# Performance

## How to measure

- **Release build**, quiet machine, interleaved A/B runs. The first ~20 s of a run
  can drift 30%; burn in first.
- **Never A/B a cvar against itself** in one process when it caches state —
  compare separate launches.
- Don't measure fps with `host_speeds` overhead in the loop you're judging.
- **Software GL (Mesa llvmpipe) overstates upload/bandwidth-bound work 4–6×.**
  Verify on the target GPU.
- `host_maxfps` < 0 sets only the network interval. Connected rendering is then
  uncapped (with vsync off), so per-frame CPU savings do show up as fps. Size
  wins against real frame times — players run ~300–400 fps on Apple silicon and
  ~2000 fps on desktop NVIDIA, where a fixed µs saving is ~5× larger in %.
- In-engine frame sampler: `netfps_probe <seconds>` prints average fps, the
  95th-percentile floor, worst and peak. It can be run over rcon, but its report
  arrives asynchronously — read it from `qconsole.log` (`-condebug`).
- macOS profiling: `sample $(pgrep -x QSS-M) 5 -f out.txt`. Under CSQC mods the
  render time shows up nested under `PR_ExecuteProgram → PF_cl_renderscene`;
  that is client rendering, not server QC.
- `developer 1` prints permanent breakdowns: `connect timing:`, `R_NewMap`,
  `GL_BuildLightmaps:`, `demos menu:`.

## Apple GL cost facts (M1 Pro, legacy 2.1 profile)

- A world draw ≈ 0.54 µs, a texture bind ≈ 0.65 µs.
- `glGet*` and default-framebuffer reads stall the pipeline; cache state instead.
- Client-memory `glTexSubImage2D` blocks on a GPU sync; stream through a PBO.
- Client-side vertex arrays are *slower* than immediate mode (~+70–100 µs sync
  penalty); stream dynamic geometry through a `GL_STREAM_DRAW` ring VBO
  (`R_DrawParticlesVBO`).
- Immediate-mode text: ~300–400 ns per glyph per-char vs ~10–40 ns batched.

## Measured dead ends — don't re-propose without a new workload

| Idea | Verdict |
|---|---|
| World texture arrays (fewer binds) | Not implemented. Worth ~+16% only on Peril-class maps with very many world batches (Apple GL revalidates Metal pixel formats per bind); ~0.1 ms on ordinary maps. |
| Lightmap page merging | Already effectively one page (512×16384). |
| Material-first lightmap allocation | Would undo sparse dirty-tile tracking (`#lmtiles`). |
| GPU lightstyles | `#lmtiles` tile-bitmap uploads already cut AD-class lightstyle ticks from 8–22 ms to <1 ms without GPU lightstyle complexity. |
| Rocket-trail LOD / fewer trail particles | ~90% of particle cost is fixed per frame; 4× fewer particles saved 1.7%. |
| Particle draw-call batching | No gain measured. |
| Classic particle client arrays / instancing | Client arrays regressed on Apple GL; 4-buffer ring VBO (`R_DrawParticlesVBO`) already recovered virtually all ~32 ns/particle submission cost. |
| Sprite VBO batching | ~0 sprites/frame in real demos; sprite-heavy maps already one batch. |
| Unified 2D HUD VBO batcher | After pic/number/scoreboard batching (`Draw_String` already batches), remaining `Sbar_Draw` ceiling is ~1–3% with high `Draw_Flush` ordering risk. |
| Partial initial lightmap upload | Landed, but the real win is 1–3 ms per load, not the ~20% llvmpipe showed. |

Wins that did land and their invariants are written up in `Misc/performance/`.
