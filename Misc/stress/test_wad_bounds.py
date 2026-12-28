"""Exercise the actual gfx.wad loader and picture checks under ASan/UBSan.

Run: python3 Misc/stress/test_wad_bounds.py
Requires a C compiler. Only file loading and console output are stubbed; wad.c is compiled
whole and the Draw_PicFromWad2 size checks are extracted from gl_draw.c.
"""

from pathlib import Path
import os
import shlex
import struct
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[2]
wad = (ROOT / "Quake/wad.c").read_text().replace('#include "quakedef.h"', "")
draw = (ROOT / "Quake/gl_draw.c").read_text()
start = draw.index("	p = (qpic_t *) W_GetLumpName (name, &info);")
checks = draw[start:draw.index("	//Spike -- if we're loading external images", start)]

source = r'''
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef unsigned char byte;
typedef int qboolean;
#define GAMENAME "id1"
#define LittleLong(x) (x)
#define q_max(a, b) ((a) > (b) ? (a) : (b))
#include "wad.h"
#define Con_Printf printf
#define Con_SafePrintf printf
#define Con_DPrintf(...) ((void)0)
#define Sys_Error(...) (printf(__VA_ARGS__), exit(3))
static long com_filesize;
static const char *com_basedir = "", *path;
static qboolean isDedicated;
static qboolean COM_FileExists(const char *name, unsigned *id) { (void)name; (void)id; return 1; }
static const char *COM_GetMissingPakHint(void) { return ""; }
static byte *COM_LoadMallocFile(const char *name, unsigned *id) {
    FILE *f = fopen(path, "rb");
    byte *data;
    (void)name; (void)id;
    fseek(f, 0, SEEK_END);
    com_filesize = ftell(f);
    rewind(f);
    data = malloc(com_filesize + 1);
    if (fread(data, 1, com_filesize, f) != (size_t)com_filesize) abort();
    data[com_filesize] = 0;
    fclose(f);
    return data;
}
''' + wad + r'''
static qpic_t nul, *pic_nul = &nul;
static qpic_t *check(const char *name) {
    qpic_t *p;
    lumpinfo_t *info;
''' + checks + r'''
    return p;
}
int main(int argc, char **argv) {
    path = argv[1];
    W_LoadWadFile();
    for (unsigned i = 0; i < wad_numlumps; i++) {
        unsigned sum = 0;
        if ((uint64_t)wad_lumps[i].filepos + wad_lumps[i].size > (uint64_t)com_filesize) abort();
        for (unsigned j = 0; j < wad_lumps[i].size; j++) sum += wad_base[wad_lumps[i].filepos + j];
        printf("lump %.16s %u %u\n", wad_lumps[i].name, wad_lumps[i].filepos, wad_lumps[i].size);
        (void)sum;
    }
    for (int i = 2; i < argc; i++) {
        qpic_t *p = check(argv[i]);
        if (p != pic_nul) printf("pic %s %ux%u\n", argv[i], p->width, p->height);
        else printf("nopic %s\n", argv[i]);
    }
    free(wad_base);
    return 0;
}
'''

PIC = struct.pack("<II", 4, 2) + bytes(8)


def make(*lumps, numlumps=None, tableofs=None):
    """Each lump is (name, body, overrides for filepos/disksize/size)."""
    body, table = b"", b""
    for name, data, fields in lumps:
        size = fields.get("size", len(data))
        table += struct.pack("<IIIbbbb16s", fields.get("filepos", 12 + len(body)),
                             fields.get("disksize", size), size, 66, 0, 0, 0, name)
        body += data
    return struct.pack("<4sII", b"WAD2", len(lumps) if numlumps is None else numlumps,
                       12 + len(body) if tableofs is None else tableofs) + body + table


