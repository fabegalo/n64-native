"""Install the pinned LLVM that builds this project on Windows, the same release x360-native uses.

Only the C++ driver, linker, archiver, resource tools and compiler headers are kept. The
Microsoft C++ library and Windows SDK still come from Visual Studio Build Tools.
--from reuses an existing copy of the same release when every tool matches its pin.
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import platform
import shutil
import sys
import tarfile
import tempfile
import urllib.request

ROOT = Path(__file__).resolve().parents[1]
LOCK = ROOT / "deps.lock.json"
TOOLCHAINS = ROOT / ".local/toolchains"


def host():
    return "windows-arm64" if platform.machine().upper() == "ARM64" else "windows-x64"


def pins():
    return json.loads(LOCK.read_bytes())["llvm"]


def prefix():
    return TOOLCHAINS / f"llvm-{pins()['version']}-{host()}"


def digest(path):
    value = hashlib.sha256()
    with path.open("rb") as stream:
        for block in iter(lambda: stream.read(1 << 20), b""):
            value.update(block)
    return value.hexdigest()


def activate():
    """Select the pinned compiler for this process and its children."""
    folder = str(prefix() / "bin")
    os.environ["PATH"] = folder + os.pathsep + os.environ.get("PATH", "")
    os.environ["CC"] = os.environ["CXX"] = "clang-cl"


def wanted(name, tools):
    return name.startswith("lib/clang/") or name.startswith("bin/") and name[4:] in tools


def from_archive(spec, tools, stage):
    archive = TOOLCHAINS / "downloads" / f"{spec['sha256']}.tar.xz"
    if not archive.is_file():
        archive.parent.mkdir(parents=True, exist_ok=True)
        partial = archive.with_name(archive.name + ".part")
        with urllib.request.urlopen(spec["url"], timeout=60) as response, partial.open("wb") as stream:
            shutil.copyfileobj(response, stream, 1 << 20)
        partial.replace(archive)
    if digest(archive) != spec["sha256"]:
        archive.unlink()
        raise ValueError("LLVM archive does not match its pin")
    links = {}
    with tarfile.open(archive, "r|xz") as source:
        for item in source:
            name = item.name.partition("/")[2]
            if not wanted(name, tools):
                continue
            if ".." in name.split("/"):
                raise ValueError("Invalid LLVM archive path")
            if item.isfile():
                path = stage / name
                path.parent.mkdir(parents=True, exist_ok=True)
                with path.open("wb") as stream:
                    shutil.copyfileobj(source.extractfile(item), stream, 1 << 20)
            elif not item.isdir():
                links[name] = item
    # The driver names can be links to one binary. Its own name may not be wanted.
    if links:
        with tarfile.open(archive, "r:xz") as source:
            for name, item in links.items():
                (stage / name).parent.mkdir(parents=True, exist_ok=True)
                with (stage / name).open("wb") as stream:
                    shutil.copyfileobj(source.extractfile(source.getmember(item.name)), stream, 1 << 20)
    archive.unlink()


def from_install(existing, tools, stage):
    (stage / "bin").mkdir()
    for name in tools:
        shutil.copyfile(existing / "bin" / name, stage / "bin" / name)
    shutil.copytree(existing / "lib/clang", stage / "lib/clang")


def install(existing=None):
    lock = pins()
    spec, tools = lock["hosts"][host()], lock["tools"]
    target = prefix()
    receipt = dict(version=lock["version"], archive=spec["sha256"])
    if (target / "receipt.json").is_file():
        found = json.loads((target / "receipt.json").read_bytes())
        if (found.get("pins") == receipt and
                all((target / "bin" / name).is_file() and digest(target / "bin" / name) == value
                    for name, value in found["tools"].items())):
            return target
        raise ValueError(f"Damaged compiler {target}. Remove it and run scripts/bootstrap_llvm.py again")
    expected = spec.get("tools")
    if existing and not expected:
        raise ValueError(f"No per-tool pins for {host()}. Install from the official archive")
    TOOLCHAINS.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=TOOLCHAINS) as temp:
        stage = Path(temp) / "llvm"
        stage.mkdir()
        if existing:
            from_install(existing, tools, stage)
        else:
            from_archive(spec, tools, stage)
        hashes = {name: digest(stage / "bin" / name) for name in tools}
        if expected and hashes != expected:
            raise ValueError("LLVM tools do not match their pins")
        if not (stage / "lib/clang").is_dir():
            raise ValueError("Unexpected LLVM archive layout")
        (stage / "receipt.json").write_text(json.dumps(dict(pins=receipt, tools=hashes), sort_keys=True), encoding="ascii")
        stage.replace(target)
    return target


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--from", dest="existing", type=Path, help="copy the pinned tools from this LLVM folder")
    options = parser.parse_args()
    if sys.platform != "win32":
        sys.exit("The pinned LLVM is the Windows build toolchain")
    print("Verified LLVM", install(options.existing))
