"""Read-only identification for the desktop launcher.

Cartridges go through the project's own importer (`n64-native inspect`); PIF dumps
are checked against the verified table scripts/aot.py uses for the IPL2 handoff.
One JSON object is printed per line. Nothing is written and nothing guest is
executed: metadata describes the file, it is not compatibility evidence.
"""
import hashlib
import json
import os
import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'scripts'))
from aot import PIF  # noqa: E402  (the PIF dumps the client accepts)
import sram  # noqa: E402  (the save hardware the client knows by board identity)

PIF_BYTES = 1984
# Header country code -> video standard (the console a cartridge was made for).
NTSC = set('AEJNGKC')
MPAL = set('B')


def cli():
    """The importer: N64_NATIVE_CLI, the package's executable, or the checkout's Release build."""
    name = 'n64-native.exe' if os.name == 'nt' else 'n64-native'
    candidates = [os.environ.get('N64_NATIVE_CLI'), ROOT / name, ROOT / '.local/build/release' / name]
    for candidate in candidates:
        if candidate and Path(candidate).is_file():
            return Path(candidate)
    raise ValueError('The n64-native CLI was not found: build the Release preset first')


def size_text(n):
    if n >= 1024 * 1024 and n % (1024 * 1024) == 0:
        return f'{n // (1024 * 1024)} MiB'
    if n >= 1024 * 1024:
        return f'{n / (1024 * 1024):.1f} MiB'
    if n >= 1024:
        return f'{n / 1024:.1f}'.rstrip('0').rstrip('.') + ' KiB'
    return f'{n} bytes'


def display_title(path):
    """File name without dump tags: 'Game (USA) (Rev 1)' -> 'Game'."""
    title = re.sub(r'\s*[\(\[][^\)\]]*[\)\]]', '', path.stem).strip()
    return title or path.stem


def video_standard(country_code):
    letter = chr(country_code) if 32 <= country_code < 127 else ''
    if letter in NTSC:
        return 'NTSC'
    if letter in MPAL:
        return 'MPAL'
    return 'PAL' if letter else ''


def pif(path):
    digest = hashlib.sha256(path.read_bytes()).hexdigest()
    known = PIF.get(digest)
    details = [dict(label='Size', value='1,984 bytes'), dict(label='SHA-256', value=digest, mono=True)]
    if not known:
        return dict(kind='firmware', role='pif-ntsc', title=display_title(path), status='unsupported', sha256=digest,
                    reason=dict(code='pif-unknown', arg=path.name), badges=['PIF ROM'], details=details)
    tv = known[0]
    details.insert(0, dict(label='Video standard', value=tv))
    return dict(kind='firmware', role='pif-' + tv.lower(), title=display_title(path), region=tv, status='ready',
                sha256=digest, badges=['PIF ROM', tv], details=details)


def cartridge(path):
    output = subprocess.run([str(cli()), 'inspect', str(path)], capture_output=True, timeout=60)
    if output.returncode:
        message = output.stderr.decode('utf-8', 'replace').strip().removeprefix('n64-native: ')
        raise ValueError(message or f'inspect failed with exit code {output.returncode}')
    meta = json.loads(output.stdout)
    tv = video_standard(meta['country_code'])
    save = ('Serial EEPROM (4 Kbit)' if meta['sha256'] in sram.EEPROM_BOARDS else
            'Battery-backed SRAM (256 Kbit)' if meta['sha256'] in sram.BOARDS else 'Not identified for this cartridge')
    byte_order = {'Z64': 'Big-endian (.z64)', 'V64': 'Byte-swapped (.v64)', 'N64': 'Little-endian (.n64)'}[meta['format']]
    details = [
        dict(label='Header title', value=meta['title'] or '—'),
        dict(label='Game code', value=meta['game_code'] or '—', mono=True),
        dict(label='Country', value=meta['region']),
        dict(label='Revision', value=str(meta['revision'])),
        dict(label='Byte order', value=byte_order),
        dict(label='Size', value=size_text(meta['size'])),
        dict(label='Save memory', value=save),
        dict(label='Entry point', value=meta['entry_point'], mono=True),
        dict(label='Header CRC', value=f"{meta['crc1']} {meta['crc2']}", mono=True),
        dict(label='SHA-256 (big-endian)', value=meta['sha256'], mono=True),
    ]
    badges = ['N64', meta['format']]
    if meta['revision']:
        badges.append(f"Rev {meta['revision']}")
    return dict(kind='game', system='n64', title=display_title(path), headerTitle=meta['title'], region=tv,
                status='ready', sha256=meta['sha256'], badges=badges, details=details)


def probe(name):
    path = Path(name)
    record = dict(path=name)
    try:
        path = path.resolve(strict=True)
        if not path.is_file():
            raise ValueError('not a file')
        if path.stat().st_size == PIF_BYTES:
            record.update(pif(path))
        else:
            record.update(cartridge(path))
        record['ok'] = True
    except (OSError, ValueError, KeyError, IndexError, subprocess.SubprocessError) as error:
        record.update(ok=False, error=str(error))
    return record


if __name__ == '__main__':
    sys.stdout.reconfigure(encoding='utf-8')
    for argument in sys.argv[1:]:
        print(json.dumps(probe(argument), ensure_ascii=False), flush=True)
