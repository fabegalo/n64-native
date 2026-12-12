"""Windows x64 integration. Requires the Release CLI and the locked offline generator."""
import hashlib
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

from homebrew.bands import TEXT, image

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "scripts"))
import aot

CAPTURE = "--save-frame" in sys.argv


def save_frame(data):
    """Serialize the verified homebrew buffer as a top-down, unfiltered 24-bit BMP."""
    pixels = bytearray()
    for word, in struct.iter_unpack(">H", data):
        for shift in (1, 6, 11):
            v = word >> shift & 31
            pixels.append(v << 3 | v >> 2)
    with (aot.ROOT / ".local/aot/bands.bmp").open("xb") as out:
        out.write(struct.pack("<2sIHHI", b"BM", 54 + len(pixels), 0, 0, 54))
        out.write(struct.pack("<IiiHH6I", 40, 320, -240, 1, 24, 0, len(pixels), 0, 0, 0, 0))
        out.write(pixels)


class Native(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory(dir=aot.ROOT / ".local/aot")
        self.addCleanup(tmp.cleanup)
        self.rom = Path(tmp.name) / "exemplo ção.z64"
        cache = patch.object(aot, "CACHE", Path(tmp.name) / "cache")
        cache.start()
        self.addCleanup(cache.stop)

    def execute(self, reason, *words):
        self.rom.write_bytes(image(struct.pack(f">{len(words)}I", *words)))
        status, result = aot.probe("run", self.rom)
        self.assertEqual(result["execution"]["reason"], reason)
        self.assertEqual(status, 0 if reason == "breakpoint" else 3)
        return result

    def test_homebrew(self):
        rom = image()
        self.rom.write_bytes(rom)
        self.assertEqual(aot.probe("analyze", self.rom)[1]["mapped_words"], 31)
        self.assertFalse(aot.CACHE.exists())
        status, first = aot.probe("prepare", self.rom)
        self.assertEqual(status, 0)
        self.assertFalse(first["reused"])
        status, result = aot.probe("run", self.rom)
        self.assertEqual(status, 0)
        self.assertTrue(result["reused"])
        state = result["execution"]
        self.assertEqual((state["reason"], state["pc"]), ("breakpoint", "0x80000430"))
        self.assertEqual((state["retired"], state["stores"]), (922575, 76800))
        self.assertEqual((state["v0"], state["v1"]), (76800, 95))
        self.assertEqual(state["vi"], dict(control=2, origin=1048576, width=320))
        pixels = b"".join(struct.pack(">H", ((x // 4 & 31) << 11) | ((y & 31) << 6) | 31)
                          for y in range(240, 0, -1) for x in range(320, 0, -1))
        self.assertEqual(state["written_bytes_at_origin"], len(pixels))
        self.assertEqual(state["origin_sha256"], hashlib.sha256(pixels).hexdigest())
        exe = aot.CACHE / result["preparation"] / aot.BINARY
        actual = subprocess.check_output([exe, "--vi-bytes"], input=TEXT, timeout=15)
        self.assertEqual(actual, pixels)
        if CAPTURE:
            save_frame(actual)
        for unit in (2, 4):
            self.rom.write_bytes(b"".join(rom[i:i+unit][::-1] for i in range(0, len(rom), unit)))
            status, other = aot.probe("run", self.rom)
            self.assertEqual(status, 0)
            self.assertEqual(result, other)
        self.rom.write_bytes(rom)
        for payload in (TEXT[:-1], TEXT + b"\0", bytes(len(TEXT))):
            run = subprocess.run([exe], input=payload, capture_output=True, timeout=15)
            self.assertEqual(run.returncode, 1)
        with exe.open("ab") as binary:
            binary.write(b"damaged")
        with self.assertRaisesRegex(ValueError, "Damaged preparation"):
            aot.probe("run", self.rom)

    def test_partial_word_and_annulled_delay_slot(self):
        # Copy 0x89abcdef through an unaligned word, then annul a faulting load.
        state = self.execute("breakpoint", 0x3c08a010, 0x3c0989ab, 0x3529cdef,
                             0xa9090001, 0xb9090004, 0x89020001, 0x99020004,
                             0x91030004, 0x55080001, 0x8d000001, 0x24000005, 13)["execution"]
        self.assertEqual((state["v0"], state["v1"]), (0xffffffff89abcdef, 0xef))
        self.assertEqual(state["retired"], 10)

    def test_cold_handoff_and_separate_receipts(self):
        rom = image()
        self.rom.write_bytes(rom)
        with self.assertRaisesRegex(ValueError, "IPL3"):
            aot.probe("analyze", self.rom, ipl3=True)
        # Read the header via SP DMEM, then check the cold flags and stack in IMEM.
        words = [0x3c08a400, 0x8d020008, 0x02754820, 0xafa9fffc, 0x8fa3fffc,
                 0x40806800, 0x40804800, 0x40805800, 0x3c08a470, 0x8d09000c,
                 0x25290014, 0xad09000c, 0xad000008, 0x3c0aa430, 0x240b010f,
                 0xad4b0000, 0x3c0ca3f8, 0x3c0d1808, 0x35ad2838, 0xad8d0008,
                 0xad800014, 0x3c0e8000, 0xad8e0004, 13]
        struct.pack_into(f">{len(words)}I", rom, 64, *words)
        self.rom.write_bytes(rom)
        status, boot = aot.probe("run", self.rom, ipl3=True)
        self.assertEqual(status, 0)
        self.assertEqual(boot["ipl3_sha256"], hashlib.sha256(rom[64:4096]).hexdigest())
        state = boot["execution"]
        self.assertEqual((state["v0"], state["v1"], state["sp"]), (0xffffffff80000400, 0, 0xa4001ff0))
        self.assertEqual((state["software_ip"], state["count_write"], state["compare"]), (0, 0, 0))
        self.assertEqual((state["ri_select"], state["dram_delay"], state["dram_id"], state["dram_refresh_row"]),
                         (20, 0x28381808, 0x80000000, 0))
        status, app = aot.probe("run", self.rom)
        self.assertEqual(status, 0)
        self.assertNotEqual(app["preparation"], boot["preparation"])
        self.assertNotIn("sp", app["execution"])
        self.assertNotIn("ri_select", app["execution"])

    def test_unknown_imem(self):
        rom = image()
        struct.pack_into(">3I", rom, 64, 0x3c08a400, 0x8d021000, 13)
        self.rom.write_bytes(rom)
        status, boot = aot.probe("run", self.rom, ipl3=True)
        self.assertEqual(status, 3)
        self.assertEqual(boot["execution"]["reason"], "unknown SP memory byte")
        self.assertEqual(boot["execution"]["detail"], "0x4001000")

    def test_protected_code_and_invalidation(self):
        first = self.execute("write to translated code", 0x3c08a000, 0xad000400, 13)
        second = self.execute("unaligned access", 0x3c08a000, 0x8d000401, 13)
        self.assertNotEqual(first["preparation"], second["preparation"])
        self.assertFalse(second["reused"])

    def test_unknown_spill(self):
        result = self.execute("unknown RDRAM byte", 0x3c08a010, 0xad1f0000, 0x8d020000, 13)
        self.assertEqual(result["execution"]["unknown_stores"], 1)
        self.assertNotIn("v0", result["execution"])

    def test_overflow_and_instruction_limit(self):
        self.execute("integer overflow", 0x3c087fff, 0x3508ffff, 0x21000001, 13)
        loop = self.execute("instruction limit", 0x1000ffff, 0)
        self.assertEqual(loop["execution"]["retired"], 2000000)

    def test_page_observation_and_revalidation(self):
        # Map the even 4 KiB page at 0x2000 to physical zero, then jump through it.
        words = [0x40800000, 0x40802800, 0x24080007, 0x40881000, 0x40801800,
                 0x24092000, 0x40895000, 0x42000002, 0x24092430, 0x01200008, 0, 0,
                 0x2402002a, 13]
        # Put another valid instruction at a different backing address to test a stale map.
        words += [13] * (1024 - len(words)) + words
        first = self.execute("unprepared physical code", *words)
        self.assertEqual(first["execution"]["fetch_page"], [8192, 0, 4096])
        self.assertTrue(first["new_mapping_for_next_preparation"])
        final = self.execute("breakpoint", *words)
        self.assertEqual(final["execution"]["v0"], 42)
        self.assertEqual(final["execution"]["tlb_writes"], 1)
        self.assertNotEqual(first["preparation"], final["preparation"])
        evidence = aot.CACHE / first["preparation"] / "fetch.json"
        evidence.write_text("[8192,4096,4096]", encoding="ascii")
        self.execute("changed code mapping", *words)


if __name__ == "__main__":
    if CAPTURE:
        sys.argv.remove("--save-frame")
    unittest.main()
