"""probe.py reports the importers' view of each file and never modifies it."""
import hashlib
import json
import subprocess
import sys
from pathlib import Path

content = Path(sys.argv[1])
probe = Path(__file__).resolve().parents[1] / 'probe.py'
files = sorted(p for p in content.rglob('*') if p.is_file())
before = {p: hashlib.sha256(p.read_bytes()).hexdigest() for p in files}
output = subprocess.run([sys.executable, str(probe)] + [str(p) for p in files] + [str(content / 'missing.z64')],
                        check=True, capture_output=True, text=True, encoding='utf-8').stdout
records = {Path(r['path']).name: r for r in map(json.loads, output.splitlines())}

cart = records['Launcher Test (USA).z64']
assert cart['ok'] and cart['kind'] == 'game' and cart['system'] == 'n64' and cart['status'] == 'ready', cart
assert cart['title'] == 'Launcher Test' and cart['headerTitle'] == 'LAUNCHER TEST' and cart['region'] == 'NTSC', cart
assert cart['badges'] == ['N64', 'Z64'], cart
assert {'label': 'Country', 'value': 'North America'} in cart['details'], cart
assert {'label': 'Save memory', 'value': 'Not identified for this cartridge'} in cart['details'], cart
canonical = cart['sha256']

swap = records['Launcher Swap (Japan) (Rev 1).v64']
assert swap['ok'] and swap['region'] == 'NTSC' and swap['badges'] == ['N64', 'V64', 'Rev 1'], swap
assert {'label': 'Byte order', 'value': 'Byte-swapped (.v64)'} in swap['details'], swap

little = records['Launcher Little (Brazil).n64']
assert little['ok'] and little['region'] == 'MPAL' and little['badges'][:2] == ['N64', 'N64'], little

pal = records['Launcher PAL (Europe).z64']
assert pal['ok'] and pal['region'] == 'PAL' and pal['status'] == 'ready', pal
assert pal['sha256'] != canonical, pal

broken = records['Broken (USA).z64']
assert not broken['ok'] and '32-bit words' in broken['error'], broken

pif = records['Not A PIF.bin']
assert pif['ok'] and pif['kind'] == 'firmware' and pif['status'] == 'unsupported', pif
assert pif['reason'] == {'code': 'pif-unknown', 'arg': 'Not A PIF.bin'}, pif

text = records['notes.txt']
assert not text['ok'], text
missing = records['missing.z64']
assert not missing['ok'], missing

after = {p: hashlib.sha256(p.read_bytes()).hexdigest() for p in files}
assert before == after, 'probe.py modified a file'
print('probe: passed')
