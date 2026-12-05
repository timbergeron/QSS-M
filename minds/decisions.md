# Settled decisions

Product choices that were made deliberately. Proposals that reverse them were
already considered and turned down; reopen one only with new information.

- **Grenade counter is a hosting aid only.** `scr_showgrenadecounter` 1 and 2
  share the same rules: require `sv.active` and time only the view player's own
  grenades. No client-side fuse estimation for remote servers or demos —
  working in multiplayer would be a regression here, not a fix.
- **UI colours come from the loaded conchars** (white/red/gold via
  `Draw_GetConcharsCursorColorByIndex`), one meaning per colour. No hard-coded
  palette indices.
- **Slime/lava particle looks are config + pak only** (`qssm_slime.cfg`,
  `qssm_lava.cfg`, opt-in via `r_particledesc`). An engine feature that read
  surface textures back at map load was rejected.
- **CSQC parity with FTE-built mods** depends on the CRC gate; see
  [fte-parity.md](fte-parity.md). Don't promise it per mod without checking.
- **`#smartafk` / `cl_afk` is legacy and low value.** It's fine to drop or
  override it during migrations.
