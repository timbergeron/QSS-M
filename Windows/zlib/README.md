# Bundled Windows zlib

Current Windows builds compile this version from pinned source as a static
library. See [the static build notes](../README-static.md). The DLLs described
below are retained for legacy build configurations.

Both DLLs are zlib 1.4 from the MSYS2 MSVCRT packages:

| Architecture | Package | SHA-256 |
| --- | --- | --- |
| x86 | `mingw-w64-i686-zlib-1.4-3-any.pkg.tar.zst` | `90f78f8d78bafba0f1d0656b2fd34aec85ac136899624852af8abea3eb647940` |
| x64 | `mingw-w64-x86_64-zlib-1.4-3-any.pkg.tar.zst` | `5b9d8501886814d21a621635c28855737218c21dac97701a71b66e4ae8cd5e7e` |

Packages come from `https://repo.msys2.org/mingw/{mingw32,mingw64}/`, with
checksums verified against the repository indexes. These retain the MSVCRT
runtime used by the other bundled libraries. Existing import libraries are
retained after checking their
required symbols against the new DLLs. `zconf.h` uses the packages' offset types
(`z_off_t` is `long`, with separate 64-bit APIs), retaining conditional header
detection so the shared header also works with MSVC.

The x86 1.4-3 package imports `libgcc_s_dw2-1.dll`, whose own runtime
requires `libwinpthread-1.dll`. Both are already retained in `Windows/codecs/x86/`;
legacy packaging must include them with zlib and curl. The current static
release packages do not use these DLLs. The package's added minizip header
installation patch does not affect the statically built zlib library.

Updated for issue #95 and refreshed to the 1.4-3 package rebuild for issue #109. The static source archive is zlib 1.4, verified against
the MSYS2 PKGBUILD SHA-256. Both DLLs retain every previous export and their
MSVCRT runtime dependencies. The zlib license is unchanged. Shared headers
include the 1.4 Windows large-file support while retaining portable feature
detection for MSVC.
