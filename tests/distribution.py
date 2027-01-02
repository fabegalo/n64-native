from pathlib import Path
import json
import struct
import sys
import tempfile
import unittest
import zipfile
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "scripts"))
from bootstrap_cmake import VERSION as CMAKE_VERSION
from package import (SDK, CLIENT, LAUNCHER, LAUNCHER_FILES, LEGAL, PLATFORMS, QT_CORE, REPOSITORY, ROOT, archive_name,
                     check_machine, client_runtime, digest, executable, libraries, validate_lock, verify, write_archive)
from release import authorize, check_assets, notes, precedence


def binary(platform):
    arm = platform.endswith("arm64")
    data = bytearray(128)
    if platform.startswith("windows-"):
        data[:2] = b"MZ"
        struct.pack_into("<I4sH", data, 60, 64, b"PE\0\0", 0xaa64 if arm else 0x8664)
        struct.pack_into("<H", data, 88, 0x20b)
    elif platform.startswith("linux-"):
        data[:6] = b"\x7fELF\x02\x01"
        struct.pack_into("<H", data, 18, 183 if arm else 62)
    else:
        struct.pack_into("<II", data, 0, 0xfeedfacf, 0x100000c if arm else 0x1000007)
    return bytes(data)


class Distribution(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.source = dict(version="0.1.0", repository=REPOSITORY, event="push", ref="refs/tags/v0.1.0")

    def test_lock(self):
        validate_lock()
        for group in ("original_gpu_sources", "n64recomp_sources"):
            lock = json.loads((ROOT/"deps.lock.json").read_bytes())
            lock[group][0]["patches"][0]["sha256"] = "0"*64
            with self.subTest(group=group), patch("package.json.loads", return_value=lock), \
                    self.assertRaisesRegex(ValueError, "Invalid source patch"):
                validate_lock()

    @patch("package.subprocess.check_output")
    def test_linux_system_libraries(self, readelf):
        common = ["libstdc++.so.6", "libgcc_s.so.1", "libc.so.6"]
        for target, loader in (("linux-x64", "ld-linux-x86-64.so.2"), ("linux-arm64", "ld-linux-aarch64.so.1")):
            for names in (common, common + [loader]):
                readelf.return_value = "".join(f"(NEEDED) Shared library: [{n}]\n" for n in names).encode()
                self.assertEqual(libraries("n64-native", target), sorted(names))
            other = "linux-arm64" if target == "linux-x64" else "linux-x64"
            with self.assertRaises(ValueError):
                libraries("n64-native", other)
            readelf.return_value += b"(NEEDED) Shared library: [libunexpected.so.1]\n"
            with self.assertRaises(ValueError):
                libraries("n64-native", target)

    def test_machines(self):
        for actual in PLATFORMS:
            data = binary(actual)
            check_machine(data, actual)
            for other in PLATFORMS:
                if actual != other:
                    with self.assertRaises(ValueError):
                        check_machine(data, other)

    def test_archive_boundaries(self):
        for target in ("linux-arm64", "macos-x64", "windows-x64"):
            exe = executable(target)
            path = self.root / archive_name("0.1.0", target)
            files = {name: (ROOT / name).read_bytes() for name in LEGAL}
            files[exe] = binary(target)
            if target.startswith("windows-"):
                runtime = self.root / "python.zip"
                with zipfile.ZipFile(runtime, "w") as archive:
                    archive.writestr("python.exe", binary(target))
                    archive.writestr("LICENSE.txt", b"fixture")
                    archive.writestr("python315._pth", b"python315.zip")
                cache = patch("package.cached", return_value=runtime)
                cache.start()
                self.addCleanup(cache.stop)
                files.update(client_runtime(target))
                self.assertIn(b"../../scripts", files["tools/python/python315._pth"])
                files.update({name: (ROOT / name).read_bytes() for name in CLIENT})
                files.update({name: (ROOT / name).read_bytes() for name in LAUNCHER_FILES})
                files.update({name: b"!<arch>\nfixture" for name in SDK})
                files[LAUNCHER] = binary(target)
                # The deployed Qt runtime: core members by shape, the source offer from the lock.
                files.update({name: binary(target) for name in QT_CORE})
                files["qml/QtQuick/qmldir"] = b"module QtQuick\n"
                qt = json.loads(files["deps.lock.json"])["launcher_qt"]
                files["licenses/Qt/SOURCES.txt"] = "".join(f"{s['url']} {s['sha256']}\n" for s in qt["sources"].values()).encode()
            meta = dict(source=self.source, platform=target, compiler="test", libraries=["test"],
                        cmake=CMAKE_VERSION, ninja="1", configuration="Release",
                        sha256={k: digest(v) for k, v in files.items()})
            if target.startswith("windows-"):
                meta.update(qt=qt["version"], libraries=["winhttp.dll", "credui.dll"],
                            launcher_libraries=["kernel32.dll", "winhttp.dll"])
                # Synthetic archives exercise structure and architecture. CI additionally
                # validates the pinned text hashes and links the actual installed libraries.
                pins = json.loads(files["deps.lock.json"])["achievements"]
                for pin in pins.values():
                    pin["license_sha256"] = digest(files[SDK[0]])
                pins["adapter"]["header_sha256"] = digest(files[SDK[0]])
                mock = patch("package.achievement_pins", return_value=pins)
                mock.start()
                self.addCleanup(mock.stop)
            files["package.json"] = json.dumps(meta).encode()
            write_archive(path, files, exe)
            self.assertEqual(verify(path, target, self.source), files)
            other = json.dumps(dict(meta, cmake="3.31.6")).encode()
            write_archive(path, {**files, "package.json": other}, exe)
            with self.assertRaisesRegex(ValueError, "provenance"):
                verify(path, target, self.source)
            write_archive(path, files, exe)
            with self.assertRaisesRegex(ValueError, "provenance"):
                verify(path, target, dict(self.source, run="other"))
            path.write_bytes(path.read_bytes() + b"x")
            with self.assertRaisesRegex(ValueError, "checksum"):
                verify(path, target, self.source)
            write_archive(path, dict(files, LICENSE=b"wrong"), exe)
            with self.assertRaisesRegex(ValueError, "hash"):
                verify(path, target, self.source)
            if target.startswith("windows-"):
                wrong_qt = json.dumps(dict(meta, qt="0.0.0")).encode()
                write_archive(path, {**files, "package.json": wrong_qt}, exe)
                with self.assertRaisesRegex(ValueError, "Wrong Qt version"):
                    verify(path, target, self.source)
                altered = dict(files)
                altered["tools/python/python.exe"] = b"wrong"
                altered["package.json"] = json.dumps(dict(meta, sha256={k: digest(v) for k, v in altered.items()
                                                                       if k != "package.json"})).encode()
                write_archive(path, altered, exe)
                with self.assertRaisesRegex(ValueError, "embedded Python payload"):
                    verify(path, target, self.source)
                missing = dict(files)
                missing.pop("sdk/NativeAchievements.lib")
                write_archive(path, missing, exe)
                with self.assertRaisesRegex(ValueError, "Incomplete"):
                    verify(path, target, self.source)
                bad = dict(files)
                bad["LICENSE-rcheevos.txt"] = b"changed"
                meta["sha256"]["LICENSE-rcheevos.txt"] = digest(bad["LICENSE-rcheevos.txt"])
                bad["package.json"] = json.dumps(meta).encode()
                write_archive(path, bad, exe)
                with self.assertRaisesRegex(ValueError, "SDK license"):
                    verify(path, target, self.source)
                for name, error in (("platforms/qwindows.dll", "Incomplete Qt runtime"),
                                    ("licenses/Qt/SOURCES.txt", "Incomplete Qt runtime")):
                    partial = dict(files)
                    partial.pop(name)
                    partial["package.json"] = json.dumps(dict(meta, sha256={k: digest(v) for k, v in partial.items()
                                                                           if k != "package.json"})).encode()
                    write_archive(path, partial, exe)
                    with self.subTest(missing=name), self.assertRaisesRegex(ValueError, error):
                        verify(path, target, self.source)
                for name in ("helper.dll", "qml/../helper.dll", "plugins/other/x.dll"):
                    write_archive(path, dict(files, **{name: b"x"}), exe)
                    with self.subTest(extra=name), self.assertRaisesRegex(ValueError, "member"):
                        verify(path, target, self.source)
            files["../extra"] = b"x"
            write_archive(path, files, exe)
            with self.assertRaisesRegex(ValueError, "member"):
                verify(path, target, self.source)

    def test_authorization(self):
        args = ("fabegalo", "fabegalo", " ".join(PLATFORMS))
        self.assertEqual(authorize(self.source, *args), tuple(PLATFORMS))
        self.assertEqual(authorize(self.source, *args[:2], "windows-x64"), ("windows-x64",))
        for changes in [dict(event="pull_request"), dict(event="workflow_dispatch"),
                        dict(ref="refs/heads/main"), dict(ref="refs/tags/v0.2.0"), dict(repository="fork/repo")]:
            with self.assertRaises(ValueError):
                authorize(dict(self.source, **changes), *args)
        for bad in [("other", args[1], args[2]), (args[0], "other", args[2]), (args[0], args[1], ""),
                    (args[0], args[1], "windows-x64 other"), (args[0], args[1], "windows-x64 windows-x64")]:
            with self.assertRaises(ValueError):
                authorize(self.source, *bad)

    def test_notes_and_draft_bytes(self):
        versions = ["0.9.0", "0.10.0-alpha", "0.10.0-beta", "0.10.0-rc.2", "0.10.0-rc.10", "0.10.0", "1.0.0"]
        self.assertEqual(sorted(reversed(versions), key=precedence), versions)
        for suffix, channel in [("", "Stable Release"), ("-rc.1", "Release Candidate")]:
            version = "0.1.0" + suffix
            title = f"n64-native v{version} — {channel}"
            for language in ("", ".pt-BR"):
                (self.root / f"{version}{language}.md").write_text("# " + title + "\n\nBody", encoding="utf-8")
            self.assertEqual(notes(version, self.root)[1], title)
        local = self.root / "asset.zip"
        remote = self.root / "download"
        remote.mkdir()
        local.write_bytes(b"original")
        (remote / local.name).write_bytes(local.read_bytes())
        check_assets([local], remote)
        (remote / local.name).write_bytes(b"changed")
        with self.assertRaises(ValueError):
            check_assets([local], remote)


if __name__ == "__main__":
    unittest.main()
