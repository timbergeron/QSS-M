"""Exercise static dependency recovery, PE imports, and updater validation."""

import hashlib
import importlib.util
import io
import json
import os
from pathlib import Path
import re
import shutil
import struct
import subprocess
import tarfile
import tempfile
from types import SimpleNamespace
import unittest
from unittest import mock
import zipfile

ROOT = Path(__file__).resolve().parents[2]
SPEC = importlib.util.spec_from_file_location("verify_static", ROOT / "Windows/verify-static.py")
VERIFY = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(VERIFY)
BUILD_SPEC = importlib.util.spec_from_file_location("build_static", ROOT / "Windows/build-static.py")
BUILD = importlib.util.module_from_spec(BUILD_SPEC)
BUILD_SPEC.loader.exec_module(BUILD)


def pe_fixture(dll, bits=64, delay=False):
    """A PE image with one .rdata section and one import descriptor."""
    data = bytearray(1024)
    data[:2] = b"MZ"
    struct.pack_into("<I", data, 0x3c, 0x80)
    data[0x80:0x84] = b"PE\0\0"
    optional_size = 240 if bits == 64 else 224
    struct.pack_into("<HH", data, 0x84, 0x8664 if bits == 64 else 0x14c, 1)
    struct.pack_into("<H", data, 0x94, optional_size)
    optional = 0x98
    struct.pack_into("<H", data, optional, 0x20b if bits == 64 else 0x10b)
    struct.pack_into("<I", data, optional + 60, 512)
    dirs = optional + (112 if bits == 64 else 96)
    struct.pack_into("<I", data, dirs - 4, 16)
    struct.pack_into("<II", data, dirs + (13 if delay else 1) * 8, 0x1000, 64 if delay else 40)
    section = optional + optional_size
    struct.pack_into("<IIII", data, section + 8, 512, 0x1000, 512, 512)
    if delay:
        struct.pack_into("<II", data, 512, 1, 0x1100)
    else:
        struct.pack_into("<I", data, 524, 0x1100)
    encoded = dll.encode("ascii") + b"\0"
    data[768:768 + len(encoded)] = encoded
    return bytes(data)


class StaticImportTests(unittest.TestCase):
    def test_system_imports_on_both_architectures(self):
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / "engine.exe"
            for bits in (32, 64):
                for delay in (False, True):
                    exe.write_bytes(pe_fixture("KERNEL32.dll", bits, delay))
                    VERIFY.verify(exe)

    def test_bundled_and_compiler_dlls_are_rejected(self):
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / "engine.exe"
            for name in ("SDL3.dll", "libcurl.dll", "libogg-0.dll", "libwinpthread-1.dll",
                         "libgcc_s_seh-1.dll", "VCRUNTIME140.dll", "api-ms-win-crt-runtime-l1-1-0.dll"):
                for delay in (False, True):
                    exe.write_bytes(pe_fixture(name, delay=delay))
                    with self.assertRaisesRegex(ValueError, "Non-system DLL"):
                        VERIFY.verify(exe)

    def test_package_cannot_hide_a_dll(self):
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / "engine.exe"
            exe.write_bytes(pe_fixture("KERNEL32.dll"))
            archive = Path(tmp) / "package.zip"
            with zipfile.ZipFile(archive, "w") as package:
                package.writestr("runtime/SDL3.DLL", b"unexpected")
            with self.assertRaisesRegex(ValueError, "contains DLLs"):
                VERIFY.verify(exe, archive)


