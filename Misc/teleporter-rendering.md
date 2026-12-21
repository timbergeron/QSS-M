# Teleporter rendering review

`r_telestyle 0` and `1` use the classic surface. Style `2` uses FTE's
refraction shader; style `3` adds its reflection pass. Distortion strengths
remain fixed at `1.0`, and targets remain half the viewport's width and height.
`r_telestyle_detail` controls what the extra views draw (see below). Ripples
move at 0.6 of FTE's speed.

Surfaces count as teleporters when their texture name starts with `*tele`, or
when every face using a `*` texture touches a `trigger_teleport` brush and at
least one of them is not horizontal (maps such as q1q3hektik name theirs
`*prtldg`). Flat-only textures stay water because they are usually pools with a
trigger underneath. Detected teleporters also follow `r_telealpha` instead of
`r_wateralpha`. `developer 1` prints each texture detected this way at load.

Ripples come from the texture's brightness. When over two thirds of it is flat,
as with subterfuge's starfield, that leaves a still mirror with a few dimples,
so a built-in pattern matched to id's `*teleport` is used instead. A
`textures/#<name>_norm` replacement still takes priority.

## Paced extra views (December 2026)

At 4K on an RTX 4070 each extra view cost the GPU about 0.02 ms but the CPU
0.05-0.14 ms, spread over target setup, world, models and particles. Style 3
drew three of them per teleporter in every frame, far more often than a display
can show at 1,500 fps.

- An image on screen is redrawn every `TELEPORT_IMAGE_INTERVAL` (1/240 s). The
  images take turns, oldest first, so three images at 720 fps cost one extra
  view per frame instead of three. Rounding error in the number of redraws
  carries to the next frame and equally old images alternate, so each image
  gets its full rate at any frame rate and with uneven frame times. At or below
  240 fps every frame still redraws every image, so nothing changes there,
  speed included.
- Each image remembers the matrix that rendered it, and the shader looks the
  face up through that matrix. Turning is therefore exact, and moving only
  delays the parallax behind the face by a few milliseconds.
- An image is redrawn at once if it is missing, older than two intervals, from
  before a camera jump, or no longer covers what the view shows on the plane
  (`R_TeleportImageCovers`). Such redraws do not use up the other images'
  turns. `cl.time` counts as age too, for captures that outrun the clock.
- Timedemos and frames with several views (stereo, CSQC insets) never reuse
  images.
- Scene caches built for teleporter views stay current for 50 ms after use
  instead of three frames, because their images now skip frames.

Median FPS, 3840x2160, `r_telealpha .6`, `r_telestyle_detail 1`, uncapped, with
the camera sweeping 20 degrees and 50 units either way in front of the teleporter:

| View | Style 1 | Style 2 before -> after | Style 3 before -> after |
| --- | ---: | ---: | ---: |
| bravado | 2,642 | 2,312 -> 2,569 | 1,442 -> 2,426 |
| aerowalk | 2,574 | 1,977 -> 2,508 | 1,570 -> 2,428 |

In a frozen scene, reused and fresh images were identical with a still camera.
After a 1.5 degree turn or a 2 unit move with refreshing disabled, at most 1.3%
of pixels differed by more than 8 levels. `test_teleport_occlusion.py` checks
each image's refresh rate from 60 to 2,000 fps with even and uneven frame times,
and timers in the engine showed 240-242 Hz per image at caps from 250 to 1,000.

## Cheaper extra views (September 2026)

Each teleporter plane costs a full scene render per pass. Measured at 4K on
aerowalk, style 3 cost ~0.66 ms per frame with one teleporter in view and
style 2 about half that; four planes rendered even when no teleporter was on
screen, because every face in the visible leaves that faced the eye was kept.

- Faces entirely behind the eye or projected off screen are no longer
  collected, and the draw path skips them instead of sending the whole chain
  through the classic fallback.
- Plane slots persist across views (matched by normal and distance, least
  recently seen evicted) so each keeps its images. Every teleporter face the
  main view draws is wrapped in a samples-passed occlusion query. A plane
  whose newest finished query found no pixels skips its extra views and shows
  its last images; it is still re-rendered every fourth view, so an image is at
  most three views old when the plane comes into sight. Results are read only
  once available and unknown planes always render.
- A teleporter is a thin slab, so both faces point at the eye. The farther
  face reuses the nearer face's refraction, which looks through the same eye
  and differs only by what lies inside the slab; the nearer face renders over
  both faces' screen area and visibility. Reflections mirror about each face's
  own plane and stay per face (sharing them changed oblique views visibly).
- `r_telestyle_detail 1` (default) omits model outlines and entity shadows from
  the half-resolution, distorted extra views, `0` also omits particles, and `2`
  draws everything.

| aerowalk view | Style 1 | Style 2 before → after | Style 3 before → after |
| --- | ---: | ---: | ---: |
| teleporter in plain view | 1,804 | 1,137 → 1,519 | 818 → 1,186 |
| mixed, some hidden | 2,204 | 1,465 → 1,877 | 1,114 → 1,406 |
| mostly hidden | 2,202 | 2,076 → 2,159 | 1,838 → 1,980 |
| hidden behind walls (occlusion alone) | 2,007 | 959 → 1,575 | 548 → 1,198 |

