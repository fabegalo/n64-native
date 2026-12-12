"""Inspect, discover and statically compile a bounded VR4300 cartridge probe."""
import argparse
import hashlib
import json
from pathlib import Path
import platform
import shutil
import subprocess
import sys
import tempfile

from bootstrap_aot import ROOT, SOURCE, RECEIPT, compiler_identity, sha
from emit import generate
from mips import DMEM_SIZE, HEADER_SIZE, IPL3_ENTRY, WINDOW, discover, mapped_window, summary

WIN = sys.platform == "win32"
RELEASE = ROOT / ".local/build/release"
CLI = RELEASE / ("n64-native.exe" if WIN else "n64-native")
CONTENT = RELEASE / ("content.lib" if WIN else "libcontent.a")
CACHE = ROOT / ".local/aot/cache"
BINARY = "probe.exe" if WIN else "probe"
FLAGS = (["/nologo", "/EHsc", "/MT", "/std:c++20", "/O2", "/DNDEBUG", "/bigobj"] if WIN else
         ["-std=c++20", "-O2", "-DNDEBUG"])


def snapshot(path, ipl3=False):
    meta = json.loads(subprocess.check_output([CLI, "inspect", path], timeout=60))
    # Recheck both identities while retaining only the candidate initial load, never a full ROM copy.
    raw, canonical = hashlib.sha256(), hashlib.sha256()
    unit = {"Z64": 1, "V64": 2, "N64": 4}[meta["format"]]
    data = bytearray()
    with path.open("rb") as stream:
        for offset in range(0, meta["size"], WINDOW):
            chunk = stream.read(min(WINDOW, meta["size"] - offset))
            if not chunk or len(chunk) % 4:
                raise ValueError("Incomplete cartridge read")
            raw.update(chunk)
            if unit != 1:
                swapped = bytearray(len(chunk))
                for i in range(unit):
                    swapped[i::unit] = chunk[unit-i-1::unit]
                chunk = swapped
            canonical.update(chunk)
            if ipl3:
                if not offset:
                    data.extend(chunk[:DMEM_SIZE])
            elif offset < WINDOW + DMEM_SIZE:
                data.extend(chunk[max(0, DMEM_SIZE-offset):WINDOW+DMEM_SIZE-offset])
        if stream.read(1) or raw.hexdigest() != meta["source_sha256"] or canonical.hexdigest() != meta["sha256"]:
            raise ValueError("Cartridge changed during preparation")
    return meta, data


def inputs(meta):
    if not RECEIPT.is_file():
        raise ValueError("Build the locked offline compiler with scripts/bootstrap_aot.py first")
    tool = compiler_identity()
    if json.loads(RECEIPT.read_bytes()) != tool:
        raise ValueError("Offline tool identity changed. Revalidate with scripts/bootstrap_aot.py")
    compiler = shutil.which("cl.exe" if WIN else "c++")
    if not compiler:
        raise ValueError("No native compiler in PATH. Use scripts/devshell.cmd on Windows")
    compiler = Path(compiler).resolve()
    files = ("scripts/aot.py", "scripts/emit.py", "scripts/mips.py", "src/runtime/probe.cpp",
             "src/runtime/machine.hpp", "src/content/sha256.hpp")
    tools = [compiler]
    if WIN:
        tools.extend(compiler.parent / p for p in ("c1xx.dll", "c2.dll", "link.exe"))
    else:
        linker = shutil.which("ld")
        if linker:
            tools.append(Path(linker))
    spec = dict(image=meta["sha256"], tool=tool, host=[sys.platform, platform.machine()],
                compiler={p.name: sha(p) for p in tools}, flags=FLAGS,
                code={name: sha(ROOT / name) for name in files}, content=sha(CONTENT),
                version=subprocess.check_output([CLI, "--version"], text=True).strip())
    return compiler, spec


def cache_path(spec):
    return CACHE / hashlib.sha256(json.dumps(spec, sort_keys=True).encode()).hexdigest()


