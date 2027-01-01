# Rendering

The renderer is legacy OpenGL with GLSL. On macOS that means the **legacy
2.1 profile on Apple's GL-on-Metal layer** (`GL_VERSION 2.1 Metal`): QSS-M sets
no `SDL_GL_CONTEXT_*` attributes. Instancing works there via the extension
branch. SSBOs are not available. Assume any CPU↔GPU sync (glGet, client-memory
`glTexSubImage2D`, `glCopyTexSubImage2D` from the default framebuffer) is
expensive on that driver.

## Memory: cache pointers dangle

Alias model data (MDL/MD3/IQM/MD5) lives in the relocatable cache inside the
last hunk segment. When `Hunk_Alloc` grows a new segment it calls
`Cache_Flush()` (`zone.c`), freeing every cached model — including the one
being drawn.

**Never keep a `Mod_Extradata()` pointer live across a call that can
`Hunk_Alloc`**: texture loads (`TexMgr_LoadImage`, colormap textures), model
loads. Re-fetch afterwards. `R_DrawAliasModel` does this after its skin block
(`#md5crash`).

## Entity transforms

- Brush models: `R_DrawBrushModel` negates `angles[0]` before
  `R_RotateForEntity` (the "stupid quake bug").
- Alias models call `R_RotateForEntity` directly.
- So a CPU matrix built from `AngleVectors` columns `[forward, -right, up]`
  matches brushes as-is (`R_BuildBrushModelMatrix`) but **alias builders must
  set `ang[0] = -angles[0]` first**. Test with a pitched model, not an upright one.

## Instanced brush models

`gl_bmodel_instancing` (`r_world.c`) batches repeated submodels.
`R_CanInstanceBrushEntity` must mirror **every** guard in both
`R_DrawBModelDrawCache` and `R_DrawBrushModel` (`skipsubmodels`,
`r_bmodelcache`, `gl_bmodel_vbo`, grass-textured surfaces…). When touching either
draw path, diff the guard lists or instanced copies render differently from
single ones.

## Surfaces and triangulation (`#collinear`)

Polys can have more verts than `numedges` after t-junction welds
(`R_FixTJunctions`) and can carry a repaired triangulation
(`glpoly_t.tridata/numtris/centervert`).

- Emit indices via `R_EmitSurfaceIndices` / `R_NumSurfaceIndices` (may return 0).
- Size VBOs via `R_SurfaceVertCount`, never `numedges`.
- Immediate-mode paths go through `GL_PolyBegin`/`GL_PolyVert` so they draw the
  same triangles as the VBO.
- Anything that copies a `glpoly_t` must size for `numverts + centervert` and
  carry `tridata`.

## Lightmaps and dynamic lights

- Lightmap atlas pages are 512 × up to 16384. Dirty texels are tracked in a
  per-atlas tile bitmap (`dirtytiles` via `R_LightmapMarkDirtyRect`, `#lmtiles`)
  and coalesced into upload rects; every dirty path must call
  `R_LightmapMarkDirtyRect`.
- Uploads stream through a scratch PBO. Client-memory `glTexSubImage2D` blocks
  Apple GL on a GPU sync.
- With the scene cache, dlight lightmap rebuilds run on the worker thread
  (`RSceneCache_RunDlightJob`). **`R_BuildLightMap` must stay off the main
  thread**: moving it back halved fps in testing.
- `R_BuildLightMapImpl` must not `alloca` full surface lightmaps: decoupled or
  high-res BSPX lightmaps can reach megabytes and blow worker-thread stacks.
  Keep the 34×34 stack fast path with a bounds-checked heap fallback.
- `RSceneCache_MarkDlightSurfs` must stay in step with `R_MarkLights`.
- `dlightbits` is a multi-word mask: reset the **whole** array when a surface
  enters a new dlight frame, not just word `num>>5`.
- Dedicated servers never run `R_AnimateLight`, so SSQC `getlight` uses cached
  `R_AnimateServerLight` (invalidated on `PF_lightstyle`, save load, and
  `Host_ClearMemory`). In `LIGHTGRID_OCTREE`, occlusion is `numstyles == 0xff`
  (matching `ericw-tools`), while style index `255` is a valid lightstyle.

## Gamma and FBOs

GLSL gamma renders the scene into an FBO (`GLSLGamma_BeginFrame`) and
composites it; that is the default on macOS. Hardware ramps are fallback-only
(`-hwgamma`, MSAA, no FBO support).

**Any code that restores the framebuffer mid-frame must bind
`GLSLGamma_SceneFBO()`, not 0.** Grep `GL_BindFramebufferFunc(GL_FRAMEBUFFER, 0)`
when adding FBO code.

## Shaders

- `GL_GetUniformLocation` sets the program to 0 if a queried uniform is missing
  or optimised out. Every queried uniform must be used in the shader; removing
  a use means removing the query.
- CPU and GLSL copies of the same maths must match (grass: `R_DrawGrassBlade`,
  `R_GrassWindBend`, `R_GrassBladeGrow` and their GLSL twins).
- **Apple GL miscompiles alias programs recompiled during a disconnected
  `vid_restart`** (garbage skinning, "successful" link). `R_NewMap` recompiles
  them once when `gl_alias_shaders_compiled_disconnected` is armed.
  **Do not delete the old alias programs before recompiling** — a mid-session
  `glDeleteProgram` corrupts other live programs on this driver (tried and
  reverted twice). The orphaned handles are absorbed by `MAX_GLSL_PROGRAMS`
  and freed at the next bulk `R_DeleteShaders`.

