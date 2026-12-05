# FTEQW parity

Much of QSS-M's extension surface comes from FTEQW via QuakeSpasm-Spiked:
`pr_ext.c` (builtins, CSQC, menuQC), `r_part_fte.c` (scripted particles), the
FTE protocol extensions in `cl_parse.c` (`PEXT2_REPLACEMENTDELTAS`,
`PEXT2_PREDINFO`). When behaviour differs, FTE is usually the reference.

## Working setup

- Keep an FTEQW clone **outside** this repo (a sibling directory works) and grep
  it directly. Finding where an FTE behaviour was introduced: `git log -S` on a
  full clone. Blame often lands on reformat commits.
- Build FTE's QC compiler from that clone: `make -C engine/qclib qcc`.
- Run FTE side by side with `-basedir B -game G -nohome +map start` (console
  goes to stdout). `Misc/csqcharness/` has an FTE differential lane and a list
  of known differences.
- When porting from FTE, follow the port rule in [AGENTS.md](AGENTS.md#conventions):
  a `from fteqw: <commit URL>` line per source commit, plus how QSS-M differs.

## Known differences

- **CSQC ABI:** QSS-M loads only CRC 5927 CSQC. FTE-default CSQC (CRC 22390)
  downloads fine but is rejected. Supporting it means mapping FTE's CSQC
  system-global layout — a separate project.
- **Dynamic lights:** FTE gates render paths on `radius` (`CL_DecayLights` zeroes
  it on expiry). QSS-M gates on `die < cl.time` in several places and also
  zeroes radius on expiry. A `lighttime 0` effect needs the lifetime floor in
  `PScript_EffectSpawned` to be visible at all.
- **Demo/protocol parsing:** with FTE replacement deltas there is no `svc_time`.
  Time is at the head of `svcfte_updateentities` (cmd 86), after an input-ack
  short when `PEXT2_PREDINFO` is set. Mirror `CLFTE_ParseEntitiesUpdate`.
- `anglemod` quantises to 360/65536 in both engines; compare angles with a
  tolerance.