class WindowsVoipTests(unittest.TestCase):
    def test_windows_static_voip_uses_embedded_opus_encoder_and_decoder(self):
        """Compile the actual VoIP source; PE imports cannot catch runtime loads."""
        expected = {"opus_encoder_create", "opus_encoder_destroy", "opus_encoder_ctl", "opus_encode",
                    "opus_decoder_create", "opus_decoder_destroy", "opus_decoder_ctl", "opus_decode"}
        available = False
        for triplet in ("x86_64-w64-mingw32", "i686-w64-mingw32"):
            if not shutil.which(triplet + "-gcc") or not shutil.which(triplet + "-nm"):
                continue
            available = True
            with self.subTest(triplet=triplet), tempfile.TemporaryDirectory() as tmp:
                obj = Path(tmp) / "voip.o"
                command = [triplet + "-gcc", "-std=gnu11", "-D_USE_WINSOCK2", "-DUSE_CODEC_OPUS",
                           "-IWindows/SDL3/include", "-IWindows/codecs/include",
                           "-IWindows/codecs/include/opus", "-IQuake",
                           "-c", "Quake/snd_voip.c", "-o", str(obj)]
                # Keep the legacy DLL path functional for non-static builds.
                result = subprocess.run(command, cwd=ROOT, capture_output=True, text=True)
                self.assertEqual(result.returncode, 0, result.stderr)
                self.assertIn(b"libopus-0.dll", obj.read_bytes())
                result = subprocess.run([*command, "-DQSSM_STATIC_WINDOWS"], cwd=ROOT,
                                        capture_output=True, text=True)
                self.assertEqual(result.returncode, 0, result.stderr)
                symbols = subprocess.check_output([triplet + "-nm", "-u", str(obj)], text=True)
                direct = set(re.findall(r"\bU\s+_?(opus_\w+)", symbols))
                self.assertTrue(expected <= direct, symbols)
                self.assertNotIn("__imp_opus_", symbols)
                self.assertNotIn("__imp__opus_", symbols)
                self.assertNotIn(b"libopus-0.dll", obj.read_bytes())
        if not available:
            self.skipTest("MinGW cross compiler and nm required")