`Misc/stress/test_teleport_occlusion.py` covers the screen-bounds rejection,
query read-back, skip decisions, face queries, slot reuse and face sharing.

## Changes from the September 11 review

- Save and clear `skyroom_drawn` while rendering subviews, and keep skyroom
  rendering out of the main-view teleporter target path. Subviews draw the
  ordinary sky; they do not recursively render another skyroom.
- Publish the shader only after all uniform lookups succeed. A failed link or
  lookup disables the path until GL reinitialization instead of retrying each
  frame and filling the program table. Precompile active styles at `R_NewMap`,
  after rebuilding a connected video context, and when enabling the effect
  after signon. Disconnected restarts defer compilation until map setup.
  Compiler diagnostics temporarily suppress screen updates to prevent
  reentrant rendering during setup. The existing lazy fallback remains for
  style changes between map setup and signon, or custom client scenes.
- Union visibility from both sides of every collected coplanar face. A probe
  in solid or sky uses the viewer's visibility instead of silently requesting
  the entire map. Each plane/pass remembers its last merged leaf to avoid
  repeated decompression and union work for adjacent faces; the memo resets
  when targets are collected for the next view.
- Maps vised with opaque liquids (jndm6) cannot see out of a teleporter slab,
  which left its refraction black. When the liquid leaf behind a face does not
  see the first open leaf beyond it, add that leaf's and the viewer's visibility.
- A teleporter face on a solid wall (travelert6) has nothing behind it, so its
  refraction showed distant rooms beyond the wall. Such planes skip the
  refraction pass: style 2 shows the classic warped texture and style 3 a
  rippling mirror of its reflection.
- Replace per-efrag visible-list searches with a separate subview stamp.
- Mark which brush models contain teleporters at load time, avoiding surface
  scans for other models. Maps without usable teleporter normal maps skip
  preparation. Unsupported textures remain exclusively in the cached water
  batches, preventing double drawing when normal-map loading fails. Hidden
  world rendering also skips preparation, and disabled entity rendering skips
  the entire brush-entity collection loop.
- Build brush transforms and model-space eye positions on the CPU. Preserve
  the current stereo eye offset, all four entity scaling pivots, and the
  `gl_zfix` origin nudge used when drawing moving brush models.
- Avoid repeating world dynamic-light marking between subviews. Visibility
  walks and necessary lightmap updates still run per view.
- Cull subview leaves, surfaces and models against the distortion-padded
  sample rectangle and the oblique near plane before updating lightmaps or
  submitting draws. Extract these planes from the actual projection/view
  matrices so reflected views and stereo skew use the same bounds as the GPU.
  Restore the ordinary four-plane frustum with the main view, including aborts.
- Validate framebuffer completeness when allocating each target, rather than
  querying it for every subview every frame. Reuse the depth/stencil attachments
  until resize or context teardown; newly allocated targets are checked again.
- Store generated normal maps in owned heap memory rather than the fixed
  zone. Generate them before diffuse upload, use a name without `*`, and
  protect retained pixels from in-place upload processing. This prevents
  `r_fastturb` and reloads from destroying the distortion map.
- Restore renderer and framebuffer state through an abort handler called by
  `Host_Error` and `Host_EndGame`, including depth/stencil write masks.
- Release reflection targets when switching to style 2 and all targets when
  switching to the classic styles. Unbind newly allocated attachments, bind
  a complete texture to the unused style-2 sampler, and explicitly disable
  attribute array 0 before immediate-mode drawing.
- Honor liquid/entity alpha, consistently classify uppercase `*TELE`
  surfaces (also `*LAVA` and `*SLIME`), preserve player pitch between main views, and damp a reflected
  player copy even when the real player was already visible. Attached
  viewmodels no longer cast shadows into subviews.

## Findings checked against local FTE source

The unusual Fresnel calculation is present in FTE's `altwater.glsl`, including
the exponent-5 behavior when the generated material says `FRESNEL=4`. It is
preserved for visual compatibility. FTE uses model-space vertex normals and
eye positions; transforming just the shader's Normal uniform to world space
would change that convention.

FTE's `GLBE_GenerateBatchTextures` returns false at the recursion limit, and
its caller skips the batch. The proposed classic-water fallback there would
change FTE's behavior. Style 2's unlit diffuse sampling is also present in FTE.
These behaviors and the existing linear normal-map filtering were retained.

Teleporter polygons already contribute to `rs_brushpolys` in surface marking,
brush-model traversal, or the cached polygon count. Only the draw-pass count
is incremented in the shader path; another polygon increment there would
double-count those surfaces.

## Bravado performance investigation

The local FTE `engine/gl/gl_rmain.c:GLR_DrawPortal` adds the portal's clipping
plane to CPU frustum culling. QSS-M previously applied that plane only in the
GPU projection, so it still chained, lit and submitted geometry that was
entirely clipped away. The new CPU frustum also narrows the four side planes
to the existing distortion-padded scissor rectangle. FTE splits portal batches
by plane in `engine/gl/gl_model.c`; Bravado's closely spaced portal faces do
require separate views with that approach too.

