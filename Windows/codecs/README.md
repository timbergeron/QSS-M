# Windows codec runtime DLLs

The current MinGW and MSVC builds use source-built static libraries; see
[the static build notes](../README-static.md). The binaries described below
are retained for legacy build configurations and are not shipped in current
Windows release packages.

Legacy prebuilt Windows codec libraries.
`x64/` holds the 64-bit binaries, `x86/` the 32-bit ones, and `include/` the
shared public headers.

All DLLs are **MSVCRT-based** MinGW builds (they import `msvcrt.dll`, not the
UCRT `api-ms-win-crt-*` DLLs). Keep it that way: every other bundled DLL —
curl, zlib, the whole codec set, and the main `QSS-M-w*.exe` (built by
`windows-msys2.yml` / `build-w*.sh` on the MINGW toolchain) — is MSVCRT, and MSVCRT is
present on all supported Windows versions. The official `SDL3.dll` imports no C
runtime DLL at all. A UCRT DLL would be the odd one out
and would need Windows 10+ (or the UCRT redistributable on 7/8.1).

## libFLAC dependency trap (read before bumping FLAC)

The old self-contained `libFLAC-8.dll` (1.3.0, 2013) imported only `KERNEL32`
and `msvcrt`, so it was a drop-in file. **Modern FLAC is not.** A current
prebuilt `libFLAC.dll` pulls in a chain of transitive dependencies, and if any
are missing the DLL **fails to load silently** — FLAC music just stops working
with no error pointing at the cause. This is almost certainly why the Windows
build sat on 1.3.0 for so long: naive drop-in updates broke mysteriously.

Full dependency closure that MUST be vendored alongside `libFLAC.dll`:

```
libFLAC.dll  ->  libogg-0.dll         (also used by Vorbis/Opus)
                 libwinpthread-1.dll  (1.5.0's multithreaded encoder)
                 libgcc_s_dw2-1.dll   (x86 ONLY -- dwarf2 exception runtime)
                 KERNEL32.dll, msvcrt.dll   (system)
```

- `libwinpthread-1.dll` is vendored in **both** `x64/` and `x86/`.
- `libgcc_s_dw2-1.dll` is **x86 only** — the 64-bit DLL uses SEH and needs no
  libgcc. (`libgcc_s_dw2-1.dll` itself also needs `libwinpthread-1.dll`.)

Verify the closure after any change:

```sh
# every import must be KERNEL32/msvcrt (system) or a sibling DLL in this dir
x86_64-w64-mingw32-objdump -p x64/libFLAC.dll | grep 'DLL Name'
i686-w64-mingw32-objdump   -p x86/libFLAC.dll | grep 'DLL Name'
```

## Currently vendored versions

| Library            | Version        | Source (MSYS2 package)                     |
|--------------------|----------------|--------------------------------------------|
| libFLAC            | 1.5.0-3 (x64), 1.5.0-2 (x86) | `mingw-w64-{x86_64,i686}-flac` |
| libopus            | 1.6.1-2        | `mingw-w64-{x86_64,i686}-opus-1.6.1-2`       |
| libopusfile        | 0.12-5 (x64), 0.12 (x86) | `mingw-w64-{x86_64,i686}-opusfile` |
| libvorbis          | 1.3.7-3        | `mingw-w64-{x86_64,i686}-libvorbis`        |
| libxmp             | 4.7.4-1        | `mingw-w64-{x86_64,i686}-libxmp`           |
| libmikmod          | 3.3.16         | MSYS2 x64 `3.3.16-1`; upstream source for x86 |
| libmpg123          | 1.34.1-1 (x64), 1.33.7-1 (x86) | `mingw-w64-{x86_64,i686}-mpg123` |
| libogg             | 1.3.6          | `mingw-w64-{x86_64,i686}-libogg-1.3.6`     |
| libwinpthread      | 14.0.0.r770.g7e515116e-1 | `mingw-w64-{x86_64,i686}-libwinpthread` |
| libgcc (x86 only)  | gcc 16.2.0-7   | `mingw-w64-i686-libgcc` (monitored as `gcc-libs`) |

Package revisions are included above for the September through November 2026
refreshes. Downloads were verified against the SHA-256 hashes in the MSYS2
repository indexes.
The matching `winpthreads` package is the development package; the runtime DLL
comes from `libwinpthread`. The monitor tracks their common source version.
The r770 binaries drop the `pthread_tls_init` export. All bundled consumers
retain their required imports on x86 and x64.

Note: modern libopus/libopusfile also import `libgcc_s_dw2-1.dll` on x86 — the
same DLL FLAC needs, so no additional runtime file. `libopusfile.dll` needs
`libogg-0.dll` + `libopus-0.dll`; it does **not** need `libopusurl-0.dll` (HTTP
streaming is unused, so that DLL is intentionally not vendored).

