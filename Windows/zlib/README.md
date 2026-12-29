# Bundled Windows zlib

Current Windows builds compile this version from pinned source as a static
library. See [the static build notes](../README-static.md). The DLLs described
below are retained for legacy build configurations.

Both DLLs are zlib 1.4 from the MSYS2 MSVCRT packages:

| Architecture | Package | SHA-256 |
| --- | --- | --- |
| x86 | `mingw-w64-i686-zlib-1.4-4-any.pkg.tar.zst` | `77a290882a257324c77b9d3e7c20c533fc9d261806c5ebf38eacffdd913ae946` |
| x64 | `mingw-w64-x86_64-zlib-1.4-4-any.pkg.tar.zst` | `57031061359aa7e9b6c5817dde7c175b42c87d16cece37569780bba192da697b` |

Packages come from `https://repo.msys2.org/mingw/{mingw32,mingw64}/`, with
checksums verified against the repository indexes. These retain the MSVCRT
runtime used by the other bundled libraries. Existing import libraries are
retained after checking their
required symbols against the new DLLs. `zconf.h` uses the packages' offset types
(`z_off_t` is `long`, with separate 64-bit APIs), retaining conditional header
detection so the shared header also works with MSVC.

The x86 1.4-4 package imports `libgcc_s_dw2-1.dll`, whose own runtime
requires `libwinpthread-1.dll`. Both are already retained in `Windows/codecs/x86/`;
legacy packaging must include them with zlib and curl. The current static
release packages do not use these DLLs. The package's added minizip header
installation patch does not affect the statically built zlib library.

Updated for issue #95 and refreshed to the 1.4-4 package rebuild alongside issue #116. The static source archive is zlib 1.4, verified against
the MSYS2 PKGBUILD SHA-256. Both DLLs retain every previous export and their
MSVCRT runtime dependencies. The zlib license is unchanged. Shared headers
include the 1.4 Windows large-file support while retaining portable feature
detection for MSVC.
