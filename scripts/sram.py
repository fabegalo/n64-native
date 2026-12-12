"""Raw PI cartridge media. No guest path or title string selects a host file."""
import os
from pathlib import Path
import tempfile

from bootstrap_aot import ROOT

SAVES = ROOT / ".local/saves"
SIZE = 32768
# Hardware identity evidence in docs/architecture.md. No implicit save type.
BOARDS = {"49acd3885f13b0730119b78fb970911cc8aba614fe383368015c21565983368d"}


def read(path):
    if path.is_symlink() or (path.exists() and (not path.is_file() or path.stat().st_size != SIZE)):
        raise ValueError("Invalid SRAM file")
    if not path.exists():
        return None
    with path.open("rb") as stream:
        data = stream.read(SIZE+1)
    if len(data) != SIZE:
        raise ValueError("Invalid SRAM extent")
    return data


def save(path: Path, original, data):
    if len(data) != SIZE:
        raise ValueError("Incomplete SRAM transfer")
    if original == data:
        return
    path.parent.mkdir(parents=True, exist_ok=True)
    lock = path.with_suffix(".lock")
    with lock.open("xb"):
        pass
    try:
        with tempfile.TemporaryDirectory(dir=path.parent) as folder:
            staged = Path(folder) / path.name
            with staged.open("xb") as stream:
                stream.write(data)
                stream.flush()
                os.fsync(stream.fileno())
            if read(path) != original:
                raise ValueError("SRAM changed during execution")
            staged.replace(path)
    finally:
        lock.unlink()