class DependencyBuildTests(unittest.TestCase):
    def test_cached_cmake_libraries_still_contribute_packaged_licenses(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            manifest = json.loads((BUILD.HERE / "static-sources.json").read_text())

            def source_tree(archive, container):
                source = container / "source"
                source.mkdir(parents=True, exist_ok=True)
                (source / "COPYING").write_text(f"License for {container.name}\n")
                return source

            with mock.patch.object(BUILD, "ROOT", root), \
                 mock.patch.object(BUILD, "compiler_identity", return_value={"instance": "test"}), \
                 mock.patch.object(BUILD, "fetch"), \
                 mock.patch.object(BUILD, "extract", side_effect=source_tree), \
                 mock.patch.object(BUILD, "apply_patches"), \
                 mock.patch.object(BUILD, "build_cmake_dependency") as cached_build, \
                 mock.patch.object(BUILD, "verify_msvc_archives"), \
                 mock.patch("sys.argv", ["build-static.py", "--toolchain", "msvc", "--arch", "x64"]):
                BUILD.main()
                prefix = root / "build/windows-static/msvc-x64-Release/prefix"
                licenses = (prefix / "third-party-licenses.txt").read_text()
                names = {call.args[0] for call in cached_build.call_args_list}
                self.assertEqual(names, set(manifest) - {"mpg123", "gmp", "nettle", "tasn1", "gnutls"})
                for name in names:
                    self.assertIn(f"License for {name}\n", licenses)

    @unittest.skipUnless(shutil.which("cmake") and shutil.which("cc"), "CMake and C compiler required")
    def test_cmake_cache_reuses_complete_install_and_recovers_missing_files(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            source = root / "source"
            source.mkdir()
            (source / "decoder.c").write_text("int decode(void) { return 1; }\n")
            (source / "decoder.h").write_text("int decode(void);\n")
            (source / "CMakeLists.txt").write_text(
                "cmake_minimum_required(VERSION 3.16)\nproject(decoder C)\n"
                "add_library(decoder STATIC decoder.c)\n"
                "install(TARGETS decoder ARCHIVE DESTINATION lib)\n"
                "install(FILES decoder.h DESTINATION include)\n")
            prefix = root / "prefix"
            prefix.mkdir()
            build = root / "build"
            dep = {"version": "1.0", "sha256": "original"}
            args = SimpleNamespace(toolchain="mingw", arch="x64", config="Release", jobs=1)
            stamp = prefix / "decoder.built"

            def install():
                BUILD.build_cmake_dependency("decoder", dep, args, source, build, prefix,
                                             [f"-DCMAKE_INSTALL_PREFIX={prefix}"], [])

            with mock.patch.object(BUILD, "run", wraps=BUILD.run) as run:
                install()
                self.assertEqual(run.call_count, 3)
                library = next((prefix / "lib").iterdir())
                before = library.stat().st_mtime_ns
                run.reset_mock()
                install()
                run.assert_not_called()
                self.assertEqual(library.stat().st_mtime_ns, before)
                for invalidate in (lambda: (prefix / "include/decoder.h").unlink(),
                                   lambda: library.unlink(),
                                   lambda: dep.update(sha256="changed"),
                                   lambda: (build / "install_manifest.txt").write_text("")):
                    invalidate()
                    run.reset_mock()
                    install()
                    self.assertEqual(run.call_count, 3)
                    self.assertTrue(library.is_file())
                    self.assertTrue((prefix / "include/decoder.h").is_file())
                    self.assertEqual(stamp.read_text(), dep["sha256"])

            # Fail each phase after invalidating an otherwise completed install.
            for phase in range(3):
                (build / "install_manifest.txt").write_text("")
                failure = subprocess.CalledProcessError(1, "cmake")
                with mock.patch.object(BUILD, "run", side_effect=[None] * phase + [failure]):
                    with self.assertRaises(subprocess.CalledProcessError):
                        install()
                self.assertFalse(stamp.exists(), "a failed build must not retain a valid stamp")
                install()
                self.assertTrue(BUILD.cmake_install_is_current(build, stamp, dep["sha256"]))

    def test_fetch_retries_tls_errors_and_rejects_corrupt_downloads(self):
        payload = b"verified archive"
        dep = {"url": "https://example.invalid/source.tar.gz",
               "sha256": hashlib.sha256(payload).hexdigest()}
        with tempfile.TemporaryDirectory() as temp:
            downloads = Path(temp)
            def download(*args):
                self.assertIn("--retry-all-errors", args)
                self.assertIn("--connect-timeout", args)
                Path(args[-1]).write_bytes(payload)
            with mock.patch.object(BUILD, "run", side_effect=download):
                archive = BUILD.fetch(dep, downloads)
            self.assertEqual(archive.read_bytes(), payload)
            archive.unlink()
            def corrupt(*args):
                Path(args[-1]).write_bytes(b"truncated")
            with mock.patch.object(BUILD, "run", side_effect=corrupt):
                with self.assertRaises(RuntimeError):
                    BUILD.fetch(dep, downloads)
            self.assertEqual(list(downloads.iterdir()), [])

    def test_native_autotools_uses_the_msys2_shell_beside_gcc(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            gcc = root / "mingw64/bin/gcc.exe"
            gcc.parent.mkdir(parents=True)
            gcc.touch()
            bash = root / "usr/bin/bash.exe"
            bash.parent.mkdir(parents=True)
            bash.touch()
            with mock.patch.object(BUILD.shutil, "which", return_value=str(gcc)) as which:
                self.assertEqual(BUILD.autotools_bash(True), bash)
                which.assert_called_once_with("gcc")
                bash.unlink()
                with self.assertRaisesRegex(RuntimeError, "MSYS2 bash"):
                    BUILD.autotools_bash(True)

    def test_msvc_archives_reject_dynamic_crt_directives(self):
        compiler = {"compiler": "cl.exe"}
        archives = [Path("opus.lib")]
        for directives in ('/DEFAULTLIB:"MSVCRT"', '/DEFAULTLIB:msvcrtd.lib\n'):
            with self.subTest(directives=directives), mock.patch.object(BUILD.subprocess, "check_output", return_value=directives):
                with self.assertRaisesRegex(RuntimeError, "opus.lib requests the DLL CRT"):
                    BUILD.verify_msvc_archives(archives, compiler)
        with mock.patch.object(BUILD.subprocess, "check_output", return_value='/DEFAULTLIB:"LIBCMT" /DEFAULTLIB:"OLDNAMES"'):
            BUILD.verify_msvc_archives(archives, compiler)

    def test_autotools_configure_does_not_receive_a_drive_letter_path(self):
        with tempfile.TemporaryDirectory() as tmp:
            work = Path(tmp)
            prefix = work / "prefix"
            prefix.mkdir()
            manifest = {name: {"version": "1.0", "sha256": name}
                        for name in ("gmp", "nettle", "tasn1", "gnutls")}
            sources = {}
            for name in manifest:
                source = work / "sources" / name / (name + "-1.0")
                source.mkdir(parents=True)
                (source / "configure").touch()
                sources[name] = source
            args = SimpleNamespace(config="Release", arch="x86", jobs=1)
            with mock.patch.object(BUILD, "autotools_bash", return_value=Path("/msys/usr/bin/bash.exe")), \
                 mock.patch.object(BUILD, "fetch"), \
                 mock.patch.object(BUILD, "extract", side_effect=lambda archive, container: sources[container.name]), \
                 mock.patch.object(BUILD, "run") as run:
                BUILD.build_gnutls(args, manifest, work, work, prefix, "i686-w64-mingw32", True)
            configure_calls = [call for call in run.call_args_list if str(call.args[0]).endswith("bash.exe")]
            self.assertEqual(len(configure_calls), 4)
            for call in configure_calls:
                script = call.args[1]
                self.assertFalse(Path(script).is_absolute(), script)
                self.assertNotIn(":", script)
                self.assertTrue((call.kwargs["cwd"] / script).is_file())

    def test_cache_tracks_recipe_configuration_sources_and_patches(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            recipe = root / "build-static.py"
            recipe.write_text("original recipe")
            adapters = root / "static-adapters"
            adapters.mkdir()
            patch = adapters / "decoder.patch"
            patch.write_text("original patch")
            args = SimpleNamespace(arch="x64", toolchain="mingw", config="Release")
            compiler = {"version": "original compiler"}
            manifest = {"decoder": {"version": "1.0"}}
            work = root / "work"
            work.mkdir()
            (work / "build.lock").touch()
            with mock.patch.object(BUILD, "HERE", root):
                def prepare():
                    BUILD.prepare_build(work, BUILD.build_fingerprint(manifest, args, compiler))

                prepare()
                archive = work / "prefix/libdecoder.a"
                archive.touch()
                prepare()
                self.assertTrue(archive.exists(), "matching inputs should reuse the cache")
                for change in (lambda: recipe.write_text("new recipe"),
                               lambda: patch.write_text("new patch"),
                               lambda: manifest["decoder"].update(version="2.0"),
                               lambda: setattr(args, "config", "Debug"),
                               lambda: compiler.update(version="updated compiler")):
                    for directory in ("sources", "objects"):
                        (work / directory).mkdir()
                        (work / directory / "stale").touch()
                    change()
                    prepare()
                    self.assertFalse(archive.exists())
                    self.assertFalse((work / "sources").exists())
                    self.assertFalse((work / "objects").exists())
                    self.assertTrue((work / "build.lock").exists())
                    archive.touch()
                (work / "build-inputs.sha256").unlink()
                prepare()
                self.assertFalse(archive.exists(), "a cache without state must be rebuilt")

    def test_unchanged_generated_files_keep_timestamps_and_use_lf(self):
        with tempfile.TemporaryDirectory() as tmp:
            for name in ("qssm-static.mk", "qssm-static.props", "third-party-licenses.txt"):
                path = Path(tmp) / name
                BUILD.write_if_changed(path, "original\n")
                os.utime(path, (1000000000, 1000000000))
                before = path.stat().st_mtime_ns
                BUILD.write_if_changed(path, "original\n")
                self.assertEqual(path.stat().st_mtime_ns, before)
                BUILD.write_if_changed(path, "changed\n")
                self.assertNotEqual(path.stat().st_mtime_ns, before)
                self.assertEqual(path.read_bytes(), b"changed\n")

    def test_extraction_recovers_from_interrupted_and_failed_runs(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            archive = root / "source.tar.gz"
            with tarfile.open(archive, "w:gz") as tar:
                info = tarfile.TarInfo("decoder/source.c")
                content = b"complete source"
                info.size = len(content)
                tar.addfile(info, io.BytesIO(content))
            container = root / "sources/decoder"
            (container / "decoder").mkdir(parents=True)
            (container / "decoder/source.c").write_text("partial source")
            source = BUILD.extract(archive, container)
            self.assertEqual((source / "source.c").read_bytes(), content)
            (source / "local-patch").touch()
            self.assertTrue((BUILD.extract(archive, container) / "local-patch").exists())
            shutil.rmtree(container)
            with mock.patch.object(tarfile.TarFile, "extractall", side_effect=OSError("interrupted")):
                with self.assertRaisesRegex(OSError, "interrupted"):
                    BUILD.extract(archive, container)
            self.assertFalse(container.exists())
            self.assertEqual((BUILD.extract(archive, container) / "source.c").read_bytes(), content)

    @unittest.skipUnless(shutil.which("git"), "Git required")
    def test_patching_resumes_after_an_interruption(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            source = root / "source"
            source.mkdir()
            (source / "first.c").write_bytes(b"after\n")  # First patch already applied.
            (source / "second.c").write_bytes(b"before\n")
            patches = []
            for name in ("first", "second"):
                patch = root / (name + ".patch")
                patch.write_bytes(f"--- a/{name}.c\n+++ b/{name}.c\n@@ -1 +1 @@\n-before\n+after\n".encode())
                patches.append(patch)
            BUILD.apply_patches(source, patches)
            BUILD.apply_patches(source, patches)
            self.assertEqual((source / "second.c").read_text(), "after\n")

    @unittest.skipUnless(shutil.which("git"), "Git required")
    def test_windows_checkout_patches_apply_to_lf_archive_sources(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            source = root / "source"
            source.mkdir()
            (source / "decoder.c").write_bytes(b"before\n")
            patch = root / "decoder.patch"
            patch.write_bytes(b"--- a/decoder.c\r\n+++ b/decoder.c\r\n@@ -1 +1 @@\r\n-before\r\n+after\r\n")
            BUILD.apply_patches(source, [patch])
            self.assertEqual((source / "decoder.c").read_bytes(), b"after\n")
            BUILD.apply_patches(source, [patch])
            self.assertEqual((source / "decoder.c").read_bytes(), b"after\n")

    @unittest.skipUnless(shutil.which("make"), "GNU Make required")
    def test_dependency_changes_relink_both_windows_targets(self):
        for arch in ("32", "64"):
            with self.subTest(arch=arch), tempfile.TemporaryDirectory() as tmp:
                root = Path(tmp)
                quake = root / "Quake"
                quake.mkdir()
                windows = root / "Windows"
                windows.mkdir()
                (windows / "verify-static.py").touch()
                makefile = ROOT / f"Quake/Makefile.w{arch}"
                (quake / "ice").mkdir()
                for source in re.findall(r"\bice/\w+\.c\b", makefile.read_text()):
                    (quake / source).touch()
                for obj in set(re.findall(r"\b\w+\.o\b", makefile.read_text())):
                    (quake / obj).touch()
                (quake / "QuakeSpasm.res").touch()
                archive = root / "decoder.a"
                archive.touch()
                config = root / "qssm-static.mk"
                config.write_text(f"WINDOWS_STATIC_ARCHIVES := {archive.as_posix()}\n")
                exe = quake / "quakespasm.exe"
                exe.touch()
                # Explicit timestamps avoid filesystem timestamp granularity.
                for file in root.rglob("*"):
                    if file.is_file():
                        os.utime(file, (1000000000, 1000000000))
                os.utime(exe, (1000000001, 1000000001))
                command = ["make", "-q", "-f", str(makefile), "CC=true",
                           f"WINDOWS_STATIC_ROOT={root}", "quakespasm.exe"]
                def status():
                    result = subprocess.run(command, cwd=quake, capture_output=True, text=True)
                    self.assertNotEqual(result.returncode, 2, result.stderr)
                    return result.returncode
                self.assertEqual(status(), 0)
                os.utime(archive, (1000000002, 1000000002))
                self.assertEqual(status(), 1, "a rebuilt archive must relink the executable")
                for option in ("VORBISLIB=tremor", "USE_CODEC_MODPLUG=1"):
                    result = subprocess.run([*command, option], cwd=quake, capture_output=True, text=True)
                    self.assertEqual(result.returncode, 2)
                    self.assertIn("unsupported by static Windows builds", result.stderr)


@unittest.skipUnless(shutil.which("cc"), "C compiler required")
class UpdatePackageTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory(prefix="qssm-static-update-")
        cls.work = Path(cls.tmp.name)
        source = (ROOT / "Quake/update.c").read_text()
        start = source.index("static qboolean M_Update_ValidateExtracted(")
        end = source.index("\nstatic const char *M_Update_PackageExecutableName", start)
        harness = r'''
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
typedef int qboolean;
#define true 1
#define false 0
#define q_snprintf snprintf
typedef struct { const char *platform; } updatereleaseinfo_t;
static int M_Update_RequireFile(const char *dir, const char *file, char *error, size_t size) {
    char path[4096]; struct stat st;
    snprintf(path, sizeof(path), "%s/%s", dir, file);
    return stat(path, &st) == 0 && S_ISREG(st.st_mode);
}
static int M_Update_FindMacOSBundleInExtract(const char *a, char *b, size_t c, char *d, size_t e) { return 0; }
'''
        harness += source[start:end]
        harness += r'''
int main(int argc, char **argv) {
    updatereleaseinfo_t info = { argv[1] }; char error[256];
    return M_Update_ValidateExtracted(&info, argv[2], error, sizeof(error)) ? 0 : 1;
}
'''
        (cls.work / "validator.c").write_text(harness)
        cls.exe = cls.work / "validator"
        subprocess.run(["cc", "-o", str(cls.exe), str(cls.work / "validator.c")], check=True)

    @classmethod
    def tearDownClass(cls):
        cls.tmp.cleanup()

    def test_static_windows_packages_and_missing_required_files(self):
        for platform, executable in (("win64", "QSS-M-w64.exe"), ("win32", "QSS-M-w32.exe")):
            with tempfile.TemporaryDirectory(dir=self.work) as tmp:
                package = Path(tmp)
                names = (executable, "qssm.pak", "quakespasm.pak")
                for name in names:
                    (package / name).write_bytes(b"data")
                def validate():
                    return subprocess.run([str(self.exe), platform, tmp]).returncode
                self.assertEqual(validate(), 0)
                # Previous packages remain acceptable when DLLs are present.
                (package / "SDL3.dll").write_bytes(b"old runtime")
                (package / "libcurl.dll").write_bytes(b"old runtime")
                self.assertEqual(validate(), 0)
                # The executable carries its own paks, so loose ones are optional.
                for name in names[1:]:
                    (package / name).unlink()
                    self.assertEqual(validate(), 0, name)
                (package / executable).unlink()
                self.assertEqual(validate(), 1, executable)


if __name__ == "__main__":
    unittest.main()