Note: the libxmp 4.7.4 packages import only Windows system libraries, including
on x86. Earlier 4.7.x builds also imported `libgcc_s_dw2-1.dll`. Unlike opus,
libxmp's version is reported from the `XMP_VERSION` macro in `include/xmp.h`, so
that header **must** be refreshed alongside the DLL (host.c/menu.c pick it up
automatically). macOS also uses libxmp, built from its vcpkg baseline with the
matching vcpkg header rather than a separate platform-specific copy.

Note: libmikmod is disabled in the MinGW and macOS builds, where libxmp handles
module playback. It remains enabled in the MSVC project. The Windows 3.3.16 DLL
is built with DirectSound/WinMM/WASAPI output drivers, so
it imports `dsound.dll` / `user32.dll` / `winmm.dll` / `ole32.dll` (system DLLs) — these
are inert here: `snd_mikmod.c` registers only `drv_nos` and decodes via
`VC_WriteBytes`. Version is header-driven (`LIBMIKMOD_VERSION_*` in
`include/mikmod.h`). MSYS2 no longer publishes this package for x86, so that
DLL is built from the same upstream release with static libgcc; see
[`include/mikmod_config.txt`](include/mikmod_config.txt) for the source checksum
and build commands. Neither architecture needs a new runtime DLL. The x64
package was also [retired from the MSYS2 index](https://github.com/msys2/MINGW-packages/pull/33859).

Note: libmpg123 is **not linked by default** — MP3 decoding uses libmad
(`MP3LIB=mad` in the makefiles, `libmad` in the MSVC project); libmpg123 is only
used with `MP3LIB=mpg123`, which the makefiles signal to the C code by defining
`-DMP3LIB_MPG123`. The version surfaces (`Quake/host.c`, `Quake/menu.c`) use that
define to pick the mad vs mpg123 branch and report the mpg123 version at runtime
via `mpg123_distversion()` (guarded by `MPG123_API_VERSION >= 48`, since that
function only exists from mpg123 1.32; older headers fall back to printing the
API version) — so no version string needs manual bumping. mpg123
1.32+ split `fmt123.h` out of `mpg123.h`, so both headers are vendored together.
The DLL imports `SHLWAPI.dll` (system) and, on x86, the shared
`libgcc_s_dw2-1.dll`.

MSYS2 no longer publishes mpg123 for mingw32, so the x86 DLL stays at 1.33.7-1.
The x64 1.34.1 DLL keeps the same PE exports, runtime imports, and LGPL license,
and the x86 DLL exports the same names, so the 1.34.1 headers and the existing
import libraries serve both. The archive
`mingw-w64-x86_64-mpg123-1.34.1-1-any.pkg.tar.zst` matches the repository
index SHA-256 `f9f725656a2557a186255f2143979990d210425d46eba06fd8593004a13e82fe`.
Static builds use the 1.34.1 source on both architectures.

The Windows import libraries (`libFLAC.dll.a` for MinGW, `libFLAC.lib` for MSVC)
target `libFLAC.dll` and were generated with `dlltool` from the shipped DLL.
Import libraries can be kept when the DLL name and required exported symbols
remain ABI-compatible. Every updated DLL in the September through November 2026
refreshes retains all previously exported names, so the existing import libraries
were retained.
The hand-patched opus headers, which
use `<opus/...>` include paths to match the `-Iinclude` build flag, were also
kept as-is.

## Updating a codec DLL

1. Download the MSYS2 `mingw64` (x64) and `mingw32` (x86) packages from
   `https://repo.msys2.org/mingw/{mingw64,mingw32}/` and extract the `.dll`
   (they are `.pkg.tar.zst`; `tar -xf` handles them).
2. Copy the DLLs into `x64/` and `x86/`. For FLAC, regenerate the import libs:
   ```sh
   x86_64-w64-mingw32-objdump -x x64/libFLAC.dll | grep -oE 'FLAC__[A-Za-z0-9_]+' \
     | sort -u > flac.def.body   # build a LIBRARY/EXPORTS .def, then:
   x86_64-w64-mingw32-dlltool -d flac.def -D libFLAC.dll -l x64/libFLAC.dll.a
   x86_64-w64-mingw32-dlltool -d flac.def -D libFLAC.dll -l x64/libFLAC.lib
   ```
3. Verify the dependency closure (see above) and vendor any new transitive deps.
4. Update the public headers in `include/` if the ABI/version changed.
5. Keep these manifests in sync — packaging globs `codecs/*/*.dll`, but these
   lists are explicit:
   - `Quake/update.c` — `update_win_files[]` and `update_win_helper_runtime_files[]`
     (the in-app auto-updater). Missing files are tolerated per-arch, so an
     x86-only DLL listed here is simply skipped on win64.
   - `.github/workflows/windows-msvc.yml` — the required-runtime-file assertion in the
     "Prepare archive" step.
   - Hardcoded version strings (libraries without a runtime version API):
     the shared `M_Version_EnumerateLocal()` collector in `Quake/menu.c`, which
     feeds both the `version` command and version menu.