Local before/after measurements used Bravado SHA-256
`5f382d591ef5080322c4f8a2da07b22795c66104a7b9a2baccd4e72789d0789d`,
1024x768, Mesa llvmpipe with `LP_NUM_THREADS=2`, `r_scenecache 1`,
`r_telestyle 3`, default effect strengths and half-resolution targets.
Temporary instrumented builds kept `timerefresh` at a fixed camera for 128
frames, using double-precision timing. Each result is the median of three runs
after one warmup; before/after runs were sequential and did not overlap builds.

| Camera (`setpos` arguments) | Extra views | Brush surfaces submitted, before → after | Frame time, before → after |
| --- | ---: | ---: | ---: |
| `-16 1100 24 0 90 0` | 4 | 924 → 694 | 42.35 → 38.27 ms |
| `0 448 24 0 180 0` | 2 | 449 → 287 | 40.31 → 33.65 ms |
| `200 800 100 0 135 0` | 4 | 912 → 325 | 36.06 → 34.31 ms |
| `-16 1100 24 0 270 0` | 2 | 715 → 123 | 39.95 → 34.32 ms |

These are 5–17% reductions in total software-rendered frame time, with timing
noise still present. The deterministic submission counts drop 25–83%.
Style-1 control medians stayed within approximately 4%. These measurements do
not predict Apple GL FPS or establish parity with FTE; no runnable FTE build
was available on this Linux host. The temporary benchmark scripts, instrumented
sources and binaries are in `/tmp/qssm-bravado-perf` for this session.

Fourteen controlled before/after Bravado captures (seven cameras, styles 1
and 3) were pixel-identical below the console notification area. They include
close, oblique and reverse-side views; `cl.time` was fixed for the capture and
animated entities were hidden in both builds. Initial captures with entities
enabled exposed different pickup rotations even in the style-1 controls, so
those were not used for exact comparison. Entity/brush rendering, dynamic
lighting and state restoration also passed the regular renderer test suite.

## Remaining limits

The scene-cache worker must finish pending writes before legacy subviews use
the same lightmap storage. Removing this wait or caching subviews requires
further renderer work. Shadows and lightmap updates still contribute to the
cost of extra views; rendering statistics include their work, and sound
updates remain enabled during expensive rendering.

The 16-plane cap, allocation reuse between views, and classic fallback on
overflow remain. Overflow selection is not sorted by screen area, and an
unmatched face can still send its chain through the classic path. Normal
maps are still generated at map load so runtime style switching has the data
available. There is console/README documentation but no menu entry.

## Validation

- `make -C Quake -j4` with the normal `-Wall` flags.
- `python3 Misc/stress/test_teleport_scissor.py`: 3,520,920 sample taps,
  coplanar bounds/PVS union, per-plane/pass leaf memoization and reset,
  missing-normal cache fallback, solid probes, and close/transformed surfaces.
  Also verifies CPU frustum inclusion against inverse-projected GPU samples
  with reflection, stereo skew, and oblique clipping, and rejects outside boxes.
- `xvfb-run -a python3 Misc/stress/test_teleport_gl.py`: link/uniform failure
  injection, shader warmup and connected/disconnected restart lifecycle,
  8,640 transforms compared with OpenGL (including `gl_zfix` and static/moving
  entities), abort restoration, and target cleanup on style changes. Actual GL
  framebuffer checks cover attachment reuse, validation only on allocation,
  resize/context teardown, and an injected completeness failure.
- `xvfb-run -a python3 Misc/stress/test_teleport_scenecache.py --basedir /path/to/quake`:
  cached/uncached rendering, style changes, moving/baked brush models,
  dynamic lighting, resizing, map changes, uppercase textures, entity alpha,
  and `r_fastturb` across forced video restarts. Also covers a disconnected
  restart followed by loading another map. The test explicitly marks video
  settings dirty because `vid_restart` otherwise does nothing.

Runtime checks used Mesa software rendering. This review did not measure
hardware FPS gains or establish performance parity with FTE.

The QSS-M Xcode scheme's source membership was checked, but `xcodebuild` is
unavailable on this Linux host. Shipping-target compilation remains unverified
until the following is run on macOS:

```sh
xcodebuild -project macOS/QuakeSpasm.xcodeproj -scheme QSS-M -configuration Debug build
```

Apple GL runtime validation is also still pending: view a teleporter with
`r_telestyle 3`, change a video setting and apply `vid_restart`, then change
maps and view another teleporter. Include a restart while disconnected followed
by loading a map. This is needed to check Apple's GLSL 1.10 immediate-mode
path and packed depth/stencil framebuffer support; Mesa results do not verify
either on Apple hardware. Precompilation avoids the explicit first-visible
shader compile but does not establish that this shader suffered the alias
shader's Apple driver issue, or that all first-draw driver work is eliminated.
