"""Embed a pak with Misc/embed_pak.py and read them back with the engine's loader.

The mount check from Quake/common.c and all of Quake/fs_zip.c are compiled as
they are, so a change to only one side fails here. Needs a C compiler and zlib,
but no engine build.
"""

from pathlib import Path
import io
import os
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest
from unittest import mock
import zipfile

ROOT = Path(__file__).resolve().parents[2]
TOOL = ROOT / "Misc/embed_pak.py"
CC = shutil.which("cc") or shutil.which("gcc")

# Z_Malloc returns a pointer inside its block, as the zone does, so passing one
# to free() aborts here too.
QUAKEDEF = r'''
#include <ctype.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
typedef int qboolean;
typedef unsigned char byte;
#define qofs_t long long
#define qofs_Make(low,high) ((unsigned int)(low) | ((qofs_t)(high)<<32))
#define true 1
#define false 0
#define MAX_QPATH 64
#define MAX_OSPATH 1024
#define q_min(a,b) ((a) < (b) ? (a) : (b))
#define q_strcasecmp strcasecmp
#define Con_Printf printf
typedef struct { char name[MAX_QPATH]; qofs_t filepos, filelen, deflatedsize; } packfile_t;
typedef struct { char filename[MAX_OSPATH]; int handle, numfiles; packfile_t *files; } pack_t;
typedef struct searchpath_s { pack_t *pack; struct searchpath_s *next; } searchpath_t;
void *Z_Malloc(int size);
void Z_Free(void *ptr);
char *q_strlwr(char *str);
size_t q_strlcpy(char *dst, const char *src, size_t size);
qofs_t Sys_FileOpenRead(const char *path, int *handle);
void Sys_FileClose(int handle);
void Sys_FileSeek(int handle, qofs_t position);
int Sys_FileRead(int handle, void *dest, int count);
void COM_BuildPackHash(pack_t *pack);
pack_t *FSZIP_LoadArchive(const char *packfile);
byte *FSZIP_Inflate(FILE *src, qofs_t srcsize, qofs_t outsize, const char *entryname);
'''
STUBS = r'''
#include "quakedef.h"
static FILE *raw;
static const char *executable, *mounted;
static searchpath_t mount, *com_searchpaths;
void *Z_Malloc(int size) { return (char *)calloc(1, size + 64) + 64; }
void Z_Free(void *ptr) { if (ptr) free((char *)ptr - 64); }
char *q_strlwr(char *str) { char *c; for (c = str; *c; c++) *c = tolower((byte)*c); return str; }
size_t q_strlcpy(char *dst, const char *src, size_t size) { return snprintf(dst, size, "%s", src); }
qofs_t Sys_FileOpenRead(const char *path, int *handle) {
    *handle = -1;
    if (!(raw = fopen(path, "rb"))) return -1;
    *handle = 1;
    fseek(raw, 0, SEEK_END);
    return ftell(raw);
}
void Sys_FileClose(int handle) { (void)handle; fclose(raw); }
void Sys_FileSeek(int handle, qofs_t position) { (void)handle; fseek(raw, (long)position, SEEK_SET); }
int Sys_FileRead(int handle, void *dest, int count) { (void)handle; return (int)fread(dest, 1, count, raw); }
void COM_BuildPackHash(pack_t *pack) { (void)pack; }
static void COM_FreePack(pack_t *pack) { Sys_FileClose(pack->handle); Z_Free(pack->files); Z_Free(pack); }
static qboolean COM_GetExecutableFile(char *out, size_t size) {
    return (size_t)snprintf(out, size, "%s", executable) < size;
}
static void COM_MountPack(searchpath_t *base, pack_t *pak, const char *purename) {
    (void)base;
    if (mounted) exit(3);
    mounted = purename;
    mount.pack = pak;
    com_searchpaths = &mount;
}
#undef __APPLE__
'''
MAIN = r'''
int main(int argc, char **argv) {
    FILE *f;
    int i;
    qofs_t j;
    (void)argc;
    executable = argv[1];
    if (!COM_AddBundledEnginePak(NULL)) return 2;
    if (!COM_AddBundledEnginePak(NULL)) return 4; /* the next game directory */
    if (strcmp(mounted, "qssm.pak")) return 5;
    f = fopen(executable, "rb");
    for (i = 0; i < mount.pack->numfiles; i++) {
        packfile_t *file = &mount.pack->files[i];
        byte *data;
        fseek(f, (long)file->filepos, SEEK_SET);
        if (file->deflatedsize)
            data = FSZIP_Inflate(f, file->deflatedsize, file->filelen, file->name);
        else if ((data = malloc((size_t)file->filelen + 1)) &&
            fread(data, 1, (size_t)file->filelen, f) != (size_t)file->filelen)
            return 6;
        if (!data) return 7;
        printf("%s ", file->name);
        for (j = 0; j < file->filelen; j++) printf("%02x", data[j]);
        printf("\n");
        free(data);
    }
    fclose(f);
    return 0;
}
'''


