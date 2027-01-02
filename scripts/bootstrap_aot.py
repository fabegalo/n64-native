"""Materialize the locked offline compiler. No global installation or live recompiler build."""
import argparse
import hashlib
import json
import os
from pathlib import Path, PurePosixPath
import re
import subprocess
import sys
import tempfile
import urllib.request
import zipfile

from bootstrap_cmake import ensure_cmake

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
    patches = spec.get("patches", [])
    expected = {}
    for patch in patches:
        path = (ROOT/patch["path"]).resolve()
        if not path.is_relative_to(ROOT.resolve()) or sha(path) != patch["sha256"]:
            raise ValueError("Invalid locked source patch")
        names = set(re.findall(r'^\+\+\+ b/(.+)$', path.read_text(), re.M))
        old_names = set(re.findall(r'^--- a/(.+)$', path.read_text(), re.M))
        if not names or names != set(patch["files"]) or old_names != names:
            raise ValueError("Patch file manifest mismatch")
        for filename, hashes in patch["files"].items():
            parts = PurePosixPath(filename)
            if (parts.is_absolute() or ".." in parts.parts or filename == spec["license_file"]
                    or filename in expected or not (dest/filename).resolve().is_relative_to(dest.resolve())
                    or not all(re.fullmatch("[0-9a-f]{64}", hashes[k]) for k in ("before", "after"))):
                raise ValueError("Invalid source patch file")
            expected[filename] = hashes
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
            hashes = expected.get(PurePosixPath(*parts[1:]).as_posix())
            if hashes and hashlib.sha256(content).hexdigest() != hashes["before"]:
                raise ValueError("Patch baseline does not match the locked archive")
            if path.exists():
                if path.read_bytes() != content and not (hashes and sha(path) == hashes["after"]):
                    raise ValueError(f"Local change in pinned source {path}")
            else:
                path.parent.mkdir(exist_ok=True, parents=True)
                path.write_bytes(content)
    for patch in patches:
        files = patch["files"]
        if all(sha(dest/name) == hashes["after"] for name, hashes in files.items()):
            continue
        if not all(sha(dest/name) == hashes["before"] for name, hashes in files.items()):
            raise ValueError("Partially applied source patch")
        prefix = dest.resolve().relative_to(ROOT.resolve()).as_posix()
        # An installed package is not a repository: neither the user's line-ending
        # setting nor a repository around the package may change the result.
        git = ["git", "-c", "core.autocrlf=false", "-c", "core.eol=lf", "apply"]
        options = ["--whitespace=error", "--directory", prefix, str((ROOT/patch["path"]).resolve())]
        env = dict(os.environ, GIT_CEILING_DIRECTORIES=str(ROOT.resolve().parent))
        subprocess.run([*git, "--check", *options], cwd=ROOT, env=env, check=True, timeout=30)
        subprocess.run([*git, *options], cwd=ROOT, env=env, check=True, timeout=30)
        if not all(sha(dest/name) == hashes["after"] for name, hashes in files.items()):
            raise ValueError("Source patch result mismatch")
    if sha(dest / spec["license_file"]) != spec["license_sha256"]:
        raise ValueError(f"License mismatch for {project}")


def toolchain_lock():
    # The host-only SDK is independently hashed in the interactive link recipe.
    # Keep the canonical pre-SDK lock encoding for compatible CPU objects.
    sources = json.loads(LOCK.read_bytes())
    sources.pop("achievements", None)
    return hashlib.sha256((json.dumps(sources, indent=2) + "\n").encode("utf-8")).hexdigest()


def fresh(build):
    """Discard a CMake cache that was configured with another Windows compiler."""
    cache = build / "CMakeCache.txt"
    if sys.platform != "win32" or not cache.is_file():
        return []
    from bootstrap_llvm import prefix
    match = re.search(r"^CMAKE_CXX_COMPILER:\w+=(.+)$", cache.read_text("utf-8", "replace"), re.M)
    return [] if match and Path(match[1]).parent == prefix() / "bin" else ["--fresh"]


def compiler_identity():
    return {"lock": toolchain_lock(), "generator": sha(GENERATOR), "header": sha(SOURCE / "include/recomp.h")}


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--runtime-header", action="store_true",
                        help="verify and prepare only the runtime ABI header and license")
    args = parser.parse_args()
    sources = json.loads(LOCK.read_bytes())["n64recomp_sources"]
    validate_sources(sources)
    if args.runtime_header:
        files = {"include/recomp.h", sources[0]["license_file"]}
        materialize(sources[0], include=lambda path: path.as_posix() in files)
        return
    for spec in sources:
        materialize(spec)
    cmake = ensure_cmake()
    subprocess.run([cmake, *fresh(BUILD), "-S", SOURCE, "-B", BUILD, "-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release",
                    "-DCMAKE_TRY_COMPILE_CONFIGURATION=Release"], check=True, timeout=120)
    subprocess.run([cmake, "--build", BUILD, "--target", "N64RecompCLI", "--parallel", "4"],
                   check=True, timeout=600)
    RECEIPT.write_text(json.dumps(compiler_identity(), sort_keys=True), encoding="utf-8")
    print(f"Verified offline tool {GENERATOR}")


if __name__ == "__main__":
    main()
