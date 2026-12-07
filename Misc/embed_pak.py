#!/usr/bin/env python3
"""Append qssm.pak to a finished Windows or Linux executable as a zip.

The engine mounts its own file as a zip (COM_AddBundledEnginePak), so the
executable always has its matching assets. Any zip tool can list the result.

Run this after stripping, which would discard the appended data, and before
packaging. Run it again with --verify on the packaged executable to check that
nothing removed or hid the zip since. macOS ships the pak in the app's Resources.
"""

import argparse
from pathlib import Path
import struct
import zipfile

EOCD_SIZE = 22  # end of central directory record, without a comment


def read_pak(pak):
    data = pak.read_bytes()
    if len(data) < 12 or data[:4] != b"PACK":
        raise SystemExit(f"{pak} is not a pak file")
    dirofs, dirlen = struct.unpack_from("<ii", data, 4)
    if dirofs < 12 or dirlen < 64 or dirlen % 64 or dirofs + dirlen > len(data):
        raise SystemExit(f"{pak} has a damaged directory")
    files = {}
    for entry in range(dirofs, dirofs + dirlen, 64):
        name, filepos, filelen = struct.unpack_from("<56sii", data, entry)
        if filepos < 0 or filelen < 0 or filepos + filelen > len(data):
            raise SystemExit(f"{pak} has an entry outside the file")
        name = name.split(b"\0")[0]
        # The zip loader lowercases names, which would hide a mixed-case file.
        if not name or not name.isascii() or name != name.lower():
            raise SystemExit(f"{pak} has an entry that is not lowercase ASCII: {name!r}")
        files.setdefault(name.decode("ascii"), data[filepos:filepos + filelen])
    return files


def ends_with_zip(executable):
    """The engine only looks for a record with no comment at the very end."""
    tail = executable.read_bytes()[-EOCD_SIZE:]
    return len(tail) == EOCD_SIZE and tail[:4] == b"PK\x05\x06" and tail[-2:] == b"\0\0"


def embed(executable, pak):
    files = read_pak(pak)
    if ends_with_zip(executable):
        raise SystemExit(f"{executable} already carries a pak")
    with executable.open("r+b") as f:
        # Starting at the end makes zipfile write offsets from the start of the executable.
        f.seek(0, 2)
        with zipfile.ZipFile(f, "w") as archive:
            for name, data in sorted(files.items()):
                # A plain ZipInfo has a fixed date, so the same pak gives the same bytes.
                archive.writestr(zipfile.ZipInfo(name), data, zipfile.ZIP_DEFLATED, 9)
    print(f"Embedded {pak.name} in {executable}")


def verify(executable, pak):
    files = read_pak(pak)
    try:
        with zipfile.ZipFile(executable) as archive:
            embedded = {name: archive.read(name) for name in archive.namelist()}
    except zipfile.BadZipFile:
        embedded = None
    if embedded != files or not ends_with_zip(executable):
        raise SystemExit(f"{executable} does not end with {pak.name}")
    print(f"Verified {pak.name} in {executable}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description="Append a pak to an executable as a zip")
    parser.add_argument("--verify", action="store_true", help="only check that the pak is there")
    parser.add_argument("executable", type=Path)
    parser.add_argument("pak", type=Path)
    args = parser.parse_args()
    (verify if args.verify else embed)(args.executable, args.pak)
