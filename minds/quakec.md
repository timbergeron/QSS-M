# QuakeC VM, extensions, CSQC

## `pr_ext.c` line endings

`Quake/pr_ext.c` is mostly CRLF with a few hundred LF-only lines. Any tool that
rewrites the whole file normalises them and a small edit becomes a diff of
hundreds of lines.

After editing, compare:

```sh
git diff --numstat Quake/pr_ext.c
git diff --numstat --ignore-cr-at-eol Quake/pr_ext.c
```

If they disagree, restore the file (`git checkout -- Quake/pr_ext.c`) and
re-apply the change byte-precisely (e.g. a Python `open(path, 'rb')` replace
whose anchors carry the neighbouring lines' real `\r\n` or `\n`). Then check the
two numstats agree.

## Builtins bound by name (`#0`)

`extensionbuiltins[]` rows with `documentednumber == 0` (the `ex_*` rerelease
builtins) are bound **by name**:

1. `PR_InitExtensions` gives them pseudo-numbers counting down from 1024.
2. `PR_EnableExtensions` rewrites the QC function's `first_statement` to
   `-number`.
3. The first call lands in `PF_Fixme`, which finds the row, caches the real
   handler and calls it — one warning per progs load, not per call.

A missing or commented-out row is **not** a silent no-op: it leaves
`first_statement == 0` → `PR_RunError("unimplemented builtin #0 - <name>")` →
the level drops.

The `desc` field's lowercase **`stub.`** prefix is load-bearing (case-sensitive
`strncmp`) in three places: `PF_Fixme` (warning vs debug print),
`PF_checkbuiltin` (reports false while unbound), and `pr_dumpplatform` (lists it
under stubs). Reuse `PF_void_stub` for no-op handlers. In `typestr`, use
`QSSDEP` for deprecation; a bare `DEP` is undefined in the dumped defs.

## CSQC / menuQC

- QSS-M accepts CSQC progs with header CRC **5927** only. FTE-targeted CSQC
  built against FTE's standard defs (CRC 22390) is rejected even after
  `cl_download_csprogs` fetches it. Check bytes 4–8 of a `.dat` before promising
  a mod works.
- menuQC CRC is 10020.
- Generate matching defs with `pr_dumpplatform -Tcs -O <name>` or
  `-Tmenu -O <name>`, run from a cfg — command-line `+cmd -arg` loses
  everything starting with `-`.
- Use `__double` in `typestr`, not `double` (fteqcc needs `-Kdouble` for the
  plain keyword).
- Many builtins have different numbers in menuQC (`documentednumber_menuqc`).
- No int64 opcodes in the VM: `__int64` builtins can only be passed through.

## Two VMs, one active

`PR_SwitchQCVM` `Sys_Error`s if a VM is already active. To call into `sv.qcvm`
from code running under `cl.qcvm`: switch to `NULL`, then to `sv.qcvm`, then
restore in reverse.

## Compiling test QC

fteqcc: shallow-clone FTEQW, `make -C engine/qclib qcc` → `fteqcc.bin`.
fteqcc has no exponent literals (`1e30` won't compile). Harnesses:
`Misc/csqcharness/`, `Misc/ssqcharness/`, `Misc/csqchud/`.
