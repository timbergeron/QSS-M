"""Run the release scripts on staging fixtures and inspect their actual ZIPs.

Compilation and Git metadata use test doubles; copying, shell control flow and
zip are real. Reusing an old ZIP must not retain retired files or an omitted runtime.
No toolchain, engine build, or writes to the source checkout are required.
"""

from pathlib import Path
import io
import os
import shutil
import struct
import subprocess
import tempfile
import unittest
import zipfile

ROOT = Path(__file__).resolve().parents[2]


def write(path, text, executable=False):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(text)
    if executable:
        path.chmod(0o755)


class ReleaseArchiveTests(unittest.TestCase):
    def run_package(self, target, runtime=False):
        with tempfile.TemporaryDirectory(prefix="qssm-package-test-") as tmp:
            root = Path(tmp)
            script = {"w32": "build-w32.sh", "w64": "build-w64.sh", "l64": "build-linux.sh"}[target]
            shutil.copy2(ROOT / script, root / script)
            shutil.copy2(ROOT / "ci-version.sh", root / "ci-version.sh")
            retired_docs = ("Quakespasm.html", "Quakespasm.txt", "Quakespasm-Music.txt",
                            "Quakespasm-Spiked.txt")
            write(root / "LICENSE.txt", "current license\n")
            write(root / "Quake/gamecontrollerdb.txt", "current data\n")
            pak = (struct.pack("<4sii", b"PACK", 18, 64) + b"assets" +
                   struct.pack("<56sii", b"gfx/test.lmp", 12, 6))
            (root / "Quake/qssm.pak").write_bytes(pak)
            (root / "Misc").mkdir()
            shutil.copy2(ROOT / "Misc/embed_pak.py", root / "Misc/embed_pak.py")
            shutil.copytree(ROOT / "Misc/qs_pak", root / "Misc/qs_pak")
            (root / "Misc/qssm_pak").mkdir()
            shutil.copy2(ROOT / "Misc/qssm_pak/createpak.sh", root / "Misc/qssm_pak/createpak.sh")
            write(root / "bin/make", "#!/bin/sh\nfor arg do [ \"$arg\" != clean ] || exit 0; done\nprintf 'fresh engine\\n' > quakespasm\n", True)
            write(root / "bin/git", "#!/bin/sh\ncase \"$*\" in\n*--format=%ct*) echo 1700000000;;\n*--format=%cd*) echo 2026-09-14;;\n*) echo 0123456789012345678901234567890123456789;;\nesac\n", True)
            if target != "l64":
                bits = "32" if target == "w32" else "64"
                arch = "x86" if target == "w32" else "x64"
                write(root / f"Quake/build_cross_win{bits}.sh", "#!/bin/sh\nprintf 'fresh engine\\n' > quakespasm.exe\n", True)
                for name in (f"Windows/codecs/{arch}/libogg-0.dll",
                             f"Windows/curl/lib/{arch}/libcurl.dll",
                             f"Windows/zlib/{arch}/zlib1.dll",
                             f"Windows/SDL3/lib/{arch}/SDL3.dll"):
                    write(root / name, "current runtime\n")
                # Dependency compilation and PE validation have separate tests;
                # this fixture exercises the real release script and archive.
                write(root / "Windows/build-static.py", "# dependency build fixture\n")
                write(root / "Windows/verify-static.py", "# PE verification fixture\n")
                write(root / f"build/windows-static/mingw-{arch}/prefix/third-party-licenses.txt",
                      "current third-party licenses\n")
                write(root / "Windows/static-sources.json", "{}\n")
            exe = f"QSS-M-{target}" + (".exe" if target != "l64" else "")
            archive = root / "Quake" / f"QSS-M-{target}.zip"
            with zipfile.ZipFile(archive, "w") as old:
                old.writestr(exe, "old engine")
                old.writestr("SDL2.dll", "obsolete SDL2")
                old.writestr("libSDL3.so.0", "old optional runtime")
                old.writestr("retired-codec.dll", "obsolete codec")
                for name in retired_docs:
                    old.writestr(name, "obsolete documentation")
            env = os.environ.copy()
            env["PATH"] = str(root / "bin") + os.pathsep + env["PATH"]
            env["TARGET_TRIPLET"] = "qssm-fixture-no-toolchain"
            env.pop("SDL3_RUNTIME", None)
            env.pop("CROSS_GNUTLS_DLL_DIRS", None)
            if runtime:
                library = root / "runtime/libSDL3.so.0"
                write(library, "current SDL3\n")
                env["SDL3_RUNTIME"] = str(library)
            result = subprocess.run(["sh", str(root / script)], cwd=root, env=env,
                                    capture_output=True, text=True, timeout=20)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            with zipfile.ZipFile(archive) as package:
                engine = package.read(exe)
                self.assertTrue(engine.startswith(b"fresh engine\n"))
                with zipfile.ZipFile(io.BytesIO(engine)) as embedded:
                    self.assertEqual(embedded.namelist(), ["gfx/test.lmp"])
                    self.assertEqual(embedded.read("gfx/test.lmp"), b"assets")
                self.assertEqual(package.read("qssm.pak"), pak)
                # The 1.7.0 updater rejects a package without this one too.
                legacy = package.read("quakespasm.pak")
                self.assertEqual(legacy[:4], b"PACK")
                dirofs, dirlen = struct.unpack_from("<ii", legacy, 4)
                self.assertEqual((dirofs + dirlen, dirlen), (len(legacy), 8 * 64))
                self.assertFalse((root / "Quake/quakespasm.pak").exists())
                self.assertEqual(package.read("LICENSE.txt"), b"current license\n")
                self.assertNotIn("SDL2.dll", package.namelist())
                self.assertNotIn("retired-codec.dll", package.namelist())
                for name in retired_docs:
                    self.assertNotIn(name, package.namelist())
                if target != "l64":
                    self.assertFalse(any(name.lower().endswith(".dll") for name in package.namelist()))
                    self.assertEqual(package.read("third-party-licenses.txt"), b"current third-party licenses\n")
                if runtime:
                    self.assertEqual(package.read("libSDL3.so.0"), b"current SDL3\n")
                else:
                    self.assertNotIn("libSDL3.so.0", package.namelist())

    def test_windows_32_rebuild_removes_retired_runtime(self):
        self.run_package("w32")

    def test_windows_64_rebuild_removes_retired_runtime(self):
        self.run_package("w64")

    def test_linux_system_rebuild_removes_previously_bundled_runtime(self):
        self.run_package("l64")

    def test_linux_bundled_rebuild_includes_selected_runtime(self):
        self.run_package("l64", runtime=True)


if __name__ == "__main__":
    unittest.main()
