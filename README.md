QSS-M is a open source port of the original ID Software Quake. Over 25 years Quake 1.09 became Fitzquake to Quakespasm that lead to Quakespasm Spiked and now Quakespasm Spiked Multiplayer (QSS-M). NetQuake competitive multiplayer clients started with ProQuake, transitioned to Qrack or Mark V, and now QSS-M made possible by all those voluntary efforts.

https://qssm.quakeone.com

Documentation:

- 📖 [**Build QSS-M from source**](https://raw.githack.com/timbergeron/QSS-M/qsrebase/BUILDING.html) — step-by-step for Linux, macOS & Windows
- [All QSS-M Commands & Variables (Google Sheets)](https://docs.google.com/spreadsheets/d/1ubOuromaXpZonfL-eJ-KA7q-xSRiBBuSvxahzF-uFOY/edit?usp=sharing)
- [Contributor and engine notes](minds/AGENTS.md) — source layout, build traps, invariants and settled decisions, written for people and AI agents working on the code

Credits:
JPG, r00k, Spoike for [QSS](https://github.com/Shpoike/Quakespasm) and [FTEQW](https://www.fteqw.org/), Ozkan Sezer & Eric Wasylishen (Quakespasm), John Fitzgibbons (FitzQuake), Baker (MarkV), MH, Joe (JoeQuake), Andrei Drexler ([Ironwail](https://github.com/andrei-drexler/ironwail)), Axel Gneiting & temx ([vkQuake](https://github.com/Novum/vkQuake)), & [many more](https://q1tools.github.io/tree/)

<details>
<summary>Ironwail Ports & Adaptations</summary>

From [Ironwail](https://github.com/andrei-drexler/ironwail) by Andrei Drexler, a high-performance QuakeSpasm fork.

**Input, Window, and Display**

- Advanced controller support: gyro, rumble, flick stick, hot-plugging, alt-modifier binds, controller menus, and test menus
- Current desktop resolution is used on first launch instead of 800x600
- Automatic UI scaling is selected from the first-run resolution
- Window resizing support with saved window size (`vid_saveresize`)
- Mouse input is ignored until the client is ready, preventing loading/signon misfires
- Mouse sensitivity precision fix for non-integer sensitivity values
- Windows Caps Lock interception and extended scan-code fixes
- Lost-focus key hook fix for smoother multi-instance play
- Startup window raise/focus fix
- Built-in zoom controls with adjusted mouse sensitivity
- Game and server summary in the window title
- Print Screen screenshot support

**Console, Commands, and Completion**

- Console text selection, copy support, selected-text highlighting, and word-by-word cursor movement
- Console toggle handling that prevents stray accents on international keyboards
- Windowed-mode clickable console links for generated files and folders
- Fading console notifications
- Multi-column tab-completion output
- Search-match highlighting in console output, tab completion, menus, and texture filters
- Natural sorting for map and command-completion lists
- Tab completion for commands, cvars, aliases, `writeconfig`, `bind`, and `unbind`
- Tab completion for files, maps, demos, sounds, models, screenshots, and classnames
- Tab completion for video, texture, fog, sky, HUD, crosshair, color, player, and rendering cvars
- Tab completion inside quoted command arguments and bind strings
- `writeconfig` support with safer `.cfg` filename handling
- Easier command discovery with `find`/apropos behavior improvements
- Updated `version` command output
- `imagelist` and `imagedump` filtering
- Per-frame timing capture with `framecapture`, for finding stutters and comparing builds ([details](Misc/performance/framecapture.md))

**Menus, Servers, and Map Browsing**

- Mouse support for classic menus, including sliders and menu navigation
- Options/menu value display improvements
- Menu live previews for visual options, including Shift pinning (`ui_live_preview`)
- Long-name scrolling and search highlighting in menu lists
- Mods, Levels/Maps, and Skill menus
- Map list ordering and category separators
- List menus that use larger windows to show more rows, wider names, and larger previews
- Classic GLQuake, WinQuake, and DOSQuake menu backgrounds with `scr_menubgstyle`
- Map descriptions and cached map metadata
- Key setup menu that merges a mod's `bindlist.lst` with the default bindings
- Autoload last save on map restart

**Demos and Gameplay**

- Demo playback controls: pause, rewind, fast-forward, speed changes, frame stepping, and position jumps
- Demo playback overlay with configurable timeout (`scr_demobar_timeout`)
- Demo rewind keeps sounds, particles, beams, dynamic lights, stats, and screen color flashes in sync
- Underwater sound filter (`snd_waterfx`)
- `nomonsters 1` support when starting maps
- Savegame pitch-angle correction
- Background savegame writing from a main-thread snapshot, keeping large-map saves from stalling gameplay, and automatic saves at safe moments (`sv_autosave`)
- Cached QuakeC field metadata for faster savegame serialization
- Mouse look lock during scripted cameras and smoother view roll after teleporting

**Rendering, Debugging, and Compatibility**

- Centerprint background styles (`scr_centerprintbg`)
- Classic screen-space underwater warp (`r_waterwarp 1`), with the GLQuake fov-wobble retained as an option (`r_waterwarp 2`)
- Sky wind support (`r_skywind`)
- Per-map skybox caching for faster live switches
- Software-renderer emulation (`r_softemu`) with world lightmap banding (`r_softemu_lightmap_banding`)
- `gl_zfix` depth bias for eligible static brush models
- `r_showbboxes` model-type coloring and filtering
- PVS-aware entity checks for more accurate bounding-box debug overlays
- `r_showfields` entity overlay inspector
- Expanded `viewpos` output with camera position and sun angle
- Status bar and intermission fixes for large monster counts
- Higher alias model frame/mesh limits for large mods
- Corrected viewmodel interpolation for >10Hz animations
- Transparent and partly transparent MD3 skin pixels (`r_aliasalphapixels`), with glow alpha scaling from FTEQW
- Fixed upright sprite rendering with Dutch-angle cameras
- Signon buffer fragmentation and server buffer crash fixes for large maps
- Larger single-player datagram buffer for complex maps
- Particle trail emission-rate limiting
- Particle trail state tracking for cleaner demo playback and rewinds
- Particle trails restart when an entity jumps to a new position
- Classic particle rendering through a ring of streaming vertex buffers, inspired by Ironwail's GPU particle work
- External HUD/menu texture clamp and padding fixes to reduce edge bleeding
- Dynamic multi-segment hunk allocator so large maps load without needing `-heapsize`
- `Hunk_AllocNoFill` skips zero-fill on hot allocation paths
- Out-of-memory and size-overflow guards on previously unchecked malloc sites

</details>

<details>
<summary>vkQuake Ports & Adaptations</summary>

From [vkQuake](https://github.com/Novum/vkQuake) by Axel Gneiting, temx, and contributors, a Vulkan port based on QuakeSpasm.

**Rendering and Model Loading**

- Combined world-surface marking and culling, with follow-up lightmap fixes for brush submodels
- Skip sky-face scans on models without sky surfaces and clear stale sky textures when changing maps
- Draw square particles before translucent liquids and keep fog fades bounded during demo rewinds
- Improved alias-model light sampling and continued entity rendering when noclipping outside the map
- Viewmodel distortion compensation at wide FOVs (`cl_gun_fovscale`), written by Andrei Drexler from Qrack code
- Position-welded MD5 normals and a bind-pose compatibility fix for the remastered rocket ogre in Dimension of the Machine
- BSP visibility row bounds and safe handling of empty textures
- Rerelease map `dynamiclight` entities, including spotlights
- Water-aware draw order for translucent entities when `r_alphasort` is on

**Multiplayer, Physics, and QuakeC**

- Scoreboard and player color fixes for mixed legacy and userinfo updates, including connecting and departing players
- Multiplayer setup supports more than four players without command-line flags. Dedicated servers skip input polling, and multiplayer hosts keep running at full speed when unfocused.
- Cached pusher candidates for maps with many entities, cached brush-model candidates for client-side traces, and cached world faces for QuakeC `getsurfacenearpoint`
- Smoother monsters riding moving platforms (`sv_smoothplatformlerps`)
- Full replacement-delta resets clear stale entities and reset interpolation
- Reliable delivery of late multicast initialization data and corrected packet space checks for sounds and particles
- Reuse freed QuakeC string slots and accommodate larger mods with a higher QuakeC runaway-loop limit
- Quake 2021 rerelease builtin remapping and compatibility stubs for rerelease debug-draw calls

**Compatibility and Diagnostics**

- Quake 64 BSP and sky support, plus localized strings for the Quake rerelease
- Loaded-map checksums and source diagnostics
- Windows backslash support in directory creation
- Skip forced console screen updates during startup and report SDL errors for failed video setup

</details>

<details>
<summary>FTEQW Ports & Adaptations</summary>

From [FTEQW](https://www.fteqw.org/) by Spoike and the FTE team ([source](https://codeberg.org/fte-team/fteqw), [GitHub mirror](https://github.com/fte-team/fteqw)). Some of these features reached QSS-M through QuakeSpasm Spiked.

**Networking and Multiplayer**

- FTE protocol extensions through QuakeSpasm Spiked, including replacement-delta snapshots, sound and particle packet splitting, and sound flags for reliable and single-client delivery
- FTE-compatible chunked downloads with QSS-M request pacing, retransmission, and shared server bandwidth limits
- WebRTC/ICE transport and secure WebSocket and DTLS support where TLS is available
- Server-side hitscan lag compensation (`sv_antilag`) and optional minimum-ping simulation (`sv_minping`)
- Network diagnostics panel drawing on FTEQW, DarkPlaces, and ezQuake, plus FTE-style server developer diagnostics
- Connection and CSQC status report (`cl_status`), server command timer (`sv_settimer`), FTE server detection, and VoIP microphone gain and state fixes

**QuakeC and Mod Compatibility**

- CSQC HUD overlays and lifecycle callbacks, including world loading, entity spawning, scoreboard updates, and renderer restarts
- Automatic download of a server's `csprogs.dat` (`cl_download_csprogs`), cached by hash
- CSQC clocks, frustum checks, view and input controls, render-entity queries, and queued 3D scene polygons
- CSQC entity sound controls and queries, particle builtins, dynamic-light queries, MD3 tag queries, and wrapped text fields
- CSQC and MenuQC builtin numbering, rotated picture drawing, resource and player queries, and extension reporting by VM
- QuakeC file searches and streams across loose files and PAK/PK3 archives, including seek support for compressed PK3 entries
- QuakeC hash tables, and string, vector, digest, and entity builtin fixes, plus server effect messages and temporary entities with FTE-compatible encodings
- Copy QuakeC lightstyle and precache strings so they stay valid for saves and late-joining clients
- Rerelease player weapon-switch preferences and rotating brush model compatibility based on FTEQW precedent
- More stable collision clipping and fixes for ladders, swimming monsters, and toss physics
- External entity file lookup (`external_ents_dir`) and QSS/FTE `bindlist.lst` compatibility
- Map-scoped `_cvar_` overrides that preserve player settings, plus server-controlled cvars and `v_cshift`

**Rendering, Audio, and Client Controls**

- Scriptable particles, model and sprite trails, styled dynamic lights, and fullbright entity effects
- Teleporter refraction (`r_telestyle 2`) and reflection (`r_telestyle 3`); `0` and `1` keep the classic surface. QSS-M renders the extra views at half width and height, keeps the main view's scene cache, skips teleporters hidden behind walls or off screen, shares views between matching faces, and redraws them at up to 240 Hz rather than in every frame. `r_telestyle_detail` sets what those views draw: `2` everything, `1` (default) no outlines or shadows, `0` no particles either.
- World-space item timer rings for observers, including later work from the QW-CTF fork of FTEQW
- Angled sprites and grouped-frame replacement textures, rotating skyboxes using `skyrotate` and `skyaxis`, and water fog adapted from JoeQuake and FTEQW
- FXAA, FTE-style `nll` texture filtering, and dynamic-light cleanup when disabling `r_dynamic`
- Named music tracks and extensible PCM WAV sound effects, plus zero-sample sound messages that stop an entity channel
- Faster demo seeking by time, frame, or marker, observer player-name display (`scr_autoid`, also sourced from JoeQuake), and top-down chase camera modes
- Viewmodel offsets (`cl_gunx`, `cl_guny`, `cl_gunz`) and an unfocused frame-rate cap (`cl_idlefps`)
- View-height adjustment (`v_viewheight`, also sourced from Qrack and ezQuake) and overlapping movement-key handling (`cl_iDrive`, also sourced from ezQuake)
- Console history privacy (`con_savehistory`) and FTE-inspired changed-cvar filters for `cvarlist`

</details>

```
timbergeron@gmail.com | discord.quakeone.com (woods#3451)
```
