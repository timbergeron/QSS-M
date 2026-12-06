# Testing

## Fast unit tests (no window, GPU or game data)

Run these first — they take seconds.

- **`Misc/stress/test_*.py`** (~110 files). Most splice real functions out of
  `Quake/*.c` by name, compile them with a small harness under ASan/UBSan, and
  assert on the results. Needs only Python 3 and a C compiler:
  ```sh
  python3 Misc/stress/test_utf8_to_quake.py
  ```
  A handful are `unittest` modules
  (`python3 -m unittest discover -s Misc/stress -p test_<name>.py`), and about a
  dozen drive a real build — those take the engine path and `--paks` as
  arguments; read the file's docstring before running one. CI runs a subset
  (`linux.yml`, `windows-mingw.yml`).
- **`make -C Misc/netdiag_test`** — netgraph collector under ASan/UBSan.
- **`Misc/chat_translate/run_tests.sh`** — chat-translate service and client
  (needs that feature's venv; see its README).
- **Node validators (CI):** `node --test .github/scripts/*.test.js`,
  `node .github/scripts/descriptions.js --validate`,
  `node .github/scripts/update-map-catalog.js --validate`.

**Writing a new unit test:** copy the pattern of an existing `test_*.py`
that covers a nearby file — extract the function by its declaration text,
stub what it calls, compile with `-fsanitize=address,undefined`. Because the
test reads the live source, it breaks loudly when the function is renamed
instead of testing a stale copy.

# Driving the engine from scripts

## Ground rules

- **Use a throwaway `-basedir`.** The engine rewrites `config.cfg` (gamedir,
  `configs/`, mod root) on quit, so archived cvars from one run leak into the
  next, and testing against a real install changes the user's settings. Build
  the sandbox from symlinks to the real `id1/` paks; never symlink `id1/`
  itself. Also place `qssm.pak` (and `quakespasm.pak`) in the **basedir root**,
  not `id1/`, or engine assets (`shellmap.tga`, `descriptions.json`, particle
  cfgs) silently fail to load.
- **Shareware blocks loose files in subdirectories.** With only `pak0.pak`,
  `COM_FindFile` refuses loose paths containing `/`. Use registered paks.
- **Argv is capped at 50 and quotes are lost** (`MAX_NUM_ARGVS`). Put settings
  in a cfg in the gamedir and `+exec` it, or the trailing `+map` silently
  vanishes and the engine sits at the console.
- A leading `-` inside a `+command` is eaten by the argv parser; put such
  commands in the cfg. `r_part_maxparticles` is latched in `PScript_Startup`
  (`+r_part_maxparticles` on the command line is ignored — set it in
  `autoexec.cfg`).
- Two `+map` arguments don't work — the second aborts the first mid-signon.
- **`wait`-spam cfgs don't work for post-spawn actions.** The client's signon
  commands queue behind the waits, so it never spawns, and `setpos` runs
  pre-spawn and gets overwritten.
- **No headless client via SDL env vars.** `SDL_VIDEODRIVER=dummy`/`offscreen`
  still creates an OpenGL window/context; `-dedicated` is the only headless
  path and is server-only.

## Recipes

**Live control via rcon** (position benchmarks, screenshots, map changes):
put `rcon_password <pw>` and `listen 1` in the exec'd cfg (`listen 1` opens
UDP 26000 without forcing deathmatch, unlike `-listen N`). Send NetQuake
control packets to 127.0.0.1:26000:

```python
body = b'\x05' + pw + b'\x00' + cmd + b'\x00'          # CCREQ_RCON
pkt  = struct.pack('>I', 0x80000000 | (len(body) + 4)) + body
```

Replies come back as UDP (skip the 5-byte header). rcon only works while a
local server is active. Anything that ends the local server (`timedemo`,
`disconnect`) ends the session via `Host_EndGame`.

**Disconnected-state bugs:** rcon can't reach them (it implies a running server).
Write a loose `id1/quake.rc` without `startdemos`, ending in the command under
test, with `echo MARKER` lines around it. Crash = the trailing marker never
prints. `cl.entities` is NULL only at first boot before any demo or connect.

**Benchmarks with timedemo:** a timedemo leaves the engine at the console; add a
temporary `-benchquit` hook in `CL_FinishTimeDemo` for scripted loops.
Multi-map demos can't be timedemo'd — the map change ends it instantly
(`-1 frames 0.0 seconds`).

**Deterministic QC screenshots:** let the QC itself fire
`localcmd("screenshot tga\n"); localcmd("quit\n");` after N frames. Turn off
HUD widgets that draw after `CSQC_DrawHud`. `screenshot tga` is uncompressed
24-bit BGR bottom-up, easy to parse with the standard library.

**Randomised crash finding:** `Misc/stress/` (`qssm_stress.py`). It needs engine
`-stress` hooks applied first — see its README.

**Unattended multi-stage scripts and clean quit:** `connect.cfg` auto-execs
~0.9 s after every `signon 4` (map load, changelevel, demo, reconnect) — chain
stages through `connect.cfg` + an `alias` instead of `wait`-spam or engine
hooks. Plain `quit` opens a confirm dialog when `key_dest != key_console`
(`signon 4` sets `key_game` when focused), so end unattended scripts with
`menu_main; toggleconsole; quit`.

**Updater and App Translocation (macOS):** the macOS update helper *is* the
bundle's own executable, so relaunches must use `open -n` (plain `open`
activates the live helper and drops `--args`). Reproducing App Translocation
needs a **notarized** build zipped and quarantined **on the zip** before
`ditto -x -k` (ad-hoc/Debug builds hang under AMFI; setting
`com.apple.quarantine` directly on a notarized `.app` auto-approves and runs in
place).

## macOS traps that look like engine hangs

- **"Reopen windows?" modal:** after crashes or kills, macOS blocks launch
  *before any engine code runs*, leaving a 0-byte `qconsole.log`. Pass
  `-ApplePersistenceIgnoreState YES`.
- **App Nap** throttles background windows. Pass `-NSAppSleepDisabled YES`.
- `~/Library/Logs/DiagnosticReports/*.ips` is machine-global. Match the `pid`
  field to your run.
- A slow first status after `map` is level loading; compare frame/time deltas
  between two samples before calling it a hang.
- `Con_Printf` doesn't reliably reach a bundle's stdout; `echo` and stderr do.
- The `Sys_Error` banner is `QUAKE ERROR:`.

## Verifying changes

- `vid_restart` is a no-op unless a video cvar changed (`vid_changed`), and it
  does not re-read textures from disk.
- Sparkle and seam bugs show while moving, not standing still.
- Perf claims need a Release build on a quiet machine — see
  [performance.md](performance.md).
