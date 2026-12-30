"""Inspect, discover and statically compile a bounded VR4300 cartridge probe."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import platform
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import zlib
import sram
import overlays

from bootstrap_aot import ROOT, SOURCE, RECEIPT, compiler_identity, sha
from bootstrap_llvm import prefix as llvm_prefix
from emit import generate, publish_directory
from mips import DMEM_SIZE, EXTRA_LIMIT, HEADER_SIZE, IPL3_ENTRY, RAM_SIZE, ROOT_LIMIT, WINDOW, WORD_LIMIT
from mips import discover, mapped_window, summary, text_entries, vector_stubs

WIN = sys.platform == "win32"
RELEASE = ROOT / ".local/build/release"
PACKAGE = ROOT / "package.json"
INSTALLED = WIN and PACKAGE.is_file()
CLI = (ROOT if INSTALLED else RELEASE) / ("n64-native.exe" if WIN else "n64-native")
CONTENT = (ROOT / "sdk" if INSTALLED else RELEASE) / ("content.lib" if WIN else "libcontent.a")
CACHE = ROOT / ".local/aot/cache"
BINARY = "probe.exe" if WIN else "probe"
# Audited IPL1 copy bounds in the 1,984-byte images. Never infer the
# handoff layout from a filename or a cartridge title.
PIF = {
    "fa7b09795ef1e54461e59f6f2d902368133e3f1cd980e34383e6a780d74beffd": ("NTSC", 0x71c),
    "3a1d7f917ab310f583c1ce95b615e1497868c8e1650f11bb2b62b13ae45d2e8e": ("MPAL", 0x720),
}
# The optimization level and x64 baseline match x360-native's Release build.
FLAGS = (["/nologo", "/EHsc", "/MT", "/std:c++20", "/O2", "/clang:-O3", "/DNDEBUG", "/bigobj",
          "-march=armv8-a" if platform.machine().upper() == "ARM64" else "-march=x86-64-v2",
          "-fuse-ld=lld", "-Wno-unused-command-line-argument"] if WIN else
         ["-std=c++20", "-O2", "-DNDEBUG", "-pthread"])


def pif_handoff(path):
    with path.open("rb") as stream:
        rom = stream.read(1985)
    digest = hashlib.sha256(rom).hexdigest()
    if len(rom) != 1984 or digest not in PIF:
        raise ValueError("Unknown PIF image or incorrect length")
    tv, end = PIF[digest]
    return {"sha256": digest, "tv": tv}, rom[0xd4:end]


def snapshot(path, ipl3=False):
    meta = json.loads(subprocess.check_output([CLI, "inspect", path], timeout=60))
    # Boot needs subsequent PI reads. Only the initial window enters the
    # compiler, and the remaining read-only cartridge bytes stay in memory.
    if ipl3 and meta["size"] > 64 * WINDOW:
        raise ValueError("Unsupported boot cartridge extent")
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
            if not offset:
                meta["header"] = bytes(chunk[:DMEM_SIZE])
            if ipl3 or offset < WINDOW + DMEM_SIZE:
                end = len(chunk) if ipl3 else WINDOW+DMEM_SIZE-offset
                data.extend(chunk[max(0, DMEM_SIZE-offset):end])
        if stream.read(1) or raw.hexdigest() != meta["source_sha256"] or canonical.hexdigest() != meta["sha256"]:
            raise ValueError("Cartridge changed during preparation")
    if ipl3:
        meta["transfer"] = data
        return meta, meta["header"]
    return meta, data


def achievements_enabled(play, preference):
    if preference is not None:
        return preference
    return play and (INSTALLED or (RELEASE / "native-achievements.txt").is_file())


def achievements_sdk():
    config = RELEASE/"native-achievements.txt"
    if INSTALLED:
        hashes = json.loads(PACKAGE.read_bytes())["sha256"]
        header, library = ROOT/"sdk/native_achievements.hpp", ROOT/"sdk/NativeAchievements.lib"
        header_sha, library_sha = hashes["sdk/native_achievements.hpp"], hashes["sdk/NativeAchievements.lib"]
        if (ROOT/"sdk").is_symlink() or CONTENT.is_symlink() or sha(CONTENT) != hashes["sdk/content.lib"]:
            raise ValueError("Installed N64 SDK changed. Restore the original package")
    else:
        if not config.is_file() or config.is_symlink():
            raise ValueError("Configure the Release CLI with NativeAchievements_DIR first")
        header, header_sha, library, library_sha = config.read_text(encoding="utf-8").splitlines()
        header, library = Path(header), Path(library)
    if (not header.is_absolute() or not library.is_absolute() or
            header.name != "native_achievements.hpp" or library.name != ("NativeAchievements.lib" if WIN else "libNativeAchievements.a") or
            header.is_symlink() or library.is_symlink() or
            sha(header) != header_sha or sha(library) != library_sha):
        raise ValueError("NativeAchievements SDK changed. Reconfigure the Release CLI")
    identity = dict(adapter=sha(ROOT/"src/runtime/achievements.hpp"), header=header_sha, library=library_sha)
    return header.parent, library, identity


def inputs(meta, original_gpu=False):
    if not RECEIPT.is_file():
        raise ValueError("Build the locked offline compiler with scripts/bootstrap_aot.py first")
    tool = compiler_identity()
    if json.loads(RECEIPT.read_bytes()) != tool:
        raise ValueError("Offline tool identity changed. Revalidate with scripts/bootstrap_aot.py")
    compiler = shutil.which("clang-cl.exe" if WIN else "c++")
    if not compiler:
        raise ValueError("No native compiler in PATH. Use scripts/devshell.cmd on Windows")
    # Clang selects C++ linkage from argv[0]. Resolving c++ to clang
    # silently drops the C++ standard library. sha() still reads the target.
    compiler = Path(compiler).resolve() if WIN else Path(compiler).absolute()
    files = ("scripts/aot.py", "scripts/emit.py", "scripts/mips.py", "scripts/overlays.py", "scripts/sram.py", "src/runtime/probe.cpp",
             "scripts/rsp.py", "src/runtime/machine.hpp", "src/runtime/machine.cpp", "src/runtime/host.hpp", "src/runtime/rdram.hpp",
             "src/runtime/rsp.hpp", "src/runtime/si.hpp", "src/runtime/memory.hpp", "src/content/sha256.hpp")
    if original_gpu:
        files += ("src/runtime/rdp_queue.hpp",)
    tools = [compiler]
    if WIN:
        if compiler.parent != (llvm_prefix() / "bin").resolve():
            raise ValueError("Unexpected compiler. Use scripts/devshell.cmd with the pinned LLVM")
        tools.append(compiler.parent / "lld-link.exe")
    else:
        linker = shutil.which("ld")
        if linker:
            tools.append(Path(linker))
    spec = dict(image=meta["sha256"], tool=tool, host=[sys.platform, platform.machine()],
                binding=sha(ROOT/"src/runtime/linked.hpp"),
                rsp_multiply=sha(ROOT/"src/runtime/rsp_multiply.hpp"),
                compiler={p.name: sha(p) for p in tools}, flags=FLAGS,
                code={name: sha(ROOT / name) for name in files}, content=sha(CONTENT),
                version=subprocess.check_output([CLI, "--version"], text=True).strip())
    if WIN:
        # The pinned compiler reads the C++ library and SDK of the installed Build Tools.
        spec["compiler"].update({name: os.environ.get(name, "") for name in ("VCToolsVersion", "WindowsSDKVersion")})
    if meta["sha256"] in sram.BOARDS:
        spec["sram_size"] = sram.SIZE
    elif meta["sha256"] in sram.EEPROM_BOARDS:
        spec["eeprom_size"] = sram.EEPROM_SIZE
    if original_gpu:
        from bootstrap_gpu import RECEIPT as gpu_receipt, identity
        if not gpu_receipt.is_file() or json.loads(gpu_receipt.read_bytes()) != identity():
            raise ValueError("Build the verified Original GPU with scripts/bootstrap_gpu.py first")
        spec["original_gpu"] = json.loads(gpu_receipt.read_bytes())
    return compiler, spec


def cache_path(spec):
    return CACHE / hashlib.sha256(json.dumps(spec, sort_keys=True).encode()).hexdigest()


def boot_path(spec):
    # Observed guest bytes and addresses survive a host rebuild. No machine
    # state, executable or compiler object uses this narrower identity.
    return cache_path(dict(schema="boot-observations-v1", image=spec["image"], pif=spec["pif"],
                           handoff=spec["handoff"], boot_flag=spec.get("boot_flag"),
                           sram_size=spec.get("sram_size"),
                           **({"eeprom_size": spec["eeprom_size"]} if "eeprom_size" in spec else {}))) / "boot.json"


def boot_record(path, observed):
    data = json.dumps([path.parent.name, observed], sort_keys=True).encode()
    return dict(observed=observed, sha256=hashlib.sha256(data).hexdigest())


def read_boot(path):
    if path.is_symlink() or path.parent.is_symlink():
        raise ValueError("Invalid boot observation path")
    if not path.exists():
        return {}
    record = json.loads(path.read_bytes())
    if (not isinstance(record, dict) or not isinstance(record.get("observed"), dict) or
            record != boot_record(path, record["observed"])):
        raise ValueError("Damaged or mismatched boot observations")
    return record["observed"]


def write_boot(path, observed):
    path.parent.mkdir(parents=True, exist_ok=True)
    if path.is_symlink() or path.parent.is_symlink():
        raise ValueError("Invalid boot observation path")
    with tempfile.TemporaryDirectory(dir=CACHE) as tmp:
        staged = Path(tmp) / "boot.json"
        staged.write_text(json.dumps(boot_record(path, observed)), encoding="ascii")
        staged.replace(path)


def native_unit(compiler, spec, unit, includes, defines, timeout, *, renderer=False):
    sources = [sha(unit)]
    if unit.name == "rsp.cpp":
        sources.append(spec["rsp_multiply"])
    for name in re.findall(r'^#include "([^"]+\.c)"', unit.read_text(), re.M):
        sources.append(sha(unit.parent/name))
        sources.append(sha((unit.parent/name).parent/"funcs.h"))
    inputs = dict(sources=sources, defines=defines,
                  **{k: spec.get(k) for k in ("compiler", "host", "flags", "tool", "code", "original_gpu")})
    # Python orchestration and the executable entry do not affect a CPU unit.
    # Its own sources and every local ABI header remain part of the identity.
    inputs["code"] = {k: v for k, v in inputs["code"].items() if k.endswith((".h", ".hpp", ".inl"))}
    if renderer:
        # The offline renderer also consumes the pinned implementation, shaders
        # and journal. Its identity is independent of the generated CPU graph.
        inputs["journal"] = spec["checkpoint"]["rdp_journal.hpp"]
    elif inputs["original_gpu"]:
        # CPU units include the opaque adapter interface. The final executable
        # additionally binds the complete renderer and shader implementation.
        inputs["original_gpu"] = {"interface": spec["original_gpu"]["inputs"]["src/runtime/original_gpu.hpp"]}
    key = hashlib.sha256(json.dumps(inputs, sort_keys=True).encode()).hexdigest()
    folder = CACHE/"units/native"/key
    obj = folder/("unit.obj" if WIN else "unit.o")
    def verified_object():
        if folder.is_symlink() or (folder/"receipt.json").is_symlink() or obj.is_symlink() or json.loads((folder/"receipt.json").read_bytes()) != dict(
                inputs=inputs, sha256=sha(obj)):
            raise ValueError("Damaged native unit cache")
        return obj

    if folder.exists():
        return verified_object()
    folder.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=folder.parent) as temp:
        stage = Path(temp)/"output"
        stage.mkdir()
        result_obj = stage/obj.name
        cmd = [compiler, *FLAGS, *includes, *defines, "-c" if not WIN else "/c", unit]
        cmd += [f"/Fo{result_obj}"] if WIN else ["-o", result_obj]
        result = subprocess.run(cmd, cwd=unit.parent, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=timeout)
        if result.returncode:
            raise ValueError("Native unit compilation failed\n"+result.stdout[:3000].decode(errors="replace"))
        (stage/"receipt.json").write_text(json.dumps(dict(inputs=inputs, sha256=sha(result_obj)), sort_keys=True))
        try:
            publish_directory(stage, folder)
        except OSError:
            # Concurrent preparations may publish the same immutable unit.
            if not folder.is_dir():
                raise
            return verified_object()
    return obj


def checkpoint_unit(compiler, spec, timeout):
    from bootstrap_gpu import GPU
    includes = ["/I" + str(ROOT / "src/content")]
    includes += ["/I" + str(GPU/sub) for sub in ("", "parallel-rdp/parallel-rdp", "volk",
                 "Granite/vulkan", "Granite/util", "Vulkan-Headers/include", "SPIRV-Cross")]
    defines = ["/DN64_ORIGINAL_GPU", "/DN64_CHECKPOINT", "/DGRANITE_VULKAN_SPIRV_CROSS",
               "/DNOMINMAX", "/DVK_USE_PLATFORM_WIN32_KHR"]
    return native_unit(compiler, spec, ROOT/"src/runtime/original_gpu.cpp", includes, defines, timeout,
                       renderer=True)


def prepare(compiler, spec, entry, data, blocks, mapping, imem, cart, application, image, variants=(), plans=None,
            *, staging=None):
    output = cache_path(spec)
    path = output / BINARY
    if output.exists():
        receipt = json.loads((output / "receipt.json").read_bytes())
        if (receipt["inputs"] != spec or receipt["sha256"] != sha(path) or path.is_symlink()
                or receipt["analysis"] != summary(blocks)):
            raise ValueError(f"Damaged preparation {output.name}. Refusing to execute")
        return path, True
    if staging is not None:
        output = staging / output.name
        path = output / BINARY
    CACHE.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=CACHE) as temp:
        work = Path(temp)
        # Expand unplaced images only on a cache miss. They never count as
        # observed allocations and carry no guessed RDRAM address.
        if spec.get("inventory"):
            plans = dict(plans or {})
            prepared = {plan[-1] for plan in plans.values()}
            for item in spec["inventory"]:
                source = item["rom"] - DMEM_SIZE
                raw = decode_yaz0(cart, source)
                key = hashlib.sha256(struct.pack(">I", item["link"])+raw).hexdigest()
                if key not in prepared:
                    plans[None, key] = linked_image(raw, item, key)
                    prepared.add(key)
        units = generate(work, entry, data, blocks, mapping, imem,
                 {int(k): v for k, v in spec.get("rsp", {}).items()}, cart, spec.get("boot_flag"), application,
                 spec.get("vectors", []), image, spec.get("modules", []), spec.get("tasks", []), variants,
                 cache=CACHE/"units", plans=plans, app_mapping=spec.get("app_mapping"),
                 pi_pages=spec.get("pi_pages", ()),
                 raw_images={(r[0], r[4]) for r in spec.get("cart_loads", ())})
        stage = work / "output"
        stage.mkdir()
        exe = stage / BINARY
        includes = [("/I" if WIN else "-I") + str(folder)
                    for folder in (work, SOURCE / "include", ROOT / "src/content", ROOT/"src/runtime")]
        defines = [("/D" if WIN else "-D") + "N64_ORIGINAL_GPU"] if "original_gpu" in spec else []
        timeout = 600 if spec.get("module_words") else 300 if spec.get("extra_words", 0) >= 24576 else 180
        def compile_unit(unit):
            return native_unit(compiler, spec, unit, includes, defines, timeout)

        if spec.get("inventory") or any(unit.stem.startswith("resident_") for unit in units):
            from concurrent.futures import ThreadPoolExecutor
            from threading import Event

            # map preserves link order, so a slow earlier unit can hide a
            # failure from the caller. Stop queued work at the worker instead.
            failed = Event()

            def compile_pending(unit):
                if failed.is_set():
                    return  # map will propagate the original exception
                try:
                    return compile_unit(unit)
                except Exception:
                    failed.set()
                    raise

            with ThreadPoolExecutor(max_workers=4) as pool:
                objects = list(pool.map(compile_pending, units))
        else:
            objects = list(map(compile_unit, units))
        objects.append(native_unit(compiler, spec, ROOT/"src/runtime/machine.cpp", includes, defines, timeout))
        if "checkpoint" in spec:
            # Link the instrumented adapter in place of its archive member.
            objects.append(checkpoint_unit(compiler, spec, timeout))
        link_inputs = objects
        if WIN and (spec.get("inventory") or sum(len(str(obj))+3 for obj in objects) > 24000):
            # A complete inventory can exceed CreateProcess's command limit.
            (work/"objects.rsp").write_text("\n".join(f'"{obj}"' for obj in objects), encoding="utf-16")
            link_inputs = ["@objects.rsp"]
        cmd = [compiler, *FLAGS, *includes, ROOT / "src/runtime/probe.cpp", *link_inputs, CONTENT]
        if "sram_size" in spec:
            cmd.append(("/D" if WIN else "-D") + f"N64_SRAM_SIZE={spec['sram_size']}")
        if "eeprom_size" in spec:
            cmd.append(("/D" if WIN else "-D") + f"N64_EEPROM_SIZE={spec['eeprom_size']}")
        if "original_gpu" in spec:
            from bootstrap_gpu import LIB
            cmd += [*defines, LIB, "winmm.lib" if WIN else "-ldl"]
        if "checkpoint" in spec:
            cmd.extend(["/DN64_CHECKPOINT", "cabinet.lib"])
        if "session" in spec:
            from bootstrap_session import SOURCE as sdl, LIB as session_lib, WINDOWS_LIBS
            if WIN:
                cmd += ["/DN64_SDL", "/I" + str(sdl/"include"), session_lib, *WINDOWS_LIBS]
            else:
                cmd += ["-DN64_SDL", "-I" + str(sdl/"include"), session_lib, "-lm", "-ldl"]
            if "achievements" in spec:
                folder, library, identity = achievements_sdk()
                if identity != spec["achievements"]:
                    raise ValueError("NativeAchievements SDK changed during preparation")
                if WIN:
                    # SDL already links user32, advapi32, shell32 and gdi32.
                    cmd += ["/DN64_ACHIEVEMENTS", "/I" + str(folder), library, "winhttp.lib"]
                else:
                    cmd += ["-DN64_ACHIEVEMENTS", "-I" + str(folder), library]
                    if sys.platform == "darwin":
                        cmd += ["-lcurl", "-framework", "AppKit", "-framework", "Foundation", "-framework", "Security"]
                    else:
                        cmd += ["-ldl", "-pthread"]
        cmd += [f"/Fe{exe}"] if WIN else ["-o", exe]
        result = subprocess.run(cmd, cwd=work, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=timeout)
        if result.returncode:
            raise ValueError("Host compilation failed\n" + result.stdout[:3000].decode(errors="replace"))
        receipt = dict(inputs=spec, sha256=sha(exe), analysis=summary(blocks),
                       objects=[dict(key=obj.parent.name, sha256=sha(obj)) for obj in objects])
        (stage / "receipt.json").write_text(json.dumps(receipt, sort_keys=True, indent=2), encoding="utf-8")
        publish_directory(stage, output)
    return path, False


def decode_yaz0(cart, offset):
    """Recover candidate code offline. The guest still performs every copy."""
    if type(offset) is not int or offset < 0 or cart[offset:offset+4] != b"Yaz0":
        raise ValueError("Missing Yaz0 stream")
    size = int.from_bytes(cart[offset+4:offset+8], "big")
    if not 0 < size <= RAM_SIZE or size % 4:
        raise ValueError("Invalid Yaz0 extent")
    output = bytearray()
    pos = offset + 16
    try:
        while len(output) < size:
            flags = cart[pos]
            pos += 1
            for bit in range(7, -1, -1):
                if flags & (1 << bit):
                    output.append(cart[pos])
                    pos += 1
                else:
                    pair = cart[pos] * 256 + cart[pos+1]
                    pos += 2
                    distance, length = (pair & 4095) + 1, pair >> 12
                    if length:
                        length += 2
                    else:
                        length = 18 + cart[pos]
                        pos += 1
                    if distance > len(output) or len(output) + length > size:
                        raise ValueError("Invalid Yaz0 back-reference")
                    for _ in range(length):
                        output.append(output[-distance])
                if len(output) == size:
                    break
    except IndexError as error:
        raise ValueError("Truncated Yaz0 stream") from error
    return output


def overlay_text(image, live=None, fields=()):
    """Only accept the guest loader's changes to declared MIPS text operands."""
    trailer = int.from_bytes(image[-4:], "big")
    if not 24 <= trailer <= len(image) or trailer % 4:
        raise ValueError("Invalid relocation footer")
    pos = len(image) - trailer
    text, data, rodata, _, count = struct.unpack_from(">5I", image, pos)
    if not text or text % 4 or text + data + rodata != pos or 24 + count*4 > trailer:
        raise ValueError("Invalid overlay sections")
    if live is not None and len(live) < text:
        raise ValueError("Incomplete overlay observation")
    code = bytearray(image[:text])
    changed = []
    masks = {4: 0x03ffffff, 5: 0xffff, 6: 0xffff}
    values = dict(fields)
    seen = set()
    for index in range(count):
        reloc, = struct.unpack_from(">I", image, pos+20+index*4)
        if reloc >> 30 != 1:
            continue
        kind, offset = (reloc >> 24) & 63, reloc & 0xffffff
        if kind not in masks or offset % 4 or offset >= text or offset in seen:
            raise ValueError("Unsupported overlay relocation")
        seen.add(offset)
        mask = masks[kind]
        original, = struct.unpack_from(">I", code, offset)
        if live is not None:
            value = struct.unpack_from(">I", live, offset)[0] & mask
        else:
            value = values.get(offset, original & mask)
        if type(value) is not int or value & ~mask:
            raise ValueError("Invalid relocation bits")
        if value != original & mask:
            changed.append([offset, value])
            struct.pack_into(">I", code, offset, (original & ~mask) | value)
    if (live is not None and code != live[:text]) or (live is None and changed != fields):
        raise ValueError("Unexplained overlay modification")
    return code, changed


