"""Black-box tests shared by the build and the clean archive install."""
from hashlib import sha256
import json
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import unittest

EXE = Path(sys.argv.pop(1)).resolve()
VERSION = sys.argv.pop(1)


def fixture(size=65536 + 60):
    data = bytearray((i * 19 + 3) & 255 for i in range(size))
    struct.pack_into(">6I", data, 0, 0x80371240, 0, 0x80000400, 0, 0x01020304, 0xff010203)
    data[32:52] = b'QA "Test"\\\x1b'.ljust(20)
    data[59:64] = b"NQAB\x07"
    return data


class Content(unittest.TestCase):
    def setUp(self):
        # Use the extended prefix for test setup on Windows even with long paths disabled.
        base = Path(tempfile.gettempdir()).resolve()
        if sys.platform == "win32" and not str(base).startswith("\\\\?\\"):
            base = Path("\\\\?\\" + str(base))
        temp = tempfile.TemporaryDirectory(dir=base)
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name) / "Área de testes 日本"
        self.root.mkdir()
        self.rom = self.root / "original rom.v64"
        self.catalog = self.root / "catalog"

    def cli(self, *args, code=0):
        result = subprocess.run([EXE, *args], cwd=self.root, capture_output=True, timeout=10)
        self.assertEqual(result.returncode, code, result.stderr)
        if code:
            self.assertTrue(result.stderr)
            self.assertFalse(result.stdout)
        return result.stdout.decode("utf-8").strip()

    def test_usage(self):
        self.assertEqual(self.cli("--version"), f"n64-native {VERSION}")
        self.assertIn("inspect", self.cli("--help"))
        for args in ([], ["play"], ["inspect"], ["import", self.rom], ["list", "x", "y"]):
            self.cli(*args, code=2)

    def test_all_orders_and_catalog(self):
        original = fixture()
        identity = sha256(original).hexdigest()
        for name, unit in [("Z64", 1), ("N64", 4), ("V64", 2)]:
            raw = b"".join(original[i:i+unit][::-1] for i in range(0, len(original), unit))
            path = self.root / (name + ".unknown")
            path.write_bytes(raw)
            before = path.stat().st_mtime_ns
            meta = json.loads(self.cli("inspect", path))
            self.assertEqual(meta, dict(schema=1, format=name, title='QA "Test"\\?', game_code="NQAB",
                                        region="Brazil", country_code=66, revision=7, size=len(raw),
                                        entry_point="0x80000400", crc1="0x01020304", crc2="0xff010203",
                                        source_sha256=sha256(raw).hexdigest(), sha256=identity))
            for _ in range(2):
                self.assertEqual(json.loads(self.cli("import", path, self.catalog)), meta)
            self.assertEqual(path.stat().st_mtime_ns, before)
            self.assertEqual(path.read_bytes(), raw)
        self.assertEqual(self.cli("list", self.catalog), identity)
        records = list((self.catalog / identity).iterdir())
        self.assertEqual(len(records), 3)
        for file in records:
            contents = file.read_bytes()
            self.assertEqual(file.name, sha256(contents).hexdigest() + ".json")
            record = json.loads(contents)
            self.assertEqual(record["sha256"], identity)
            self.assertTrue(Path(record["path"]).samefile(self.root / (record["format"] + ".unknown")))
        self.assertTrue(all(p.stat().st_size < 2048 for p in records))

    def test_sizes_regions_and_changes(self):
        ids = []
        for n, code, region in [(64, 0, "Unknown"), (116, 74, "Japan"), (120, 69, "North America"),
                                (65536, 80, "Europe"), (65540, 85, "Australia")]:
            data = fixture(n)
            data[62] = code
            self.rom.write_bytes(data)
            meta = json.loads(self.cli("import", self.rom, self.catalog))
            self.assertEqual((meta["region"], meta["country_code"]), (region, code))
            self.assertEqual(meta["sha256"], sha256(data).hexdigest())
            ids.append(meta["sha256"])
        self.assertEqual(self.cli("list", self.catalog).splitlines(), sorted(ids))
        data[63] += 1
        self.rom.write_bytes(data)
        changed = json.loads(self.cli("import", self.rom, self.catalog))
        self.assertNotIn(changed["sha256"], ids)
        self.assertEqual(changed["revision"], 8)

    def test_invalid_input(self):
        for src in (self.root, self.rom):
            self.cli("inspect", src, code=1)
        for invalid in (b"", fixture(64)[:63], bytes(64), fixture(64) + b"x", fixture(64) + b"xx"):
            self.rom.write_bytes(invalid)
            self.cli("import", self.rom, self.catalog, code=1)
            self.assertEqual(self.rom.read_bytes(), invalid)
        self.assertFalse(self.catalog.exists())
        self.cli("list", self.catalog, code=1)
        data = fixture(64)
        self.rom.write_bytes(data)
        self.cli("import", self.rom, self.rom, code=1)
        self.assertEqual(self.rom.read_bytes(), data)

    def test_damaged_record_preserved(self):
        self.rom.write_bytes(fixture(64))
        self.cli("import", self.rom, self.catalog)
        record = next(self.catalog.glob("*/*.json"))
        record.write_bytes(b"broken")
        self.cli("list", self.catalog, code=1)
        self.cli("import", self.rom, self.catalog, code=1)
        self.assertEqual(record.read_bytes(), b"broken")

    def test_long_paths(self):
        folder = self.root / ("a" * 115) / ("b" * 115)
        folder.mkdir(parents=True)
        source = folder / "test.z64"
        source.write_bytes(fixture(64))
        plain = str(source).removeprefix("\\\\?\\")
        catalog = str(folder / "catalog").removeprefix("\\\\?\\")
        info = json.loads(self.cli("import", plain, catalog))
        self.assertEqual(self.cli("list", catalog), info["sha256"])
        self.assertEqual(json.loads(self.cli("inspect", plain)), info)


if __name__ == "__main__":
    unittest.main()