## Overlays drawn in world space

Anything projected into the 3D view after the scene (autoid, grenade timer)
needs **two** hooks:

1. `V_RenderView` (`view.c`)
2. `PF_cl_renderscene` (`pr_ext.c`), used instead whenever a loaded CSQC
   overrides the view.

If the overlay reads server edicts from inside the CSQC call, `cl.qcvm` is
active: `PR_SwitchQCVM(NULL)`, switch to `sv.qcvm`, then restore in reverse.
Switching straight from one VM to another `Sys_Error`s. The 2D HUD pass in
`SCR_UpdateScreen` runs with `qcvm == NULL` and needs none of this.

## 2D drawing

- `qpic_t.width/height` are `unsigned`. `y + pic->height` with a negative `y`
  wraps to ~4e9. Cast to `int` in any new pic-drawing code.
- `Draw_String` batches a whole string; per-character `Draw_Character*` loops
  are several hundred ns per glyph on Apple GL. Prefer the string calls.
- "Quake font colours" means the three colours sampled from the loaded
  conchars — `Draw_GetConcharsCursorColorByIndex(0/1/2)` = white/red/gold —
  never fixed palette indices (replacement charsets would mismatch).
- `max_word_length` (`host_cmd.c`) is a global shared by map-description parsing,
  the `maps` command and menus. Save and restore it if you change it.

## Model files and particles

- Embedded BSP texture `source_offset` is an absolute offset into the file on
  disk; after `Mod_RealignBSPLumps` copies misaligned lumps it needs
  `mod_texturelump_shift`. `vid_restart` does not re-read textures from disk,
  so it can't verify texture-loading changes — use `imagedump`.
- **BSP visleaf indexing is `1..model->numleafs` inclusive** (`leafs[0]` is the
  solid leaf). Using `i < numleafs` silently drops the last visleaf.
- **BSP index preflight (`Mod_BSPIndicesInvalid`)** must validate only
  face-referenced edges: real maps (13 of 2,576 tested, e.g. `ctf3m8`,
  `ctfgold8`, `bluera`) carry unreferenced edges with garbage vertex indices
  and load fine; a whole-lump edge check rejects them.
- **`MD5_ComputeNormals` builds normals inward** (Quake winding). The skeletal
  shader flips them once into `lerpedNormal` for outlines and powerup shells.
- `R_CalculateAliasModelRadius`'s MD3 branch divides by 64 twice; `r_outline`
  is tuned around it, so don't "fix" it without retuning outlines.
- **FTE textured particles are 45° diamonds:** `R_AddTexturedParticle` places
  quad corners on `±pup`/`±pright`, so `rotationstart 225` displays upright.

## Liquid colors (`#autocshift`)

- One color per liquid texture, `texture_t.liquid_color`, feeds both the underwater
  fog and `gl_cshift_contents_auto`. `V_SetupLiquidColor` picks it once per view, so
  change the color there or in `Mod_DetectLiquidTexture`, never in only one user.
- A leaf doesn't know its liquid's texture. `Mod_FindLiquidLeafs` works it out at load
  and stores a texture number, not a color, so live texture reloads stay correct.
- It only searches for kinds of liquid drawn with two or more textures; the rest get their
  one texture directly. It relies on node and leaf `minmaxs` to skip far parts of the tree.
- `mnode_t` has no `parent` here, unlike most Quake engines, and its `plane` sits where
  `mleaf_t` has `parent`: ported code that climbs the tree needs its own parent table.
- `Misc/stress/test_liquid_colors.py` checks all of it without a map.

## A second view in the same frame (`#powcam`)

`R_RenderPowcamView` (`gl_rmain.c`) draws the observer powerup cam on top of
the finished main view. Things that bite when adding any such view:

- `R_Clear`'s `glClear` is unscissored: enable a scissor around the view first
  and set `r_csqc_scissor_active`/`r_csqc_scissor_box`, which passes that drop
  the scissor use to put it back.
- `R_SetupView` advances `r_framecount`, overwrites the contents colour shift
  and `v_blend`, and moves `r_viewleaf`; once-per-frame work keyed on those
  (misc_emitters, particle steps, the teleporter prepass) must check the
  view's flag (`r_powcam_drawing`, like `skyroom_drawing`).
- The renderer multiplies the view player's `angles[0]` by 0.3 on every draw,
  and first person leaves that player out of `cl_visedicts`: add them for the
  extra view and restore their angles afterwards.
- Skip `R_WarpScaleView`: force `r_scale` to 1 and `water_warp` off for the view.
- Servers only send what the observer's own position can see. CRMod lifts that
  (`viewpvsflags`) for observers whose userinfo has `scr_powcam` on; without it
  a far-away view is an empty room.
- The capture cam (`scr_powcam 2`, `SCR_CapcamUpdate`) finds each stand from the flag entity
  while the serverinfo says "at base", and the carrier from the key bits in
  `//tinfo`. Recorded demos rebuild their signon, so `CL_Record_Spawn` has to
  write any serverinfo state a view depends on, and rewinding has to undo it
  (`DFE_FLAG`, `DFE_TEAMINFO`): servers only send these when they change. For
  the same reason `tinfo.time` running out does not mean a carrier is gone.
