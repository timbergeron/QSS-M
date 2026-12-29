"""Load large and damaged PAK files with the engine's own code.

Entries past 2 GB have to be found and read, and entries outside the file left
out. The large files are sparse, so they take almost no disk space.

Run: python3 Misc/stress/test_pak_bounds.py
"""
from pathlib import Path
import os
import shlex
import struct
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
GB = 1 << 30

common = (ROOT / "Quake/common.c").read_text(encoding="utf-8", errors="replace")
header = (ROOT / "Quake/common.h").read_text(encoding="utf-8", errors="replace")
unix = (ROOT / "Quake/sys_sdl_unix.c").read_text(encoding="utf-8", errors="replace")


def block(text, start, end="\n}\n"):
    begin = text.index(start)
    return text[begin:text.index(end, begin) + len(end)]


SOURCE = r'''
#include <errno.h>
#include <limits.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
typedef int qboolean;
typedef unsigned char byte;
#define true 1
#define false 0
#define MAX_QPATH 64
#define MAX_OSPATH 1024
#define qofs_t long long
#define q_min(a,b) ((a) < (b) ? (a) : (b))
#define PAK0_COUNT 339
#define PAK0_CRC_V100 0
#define PAK0_CRC_V101 0
#define PAK0_CRC_V106 0
#define Con_Warning printf
#define Sys_Printf printf
#define CRC_Init(crc) (void)(crc)
#define CRC_ProcessByte(crc, value) (void)(crc)
static qboolean com_modified, pak0;
static int NoSwap(int value) { return value; }
static int (*LittleLong)(int) = NoSwap;
static void Sys_Error(const char *text, ...) {
    va_list args;
    va_start(args, text);
    vprintf(text, args);
    exit(9);
}
static size_t q_strlcpy(char *dst, const char *src, size_t size) { return snprintf(dst, size, "%s", src); }
static void *Z_Malloc(int size) { return calloc(1, size); }
'''
SOURCE += block(header, "typedef struct\n{\n\tchar\tname[MAX_QPATH];\n\tqofs_t\tfilepos", "} pack_t;\n")
SOURCE += block(header, "typedef struct _fshandle_t", "} fshandle_t;\n")
SOURCE += block(header, "static inline qboolean FS_IsOpen(")
SOURCE += r'''
static void COM_BuildPackHash(pack_t *pack) { (void)pack; }
static byte *FSZIP_Inflate(FILE *src, qofs_t a, qofs_t b, const char *name) {
    (void)src; (void)a; (void)b; (void)name; return NULL;
}
static FILE *raw;
'''
SOURCE += block(unix, "qofs_t Sys_filelength (FILE *f)")
SOURCE += r'''
static qofs_t Sys_FileOpenRead(const char *path, int *handle) {
    raw = fopen(path, "rb");
    *handle = raw ? 1 : -1;
    return raw ? Sys_filelength(raw) : -1;
}
static void Sys_FileClose(int handle) { (void)handle; fclose(raw); }
static void Sys_FileSeek(int handle, qofs_t position) { (void)handle; fseek(raw, position, SEEK_SET); }
static int Sys_FileRead(int handle, void *dest, int count) { (void)handle; return (int)fread(dest, 1, count, raw); }
'''
SOURCE += block(common, "typedef struct\n{\n\tchar\tname[56];", "#define MAX_FILES_IN_PACK\t4096\n")
for name in ("qboolean FS_InitRead(", "size_t FS_fread(", "int FS_fseek(", "int FS_fclose(",
             "qboolean COM_OpenPackEntry(", "static pack_t *COM_LoadPackFile (",
             "qboolean COM_PackFileHeaderOkay("):
    SOURCE += block(common, name)
SOURCE += r'''
int main(int argc, char **argv) {
    pack_t *pack;
    (void)argc;
    printf("header %d\n", COM_PackFileHeaderOkay(argv[1]));
    pack = COM_LoadPackFile(argv[1]);
    for (int i = 0; pack && i < pack->numfiles; i++) {
        packfile_t *entry = &pack->files[i];
        char data[5] = "", again[5] = "";
        fshandle_t file;
        if (!COM_OpenPackEntry(pack, entry, &file)) {
            printf("file %s unreadable\n", entry->name);
            continue;
        }
        FS_fread(data, 1, 4, &file);
        FS_fseek(&file, 0, SEEK_SET);
        FS_fread(again, 1, 4, &file);
        FS_fclose(&file);
        if (strcmp(data, again)) return 1;
        memset(again, 0, sizeof(again));
        Sys_FileSeek(pack->handle, entry->filepos);
        Sys_FileRead(pack->handle, again, (int)q_min(entry->filelen, 4));
        if (strcmp(data, again)) return 2;
        printf("file %s %lld %s\n", entry->name, (long long)entry->filelen, data);
    }
    return 0;
}
'''


class PakBoundsTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        temporary = tempfile.TemporaryDirectory(prefix="qssm-pak-bounds-")
        cls.addClassCleanup(temporary.cleanup)
        cls.work = Path(temporary.name)
        (cls.work / "test.c").write_text(SOURCE)
        cls.binary = cls.work / "test"
        subprocess.run([*shlex.split(os.environ.get("CC", "cc")), "-std=gnu11", "-w", "-g",
                        "-D_FILE_OFFSET_BITS=64", "-fsanitize=address,undefined",
                        "-fno-sanitize-recover=all", str(cls.work / "test.c"),
                        "-o", str(cls.binary)], check=True)

    def load(self, entries, dirofs, size=None, header=None):
        """entries are (name, offset, length, data to write there)."""
        path = self.work / "test.pak"
        directory = b"".join(struct.pack("<56sII", name.encode(), offset, length)
                             for name, offset, length, _ in entries)
        with path.open("wb") as pak:
            pak.write(header or struct.pack("<4sII", b"PACK", dirofs, len(directory)))
            for _, offset, _, data in entries:
                if data:
                    pak.seek(offset)
                    pak.write(data)
            pak.seek(dirofs)
            pak.write(directory)
            pak.truncate(size or pak.seek(0, os.SEEK_END))
        result = subprocess.run([str(self.binary), str(path)], capture_output=True, text=True, timeout=30)
        path.unlink()
        return result

    def test_normal_pak(self):
        result = self.load([("a.txt", 12, 4, b"good"), ("empty.txt", 16, 0, b"")], 16)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertEqual(result.stdout, "header 1\nfile a.txt 4 good\nfile empty.txt 0 \n")

    def test_entries_and_directory_past_2gb(self):
        result = self.load([("low.txt", 12, 4, b"low!"), ("high.txt", 2 * GB + 5, 4, b"high"),
                            ("higher.txt", 4 * GB - 9000, 4, b"more")], 3 * GB)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertEqual(result.stdout, "header 1\nfile low.txt 4 low!\nfile high.txt 4 high\n"
                                        "file higher.txt 4 more\n")

    def test_entry_ending_past_4gb(self):
        result = self.load([("end.txt", 4 * GB - 2, 4, b"wide")], 16)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn("file end.txt 4 wide\n", result.stdout)

    def test_entry_too_big_to_load_is_refused(self):
        result = self.load([("huge.bin", 12, 3 * GB, b""), ("a.txt", 12, 4, b"good")], 3 * GB + 100)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn("file huge.bin unreadable\nfile a.txt 4 good\n", result.stdout)

    def test_entries_outside_the_file_are_left_out(self):
        result = self.load([("past.txt", 5000, 4, b""), ("a.txt", 12, 4, b"good"),
                            ("long.txt", 12, 5000, b""), ("wrap.txt", 0xffffffff, 4, b""),
                            ("negative.txt", 12, 0xfffffffe, b""), ("empty.txt", 5000, 0, b"")], 16)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn("ignoring 4 files", result.stdout)
        self.assertEqual([line for line in result.stdout.splitlines() if line.startswith("file ")],
                         ["file a.txt 4 good", "file empty.txt 0 "])

    def test_every_entry_outside_the_file(self):
        result = self.load([("past.txt", 5000, 4, b"")], 16)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertNotIn("file past.txt", result.stdout)

    def test_directory_outside_the_file(self):
        for dirofs, dirlen in ((5000, 64), (16, 6400), (0xfffffff0, 64), (16, 0xffffffc0)):
            result = self.load([("a.txt", 12, 4, b"good")], 16,
                               header=struct.pack("<4sII", b"PACK", dirofs, dirlen))
            self.assertEqual(result.returncode, 9, result.stdout + result.stderr)
            self.assertTrue(result.stdout.startswith("header 0\n"))


if __name__ == "__main__":
    unittest.main()