def make_pak(files, filepos=None):
    body = b"".join(files.values())
    directory, offset = b"", 12
    for name, data in files.items():
        directory += struct.pack("<56sii", name.encode("latin-1"),
                                 offset if filepos is None else filepos, len(data))
        offset += len(data)
    return struct.pack("<4sii", b"PACK", 12 + len(body), len(directory)) + body + directory


@unittest.skipUnless(CC, "C compiler required")
class EmbeddedPakTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        build = tempfile.TemporaryDirectory(prefix="qssm-embed-build-")
        cls.addClassCleanup(build.cleanup)
        work = Path(build.name)
        source = (ROOT / "Quake/common.c").read_text(encoding="utf-8", errors="replace")
        start = source.index("static qboolean COM_AddBundledEnginePak (")
        (work / "quakedef.h").write_text(QUAKEDEF)
        (work / "mount.c").write_text(STUBS + source[start:source.index("\n}\n", start) + 3] + MAIN)
        shutil.copy2(ROOT / "Quake/fs_zip.c", work / "fs_zip.c")
        suffix = ".exe" if os.name == "nt" else ""
        cls.loader, cls.loader_without_zlib = work / f"loader{suffix}", work / f"nozlib{suffix}"
        for loader, flags in ((cls.loader, ["-DUSE_ZLIB"]), (cls.loader_without_zlib, [])):
            subprocess.run([CC, "-w", *flags, "-o", str(loader), str(work / "mount.c"),
                            str(work / "fs_zip.c"), *(["-lz"] if flags else [])], check=True)

    def setUp(self):
        tmp = tempfile.TemporaryDirectory(prefix="qssm-embed-")
        self.addCleanup(tmp.cleanup)
        self.work = Path(tmp.name)
        self.exe = self.work / "engine"
        self.plain = b"engine code" * 200
        self.exe.write_bytes(self.plain)
        self.files = {"gfx/conback.lmp": b"background", "misc/empty.txt": b"",
                      "gfx/icon.tga": bytes(range(256)) * 300}
        self.pak = self.work / "qssm.pak"
        self.pak.write_bytes(make_pak(self.files))

    def tool(self, *args):
        return subprocess.run([sys.executable, str(TOOL), *map(str, args)],
                              capture_output=True, text=True)

    def load(self, loader=None):
        """What the engine mounts, or None if it falls back to the loose pak."""
        result = subprocess.run([str(loader or self.loader), str(self.exe)],
                                capture_output=True, text=True)
        self.assertIn(result.returncode, (0, 2), result.stdout + result.stderr)
        if result.returncode:
            return None
        files = (line.split(" ") for line in result.stdout.splitlines())
        return {name: bytes.fromhex(data) for name, data in files}

    def embed(self):
        result = self.tool(self.exe, self.pak)
        self.assertEqual(result.returncode, 0, result.stderr)

    def test_engine_reads_the_embedded_pak(self):
        self.embed()
        data = self.exe.read_bytes()
        self.assertTrue(data.startswith(self.plain))
        self.assertLess(len(data), len(self.plain) + sum(map(len, self.files.values())) // 10)
        self.assertEqual(self.load(), self.files)

    def test_engine_reads_a_zip_appended_without_fixing_its_offsets(self):
        archive = io.BytesIO()
        with zipfile.ZipFile(archive, "w", zipfile.ZIP_DEFLATED) as package:
            for name, data in self.files.items():
                package.writestr(name, data)
        self.exe.write_bytes(self.plain + archive.getvalue())
        self.assertEqual(self.load(), self.files)

    def test_same_input_gives_the_same_executable(self):
        self.embed()
        first = self.exe.read_bytes()
        self.exe.write_bytes(self.plain)
        self.embed()
        self.assertEqual(self.exe.read_bytes(), first)

    def test_missing_hidden_and_damaged_zips_fall_back(self):
        self.assertIsNone(self.load())
        self.embed()
        data = self.exe.read_bytes()
        directory = struct.unpack("<I", data[-6:-2])[0]
        for damaged in (data[:-1], data + b"signature", b"", b"PK",
                        data[:directory] + b"XXXX" + data[directory + 4:],
                        self.plain + b"XXXX" + data[len(self.plain) + 4:]):
            self.exe.write_bytes(damaged)
            self.assertIsNone(self.load())

    def test_build_without_zlib_falls_back(self):
        self.embed()
        self.assertIsNone(self.load(self.loader_without_zlib))

    def test_zip64_locator_is_only_read_where_it_belongs(self):
        self.files["gfx/noise.bin"] = b"PK\x06\x07" + b"\xff" * 40
        for limit in (zipfile.ZIP_FILECOUNT_LIMIT, 0):  # 0 forces real zip64 records
            self.exe.write_bytes(self.plain)
            with mock.patch.object(zipfile, "ZIP_FILECOUNT_LIMIT", limit), self.exe.open("r+b") as f:
                f.seek(0, 2)
                with zipfile.ZipFile(f, "w") as package:
                    for name, data in self.files.items():
                        package.writestr(name, data)
            self.assertEqual(b"PK\x06\x06" in self.exe.read_bytes(), limit == 0)
            self.assertEqual(self.load(), self.files)

    def test_verify_notices_a_removed_hidden_and_stale_pak(self):
        self.embed()
        embedded = self.exe.read_bytes()
        self.assertEqual(self.tool("--verify", self.exe, self.pak).returncode, 0)
        for data in (self.plain, embedded + b"signature"):
            self.exe.write_bytes(data)
            self.assertNotEqual(self.tool("--verify", self.exe, self.pak).returncode, 0)
        self.exe.write_bytes(embedded)
        self.pak.write_bytes(make_pak({"gfx/icon.tga": b"changed"}))
        self.assertNotEqual(self.tool("--verify", self.exe, self.pak).returncode, 0)

    def test_tool_refuses_bad_input_without_touching_the_executable(self):
        bad = self.work / "bad.pak"
        for data in (b"PACK", b"not a pak file", struct.pack("<4sii", b"PACK", 12, 6400),
                     make_pak({"gfx/test.lmp": b"data"}, filepos=-4),
                     make_pak({"gfx/Test.lmp": b"data"}), make_pak({"gfx/\xe9.lmp": b"data"})):
            bad.write_bytes(data)
            self.assertNotEqual(self.tool(self.exe, bad).returncode, 0, data)
            self.assertEqual(self.exe.read_bytes(), self.plain)
        self.embed()
        embedded = self.exe.read_bytes()
        self.assertNotEqual(self.tool(self.exe, self.pak).returncode, 0)
        self.assertEqual(self.exe.read_bytes(), embedded)


if __name__ == "__main__":
    unittest.main()
