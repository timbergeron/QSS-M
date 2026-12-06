# QSS-M — notes for minds, artificial or otherwise

QSS-M is a Quake engine in C: id Quake → FitzQuake → QuakeSpasm → QuakeSpasm-Spiked
→ QSS-M, with large ports from Ironwail and FTEQW. It targets NetQuake multiplayer
and runs on macOS, Windows and Linux via SDL3 + legacy OpenGL.

This file is the entry point to `minds/`; the topic notes sit beside it.
They record what the code does not say on its own: invariants, traps, settled
decisions, and measurements that already answered a question. Paths in these
notes are relative to the repository root unless they are links.

Agent tools don't load this folder automatically. Start a session by pointing
yours here, e.g. "read `minds/AGENTS.md` first".

**Notes can go stale.** Every note names functions and files, not line numbers —
`grep` the name before trusting a claim. If a note is wrong, fix it in the same
commit as the code.

## Layout

| Path | What |
|---|---|
| `Quake/` | All engine source (one flat directory). `quakedef.h` is the master include. |
| `Quake/cl_*.c`, `client.h` | Client: parsing (`cl_parse.c`), demos, input, temp ents |
| `Quake/sv_*.c`, `server.h`, `world.c` | Server and physics |
| `Quake/net_*.c` | Network layer; `qsocket_t` is private to it (`net_defs.h`) |
| `Quake/pr_*.c` | QuakeC VM. `pr_ext.c` = FTE-derived extensions + CSQC/menuQC builtins |
| `Quake/gl_*.c`, `r_*.c`, `glquake.h` | Renderer. `r_world.c` world/bmodels/scenecache, `r_brush.c` surfaces + lightmaps, `r_alias.c` MDL/MD3/IQM/MD5 |
| `Quake/gl_screen.c`, `sbar.c`, `menu.c`, `console.c` | 2D: HUD overlays, menus, console |
| `macOS/QuakeSpasm.xcodeproj` | Xcode project, scheme `QSS-M` |
| `Windows/VisualStudio/` | VS solution; `Windows/build-static.py` for static builds |
| `Quake/Makefile` | Linux / MinGW |
| `Misc/` | Feature docs, test harnesses, perf write-ups (see index below) |

## Build

- macOS: run `macOS/setup-vcpkg.sh` once, then
  `cd macOS && xcodebuild -project QuakeSpasm.xcodeproj -scheme QSS-M -configuration Debug -derivedDataPath build/dd build`.
  Where the app lands depends on how it was built — see [build.md](build.md)
  before testing a binary.
- Linux: `cd Quake && make` (see `build-linux.sh`). Windows: see `BUILDING.html`.
- A green macOS build proves nothing about `#else` branches for other platforms.

## Conventions

- **Feature tags.** Changes carry a trailing comment `// woods #tagname`
  (2000+ in `Quake/`). `grep -rn "#tagname" Quake/` finds every piece of a
  feature; reuse the existing tag when extending one, invent a short new one
  for a new feature.
