#!/usr/bin/env python3
"""Provision Kitware CMake for the host without changing system settings."""
import argparse
import hashlib
import json
import os
import platform
import shutil
import subprocess
import sys
import tarfile
import tempfile
import urllib.request
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
PIN = json.loads((ROOT / "deps.lock.json").read_bytes())["cmake"]
VERSION = PIN["version"]
SHA256 = PIN["sha256"]
BASE = f"https://github.com/Kitware/CMake/releases/download/v{VERSION}"
CACHE = ROOT / ".local/toolchains"


def host_asset():
    machine = platform.machine().lower()
    arm = machine in ("arm64", "aarch64")
    if arm or machine in ("x86_64", "amd64"):
        if sys.platform == "win32":
            return "windows-arm64.zip" if arm else "windows-x86_64.zip"
        if sys.platform == "linux":
            return "linux-aarch64.tar.gz" if arm else "linux-x86_64.tar.gz"
        if sys.platform == "darwin":
            return "macos-universal.tar.gz"
    raise RuntimeError(f"Unsupported CMake host: {sys.platform} {machine}")


def sha256(path):
    digest = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(1024 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest()


def ensure_cmake(cache=CACHE):
    """Return the absolute path to the pinned cmake executable."""
    asset = host_asset()
    filename = f"cmake-{VERSION}-{asset}"
    prefix = filename.removesuffix(".zip").removesuffix(".tar.gz")
    dest = Path(cache).resolve() / prefix
    binary = Path("bin") / ("cmake.exe" if sys.platform == "win32" else "cmake")
    if sys.platform == "darwin":
        binary = Path("CMake.app/Contents") / binary
    ctest = binary.with_name("ctest" + binary.suffix)
    receipt = ".kitware-sha256"

    def signature(folder):
        return " ".join((SHA256[asset], sha256(folder / binary), sha256(folder / ctest)))

    if not dest.exists():
        dest.parent.mkdir(parents=True, exist_ok=True)
        with tempfile.TemporaryDirectory(dir=dest.parent) as temp:
            # An offline build may pre-seed the official archive alongside the installation.
            archive = dest.parent / filename
            if not archive.is_file():
                archive = Path(temp) / filename
                with urllib.request.urlopen(f"{BASE}/{filename}", timeout=90) as src, archive.open("wb") as out:
                    shutil.copyfileobj(src, out)
            if sha256(archive) != SHA256[asset]:
                raise RuntimeError(f"SHA-256 mismatch for {filename}")
            if filename.endswith(".zip"):
                with zipfile.ZipFile(archive) as bundle:
                    # The temporary staging path can exceed MAX_PATH even when
                    # the final installation fits. Keep long-path handling local.
                    target = str(Path(temp).resolve())
                    if target.startswith('\\\\'):
                        target = 'UNC' + target[1:]
                    bundle.extractall('\\\\?\\' + target)
            else:
                with tarfile.open(archive, "r:gz") as bundle:
                    bundle.extractall(temp, filter="data")
            staged = Path(temp) / prefix
            (staged / receipt).write_text(signature(staged), encoding="ascii")
            try:
                staged.rename(dest)
            except OSError:
                if not dest.is_dir():
                    raise
    exe = dest / binary
    if (dest / receipt).read_text(encoding="ascii") != signature(dest):
        raise RuntimeError(f"Invalid CMake installation at {dest}")
    modules = exe.parents[1] / "share" / ("cmake-" + VERSION.rsplit(".", 1)[0]) / "Modules"
    if not (modules / "CMake.cmake").is_file():
        raise RuntimeError(f"Missing CMake modules at {modules}")
    output = subprocess.check_output([exe, "--version"], text=True, timeout=15)
    if output.splitlines()[0] != f"cmake version {VERSION}":
        raise RuntimeError(f"Unexpected CMake version at {exe}")
    return exe


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--github-path", action="store_true", help="Add tools to later Actions steps")
    parser.add_argument("--run", nargs=argparse.REMAINDER, help="Run the pinned cmake or ctest")
    args = parser.parse_args()
    if args.run is not None:
        if not args.run or args.run[0] not in ("cmake", "ctest"):
            parser.error("--run requires cmake or ctest")
        binary = ensure_cmake()
        tool = binary.with_name(args.run[0] + binary.suffix)
        sys.exit(subprocess.call([tool, *args.run[1:]]))
    directory = ensure_cmake().parent
    if args.github_path:
        with open(os.environ["GITHUB_PATH"], "a", encoding="utf-8") as f:
            print(directory, file=f)
    print(directory)