good = (b"GOOD", PIC, {})
end = len(make(good, (b"bad", PIC, {})))
cases = {
    # name: (file, expected output lines, unexpected text)
    "valid": (make(good), ["lump good 12 16", "pic good 4x2"], "Wad file"),
    "empty": (b"", ["too short"], "lump "),
    "short header": (b"WAD2", ["too short"], "lump "),
    "bad id": (b"PACK" + bytes(20), ["doesn't have WAD2 id"], "lump "),
    "table offset": (make(good, tableofs=0xfffffff0), ["header extends beyond"], "lump "),
    "lump count": (make(good, numlumps=0x8000001), ["header extends beyond"], "lump "),
    "negative count": (make(good, numlumps=0xffffffff), ["header extends beyond"], "lump "),
    "disksize fallback": (make(good, (b"bad", PIC, {"size": 70000, "disksize": 16})),
                          ["pic good 4x2", "pic bad 4x2"], "Wad file"),
    "wrapped offset": (make(good, (b"bad", PIC, {"filepos": 0xfffffff0, "size": 32})),
                       ["begins", "lump bad 0 0", "pic good 4x2", "nopic bad"], None),
    "past the end": (make(good, (b"bad", PIC, {"filepos": end + 1, "size": 70000})),
                     ["begins 1 bytes beyond", "nopic bad", "pic good 4x2"], None),
    "header at end": (make(good, (b"bad", PIC, {"filepos": end - 2, "size": 2})),
                      ["nopic bad", "pic good 4x2"], None),
    "size too large": (make(good, (b"bad", PIC, {"size": 0xffffffff})),
                       ["extends", "pic good 4x2", "pic bad 4x2"], None),
    "picture truncated": (make(good, (b"bad", struct.pack("<II", 64, 64) + bytes(8), {})),
                          ["nopic bad", "pic good 4x2"], None),
    "picture size wraps": (make(good, (b"bad", struct.pack("<II", 65536, 65536) + bytes(65536), {})),
                           ["at least 4294967304 bytes", "nopic bad", "pic good 4x2"], None),
    "zero by huge picture": (make(good, (b"bad", struct.pack("<II", 0, 0x7fffffff) + bytes(8), {})),
                             ["bad size", "nopic bad", "pic good 4x2"], None),
    # these fit their lump, but the texture code would pad them and read before the image
    "0x0 picture": (make(good, (b"bad", bytes(8), {})), ["bad size", "nopic bad", "pic good 4x2"], None),
    "0x64 picture": (make(good, (b"bad", struct.pack("<II", 0, 64) + bytes(64), {})),
                     ["bad size", "nopic bad", "pic good 4x2"], None),
    "64x0 picture": (make(good, (b"bad", struct.pack("<II", 64, 0) + bytes(64), {})),
                     ["bad size", "nopic bad", "pic good 4x2"], None),
    "unterminated name": (make((b"abcdefghijklmnop", PIC, {})),
                          ["pic abcdefghijklmnop 4x2"], None),
}

with tempfile.TemporaryDirectory() as tmp:
    tmp = Path(tmp)
    (tmp / "test.c").write_text(source)
    subprocess.run([*shlex.split(os.environ.get("CC", "cc")), "-g", "-O1", "-w",
                    "-fsanitize=address,undefined", "-fno-sanitize-recover=all",
                    "-fno-sanitize=alignment", f"-I{ROOT / 'Quake'}",
                    str(tmp / "test.c"), "-o", str(tmp / "test")], check=True)
    for name, (data, expected, unexpected) in cases.items():
        (tmp / "gfx.wad").write_bytes(data)
        pics = ["abcdefghijklmnop"] if name == "unterminated name" else ["good", "bad"]
        run = subprocess.run([str(tmp / "test"), str(tmp / "gfx.wad"), *pics],
                             capture_output=True, text=True)
        assert run.returncode == 0, f"{name}: exit {run.returncode}\n{run.stdout}{run.stderr}"
        for text in expected:
            assert text in run.stdout, f"{name}: missing {text!r}\n{run.stdout}"
        assert not unexpected or unexpected not in run.stdout, f"{name}: {run.stdout}"

print(f"PASS: {len(cases)} gfx.wad cases")
