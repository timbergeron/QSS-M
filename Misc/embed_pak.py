#!/usr/bin/env python3
"""Append the engine paks to a finished Windows or Linux executable.

The engine reads them back from its own file (COM_FindBundledEnginePak), so the
executable always has its matching assets. Each pak is followed by a footer:
its name (16 bytes, NUL padded), its size (little-endian uint32) and the magic.

Run this after stripping, which would discard the appended data, and before
packaging. Run it again with --verify on the packaged executable to check that
nothing removed or hid the paks since. macOS ships them in the app's Resources.
"""

import argparse
from pathlib import Path
import struct

MAGIC = b"QSSM-PAK"  # ENGINEPAK_MAGIC in Quake/common.c


def check_pak(pak, data):
    if len(data) < 12 or data[:4] != b"PACK":
        raise SystemExit(f"{pak} is not a pak file")
    dirofs, dirlen = struct.unpack_from("<ii", data, 4)
    if dirofs < 12 or dirlen < 64 or dirlen % 64 or dirofs + dirlen > len(data):
        raise SystemExit(f"{pak} has a damaged directory")
    for entry in range(dirofs, dirofs + dirlen, 64):
        filepos, filelen = struct.unpack_from("<ii", data, entry + 56)
        if filepos < 0 or filelen < 0 or filepos + filelen > len(data):
            raise SystemExit(f"{pak} has an entry outside the file")


def payload(paks):
    blocks = []
    names = set()
    for pak in paks:
        data = pak.read_bytes()
        check_pak(pak, data)
        if not pak.name.isascii() or len(pak.name) > 15:
            raise SystemExit(f"{pak.name} must be at most 15 ASCII characters")
        if pak.name.lower() in names:
            raise SystemExit(f"{pak.name} is listed twice")
        names.add(pak.name.lower())
        blocks.append(data + struct.pack("<16sI8s", pak.name.encode("ascii"), len(data), MAGIC))
    return b"".join(blocks)


def embed(executable, paks):
    data = payload(paks)
    if executable.read_bytes().endswith(MAGIC):
        raise SystemExit(f"{executable} already carries paks")
    with executable.open("ab") as f:
        f.write(data)
    print(f"Embedded {', '.join(pak.name for pak in paks)} in {executable}")


def verify(executable, paks):
    if not executable.read_bytes().endswith(payload(paks)):
        raise SystemExit(f"{executable} does not end with {', '.join(pak.name for pak in paks)}")
    print(f"Verified {', '.join(pak.name for pak in paks)} in {executable}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description="Append engine paks to an executable")
    parser.add_argument("--verify", action="store_true", help="only check that the paks are there")
    parser.add_argument("executable", type=Path)
    parser.add_argument("paks", type=Path, nargs="+")
    args = parser.parse_args()
    (verify if args.verify else embed)(args.executable, args.paks)
