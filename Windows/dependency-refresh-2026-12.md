# December 2026 dependency refresh

This refresh addresses dependency notification [#109](https://github.com/timbergeron/QSS-M/issues/109).

| Dependency | Baseline | Action |
| --- | --- | --- |
| curl | 8.24.0-1 | Windows static source and legacy Schannel DLLs updated to 8.24.0; public headers refreshed (comment-only changes) |
| zlib | 1.4-3 | Legacy MSYS2 DLLs refreshed; the recipe change only fixes the minizip pkg-config file and serializes the build. The static source is unchanged |
| GMP | 6.3.0-3 | Baseline only; the rebuild adds `-std=gnu17` for GCC 16. The static build already compiles GMP with `-std=gnu11`, and the source is unchanged |

## Provenance and licensing

The curl 8.24.0 source SHA-256 `fc2186817a3966cc99567da5d7284bcd5ed0538d654a634f666ebeeeebe4b174`
matches the MSYS2 8.24.0-1 PKGBUILD. Legacy curl is still built locally with
Schannel and Windows IDN, with zlib as its direct bundled dependency; see
`curl/README.md`.

curl 8.24.0 drops NTLM support, and SMB with it. QSS-M sets no HTTP or proxy
authentication options and uses no SMB URLs, so nothing in the engine changes.

The zlib archives were verified against the SHA-256 fields in the MSYS2
repository indexes downloaded on December 11, 2026:

| Package | SHA-256 |
| --- | --- |
| `mingw-w64-i686-zlib-1.4-3-any.pkg.tar.zst` | `90f78f8d78bafba0f1d0656b2fd34aec85ac136899624852af8abea3eb647940` |
| `mingw-w64-x86_64-zlib-1.4-3-any.pkg.tar.zst` | `5b9d8501886814d21a621635c28855737218c21dac97701a71b66e4ae8cd5e7e` |

The licenses are unchanged.

## Validation

- Both curl DLLs export the same 101 names as 8.23.0, so the existing import
  libraries are retained. They import only Windows system DLLs, `msvcrt.dll`
  and the bundled `zlib1.dll`; every zlib symbol resolves against the bundled
  DLL. They no longer import `ADVAPI32.dll`. No UCRT dependency is introduced.
- Both zlib DLLs keep the same 97 exports and the same imports. The x86 DLL's
  `libgcc_s_dw2-1.dll` import resolves against the bundled runtime. `zlib.h`
  is byte-identical to the package header.
- Native Windows testing requires Windows; the macOS refresh host cannot run it.

## December 20 follow-up

- **libmikmod:** Windows static builds use 3.3.17. The source archive
  matches the [MSYS2 recipe](https://github.com/msys2/MINGW-packages/blob/master/mingw-w64-libmikmod/PKGBUILD);
  its public header changes only the revision macro and its license files
  are unchanged. The legacy 3.3.16 MSVCRT DLLs and matching headers stay
  paired; the MSYS2 3.3.17 binaries are not MSVCRT replacements.
- **GnuTLS:** The MSYS2 3.8.14-2 rebuild
  [enables leancrypto for non-MINGW64 targets](https://github.com/msys2/MINGW-packages/commit/b1f6faff62e5ec4dededf699d4e268608ed12fa0).
  The source archive is unchanged and QSS-M builds with
  `--without-leancrypto`, so only the monitor's package baseline changes.

## December 23 follow-up

- **GnuTLS:** The MSYS2 3.8.14-3 rebuild
  [defines `GMP_STATICLIB` for its static library](https://github.com/msys2/MINGW-packages/commit/ace146dcdb78a99b0c434904c57bb2a810f0a348),
  because the MSYS2 GMP package installs the shared build's `gmp.h`, which
  marks symbols `dllimport`. QSS-M builds GMP from source with
  `--disable-shared`, so its `gmp.h` already sets `__GMP_LIBGMP_DLL` to 0 on
  x86 and x64. The GnuTLS source archive is unchanged, so only the monitor's
  package baseline changes.