def prepare(compiler, spec, entry, data, blocks, mapping):
    output = cache_path(spec)
    path = output / BINARY
    if output.exists():
        receipt = json.loads((output / "receipt.json").read_bytes())
        if (receipt["inputs"] != spec or receipt["sha256"] != sha(path) or path.is_symlink()
                or receipt["analysis"] != summary(blocks)):
            raise ValueError(f"Damaged preparation {output.name}. Refusing to execute")
        return path, True
    CACHE.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=CACHE) as temp:
        work = Path(temp)
        generate(work, entry, data, blocks, mapping)
        stage = work / "output"
        stage.mkdir()
        exe = stage / BINARY
        includes = [("/I" if WIN else "-I") + str(folder)
                    for folder in (work, SOURCE / "include", ROOT / "src/content")]
        cmd = [compiler, *FLAGS, *includes, ROOT / "src/runtime/probe.cpp", CONTENT]
        cmd += [f"/Fe{exe}"] if WIN else ["-o", exe]
        result = subprocess.run(cmd, cwd=work, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=180)
        if result.returncode:
            raise ValueError("Host compilation failed\n" + result.stdout[:3000].decode(errors="replace"))
        receipt = dict(inputs=spec, sha256=sha(exe), analysis=summary(blocks))
        (stage / "receipt.json").write_text(json.dumps(receipt, sort_keys=True, indent=2), encoding="utf-8")
        stage.rename(output)
    return path, False


def probe(action, path, *, ipl3=False):
    meta, data = snapshot(path, ipl3)
    entry = IPL3_ENTRY if ipl3 else int(meta["entry_point"], 16)
    handoff = "partial PIF HLE to cartridge IPL3" if ipl3 else "diagnostic application entry"
    mapping = None
    if action != "analyze":
        compiler, spec = inputs(meta)
        spec["handoff"] = handoff
        evidence = cache_path(spec) / "fetch.json"
        if not ipl3 and evidence.exists():
            spec["fetch_page"] = json.loads(evidence.read_bytes())
            mapping = mapped_window(entry, len(data), spec["fetch_page"])
    blocks = discover(entry, data[HEADER_SIZE:] if ipl3 else data, mapping, ipl3=ipl3)
    info = summary(blocks)
    result = dict(sha256=meta["sha256"], game_code=meta["game_code"], revision=meta["revision"],
                  handoff=handoff, entry=hex(entry), load_bytes=len(data),
                  blocks=info["blocks"], mapped_words=info["mapped_words"])
    if ipl3:
        result["ipl3_sha256"] = hashlib.sha256(data[HEADER_SIZE:]).hexdigest()
    if action == "analyze":
        result["analysis"] = info
        return 0, result
    exe, reused = prepare(compiler, spec, entry, data, blocks, mapping)
    if mapping:
        result["fetch_page"] = spec["fetch_page"]
    result.update(preparation=exe.parent.name, reused=reused)
    if action == "prepare":
        return 0, result
    native = subprocess.run([exe], input=data, stdout=subprocess.PIPE, timeout=15, cwd=exe.parent)
    if native.returncode not in (0, 3):
        raise ValueError(f"Native probe failed with exit code {native.returncode}")
    stop = result["execution"] = json.loads(native.stdout)
    # A stopped process can supply evidence for a later offline build. Never
    # compile inside a session or resume it with a modified dispatch table.
    if (not ipl3 and not mapping and "fetch_page" in stop and
            0 <= int(stop["detail"], 16) - (entry - 0x80000000) < len(data)):
        mapped_window(entry, len(data), stop["fetch_page"])
        with tempfile.TemporaryDirectory(dir=CACHE) as tmp:
            staged = Path(tmp) / "fetch.json"
            staged.write_text(json.dumps(stop["fetch_page"]), encoding="ascii")
            staged.replace(evidence)
        result["new_mapping_for_next_preparation"] = True
    return native.returncode, result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("action", choices=["analyze", "prepare", "run"])
    parser.add_argument("rom", type=Path)
    parser.add_argument("--ipl3", action="store_true", help="start with the original IPL3 in SP DMEM")
    args = parser.parse_args()
    try:
        status, result = probe(args.action, args.rom, ipl3=args.ipl3)
        print(json.dumps(result, sort_keys=True))
        return status
    except (OSError, ValueError, KeyError, subprocess.SubprocessError) as error:
        print(f"n64-native: {error}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
