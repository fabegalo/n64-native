"""Materialize the locked offline compiler. No global installation or live recompiler build."""
import hashlib
import json
from pathlib import Path, PurePosixPath
import re
import subprocess
import sys
import tempfile
import urllib.request
import zipfile

ROOT = Path(__file__).resolve().parents[1]
LOCK = ROOT / "deps.lock.json"
TOOLS = ROOT / ".local/aot"
SOURCE = TOOLS / "src"
BUILD = TOOLS / "build"
GENERATOR = BUILD / ("N64Recomp.exe" if sys.platform == "win32" else "N64Recomp")
RECEIPT = TOOLS / "compiler.json"
PROJECTS = {"N64Recomp/N64Recomp": "MIT", "serge1/ELFIO": "MIT", "fmtlib/fmt": "MIT with fmt exception",
            "Decompollaborate/rabbitizer": "MIT", "marzer/tomlplusplus": "MIT", "zherczeg/sljit": "BSD-2-Clause"}


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def validate_sources(sources):
    if [x["project"] for x in sources] != list(PROJECTS):
        raise ValueError("Unexpected N64Recomp source set")
    for spec in sources:
        if (spec["license"] != PROJECTS[spec["project"]] or spec["license_file"] not in ("LICENSE", "LICENSE.txt")
                or not re.fullmatch("[0-9a-f]{40}", spec["commit"])
                or not all(re.fullmatch("[0-9a-f]{64}", spec[k]) for k in ("sha256", "license_sha256"))):
            raise ValueError(f"Invalid source lock for {spec['project']}")


def materialize(spec, destination=None, include=None):
    project, rev = spec["project"], spec["commit"]
    archive = TOOLS / "downloads" / (rev + ".zip")
    archive.parent.mkdir(parents=True, exist_ok=True)
    if not archive.exists():
        url = f"https://codeload.github.com/{project}/zip/{rev}"
        with urllib.request.urlopen(url, timeout=60) as response:
            data = response.read(32 * 1024 * 1024)
        if hashlib.sha256(data).hexdigest() != spec["sha256"]:
            raise ValueError(f"Unexpected download for {project}")
        with tempfile.TemporaryDirectory(dir=archive.parent) as temp:
            staged = Path(temp) / archive.name
            staged.write_bytes(data)
            staged.replace(archive)
    if sha(archive) != spec["sha256"]:
        raise ValueError(f"Damaged source archive {archive}")

    name = project.split("/")[1]
    dest = destination or (SOURCE if name == "N64Recomp" else SOURCE / "lib" / name)
    with zipfile.ZipFile(archive) as z:
        for item in z.infolist():
            parts = PurePosixPath(item.filename).parts
            if not parts or parts[0] != f"{name}-{rev}" or ".." in parts:
                raise ValueError("Invalid upstream source path")
            if item.is_dir():
                continue
            if include and not include(PurePosixPath(*parts[1:])):
                continue
            path = dest.joinpath(*parts[1:])
            if not path.resolve().is_relative_to(dest.resolve()):
                raise ValueError(f"Unexpected source link {path}")
            content = z.read(item)
            if path.exists():
                if path.read_bytes() != content:
                    raise ValueError(f"Local change in pinned source {path}")
            else:
                path.parent.mkdir(exist_ok=True, parents=True)
                path.write_bytes(content)
    if sha(dest / spec["license_file"]) != spec["license_sha256"]:
        raise ValueError(f"License mismatch for {project}")


def compiler_identity():
    return {"lock": sha(LOCK), "generator": sha(GENERATOR), "header": sha(SOURCE / "include/recomp.h")}


def main():
    sources = json.loads(LOCK.read_bytes())["n64recomp_sources"]
    validate_sources(sources)
    for spec in sources:
        materialize(spec)
    subprocess.run(["cmake", "-S", SOURCE, "-B", BUILD, "-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release",
                    "-DCMAKE_TRY_COMPILE_CONFIGURATION=Release"], check=True, timeout=120)
    subprocess.run(["cmake", "--build", BUILD, "--target", "N64RecompCLI", "--parallel", "4"],
                   check=True, timeout=600)
    RECEIPT.write_text(json.dumps(compiler_identity(), sort_keys=True), encoding="utf-8")
    print(f"Verified offline tool {GENERATOR}")


if __name__ == "__main__":
    main()