def decode_mio0(cart, source, end):
    """Decode only within the observed PI transfer, with independent stream bounds."""
    if not 0 <= source <= end-16 <= len(cart)-16 or cart[source:source+4] != b"MIO0":
        raise ValueError("Invalid MIO0 header")
    size, pairs, literals = struct.unpack_from(">III", cart, source+4)
    if not 0 < size <= RAM_SIZE or not 16 < pairs <= literals <= end-source:
        raise ValueError("Invalid MIO0 extent")
    control = source + 16
    pair_limit, literal_limit = source+pairs, source+literals
    pair, literal = pair_limit, literal_limit
    result = bytearray()
    while len(result) < size:
        if control >= pair_limit:
            raise ValueError("Truncated MIO0 controls")
        bits = cart[control]
        control += 1
        for shift in range(7, -1, -1):
            if bits & (1 << shift):
                if literal >= end:
                    raise ValueError("Truncated MIO0 literal")
                result.append(cart[literal])
                literal += 1
            else:
                if pair+2 > literal_limit:
                    raise ValueError("Truncated MIO0 pair")
                token, = struct.unpack_from(">H", cart, pair)
                pair += 2
                distance, length = (token & 4095)+1, (token >> 12)+3
                if distance > len(result) or len(result)+length > size:
                    raise ValueError("Invalid MIO0 backreference")
                for _ in range(length):
                    result.append(result[-distance])
            if len(result) == size:
                break
    return bytes(result)


