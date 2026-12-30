"""Windows launcher entry point. Cartridge paths never pass through cmd.exe."""
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys

import aot
import bootstrap_aot
import bootstrap_gpu
import bootstrap_llvm
import bootstrap_session


def find_build_tools():
    # VS can install CMake and Ninja as components of a different instance
    # from the selected C++ compiler. Respect a user-configured PATH first.
    locator = Path(os.environ.get("ProgramFiles(x86)", "")) / "Microsoft Visual Studio/Installer/vswhere.exe"
    if not locator.is_file():
        return
    for tool in ("cmake", "ninja"):
        if shutil.which(tool):
            continue
        found = subprocess.check_output([locator, "-products", "*", "-utf8", "-find",
                                         f"Common7/IDE/CommonExtensions/Microsoft/CMake/**/{tool}.exe"],
                                        encoding="utf-8", timeout=15)
        for line in found.splitlines():
            path = Path(line)
            if path.is_absolute() and path.is_file():
                os.environ["PATH"] = str(path.parent) + os.pathsep + os.environ.get("PATH", "")
                break


def select_compiler():
    if not os.environ.get("INCLUDE"):
        raise ValueError("Missing the Visual Studio C++ library and Windows SDK environment")
    if not (bootstrap_llvm.prefix() / "receipt.json").is_file():
        print("Preparing bootstrap_llvm", flush=True)
    bootstrap_llvm.install()
    bootstrap_llvm.activate()


def ensure(component, identity):
    try:
        if json.loads(component.RECEIPT.read_bytes()) == identity():
            return
    except (OSError, ValueError):
        pass
    tools = ["cmake", "ninja", "git", "clang-cl"]
    if component is bootstrap_gpu and not aot.INSTALLED:
        tools.append("glslc")
    missing = [tool for tool in tools if not shutil.which(tool)]
    if missing:
        raise ValueError("Missing build tools on PATH: " + ", ".join(missing))
    print("Preparing", component.__name__, flush=True)
    subprocess.run([sys.executable, component.__file__], check=True, timeout=1800)


def discover(rom, pif):
    """Follow the original startup offline, compiling each newly loaded image, before the first session."""
    print("Discovering startup code", flush=True)
    try:
        # The guest reads the personal save here, but nothing is written back.
        _, result = aot.run_passes("run", rom, pif=pif, ipl3=True, original_gpu=True, passes=64,
                                   steps=800_000_000, publish_save=False)
    except subprocess.TimeoutExpired as error:
        # Only the bounded guest run is optional. Falling through after a
        # compiler timeout would immediately request the same missing object.
        cmd = error.cmd
        if not (isinstance(cmd, (list, tuple)) and len(cmd) == 3
                and Path(cmd[0]).name == aot.BINARY and cmd[1] == "--steps"):
            raise
        print("Startup discovery reached its time limit", flush=True)
        return
    stop = result["execution"]
    print(f"Startup discovery: {result['passes']} passes, {stop['reason']}", flush=True)


def main():
    action = os.environ["N64_NATIVE_ACTION"]
    rom = Path(os.environ["N64_NATIVE_ROM"])
    pif = os.environ.get("N64_NATIVE_PIF") or None
    if action not in ("prepare", "run") or not rom.is_file():
        raise ValueError("Select a cartridge to prepare or play")
    if pif:
        pif = Path(pif)
        aot.pif_handoff(pif)
    if aot.INSTALLED:
        aot.achievements_sdk()
    find_build_tools()
    select_compiler()
    ensure(bootstrap_aot, bootstrap_aot.compiler_identity)
    ensure(bootstrap_gpu, bootstrap_gpu.identity)
    ensure(bootstrap_session, bootstrap_session.identity)
    if action == "prepare":
        discover(rom, pif)
    status, result = aot.run_passes(action, rom, pif=pif, ipl3=True, original_gpu=True, play=True)
    print(json.dumps(result, sort_keys=True))
    return status


if __name__ == "__main__":
    try:
        sys.exit(main())
    except (OSError, ValueError, KeyError, subprocess.SubprocessError) as error:
        print(f"n64-native: {error}", file=sys.stderr)
        sys.exit(1)
