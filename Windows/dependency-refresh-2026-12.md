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

## December 25 follow-up

This follow-up addresses dependency notification [#114](https://github.com/timbergeron/QSS-M/issues/114).

- **libmikmod:** Windows static builds use 3.3.18 (`dsm` loader and
  `mmcmp`/`pp20` depacker bounds fixes). The source archive SHA-256
  `5d875a9e15a5579bf35fbbda163f7dc5ac445d50afd67e6bb726e2c72d15439a` matches
  the [MSYS2 3.3.18-1 recipe](https://github.com/msys2/MINGW-packages/commit/48d6cd341186a3143a729d9ddf5f7f27737a09e9);
  its public header changes only `LIBMIKMOD_REVISION` and its license files
  are unchanged. The legacy 3.3.16 MSVCRT DLLs and matching headers stay
  paired; MSYS2 no longer ships MSVCRT libmikmod packages.
- **libgcc:** Refreshed the legacy x86 `Windows/codecs/x86/libgcc_s_dw2-1.dll`
  from `mingw-w64-i686-libgcc-16.2.0-8-any.pkg.tar.zst` (SHA-256
  `a2075558d995300f327f83e1d8db70018e6212f2f9964a00521c3a72d442e9c5`, verified
  against the MSYS2 `mingw32` index). The
  [MSYS2 16.2.0-8 rebuild](https://github.com/msys2/MINGW-packages/commit/a90586cb321017c47d3da85cb400b94f33829254)
  disables extra compilers and plugins on `mingw64`. The refreshed x86 DLL
  keeps the same PE architecture and 128 exports, imports only `KERNEL32.dll`,
  `msvcrt.dll`, and the bundled `libwinpthread-1.dll` (all 7 symbols resolve,
  no UCRT imports), and satisfies every bundled x86 consumer (`libFLAC.dll`,
  `libmpg123-0.dll`, `libopus-0.dll`, `libopusfile-0.dll`, `zlib1.dll`). The
  license terms are unchanged.

## December 26 follow-up

This follow-up addresses dependency notification [#115](https://github.com/timbergeron/QSS-M/issues/115).

- **libgcc:** Refreshed the legacy x86 `Windows/codecs/x86/libgcc_s_dw2-1.dll`
  from `mingw-w64-i686-libgcc-16.2.0-9-any.pkg.tar.zst` (SHA-256
  `58d0473de2bf6e7a016719a1224558a5ab7422216b9cbefaf44c3e5ab5952863`, verified
  against the MSYS2 `mingw32` index). The
  [MSYS2 16.2.0-9 rebuild](https://github.com/msys2/MINGW-packages/commit/91eb8f956363551843f70ccd5e25dce44b4ebbaf)
  cleans up build/packaging rules and backports compiler fixes. The refreshed
  x86 DLL keeps the same PE architecture, 128 exports, and imports
  (`KERNEL32.dll`, `msvcrt.dll`, and the bundled `libwinpthread-1.dll`, with
  no UCRT imports), and satisfies every bundled x86 consumer (`libFLAC.dll`,
  `libmpg123-0.dll`, `libopus-0.dll`, `libopusfile-0.dll`, `zlib1.dll`). The
  license terms are unchanged.
- **GnuTLS:** The [MSYS2 3.8.14-4 rebuild](https://github.com/msys2/MINGW-packages/commit/6749c8b9b61a815a3a67cc665337dc2e74083686)
  drops `-latomic` from `gnutls.pc` `Libs.private` and passes
  `--without-default-trust-store-file` so Windows builds keep using the
  Windows trust store instead of probing `/etc/ssl/...` in MSYS2. The source
  archive is unchanged; `Windows/build-static.py` now also passes
  `--without-default-trust-store-file` when configuring GnuTLS, and the
  monitor's package baseline is updated to `3.8.14-4`.

## December 29 follow-up

This follow-up addresses dependency notification [#116](https://github.com/timbergeron/QSS-M/issues/116).

- **libtasn1:** The [MSYS2 4.21.0-3 rebuild](https://github.com/msys2/MINGW-packages/commit/e131c1d6a58c960e5c736656d331a0c4ec1cb54e)
  only disables documentation on `mingw64`. The source archive is unchanged
  and QSS-M already builds with `--disable-doc`, so only the monitor's
  package baseline changes.
- **GnuTLS:** The [MSYS2 3.8.14-5 rebuild](https://github.com/msys2/MINGW-packages/commit/92a54f4ef739fd41345d752c4ddc167603348647)
  only drops an unused `gtk-doc` build dependency. The source archive is
  unchanged and QSS-M already builds with `--disable-doc`, so only the
  monitor's package baseline changes.
- **zlib:** Not listed in #116; the [MSYS2 1.4-4 rebuild](https://github.com/msys2/MINGW-packages/commit/c15b95b2de5c3a1cc70eb3cb7ec1e2e344a74394)
  was published just after those versions. It stops building minizip on
  `mingw32` and `mingw64`; the source archive is unchanged, so the static
  build is unaffected. The legacy DLLs in `Windows/zlib` were refreshed from
  these packages, verified against the MSYS2 repository indexes:

  | Package | SHA-256 |
  | --- | --- |
  | `mingw-w64-i686-zlib-1.4-4-any.pkg.tar.zst` | `77a290882a257324c77b9d3e7c20c533fc9d261806c5ebf38eacffdd913ae946` |
  | `mingw-w64-x86_64-zlib-1.4-4-any.pkg.tar.zst` | `57031061359aa7e9b6c5817dde7c175b42c87d16cece37569780bba192da697b` |

  Both DLLs keep the same architecture, 96 exports and imported symbols, with
  no UCRT imports. The bundled `libcurl.dll` and the existing import libraries
  resolve against them, and the x86 `libgcc_s_dw2-1.dll` import resolves
  against the bundled runtime. The package headers are identical to 1.4-3 and
  the license is unchanged.