def cartridge_variants(entry, window, cart, records):
    """Rebuild independently placed PI images. Verify full live identity at dispatch."""
    if len(records) > 64:
        raise ValueError("Too many PI images")
    variants = []
    for base, start, end, compressed, digest in records:
        if not 0 <= start < end <= len(cart) or end-start > WINDOW:
            raise ValueError("Invalid PI image source")
        text = decode_mio0(cart, start, end) if compressed else cart[start:end]
        if ((base | len(text)) & 3 or not 4 <= len(text) <= WINDOW or
                not 0x80000000 <= base <= 0x80000000 + RAM_SIZE-len(text) or
                not (base+len(text) <= entry or base >= entry+window) or
                hashlib.sha256(text).hexdigest() != digest):
            raise ValueError("Invalid PI image identity")
        graph = discover(base, text, overlay_targets=text_entries(base, text),
                         extra_words=max(0, len(text)//4 - WORD_LIMIT))
        variants.append((base, text, digest, {pc: b for pc, b in graph.items() if base <= pc < base+len(text)}))
    return variants


def module_image(entry, cart, modules, raw=()):
    image = bytearray(cart[:WINDOW])
    ranges = []
    if len(modules) + len(raw) > 64:
        raise ValueError("Too many observed modules")
    if any(a[0] >= b[0] for a, b in zip(modules, modules[1:])):
        raise ValueError("Invalid module mapping")
    for record in sorted([*modules, *raw], key=lambda item: item[0]):
        start, offset, digest, *relocations = record
        if type(start) is not int or start & 3 or start < entry or (ranges and start < entry + len(image)):
            raise ValueError("Invalid module mapping")
        if record in raw:
            length, = relocations
            if (type(length) is not int or type(offset) is not int or length & 3 or
                    not 4 <= length <= WINDOW or not 0 <= offset <= len(cart)-length or
                    len(cart) < WINDOW or start < entry+len(image)):
                raise ValueError("Invalid raw DMA extent")
            decoded = cart[offset:offset+length]
        else:
            decoded = decode_yaz0(cart, offset)
        if relocations and record not in raw:
            fields, = relocations
            decoded, _ = overlay_text(decoded, fields=fields)
        if start + len(decoded) > 0x80000000 + RAM_SIZE or hashlib.sha256(decoded).hexdigest() != digest:
            raise ValueError("Invalid module identity")
        if start > entry + len(image):
            if not ranges and record not in raw:
                raise ValueError("Unmapped initial module gap")
            image.extend(bytes(start - entry - len(image)))
        image[start-entry:] = decoded
        ranges.append([start, len(decoded), digest])
    return image, ranges


def cartridge_index(meta, data, cart):
    identity = dict(image=meta["sha256"], format=sha(ROOT/"scripts/overlays.py"), decoder=sha(Path(__file__)))
    path = cache_path(identity)/"inventory.json"
    if not path.exists():
        write_boot(path, {"entries": overlays.catalog(data + cart, decode_yaz0, overlay_text)})
    return read_boot(path)["entries"]


def linked_image(image, item, key):
    link = item["link"]
    text = image[:item["text"]]
    fixups, checks = {}, []
    if (hashlib.sha256(text).hexdigest() != item["sha256"] or
            overlays.relocate(image, link, link, fixups, checks) != text):
        raise ValueError("Linked text identity mismatch")
    graph = discover(link, text, linked=True, overlay_targets=text_entries(link, text),
                     extra_words=min(EXTRA_LIMIT, max(0, len(text)//4 - WORD_LIMIT)))
    local = {pc: block for pc, block in graph.items() if link <= pc < link+len(text)}
    return link, text, local, fixups, checks, key


def linked_plans(cart, records, variants, inventory):
    by_source = {r["rom"]-DMEM_SIZE: r for r in inventory}
    plans, compiled = {}, {}
    for record, (base, actual, digest, _) in zip((r for r in records if len(r) == 4), variants, strict=True):
        source = record[1]
        if source not in by_source:
            continue
        item = by_source[source]
        link = item["link"]
        image = decode_yaz0(cart, source)
        if overlays.relocate(image, link, base) != actual:
            continue
        if source not in compiled:
            key = hashlib.sha256(struct.pack(">I", link)+image).hexdigest()
            compiled[source] = linked_image(image, item, key)
        plans[base, digest] = compiled[source]
    return plans


def variant_images(entry, cart, records, roots, raw=()):
    if len(roots) > ROOT_LIMIT:
        raise ValueError("Too many observed application targets")
    if len(records) > 64:
        raise ValueError("Too many observed modules")
    image, modules = module_image(entry, cart, [m for m in records if len(m) != 4], raw)
    variants = []
    external = set()
    for record in records:
        if len(record) != 4:
            continue
        base, offset, digest, fields = record
        text, _ = overlay_text(decode_yaz0(cart, offset), fields=fields)
        if (type(base) is not int or base & 3 or base < entry + len(image) or
                base + len(text) > 0x80000000 + RAM_SIZE or hashlib.sha256(text).hexdigest() != digest):
            raise ValueError("Invalid overlay identity")
        targets = [pc for pc in roots if base <= pc < base + len(text)]
        if not targets:
            raise ValueError("Missing observed overlay entry")
        graph = discover(base, text,
                         overlay_targets=text_entries(base, text),
                         extra_words=min(EXTRA_LIMIT, max(0, len(text)//4 - WORD_LIMIT)))
        external.update(pc for pc in graph if entry <= pc < entry+len(image))
        local = {pc: b for pc, b in graph.items() if base <= pc < base+len(text)}
        variants.append((base, text, digest, local))
    core = [pc for pc in roots if not any(a <= pc < a+len(t) for a, t, _, _ in variants)]
    return image, modules, variants, core, sorted(external.difference(core))


def overlay_offsets(image, live, target):
    """Filter possible bases using opcode bits that no accepted fixup changes."""
    trailer = int.from_bytes(image[-4:], "big")
    if not 24 <= trailer <= len(image) or trailer % 4:
        return []
    text, = struct.unpack_from(">I", image, len(image)-trailer)
    if not text or text % 4 or text > min(len(live), len(image)-trailer):
        return []
    # The first present byte of the observation need not be word aligned.
    alignment = target % 4
    mask = bytes(i & 0xfc for i in range(256))
    prefix = image[:min(text, 256):4].translate(mask)
    opcodes = live[alignment::4].translate(mask)
    offsets = []
    match = opcodes.find(prefix)
    while match >= 0:
        start = alignment + 4*match
        if start > target or start + text > len(live):
            break
        if target < start + text:
            offsets.append(target - start)
            if len(offsets) > 64:
                return None
        match = opcodes.find(prefix, match+1)
    return offsets


def resident_entries(entry, image, modules):
    # Gaps have no cartridge backing and must never become prepared code.
    ranges = ([(entry, min(WINDOW, modules[0][0]-entry))] if modules else [(entry, len(image))])
    ranges += [(base, length) for base, length, _ in modules]
    words = sum(length//4 for _, length in ranges)
    if words > WORD_LIMIT + EXTRA_LIMIT:
        raise ValueError("Resident module preparation exceeds the offline word budget")
    starts = []
    for base, length in ranges:
        starts.extend(text_entries(base, image[base-entry:base-entry+length]))
    return starts, words


def boot_evidence(stop, data, observed, application=None, window=0, cart=b"", variants=()):
    if (stop["reason"] == "unprepared physical code" and "pi_page" in stop and
            stop.get("application_start") and application and observed.get("app_page")):
        va, pa, size = stop["fetch_page"]
        source, digest = stop["pi_page"]
        pc, physical = int(stop["pc"], 16), int(stop["detail"], 16)
        alias, _, extent = mapped_window(int.from_bytes(data[8:12], "big"), min(window, WINDOW),
                                        observed["app_page"])
        pages = observed.get("pi_pages", [])
        if (size == 4096 and not (va | pa) & 4095 and not pc & 3 and
                0 <= va <= pc < va+size <= 0x80000000 and 0 <= pa <= RAM_SIZE-size and
                pc-va == physical-pa and (va+size <= alias or va >= alias+extent) and
                0 <= source <= len(cart)-size and hashlib.sha256(cart[source:source+size]).hexdigest() == digest
                and len(pages) < ROOT_LIMIT and not any(record[0] == va for record in pages)):
            observed.setdefault("pi_pages", []).append([va, source, digest])
            return True
        return False
    if (application and stop.get("application_start") and "dma_sources" in stop and
            stop["reason"] in ("unresolved native target", "unprepared physical code") and
            len(observed.get("cart_loads", [])) < 64):
        entry = int.from_bytes(data[8:12], "big")
        pc = int(stop["detail"] if stop["reason"] == "unresolved native target" else stop["pc"], 16)
        candidates = []
        if "raw_load" in stop:
            base, start, length, digest = stop["raw_load"]
            if (0x80000000 <= base <= pc < base+length <= entry and not (base | pc | length) & 3 and
                    0 <= start <= len(cart)-length and 4 <= length <= WINDOW and
                    [start, start+length] in stop["dma_sources"] and
                    hashlib.sha256(cart[start:start+length]).hexdigest() == digest):
                candidates.append([base, start, start+length, False, digest])
        # MIO0 is decoded offline for identification only. The guest still
        # performs decompression. No bytes are injected into the machine.
        # An indirect target can lie inside the decoded image. Locate its
        # observed fetch window there; every aligned match is a candidate.
        fetched = None
        if "observed_text" in stop and "observed_start" in stop:
            begin = stop["observed_start"]
            fetched = bytes.fromhex(stop["observed_text"])[pc-begin:pc-begin+64] if begin <= pc else b""
            if hashlib.sha256(fetched).hexdigest() != stop.get("code_sha256"):
                fetched = None
        if 0x80000000 <= pc < 0x80000000+RAM_SIZE and not pc & 3 and not candidates:
            for start, end in stop["dma_sources"]:
                if cart[start:start+4] != b"MIO0" or end-start > WINDOW:
                    continue
                try:
                    text = decode_mio0(cart, start, end)
                except ValueError:
                    continue
                if not 64 <= len(text) <= WINDOW or len(text) & 3:
                    continue
                offsets = [0] if hashlib.sha256(text[:64]).hexdigest() == stop.get("code_sha256") else []
                at = text.find(fetched, 4) if fetched else -1
                while at >= 0:
                    if not at & 3:
                        offsets.append(at)
                    at = text.find(fetched, at+1)
                for offset in offsets:
                    base = pc - offset
                    if (base >= 0x80000000 and base+len(text) <= 0x80000000+RAM_SIZE and
                            (base+len(text) <= entry or base >= entry+window)):
                        candidates.append([base, start, end, True, hashlib.sha256(text).hexdigest()])
        if len(candidates) == 1 and candidates[0] not in observed.get("cart_loads", []):
            observed.setdefault("cart_loads", []).append(candidates[0])
            stop.pop("observed_text", None)
            stop.pop("observed_start", None)
            return True
    if ("raw_load" in stop and application and stop.get("application_start") and len(cart) >= WINDOW
            and stop["reason"] in ("unresolved native target", "unprepared physical code")):
        base, source, length, digest = stop["raw_load"]
        pc = int(stop["detail"] if stop["reason"] == "unresolved native target" else stop["pc"], 16)
        entry = int.from_bytes(data[8:12], "big")
        if (entry+window <= base <= pc < base+length <= 0x80000000+RAM_SIZE and
                not (base | length | pc) & 3 and 4 <= length <= WINDOW and
                0 <= source <= len(cart)-length and [source, source+length] in stop["dma_sources"] and
                hashlib.sha256(cart[source:source+length]).hexdigest() == digest and
                len(observed.get("raw_modules", [])) + len(observed.get("modules", [])) < 64):
            stop.pop("observed_text", None)
            stop.pop("observed_start", None)
            observed.setdefault("raw_modules", []).append([base, source, digest, length])
            return True
    if stop["reason"] == "unprepared physical code" and stop.get("fetch_page") and stop.get("application_start"):
        # A virtual code page is independent of the earlier IPL3 relocation.
        # Admit only a live, aligned instruction backed by the initial PI load.
        entry = int.from_bytes(data[8:12], "big")
        pc, pa = int(stop["pc"], 16), int(stop["detail"], 16)
        length = stop.get("copy_bytes", 0)
        offset = pa - (entry - 0x80000000)
        page = stop["fetch_page"]
        if (observed.get("app_page") or (pc | pa) & 3 or length < 4 or
                not 0 <= offset <= min(window, WINDOW, len(cart))-4):
            return False
        start, source, size = mapped_window(entry, min(window, WINDOW), page)
        if (not start <= pc < start+size or pc-start+source != offset or
                hashlib.sha256(cart[offset:offset+length]).hexdigest() != stop.get("copy_sha256")):
            return False
        observed["app_page"] = page
        observed["mapped_roots"] = [pc]
        return True
    if stop["reason"] == "static discovery limit" and application and stop.get("application_start"):
        pc = int(stop["pc"], 16)
        extra = observed.get("extra_words", 0)
        if extra < EXTRA_LIMIT and any(b.end == pc and b.stop == stop["reason"] for b in application.values()):
            # Once the graph has filled 64 Ki words, avoid recompiling and
            # replaying a long boot for every further 8 Ki of reachable code.
            observed["extra_words"] = extra + 8192 if extra < WORD_LIMIT else EXTRA_LIMIT
            return True
        return False
    live = bytes.fromhex(stop.pop("observed_text", ""))
    begin = stop.pop("observed_start", 0)
    words = stop.pop("task_words", [])
    if words:
        task = [stop["task_base"], words]
        tasks = observed.setdefault("tasks", [])
        if task in tasks or len(tasks) >= 16:
            return False
        tasks.append(task)
        return True
    if "code_sha256" in stop and len(observed.get("modules", [])) < 64:
        entry = int.from_bytes(data[8:12], "big")
        indirect = stop["reason"] == "unresolved native target"
        pc = int(stop["detail"] if indirect else stop["pc"], 16)
        if indirect and (pc < begin or pc-begin+64 > len(live) or
                         hashlib.sha256(live[pc-begin:pc-begin+64]).hexdigest() != stop["code_sha256"]):
            return False
        candidates = []
        offsets = set()
        for start, end in stop["dma_sources"]:
            offset = cart.find(b"Yaz0", start, end)
            while offset >= 0:
                offsets.add(offset)
                if len(offsets) > 16:
                    return False
                offset = cart.find(b"Yaz0", offset+4, end)
        # Audio and asset transfers can evict a loaded overlay from the
        # machine's recent PI ring before its first call. Retain only ROM
        # offsets, never guest RAM. Older candidates require full live text.
        history = observed.get("yaz0_sources", [])
        if (not isinstance(history, list) or len(history) > 256 or
                any(type(o) is not int or o < 0 or cart[o:o+4] != b"Yaz0" for o in history)):
            raise ValueError("Invalid observed PI source")
        sources = list(dict.fromkeys([*sorted(offsets), *history]))[:256]
        for offset in sources if indirect else sorted(offsets):
            # A later allocation can relocate the same cartridge image.
            # Only indirect recovery verifies the complete relocated text.
            if not indirect and any(item[1] == offset for item in observed.get("modules", [])):
                continue
            try:
                image = decode_yaz0(cart, offset)
            except ValueError:
                continue
            view = memoryview(image)
            # Even the first 64 bytes at an indirect target can contain
            # relocated operands. Compare the whole bounded observation.
            positions = overlay_offsets(image, live, pc-begin) if indirect else range(0, len(image)-63, 4)
            if positions is None:
                return False
            for i in positions:
                if not entry <= pc-i <= 0x80000000 + RAM_SIZE - len(image):
                    continue
                code, extra = image, []
                if indirect:
                    try:
                        code, changes = overlay_text(image, live[pc-i-begin:])
                    except ValueError:
                        continue
                    if i >= len(code):
                        continue
                    extra.append(changes)
                elif hashlib.sha256(view[i:i+64]).hexdigest() != stop["code_sha256"]:
                    continue
                candidates.append([pc-i, offset, hashlib.sha256(code).hexdigest(), *extra])
                if len(candidates) > 1:
                    return False
        if candidates and candidates[0] not in observed.get("modules", []):
            if indirect:
                roots = observed.setdefault("roots", [])
                if pc not in roots and len(roots) >= ROOT_LIMIT:
                    return False
                if pc not in roots:
                    roots.append(pc)
            observed.setdefault("modules", []).append(candidates[0])
            observed["modules"].sort()
            observed["yaz0_sources"] = sources
            return True
    if (stop["reason"] == "unresolved native target" and application and stop.get("application_start")):
        pc = int(stop["detail"], 16)
        entry = int.from_bytes(data[8:12], "big")
        if observed.get("app_page"):
            start, _, size = mapped_window(entry, min(window, WINDOW), observed["app_page"])
            if start <= pc < start+size and not pc & 3:
                targets = observed["mapped_roots"]
                if pc in targets or len(targets) >= ROOT_LIMIT:
                    return False
                targets.append(pc)
                return True
        roots = observed.setdefault("roots", [])
        resident = entry <= pc < entry + window
        if observed.get("raw_modules") and pc >= entry + WINDOW:
            resident = any(base <= pc < base + size for base, _, _, size in observed["raw_modules"])
        mapped = resident or any(
            base <= pc < base + len(text) and base >= begin and
            live[base-begin:base-begin+len(text)] == text for base, text, _, _ in variants)
        if mapped and not pc & 3 and pc not in roots and len(roots) < ROOT_LIMIT:
            roots.append(pc)
            return True
    words = stop.pop("observed_imem", [])
    if words:
        start = int(stop["detail"], 16)
        if start & 3 or start + len(words)*4 > DMEM_SIZE:
            raise ValueError("Invalid IMEM observation")
        table = observed.setdefault("rsp", {})
        for i, word in enumerate(words):
            pc = str(start + i * 4)
            if table.setdefault(pc, word) != word:
                raise ValueError("Conflicting RSP load")
        return True
    if "copy_bytes" in stop and "relocation" not in observed:
        length = stop["copy_bytes"]
        va = int(stop["pc"], 16)
        if va != 0x80000000 + int(stop["detail"], 16) or length < 4 or length & 3:
            return False
        sources = [i for i in range(HEADER_SIZE, len(data) - length + 1, 4)
                   if hashlib.sha256(data[i:i+length]).hexdigest() == stop["copy_sha256"]]
        if len(sources) == 1:
            observed["relocation"] = [va, sources[0] - HEADER_SIZE, length]
            return True
    return False


def save_scanout(state, rgba):
    """Check the exact VI readback before storing its RGB channels losslessly."""
    if not rgba and "scan_sha256" not in state:
        return None
    digest = hashlib.sha256(rgba).hexdigest()
    width, height = state.get("scan_width", 0), state.get("scan_height", 0)
    if not width or not height or len(rgba) != 4*width*height or digest != state.get("scan_sha256"):
        raise ValueError("Invalid VI readback")

    def chunk(tag, data):
        return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag+data))

    rows = bytearray((3*width + 1)*height)
    for y in range(height):
        row = y*(3*width + 1)
        for channel in range(3):
            rows[row+1+channel:row+1+3*width:3] = rgba[4*width*y+channel:4*width*(y+1):4]
    header = struct.pack(">2I5B", width, height, 8, 2, 0, 0, 0)
    png = (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", header) +
           chunk(b"IDAT", zlib.compress(rows)) + chunk(b"IEND", b""))
    path = CACHE.parent / f"vi-{digest[:12]}.png"
    if path.is_symlink() or (path.exists() and path.read_bytes() != png):
        raise ValueError("Refusing to overwrite a different VI capture")
    if not path.exists():
        with path.open("xb") as out:
            out.write(png)
    return str(path)


def session_output(native):
    """Validate the child exit and report before accepting saves or discovery data."""
    if native.returncode not in (0, 3):
        raise ValueError(f"Native probe failed with exit code {native.returncode}")
    report, delimiter, payload = native.stdout.partition(b"\n")
    if not delimiter:
        raise ValueError("Incomplete native session report")
    stop = json.loads(report)
    reason = stop.get("reason") if isinstance(stop, dict) else None
    if not isinstance(reason, str) or not reason:
        raise ValueError("Missing native stop reason")
    if (native.returncode == 0) != (reason in ("breakpoint", "session closed")):
        raise ValueError("Native exit code disagrees with stop reason")
    return stop, payload


def probe(action, path, *, ipl3=False, pif=None, original_gpu=False, steps=None, save_scan=False, play=False,
          checkpoint=None, final=True, precompile_overlays=False, staging=None, achievements=False, publish_save=True):
    if achievements and not play:
        raise ValueError("--achievements requires --play")
    if precompile_overlays and (not ipl3 or action == "analyze"):
        raise ValueError("--precompile-overlays requires prepare or run with --ipl3")
    if play and (not original_gpu or not ipl3 or steps is not None or save_scan or action == "analyze"):
        raise ValueError("--play requires --original-gpu --ipl3 and no diagnostic capture or step limit")
    if not WIN and checkpoint:
        raise ValueError("Checkpoint replay currently requires Windows compression")
    if pif and not ipl3:
        raise ValueError("--pif requires --ipl3")
    if steps is not None and (action != "run" or not ipl3 or type(steps) is not int or not 1 <= steps <= 800_000_000):
        raise ValueError("Use --steps 1..800000000 with run --ipl3")
    if save_scan and (action != "run" or not original_gpu):
        raise ValueError("--save-scan requires run --original-gpu")
    profile, imem = pif_handoff(pif) if pif else (None, b"")
    meta, data = snapshot(path, ipl3)
    cart = meta["transfer"] if ipl3 else meta["header"] if len(data) == WINDOW else b""
    entry = IPL3_ENTRY if ipl3 else int(meta["entry_point"], 16)
    handoff = "partial PIF HLE to cartridge IPL3" if ipl3 else "diagnostic application entry"
    mapping = None
    observed = {}
    if action != "analyze":
        compiler, spec = inputs(meta, original_gpu)
        spec["handoff"] = handoff
        spec["pif"] = profile
        if ipl3 and profile:
            # Standard cartridge boot input selected by IPL3 family. The CPU
            # executes the original checksum code and both comparisons.
            spec["boot_flag"] = {0x6170a4a1: 0x3f, 0x90bb6cb5: 0x3f, 0x98bc2c86: 0x91}.get(
                zlib.crc32(data[HEADER_SIZE:]))
        evidence = boot_path(spec) if ipl3 else cache_path(spec) / "fetch.json"
        if ipl3:
            observed = read_boot(evidence)
        if observed:
            spec["rsp"] = observed.get("rsp", {})
            spec["tasks"] = observed.get("tasks", [])
            spec["relocation"] = mapping = observed.get("relocation")
        if not ipl3 and evidence.exists():
            spec["fetch_page"] = json.loads(evidence.read_bytes())
            mapping = mapped_window(entry, len(data), spec["fetch_page"])
    blocks = discover(entry, data[HEADER_SIZE:] if ipl3 else data, mapping, ipl3=ipl3)
    application = None
    image = b""
    variants = []
    plans = {}
    info = summary(blocks)
    result = dict(sha256=meta["sha256"], game_code=meta["game_code"], revision=meta["revision"],
                  handoff=handoff, entry=hex(entry), load_bytes=len(data),
                  blocks=info["blocks"], mapped_words=info["mapped_words"])
    if ipl3:
        result["ipl3_sha256"] = hashlib.sha256(data[HEADER_SIZE:]).hexdigest()
        result["pif"] = profile
        if mapping and len(cart) >= 4:
            app = int(meta["entry_point"], 16)
            if app < mapping[0] + mapping[2]:
                raise ValueError("Overlapping application transfer")
            spec["roots"] = observed.get("roots", [])
            image, modules, variants, roots, linked = variant_images(
                app, cart, observed.get("modules", []), spec["roots"], observed.get("raw_modules", []))
            if variants or precompile_overlays:
                inventory = cartridge_index(meta, data, cart)
                if precompile_overlays:
                    if len(inventory) > 1024 or sum(item["text"] for item in inventory) > RAM_SIZE:
                        raise ValueError("Overlay inventory exceeds offline compilation budget")
                    spec["inventory"] = inventory
                    result["inventory_images"] = len(inventory)
                plans = linked_plans(cart, observed.get("modules", []), variants, inventory)
                result["linked_loads"] = len(plans)
                result["linked_units"] = len({p[-1] for p in plans.values()})
            if observed.get("cart_loads"):
                spec["cart_loads"] = observed["cart_loads"]
                variants.extend(cartridge_variants(app, len(image), cart, spec["cart_loads"]))
            spec["modules"] = modules
            spec["variants"] = [[a, len(t), h, summary(g), plans[a, h][-1] if (a, h) in plans else None]
                                for a, t, h, g in variants]
            result["modules"] = [hex(m[0]) for m in modules + spec["variants"]]
            spec["vectors"] = vector_stubs(app, image[:min(WINDOW, modules[0][0]-app)] if modules else image)
            spec["extra_words"] = observed.get("extra_words", 0)
            # Repeated indirect dispatch (including ERET to another thread)
            # can expose many independent entry points in the initial DMA.
            # Reuse the resident run inventory without marking any byte as
            # executed or bypassing the first live instruction check.
            if modules or (len(roots) >= 4 and not observed.get("app_page")):
                complete, words = resident_entries(app, image, modules)
                spec["module_words"] = words
                spec["extra_words"] = max(0, words-WORD_LIMIT)
                # Complete backing already covers every resident entry. A
                # newly observed callback must not reshape unchanged units.
                roots = []
                linked = sorted(set(complete))
            app_mapping = None
            if observed.get("app_page"):
                app_mapping = mapped_window(app, min(WINDOW, len(image)), observed["app_page"])
                spec["app_mapping"] = list(app_mapping)
                spec["mapped_roots"] = observed["mapped_roots"]
                if len(spec["mapped_roots"]) >= 4 and not modules:
                    # Enumerate the same resident runs at the verified virtual
                    # alias. Ordinary KSEG boot and vector roots remain live.
                    va, source, size = app_mapping
                    linked = sorted(set(linked).union(text_entries(va, image[source:source+size])))
                    spec["module_words"] = size//4
                    spec["extra_words"] = EXTRA_LIMIT
                else:
                    roots = roots + spec["mapped_roots"]
                if observed.get("pi_pages"):
                    spec["pi_pages"] = observed["pi_pages"]
            application = discover(app, image, app_mapping, roots=roots + spec["vectors"], modules=modules,
                                   extra_words=spec["extra_words"], overlay_targets=linked)
            spec["application"] = summary(application)
            result["application_words"] = spec["application"]["mapped_words"] + sum(
                v[3]["mapped_words"] for v in spec["variants"])
    if action == "analyze":
        result["analysis"] = info
        if ipl3:
            result["overlay_inventory"] = overlays.catalog(data + cart, decode_yaz0, overlay_text)
        return 0, result
    if play:
        from bootstrap_session import RECEIPT as session_receipt, identity as session_identity
        if not session_receipt.is_file() or json.loads(session_receipt.read_bytes()) != session_identity():
            raise ValueError("Build the locked SDL adapter with scripts/bootstrap_session.py")
        spec["session"] = session_identity()
        if achievements:
            spec["achievements"] = achievements_sdk()[2]
    if checkpoint:
        if not original_gpu or play or not ipl3:
            raise ValueError("Checkpoints require offline IPL3 and Original GPU")
        # Keep the initial discovery binary at the base evidence path.
        # There is no overlay boundary to restore before resident code loads.
        if observed.get("modules"):
            spec["checkpoint"] = checkpoint.build_inputs()
        else:
            checkpoint = None
    exe, reused = prepare(compiler, spec, entry, data, blocks, mapping, imem, cart, application, image,
                          variants, plans, staging=staging)
    if mapping and not ipl3:
        result["fetch_page"] = spec["fetch_page"]
    if ipl3:
        result["rsp_words"] = len(spec.get("rsp", {}))
        result["relocation"] = mapping
    result.update(preparation=exe.parent.name, reused=reused)
    if action == "prepare":
        return 0, result
    args = [exe]
    if play:
        args.append("--play-achievements" if achievements else "--play")
    if steps is not None:
        args.extend(["--steps", str(steps)])
    if save_scan:
        args.append("--vi-scan")
    timeout = (60 if original_gpu else 20) + (steps or 0) // 4_000_000
    media = b""
    if "sram_size" in spec or "eeprom_size" in spec:
        kind, suffix, fill = ("eeprom", ".eep", 255) if "eeprom_size" in spec else ("sram", ".sra", 0)
        size = spec[kind+"_size"]
        save = sram.SAVES / (meta["sha256"] + suffix)
        original = sram.read(save, size)
        media = original if original is not None else bytes([fill])*size
    payload = media + data + imem + cart
    if checkpoint:
        identity = {k: v for k, v in spec.items() if k not in ("variants", "roots", "application")}
        native = checkpoint.execute(args, payload, timeout, identity, final)
    else:
        native = subprocess.run(args, input=payload, stdout=subprocess.PIPE,
                                timeout=None if play else timeout, cwd=exe.parent)
    stop, pixels = session_output(native)
    result["execution"] = stop
    if media:
        updated = media
        if stop[kind+"_writes"]:
            updated, pixels = pixels[:size], pixels[size:]
        if len(updated) != size or hashlib.sha256(updated).hexdigest() != stop[kind+"_sha256"]:
            raise ValueError(f"{kind.upper()} transfer verification failed")
    if pixels and not save_scan:
        raise ValueError("Unexpected native output")
    # A stopped process can supply evidence for a later offline build. Never
    # compile inside a session or resume it with a modified dispatch table.
    learned = ipl3 and boot_evidence(stop, data, observed, application, len(image), cart, variants)
    if checkpoint and (final or not learned):
        checkpoint.confirm(native)
    if learned:
        write_boot(evidence, observed)
        result["new_mapping_for_next_preparation"] = True
    if (not ipl3 and not mapping and "fetch_page" in stop and
            0 <= int(stop["detail"], 16) - (entry - 0x80000000) < len(data)):
        mapped_window(entry, len(data), stop["fetch_page"])
        with tempfile.TemporaryDirectory(dir=CACHE) as tmp:
            staged = Path(tmp) / "fetch.json"
            staged.write_text(json.dumps(stop["fetch_page"]), encoding="ascii")
            staged.replace(evidence)
        result["new_mapping_for_next_preparation"] = True
    if save_scan and not result.get("new_mapping_for_next_preparation"):
        result["scanout"] = save_scanout(stop, pixels)
    # Diagnostic discovery passes leave personal saves alone. Interactive
    # sessions preserve completed guest writes even at an unsupported boundary.
    if publish_save and media and stop[kind+"_writes"] and (play or not result.get("new_mapping_for_next_preparation")):
        sram.save(save, original, updated, size)
    return native.returncode, result


def run_passes(action, path, *, ipl3=False, pif=None, passes=1, original_gpu=False, steps=None, save_scan=False,
               play=False, checkpoints=False, precompile_overlays=False, achievements=None, publish_save=True):
    if not 1 <= passes <= 64 or (passes != 1 and action != "run"):
        raise ValueError("Use --passes 1..64 with run only")
    if checkpoints and (play or not ipl3 or not original_gpu or passes < 2):
        raise ValueError("Use --checkpoints with offline run --ipl3 --original-gpu --passes 2..64")
    achievements = achievements_enabled(play, achievements)
    if achievements and passes != 1:
        raise ValueError("--achievements requires a single interactive pass")
    from contextlib import nullcontext
    with tempfile.TemporaryDirectory(dir=CACHE.parent) if checkpoints else nullcontext() as directory:
        checkpoint = None
        if checkpoints:
            from checkpoint import Checkpoint
            checkpoint = Checkpoint(Path(directory))
        for count in range(1, passes + 1):
            # Each new IPL3 mapping supersedes this pass's executable. Keep
            # verified units and existing cache hits, but publish only the
            # terminal build. Direct entry keeps fetch.json beside its binary.
            stage = ipl3 and not play and count < passes
            if stage:
                CACHE.mkdir(parents=True, exist_ok=True)
            with tempfile.TemporaryDirectory(dir=CACHE) if stage else nullcontext() as tmp:
                staging = Path(tmp) if tmp else None
                status, result = probe(action, path, ipl3=ipl3, pif=pif, original_gpu=original_gpu,
                                       steps=steps, save_scan=save_scan, play=play, checkpoint=checkpoint,
                                       final=count == passes, precompile_overlays=precompile_overlays, staging=staging,
                                       achievements=achievements, publish_save=publish_save)
                if not result.get("new_mapping_for_next_preparation"):
                    if staging and not result["reused"]:
                        name = result["preparation"]
                        publish_directory(staging/name, CACHE/name)
                    break
        if checkpoint:
            result["checkpoint_restores"] = checkpoint.restores
        if passes > 1:
            result["passes"] = count
    return status, result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("action", choices=["analyze", "prepare", "run"])
    parser.add_argument("rom", type=Path)
    parser.add_argument("--ipl3", action="store_true", help="start with the original IPL3 in SP DMEM")
    parser.add_argument("--pif", type=Path, help="use the verified IPL2 IMEM handoff from a local PIF dump")
    parser.add_argument("--passes", type=int, default=1, help="limit offline attempts after new evidence (1..64)")
    parser.add_argument("--original-gpu", action="store_true", help="enable verified paraLLEl-RDP on Windows x64")
    parser.add_argument("--steps", type=int, help="IPL3 instruction limit, 1 to 800000000 (default 80000000)")
    parser.add_argument("--save-scan", action="store_true", help="save the last verified VI scan under .local/aot")
    parser.add_argument("--checkpoints", action="store_true", help="test offline overlay restoration and compare against full boot")
    parser.add_argument("--achievements", action=argparse.BooleanOptionalAction,
                        help="enable RetroAchievements for --play (default with SDK, --no-achievements for offline play)")
    parser.add_argument("--play", action="store_true", help="open the approved SDL session until window close")
    parser.add_argument("--precompile-overlays", action="store_true", help="compile supported inventory images before their first guest load")
    args = parser.parse_args()
    try:
        status, result = run_passes(
            args.action, args.rom, ipl3=args.ipl3, pif=args.pif, passes=args.passes, original_gpu=args.original_gpu,
            steps=args.steps, save_scan=args.save_scan, play=args.play, checkpoints=args.checkpoints,
            precompile_overlays=args.precompile_overlays, achievements=args.achievements)
        print(json.dumps(result, sort_keys=True))
        return status
    except (OSError, ValueError, KeyError, subprocess.SubprocessError) as error:
        print(f"n64-native: {error}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
