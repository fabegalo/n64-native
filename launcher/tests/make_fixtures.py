"""Synthetic launcher test content: header-only cartridge images in the three byte
orders, a truncated file and a 1,984-byte stand-in that is not a PIF dump. None of
it is console software; it only exercises identification."""
import json
import locale
import shutil
import sys
from pathlib import Path


def cartridge(title, code, country, revision, size=4096):
    data = bytearray(size)
    data[0:4] = (0x80371240).to_bytes(4, 'big')
    data[8:12] = (0x80000400).to_bytes(4, 'big')
    data[0x10:0x18] = bytes.fromhex('0123456789abcdef')
    data[0x20:0x34] = title.ljust(20).encode('ascii')
    data[0x3b:0x3f] = (code + country).encode('ascii')[:4]
    data[0x3e] = ord(country)
    data[0x3f] = revision
    for i in range(0x1000 // 4, size // 4):
        data[i * 4:i * 4 + 4] = (i * 2654435761 & 0xFFFFFFFF).to_bytes(4, 'big')
    return bytes(data)


def reorder(data, unit):
    """Big-endian words to the byte-swapped (2) or little-endian (4) dump layouts."""
    out = bytearray(len(data))
    for i in range(0, len(data), unit):
        out[i:i + unit] = data[i:i + unit][::-1]
    return bytes(out)


# A saved language other than the system's shows whether the window applies it at start.
def settings(root):
    language = 'en' if (locale.getlocale()[0] or '').lower().startswith(('pt', 'portuguese')) else 'pt-BR'
    (root / 'data').mkdir(parents=True)
    (root / 'data/settings.json').write_text(json.dumps({'schema': 1, 'language': language}), encoding='utf-8')


if __name__ == '__main__':
    root = Path(sys.argv[1])
    shutil.rmtree(root, ignore_errors=True)
    settings(root)
    content = root / 'content'
    roms, firmware = content / 'roms', content / 'firmware'
    for folder in (roms, firmware):
        folder.mkdir(parents=True)
    (roms / 'Launcher Test (USA).z64').write_bytes(cartridge('LAUNCHER TEST', 'NLT', 'E', 0))
    (roms / 'Launcher Swap (Japan) (Rev 1).v64').write_bytes(reorder(cartridge('LAUNCHER SWAP', 'NLS', 'J', 1), 2))
    (roms / 'Launcher Little (Brazil).n64').write_bytes(reorder(cartridge('LAUNCHER LITTLE', 'NLL', 'B', 0), 4))
    (roms / 'Launcher PAL (Europe).z64').write_bytes(cartridge('LAUNCHER PAL', 'NLP', 'P', 0))
    (roms / 'Broken (USA).z64').write_bytes(bytes(777))
    (roms / 'notes.txt').write_text('ignored by folder scans\n')
    (firmware / 'Not A PIF.bin').write_bytes(bytes((i * 7 + 3) & 0xFF for i in range(1984)))
    print('fixtures:', content)
