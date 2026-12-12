"""Build the locked, optional Original GPU library for local AOT diagnostics."""
import itertools
import json
import re
import shutil
import subprocess
import tempfile
from pathlib import Path

from bootstrap_aot import LOCK, ROOT, TOOLS, materialize, sha

GPU = TOOLS / "gpu"
BUILD = ROOT / ".local/build/release"
LIB = BUILD / "n64-rdp.lib"
RECEIPT = GPU / "renderer.json"
PROJECTS = {"Themaister/parallel-rdp": "MIT", "Themaister/Granite": "MIT", "zeux/volk": "MIT",
            "KhronosGroup/Vulkan-Headers": "Apache-2.0", "KhronosGroup/SPIRV-Cross": "Apache-2.0"}


def needed(path):
    if path.name.startswith("LICENSE") or path.parts[0] == "LICENSES":
        return True
    if path.parent.as_posix() in ("parallel-rdp/shaders", "parallel-rdp"):
        return True
    if path.as_posix() == "assets/shaders/inc/debug_channel.h":
        return True
    return path.parent.as_posix() in (".", "util", "vulkan", "vulkan/texture",
                                     "include/vulkan", "include/vk_video") and path.suffix in (
                                         ".c", ".cpp", ".h", ".hpp")


def shaders(glslc):
    # Compile upstream's permutation manifest. Granite reflects the selected
    # SPIR-V at device creation via its SPIRV-Cross path.
    base = GPU / "parallel-rdp/parallel-rdp/shaders"
    desc = json.loads((base / "slangmosh.json").read_bytes())
    fields, init = [], []
    for shader in desc["shaders"]:
        name = shader["name"]
        compute = shader.get("compute", False)
        variants = shader.get("variants", [])
        extents = [range(v["count"]) for v in variants]
        shape = "".join(f'[{v["count"]}]' for v in variants if not v.get("resolve"))
        fields.append(f'    {"Program" if compute else "Shader"} {name}{shape}{{}};')
        for values in itertools.product(*extents):
            suffix, tests, defines = "", [], []
            for variant, value in zip(variants, values):
                define = variant["define"]
                defines.append(f"-D{define}={value}")
                if variant.get("resolve"):
                    tests.append(f'resolver("{name}", "{define}") == {value}')
                else:
                    suffix += f"[{value}]"
            cmd = [glslc, "-O", "--target-env=vulkan1.1", "-mfmt=c",
                   "-I", GPU / "Granite/assets/shaders/inc", *defines, base / shader["path"], "-o", "-"]
            data = subprocess.check_output(cmd, timeout=60, text=True)
            init.append(("if (" + " && ".join(tests) + ") " if tests else "") + "{")
            init.append(f"static constexpr uint32_t code[] = {data.strip()};")
            method = "request_program" if compute else "request_shader"
            init.append(f"{name}{suffix} = device.{method}(code, sizeof(code));")
            init.append("}")
        for values in itertools.product(*(r for r, v in zip(extents, variants) if not v.get("resolve"))):
            index = "".join(f"[{v}]" for v in values)
            init.append(f'if (!{name}{index}) throw std::runtime_error("Missing shader {name}");')
    return "\n".join(["#pragma once", "#include <stdexcept>", "namespace RDP {",
                      "template<class Program, class Shader> struct Shaders {", *fields,
                      "template<class Device, class Layout, class Resolver>",
                      "Shaders(Device &device, Layout &, const Resolver &resolver) {", *init, "}", "};", "}"])


def identity():
    files = ["deps.lock.json", "CMakeLists.txt", "scripts/bootstrap_gpu.py", "scripts/bootstrap_aot.py",
             "src/runtime/original_gpu.cpp", "src/runtime/original_gpu.hpp", "src/runtime/memory.hpp"]
    return dict(inputs={p: sha(ROOT / p) for p in files}, library=sha(LIB), shaders=sha(GPU / "shaders/slangmosh.hpp"))


def main():
    lock = json.loads(LOCK.read_bytes())
    glslc = shutil.which("glslc.exe")
    if not glslc or sha(Path(glslc)) != lock["original_gpu_glslc"]["windows-x64"]:
        raise ValueError("Expected the locked Windows x64 glslc from Vulkan SDK 1.4.363.0")
    sources = lock["original_gpu_sources"]
    if [s["project"] for s in sources] != list(PROJECTS):
        raise ValueError("Unexpected Original GPU source set")
    for spec in sources:
        if (spec["license"] != PROJECTS[spec["project"]] or spec["license_file"] not in ("LICENSE", "LICENSE.md")
                or not re.fullmatch("[0-9a-f]{40}", spec["commit"])
                or not all(re.fullmatch("[0-9a-f]{64}", spec[k]) for k in ("sha256", "license_sha256"))):
            raise ValueError("Invalid Original GPU lock")
        materialize(spec, GPU / spec["project"].split("/")[1], needed)
    header = GPU / "shaders/slangmosh.hpp"
    header.parent.mkdir(exist_ok=True)
    data = shaders(glslc).encode("ascii")
    if not header.exists() or header.read_bytes() != data:
        with tempfile.TemporaryDirectory(dir=GPU) as temp:
            staged = Path(temp) / header.name
            staged.write_bytes(data)
            staged.replace(header)
    subprocess.run(["cmake", "--preset", "release"], cwd=ROOT, check=True, timeout=120)
    subprocess.run(["cmake", "--build", "--preset", "release", "--target", "n64-rdp", "--parallel", "4"],
                   cwd=ROOT, check=True, timeout=600)
    RECEIPT.write_text(json.dumps(identity(), sort_keys=True), encoding="ascii")
    print(f"Verified Original GPU library {LIB}")


if __name__ == "__main__":
    main()
