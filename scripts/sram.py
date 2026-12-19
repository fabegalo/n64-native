"""Atomic raw cartridge saves selected by verified board identity."""
import os
from pathlib import Path
import tempfile
import time

from bootstrap_aot import ROOT

SAVES = ROOT / ".local/saves"
SIZE = 32768
# Hardware identity evidence in docs/architecture.md. No implicit save type.
BOARDS = {"49acd3885f13b0730119b78fb970911cc8aba614fe383368015c21565983368d"}
EEPROM_SIZE = 512
EEPROM_BOARDS = {
    "17ce077343c6133f8c9f2d6d6d9a4ab62c8cd2aa57c40aea1f490b4c8bb21d91",
    "385bcf1901ed12fb1152f3c227d1968cc54ae41e8566da66695df71af40a573f",
}


def read(path, size=SIZE):
    kind = "EEPROM" if size == EEPROM_SIZE else "SRAM"
    if path.is_symlink() or (path.exists() and (not path.is_file() or path.stat().st_size != size)):
        raise ValueError(f"Invalid {kind} file")
    if not path.exists():
        return None
    with path.open("rb") as stream:
        data = stream.read(size+1)
    if len(data) != size:
        raise ValueError(f"Invalid {kind} extent")
    return data


def save(path: Path, original, data, size=SIZE):
    if size not in (SIZE, EEPROM_SIZE) or len(data) != size:
        raise ValueError("Incomplete cartridge save transfer")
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
            # Windows readers can briefly deny replacement. Check the
            # original again after every wait, including first publication.
            for attempt in range(6):
                try:
                    if read(path, size) != original:
                        raise ValueError("Cartridge save changed during execution")
                    staged.replace(path)
                    break
                except PermissionError as error:
                    if attempt == 5 or getattr(error, "winerror", None) not in (5, 32, 33):
                        raise
                    time.sleep(0.05 * 2**attempt)
    finally:
        lock.unlink()
