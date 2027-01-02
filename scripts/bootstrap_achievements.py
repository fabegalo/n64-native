"""Build the shared SDK for sessions and the Qt launcher."""
import argparse
import hashlib
import json
from pathlib import Path
import subprocess
import sys

from bootstrap_cmake import ensure_cmake
from bootstrap_aot import fresh

ROOT = Path(__file__).resolve().parents[1]
BASE = ROOT / ".local/achievements"


def build(adapter, rcheevos):
    lock = json.loads((ROOT / "deps.lock.json").read_bytes())["achievements"]
    for name, project in (("adapter", adapter), ("rcheevos", rcheevos)):
        git = ["git", "-C", project]
        spec = lock[name]
        if subprocess.check_output([*git, "rev-parse", "HEAD"], text=True).strip() != spec["commit"]:
            raise ValueError(f"Check out {spec['project']} at {spec['commit']}")
        paths = ["."] if name == "adapter" else ["include", "src", "LICENSE"]
        if subprocess.check_output([*git, "status", "--porcelain", "--untracked-files=all", "--", *paths]):
            raise ValueError(f"Modified {name} sources")
        license_text = (project / "LICENSE").read_bytes().replace(b"\r\n", b"\n")
        if hashlib.sha256(license_text).hexdigest() != spec["license_sha256"]:
            raise ValueError(f"Unexpected {name} license")
    sdk = BASE / "sdk"
    install(adapter, rcheevos, BASE / "build-sdk", sdk, "MultiThreaded")
    if sys.platform == "win32":
        install(adapter, rcheevos, BASE / "build-sdk-qt", sdk / "qt", "MultiThreadedDLL")


def install(adapter, rcheevos, out, sdk, runtime):
    options = [f"-DCMAKE_MSVC_RUNTIME_LIBRARY={runtime}"] if sys.platform == "win32" else []
    cmake = ensure_cmake()
    subprocess.run([cmake, *fresh(out), "-S", adapter, "-B", out, "-G", "Ninja",
                    "-DCMAKE_BUILD_TYPE=Release", *options,
                    f"-DRCHEEVOS_SOURCE_DIR={rcheevos.resolve()}", f"-DCMAKE_INSTALL_PREFIX={sdk}"],
                   check=True, timeout=120)
    subprocess.run([cmake, "--build", out, "--parallel", "3"], check=True, timeout=300)
    subprocess.run([cmake.with_name("ctest" + cmake.suffix), "--test-dir", out, "--output-on-failure", "--no-tests=error"], check=True, timeout=60)
    subprocess.run([cmake, "--install", out], check=True, timeout=60)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--adapter", type=Path, default=BASE / "adapter")
    parser.add_argument("--rcheevos", type=Path, default=BASE / "rcheevos")
    opts = parser.parse_args()
    build(opts.adapter, opts.rcheevos)
