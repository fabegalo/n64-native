"""Offline discovery and source-lock regressions. Does not fetch tools or run native code."""
import json
from pathlib import Path
import struct
import sys
import unittest
from unittest.mock import patch

from homebrew.bands import ENTRY, TEXT

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "scripts"))
import mips
from bootstrap_aot import LOCK, validate_sources


def analyze(*words):
    return mips.discover(ENTRY, struct.pack(f">{len(words)}I", *words))


class Discovery(unittest.TestCase):
    def test_stripped_homebrew(self):
        blocks = mips.discover(ENTRY, TEXT)
        info = mips.summary(blocks)
        self.assertEqual(info["calls"], [hex(ENTRY + 64)])
        self.assertEqual(info["mapped_words"], 31)
        self.assertEqual(info["boundaries"], {hex(ENTRY+48): "breakpoint"})
        addresses = {i.pc for b in blocks.values() for i in b.body}
        self.assertFalse(addresses.intersection(range(ENTRY+52, ENTRY+64, 4)))
        self.assertEqual(blocks[ENTRY+72].target, ENTRY+72)

    def test_fallthrough_keeps_existing_target(self):
        blocks = analyze(0x11000002, 0, 0x24020003, 0x24030004, 13)
        self.assertEqual(blocks[ENTRY+8].end, ENTRY+12)
        target = blocks[ENTRY+12]
        self.assertEqual(target.stop, "breakpoint")
        self.assertEqual(len(target.body), 1)

    def test_backward_split_and_unconditional_transfer(self):
        blocks = analyze(0x24020001, 0x24420001, 0x1000fffe, 0, 0xffffffff)
        self.assertEqual(list(blocks), [ENTRY, ENTRY+4])
        self.assertEqual(blocks[ENTRY+4].target, ENTRY+4)
        self.assertEqual(blocks[ENTRY].end, ENTRY+4)

    def test_slots_and_indirect_control(self):
        self.assertIn("delay slot", analyze(0x10000001)[ENTRY].stop)
        self.assertIn("delay slot", analyze(0x10000000, 0)[ENTRY+4].stop)
        self.assertIn("delay slot", analyze(0x10000002, 0x03e00008)[ENTRY].stop)
        self.assertIsNone(analyze(0x03e00008, 0)[ENTRY].target)
        self.assertEqual(analyze(0x3c088001, 0x2508fff0, 0x01000008, 0)[ENTRY].target, 0x8000fff0)

    def test_invalid_loads_and_limits(self):
        for entry, data in ((ENTRY, b""), (ENTRY, b"123"), (ENTRY+1, TEXT),
                            (0x803ffffc, TEXT), (0x400, TEXT)):
            with self.subTest(entry=entry), self.assertRaises(ValueError):
                mips.discover(entry, data)
        with patch.object(mips, "WORD_LIMIT", 2):
            blocks = analyze(0, 0x10000001, 0, 13)
            self.assertEqual(blocks[ENTRY].stop, "static discovery limit")
            self.assertEqual(mips.summary(blocks)["mapped_words"], 1)

    def test_mapping_is_clipped_to_the_loaded_bytes(self):
        page = mips.mapped_window(ENTRY, 4096, [0x2000, 0, 4096])
        self.assertEqual(page, (0x2400, 0, 3072))
        for bad in ([0, 0, 8192], [1, 0, 4096], [0, 4096, 4096], [0x80000000, 0, 4096]):
            with self.assertRaises(ValueError):
                mips.mapped_window(ENTRY, 12, bad)

    def test_source_lock(self):
        sources = json.loads(LOCK.read_bytes())["n64recomp_sources"]
        validate_sources(sources)
        with self.assertRaises(ValueError):
            validate_sources(sources[:-1])
        for field in ("license", "commit", "sha256", "license_sha256", "license_file"):
            with self.assertRaises(ValueError):
                validate_sources([dict(sources[0], **{field: "invalid"}), *sources[1:]])


if __name__ == "__main__":
    unittest.main()
