"""Build a cartridge test image from our independently assembled MIPS III .text."""
import argparse
from pathlib import Path
import struct

ENTRY = 0x80000400
# Big-endian output of bands.s, so tests also run without a MIPS toolchain.
TEXT = bytes.fromhex("""
3c10a010 34110140 341200f0 02002021 0c000110 02402821 3c08a440 3c090010
ad090004 ad110008 340a0002 ad0a0000 0000000d ffffffff feedbeef deadbeef
00001021 02205821 000b6082 318c001f 000c62c0 30ad001f 000d6980 018d6025
358c001f a48c0000 256bffff 24420001 1560fff5 24840002 24a5ffff 14a0fff1
00000000 03e00008 9483fffe
""")


def image(payload=TEXT):
    header = bytearray(4096)
    struct.pack_into(">III", header, 0, 0x80371240, 0, ENTRY)
    header[32:52] = b"N64N COLOR BANDS".ljust(20)
    # The IPL area is intentionally empty. Only the application handoff is under test.
    return header + payload


def verify_elf(elf):
    data = elf.read_bytes()
    if data[:6] != b"\x7fELF\x01\x02" or struct.unpack_from(">H", data, 18)[0] != 8:
        raise ValueError("Expected ELF32 big-endian MIPS")
    entry, _, section_table = struct.unpack_from(">III", data, 24)
    stride, count, names = struct.unpack_from(">HHH", data, 46)
    sections = [struct.unpack_from(">10I", data, section_table + stride*i) for i in range(count)]
    for name, _, _, addr, offset, size, *_ in sections:
        start = sections[names][4] + name
        if data[start:start+6] == b".text\0":
            if entry != ENTRY or addr != ENTRY or data[offset:offset+size] != TEXT:
                raise ValueError("ELF disagrees with the reference entry or instruction bytes")
            return
    raise ValueError("Missing .text")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path)
    parser.add_argument("--elf", type=Path)
    args = parser.parse_args()
    if args.elf:
        verify_elf(args.elf)
    with args.output.open("xb") as file:
        file.write(image())