- **Commits:** one short lowercase subject (~7 words), no trailers. A feature
  branch lands as one squashed commit unless asked otherwise.
  - Original QSS-M work: subject only, no body.
  - **Ports** (FTEQW, Ironwail, vkQuake, QuakeSpasm, …): add a body with one
    line per upstream source, so anyone borrowing the patch can trace it:
    ```
    from ironwail: https://github.com/andrei-drexler/ironwail/commit/<sha>
    mirrors fteqw's R_DrawTextField: https://github.com/fte-team/fteqw/blob/<sha>/engine/client/cl_screen.c#L1086-L1112
    report: <issue URL, if any>
    ```
    If the port diverges from upstream, add a short prose paragraph saying how
    and why (see `git log` for "speed up connect and changelevel signon
    traffic"). Link a pinned SHA, never a branch.
- **Line endings:** `Quake/pr_ext.c` has mixed CRLF/LF. Editors that normalise
  turn a 40-line change into an 800-line diff. See [quakec.md](quakec.md).
- **New cvars and commands** get their help text (menu tooltip, `describe`,
  bare-cvar query) from the project's cvar sheet, exported to
  `Misc/qssm_pak/misc/descriptions.json`. Don't hand-edit the JSON; follow
  `Misc/descriptions.md`, then rebuild `qssm.pak` (see [build.md](build.md)).
- Keep upstream style: tabs, `Q_` string helpers (`q_strlcpy`, `q_snprintf`),
  `Con_Printf`/`Con_DPrintf` for output, `Cvar_RegisterVariable` in the
  subsystem's init.
- **C / macro footguns:** `VectorCopy(src, dst)` evaluates `dst` three times —
  never pass `arr[n++]`. Never cast an out-of-range `float` directly to `byte`
  (UB under UBSan, e.g. `(byte)ent->v.weapon` when > 255) — convert via `int`
  first. `Con_Printf` inside `SCR_UpdateScreen` recurses into
  `SCR_UpdateScreen`; use `Con_SafePrintf`.

## The traps that bite first

1. Never hold a `Mod_Extradata` / cache pointer across anything that may
   `Hunk_Alloc` (texture or model loads). The dynamic hunk `Cache_Flush`es on
   growth and the pointer dangles. Re-fetch afterwards.
2. Alias-model matrices must negate pitch; brush-model ones must not.
3. World-space overlays need a hook in **both** `V_RenderView` and
   `PF_cl_renderscene`, or they vanish whenever a CSQC is loaded.
4. Mid-frame FBO restores bind `GLSLGamma_SceneFBO()`, never framebuffer 0.
5. `GL_GetUniformLocation` zeroes the whole program if a queried uniform was
   optimised out.
6. Command lines keep only 50 argv and lose quotes — harnesses must `+exec` a cfg.
7. Running the game rewrites `config.cfg`. Test in a throwaway `-basedir`.

Details and more in the topic notes.

## Topic notes (this folder)

| Note | Read when |
|---|---|
| [build.md](build.md) | building, adding a source file, MSVC/SDL/Linux CI traps, `qssm.pak` assets, which binary you're testing |
| [rendering.md](rendering.md) | touching `gl_*`/`r_*`, shaders, FBOs, models, lightmaps |
| [quakec.md](quakec.md) | builtins, `pr_ext.c`, CSQC/menuQC, `pr_dumpplatform` |
| [networking.md](networking.md) | sign-on, entity updates, protocol extensions, demos; smoke test for connect/changelevel/demo |
| [testing.md](testing.md) | fast unit tests (no game data), then driving the engine: rcon, cfgs, timedemo, crash repro |
| [performance.md](performance.md) | before proposing an optimisation — several are measured dead ends |
| [fte-parity.md](fte-parity.md) | comparing with FTEQW or porting from it |
| [decisions.md](decisions.md) | settled product choices; don't re-propose the rejected ones |

## Existing docs in `Misc/`

- `Misc/stress/` — ~110 standalone `test_*.py` unit tests plus the randomised crash finder (`qssm_stress.py`)
- `Misc/csqcharness/`, `Misc/ssqcharness/`, `Misc/csqchud/` — QuakeC test harnesses, FTE parity audit
- `Misc/performance/` — per-investigation perf write-ups
- `Misc/sdl3/` — SDL3 migration notes
- `Misc/valgrind/` — Memcheck scenario runner
- `Misc/releases/` — release script and notes
- Feature docs: `Misc/*.md` (grenade counter, live settings, mac mouse input, UTF-8 text, …)

## Adding to these notes

Write a note when something cost real time to discover and the code won't
tell the next person: an invariant, a trap with a misleading symptom, a
measured verdict, or a decision. State the fact, why it matters, and how to
apply it. Skip anything `git log` or a quick grep already answers.
