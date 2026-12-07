"""Embed paks with Misc/embed_pak.py and read them back with the engine's loader.

The footer walk and header check are compiled straight from Quake/common.c, so a
change to only one side of the format fails here. No engine build is needed.
"""

from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
TOOL = ROOT / "Misc/embed_pak.py"
FOOTER = "<16sI8s"

HARNESS = r'''
#include <stdio.h>
#include <string.h>
#include <strings.h>
typedef int qboolean;
typedef unsigned char byte;
typedef long qofs_t;
#define true 1
#define false 0
#define q_strcasecmp strcasecmp
#define LittleLong(x) (x)
#define MAX_FILES_IN_PACK 2048
typedef struct { char id[4]; int dirofs, dirlen; } dpackheader_t;
typedef struct { char name[56]; int filepos, filelen; } dpackfile_t;
static const char *executable;
static qboolean COM_GetExecutableFile(char *out, size_t size) {
    return (size_t)snprintf(out, size, "%s", executable) < size;
}
'''
MAIN = r'''
int main(int argc, char **argv) {
    char path[1024]; qofs_t base;
    executable = argv[1];
    if (!COM_FindBundledEnginePak(argv[2], path, sizeof(path), &base)) return 1;
    printf("%ld", base);
    return 0;
}
'''


def make_pak(content, filepos=12):
    return (struct.pack("<4sii", b"PACK", 12 + len(content), 64) + content +
            struct.pack("<56sii", b"gfx/test.lmp", filepos, len(content)))


@unittest.skipUnless(shutil.which("cc"), "C compiler required")
class EmbeddedPakTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.build = tempfile.TemporaryDirectory(prefix="qssm-embed-build-")
        source = (ROOT / "Quake/common.c").read_text(encoding="utf-8", errors="replace")

        def function(signature):
            start = source.index(signature)
            return source[start:source.index("\n}\n", start) + 3]

        code = (HARNESS + function("static qboolean COM_PackHeaderOkay(") +
                '#undef __APPLE__\n#define ENGINEPAK_MAGIC "QSSM-PAK"\n' +
                function("static qboolean COM_FindBundledEnginePak (") + MAIN)
        path = Path(cls.build.name) / "finder.c"
        path.write_text(code)
        cls.finder = Path(cls.build.name) / "finder"
        subprocess.run(["cc", "-o", str(cls.finder), str(path)], check=True)

    @classmethod
    def tearDownClass(cls):
        cls.build.cleanup()

    def setUp(self):
        tmp = tempfile.TemporaryDirectory(prefix="qssm-embed-")
        self.addCleanup(tmp.cleanup)
        self.work = Path(tmp.name)
        self.exe = self.work / "engine"
        self.exe.write_bytes(b"engine code" * 20)
        self.paks = {"quakespasm.pak": make_pak(b"first"), "qssm.pak": make_pak(b"second pak")}
        for name, data in self.paks.items():
            (self.work / name).write_bytes(data)

    def tool(self, *args):
        return subprocess.run([sys.executable, str(TOOL), *map(str, args)],
                              capture_output=True, text=True)

    def find(self, name):
        result = subprocess.run([str(self.finder), str(self.exe), name],
                                capture_output=True, text=True)
        self.assertIn(result.returncode, (0, 1), result.stderr)
        return int(result.stdout) if result.returncode == 0 else None

    def embed(self):
        paths = [self.work / name for name in self.paks]
        result = self.tool(self.exe, *paths)
        self.assertEqual(result.returncode, 0, result.stderr)
        return paths

    def test_engine_finds_every_embedded_pak(self):
        self.embed()
        data = self.exe.read_bytes()
        for name, pak in self.paks.items():
            base = self.find(name)
            self.assertIsNotNone(base, name)
            self.assertEqual(data[base:base + len(pak)], pak)
        self.assertIsNone(self.find("other.pak"))

    def test_plain_executable_has_none(self):
        self.assertIsNone(self.find("qssm.pak"))

    def test_damaged_paks_are_refused(self):
        plain = self.exe.read_bytes()

        def footer(size):
            return struct.pack(FOOTER, b"qssm.pak", size, b"QSSM-PAK")

        bad_directory = struct.pack("<4sii", b"PACK", 12, 6400)
        for data in (footer(0), footer(0xffffffff), b"PACK" + footer(4),
                     b"x" * 80 + footer(80), bad_directory + footer(12)):
            self.exe.write_bytes(plain + data)
            self.assertIsNone(self.find("qssm.pak"), data)

    def test_verify_notices_removed_and_hidden_paks(self):
        plain = self.exe.read_bytes()
        paths = self.embed()
        embedded = self.exe.read_bytes()
        self.assertEqual(self.tool("--verify", self.exe, *paths).returncode, 0)
        for data in (plain, embedded + b"signature"):
            self.exe.write_bytes(data)
            self.assertNotEqual(self.tool("--verify", self.exe, *paths).returncode, 0)

    def test_tool_refuses_bad_input_without_touching_the_executable(self):
        good = self.work / "qssm.pak"
        before = self.exe.read_bytes()
        for name, data in (("short.pak", b"PACK"), ("text.pak", b"not a pak file"),
                           ("outside.pak", make_pak(b"data", filepos=-4)),
                           ("a-name-that-is-too-long.pak", self.paks["qssm.pak"]),
                           ("é.pak", self.paks["qssm.pak"])):
            bad = self.work / name
            bad.write_bytes(data)
            self.assertNotEqual(self.tool(self.exe, good, bad).returncode, 0, name)
        self.assertNotEqual(self.tool(self.exe, good, good).returncode, 0)
        self.assertEqual(self.exe.read_bytes(), before)
        self.embed()
        self.assertNotEqual(self.tool(self.exe, good).returncode, 0)


if __name__ == "__main__":
    unittest.main()
