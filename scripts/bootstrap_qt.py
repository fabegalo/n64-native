"""Install the pinned Qt 6 kit for building the Windows desktop launcher.

Each official archive in deps.lock.json `launcher_qt` is downloaded once to
.local/qt/downloads, checked against its pinned size and SHA-256, and only then
extracted. ARM64 also installs the x64 kit: Qt's host tools run from it.
Prints KEY=value lines for the configure step (QT_PREFIX, and QT_HOST on ARM64).
"""
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import urllib.request

ROOT = Path(__file__).resolve().parents[1]
QT = ROOT / ".local/qt"
KITS = {"windows-x64": ("msvc2022_64",), "windows-arm64": ("msvc2022_64", "msvc2022_arm64")}


def pins():
    return json.loads((ROOT / "deps.lock.json").read_bytes())["launcher_qt"]


def verified(archive, spec):
    if not archive.is_file() or archive.stat().st_size != spec["size"]:
        return False
    digest = hashlib.sha256()
    with archive.open("rb") as stream:
        for block in iter(lambda: stream.read(1 << 20), b""):
            digest.update(block)
    return digest.hexdigest() == spec["sha256"]


def fetch(spec):
    archive = QT / "downloads" / spec["url"].rsplit("/", 1)[1]
    if verified(archive, spec):
        return archive
    archive.parent.mkdir(parents=True, exist_ok=True)
    partial = archive.with_name(archive.name + ".part")
    with urllib.request.urlopen(spec["url"], timeout=60) as response, partial.open("wb") as stream:
        shutil.copyfileobj(response, stream, 1 << 20)
    if not verified(partial, spec):
        partial.unlink()
        raise ValueError(f"Qt archive does not match its pin: {archive.name}")
    partial.replace(archive)
    return archive


def extract_command(archive, destination):
    # Qt's archives are LZMA 7z. 7-Zip reads them everywhere; the libarchive tar in
    # Windows 11 does too, but the one on Windows Server 2022 lacks the LZMA codec.
    # A GNU tar earlier on PATH reads neither, so the system tar is named by path.
    sevenzip = shutil.which("7z") or Path(os.environ.get("ProgramFiles", r"C:\Program Files")) / "7-Zip/7z.exe"
    if Path(sevenzip).is_file():
        return [sevenzip, "x", "-y", "-bso0", "-bsp0", f"-o{destination}", archive]
    return [Path(os.environ.get("SystemRoot", r"C:\Windows")) / "System32/tar.exe", "-xf", archive, "-C", destination]


def install(kit):
    lock = pins()
    prefix = QT / kit
    stamp = prefix / ".pins.json"
    expected = json.dumps(lock["kits"][kit], sort_keys=True)
    if stamp.is_file() and stamp.read_text("utf-8") == expected:
        return prefix
    shutil.rmtree(prefix, ignore_errors=True)
    extracted = QT / f"{kit}.extract"
    shutil.rmtree(extracted, ignore_errors=True)
    extracted.mkdir(parents=True)
    for spec in lock["kits"][kit].values():
        # Each archive holds paths relative to the kit prefix (bin/, lib/, qml/, ...).
        subprocess.run(extract_command(fetch(spec), extracted), check=True, timeout=900)
    if not (extracted / "bin/Qt6Core.dll").is_file() or not (extracted / "lib/cmake/Qt6").is_dir():
        raise ValueError(f"Unexpected Qt archive layout for {kit}")
    extracted.replace(prefix)
    stamp.write_text(expected, encoding="utf-8")
    return prefix


def main(platform):
    if platform not in KITS:
        raise ValueError(f"Qt kit is pinned only for {', '.join(KITS)}")
    prefixes = [install(kit) for kit in KITS[platform]]
    print(f"QT_PREFIX={prefixes[-1]}")
    if len(prefixes) > 1:
        print(f"QT_HOST={prefixes[0]}")


if __name__ == "__main__":
    main(sys.argv[1])
