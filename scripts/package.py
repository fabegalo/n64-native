"""Produce and independently read back one native Release archive."""
import hashlib
import io
import json
import os
from pathlib import Path
import re
import stat
import struct
import subprocess
import sys
import tarfile
import tempfile
import urllib.request
import zipfile

from bootstrap_aot import validate_sources
from compute_version import ROOT, current, git

PLATFORMS = tuple(f"{os_name}-{cpu}" for os_name in ("windows", "linux", "macos") for cpu in ("x64", "arm64"))
LEGAL = ("LICENSE", "THIRD_PARTY_NOTICES.md", "deps.lock.json")
PACKAGES = ROOT / ".local/packages"
BUILD = ROOT / ".local/build/release"
REPOSITORY = "fabegalo/n64-native"
LAUNCHER = "n64-launcher.exe"
SDK = ("sdk/native_achievements.hpp", "sdk/NativeAchievements.lib", "sdk/content.lib",
       "LICENSE-rcheevos.txt", "LICENSE-native-achievements.txt")
# Only preparation sources belong here. Never walk user directories or a build tree.
CLIENT = ("CMakeLists.txt", "CMakePresets.json", "cmake/renderer.cmake", "scripts/devshell.cmd",
          "src/content/sha256.hpp", "src/runtime/machine.cpp", "src/runtime/original_gpu.cpp", "src/runtime/probe.cpp",
          "patches/granite-memory-type.patch", "patches/n64recomp-msvc-multiply.patch",
          "patches/parallel-rdp-rdram-access.patch",
          *(f"scripts/{name}.py" for name in ("aot", "bootstrap_aot", "bootstrap_gpu", "bootstrap_session",
                                              "client", "checkpoint", "emit", "mips", "overlays", "rsp", "sram")),
          *(f"src/runtime/{name}.hpp" for name in ("achievements", "checkpoint", "host", "linked", "machine",
                                                    "memory", "original_gpu", "rdp_journal", "rdp_queue",
                                                    "rdram", "rsp", "rsp_multiply", "sdl_session", "si")))


def require(condition, message):
    if not condition:
        raise ValueError(message)


def digest(data):
    return hashlib.sha256(data).hexdigest()


def validate_lock(online=False):
    lock = json.loads((ROOT / "deps.lock.json").read_bytes())
    validate_sources(lock["n64recomp_sources"])
    require(lock["schema_version"] == 1 and lock["dependencies"] == [] and lock["patches"] == [],
            "Unreviewed runtime dependency or patch")
    registered = {ROOT/"patches"/".gitattributes"}
    for source in lock["n64recomp_sources"] + lock["original_gpu_sources"]:
        for patch in source.get("patches", []):
            path = ROOT/patch["path"]
            require(path.parent == ROOT/"patches" and path.suffix == ".patch" and path not in registered
                    and not path.is_symlink() and path.is_file() and digest(path.read_bytes()) == patch["sha256"],
                    "Invalid source patch")
            registered.add(path)
    for folder, allowed in (("external", {ROOT/"external"/".gitignore"}), ("patches", registered)):
        require(set((ROOT / folder).iterdir()) == allowed,
                "Unregistered third-party code or patches")
    require("BSD-3-Clause" in (ROOT / "THIRD_PARTY_NOTICES.md").read_text("utf-8") and
            "Redistribution and use" in (ROOT / "LICENSE").read_text("utf-8"), "Missing license notices")
    workflow = (ROOT / ".github/workflows/ci.yml").read_text("utf-8")
    for spec in lock["achievements"].values():
        require(re.fullmatch("[a-f0-9]{40}", spec["commit"]) and re.fullmatch("[a-f0-9]{64}", spec["license_sha256"])
                and f"repository: {spec['project']}\n          ref: {spec['commit']}\n" in workflow,
                "Achievement dependency pin mismatch")
    uses = set(re.findall(r"uses:\s+(\S+)", workflow))
    actions = lock["actions"]
    require(set(actions) == {"actions/checkout", "actions/upload-artifact", "actions/download-artifact"}
            and uses == {name + "@" + spec["commit"] for name, spec in actions.items()}, "Action lock mismatch")
    for name, spec in actions.items():
        require(spec["license"] == "MIT" and re.fullmatch(r"[a-f0-9]{40}", spec["commit"])
                and re.fullmatch(r"[a-f0-9]{64}", spec["action_yml_sha256"])
                and re.fullmatch(r"v\d+\.\d+\.\d+", spec["version"]), "Invalid action metadata")
        if online:
            base = f"https://raw.githubusercontent.com/{name}/{spec['commit']}"
            with urllib.request.urlopen(base + "/action.yml", timeout=30) as stream:
                require(digest(stream.read()) == spec["action_yml_sha256"], "Action manifest hash mismatch")
            with urllib.request.urlopen(base + "/LICENSE", timeout=30) as stream:
                require(b"MIT License" in stream.read(), "Action license changed")


def identity():
    sha = git("rev-parse", "HEAD")
    env = os.environ
    require(sha == env.get("GITHUB_SHA", sha), "Unexpected checkout")
    require(not git("status", "--porcelain"), "Packaging requires a clean checkout")
    return dict(version=current(), commit=sha, repository=env.get("GITHUB_REPOSITORY", REPOSITORY),
                ref=env.get("GITHUB_REF", "local"), event=env.get("GITHUB_EVENT_NAME", "local"),
                run=env.get("GITHUB_RUN_ID", "local"), attempt=env.get("GITHUB_RUN_ATTEMPT", "local"),
                workflow=env.get("GITHUB_WORKFLOW_REF", "local"))


def executable(platform):
    return "n64-native.exe" if platform.startswith("windows-") else "n64-native"


def archive_name(version, platform):
    require(platform in PLATFORMS, "Unrecognized platform")
    ext = ".tar.gz" if platform.startswith("linux-") else ".zip"
    return f"n64-native-{version}-{platform}{ext}"


def check_machine(data, platform):
    require(platform in PLATFORMS and len(data) >= 64, "Invalid executable")
    arm = platform.endswith("arm64")
    if platform.startswith("windows-"):
        offset = struct.unpack_from("<I", data, 60)[0]
        valid = (data[:2] == b"MZ" and data[offset:offset+4] == b"PE\0\0" and offset + 26 <= len(data)
                 and struct.unpack_from("<H", data, offset+4)[0] == (0xaa64 if arm else 0x8664)
                 and data[offset+24:offset+26] == b"\x0b\x02")
    elif platform.startswith("linux-"):
        valid = data[:6] == b"\x7fELF\x02\x01" and struct.unpack_from("<H", data, 18)[0] == (183 if arm else 62)
    else:
        valid = data[:4] == b"\xcf\xfa\xed\xfe" and struct.unpack_from("<I", data, 4)[0] == (0x100000c if arm else 0x1000007)
    require(valid, f"Executable does not match {platform}")


def libraries(path, platform):
    if platform.startswith("windows-"):
        lines = subprocess.check_output(["dumpbin", "/dependents", path]).decode(errors="replace")
        libs = re.findall(r"^\s*([-\w.]+\.dll)\s*$", lines.lower(), re.M)
        allowed = {"kernel32.dll", "advapi32.dll", "bcrypt.dll", "user32.dll"}
        if Path(path).name == LAUNCHER:
            allowed.update({"gdiplus.dll", "comdlg32.dll", "shell32.dll", "ole32.dll", "comctl32.dll",
                            "dwmapi.dll", "gdi32.dll"})
        else:
            allowed.update({"winhttp.dll", "credui.dll"})
            require({"winhttp.dll", "credui.dll"} <= set(libs), "CLI missing achievement support")
        valid = all(x in allowed or x.startswith("api-ms-win-") for x in libs)
    elif platform.startswith("linux-"):
        lines = subprocess.check_output(["readelf", "-d", path], env=dict(os.environ, LC_ALL="C")).decode()
        libs = re.findall(r"NEEDED.*?\[(.*?)\]", lines)
        loader = "ld-linux-aarch64.so.1" if platform == "linux-arm64" else "ld-linux-x86-64.so.2"
        valid = all(x == loader or re.fullmatch(r"lib(stdc\+\+|gcc_s|m|c|pthread|atomic)\.so\.[0-9]+", x)
                    for x in libs)
    else:
        lines = subprocess.check_output(["otool", "-L", path]).decode()
        libs = [line.split()[0] for line in lines.splitlines()[1:]]
        valid = all(x.startswith(("/usr/lib/", "/System/Library/")) for x in libs)
    require(libs and valid, f"Review linked dependencies: {libs}")
    return sorted(libs)


def write_archive(path, files, exe):
    if path.suffix == ".zip":
        with zipfile.ZipFile(path, "w") as archive:
            for name, data in files.items():
                item = zipfile.ZipInfo(name)
                item.create_system = 3
                item.external_attr = (stat.S_IFREG | (0o755 if name in (exe, LAUNCHER) else 0o644)) << 16
                archive.writestr(item, data, compress_type=zipfile.ZIP_DEFLATED)
    else:
        with tarfile.open(path, "w:gz") as archive:
            for name, data in files.items():
                item = tarfile.TarInfo(name)
                item.size = len(data)
                item.mode = 0o755 if name in (exe, LAUNCHER) else 0o644
                archive.addfile(item, io.BytesIO(data))
    path.with_name(path.name + ".sha256").write_bytes(f"{digest(path.read_bytes())}  {path.name}\n".encode())


def achievement_pins():
    return json.loads((ROOT / "deps.lock.json").read_bytes())["achievements"]


def verify_windows(files, platform):
    check_machine(files[LAUNCHER], platform)
    pins = achievement_pins()
    for key, filename in (("adapter", "LICENSE-native-achievements.txt"), ("rcheevos", "LICENSE-rcheevos.txt")):
        require(digest(files[filename].replace(b"\r\n", b"\n")) == pins[key]["license_sha256"], "Wrong SDK license")
    require(digest(files["sdk/native_achievements.hpp"].replace(b"\r\n", b"\n")) == pins["adapter"]["header_sha256"],
            "Unexpected SDK interface")
    for lib in ("sdk/NativeAchievements.lib", "sdk/content.lib"):
        require(files[lib].startswith(b"!<arch>\n"), "Invalid client static library")
    for name in CLIENT:
        require(files[name] == (ROOT / name).read_bytes(), f"Wrong client input {name}")


def verify(path, platform, source):
    require(path.name == archive_name(source["version"], platform), "Wrong archive name")
    checksum = path.with_name(path.name + ".sha256").read_bytes()
    require(checksum == f"{digest(path.read_bytes())}  {path.name}\n".encode(), "Archive checksum mismatch")
    exe = executable(platform)
    expected = {*LEGAL, exe, "package.json"}
    if platform.startswith("windows-"):
        expected.update({LAUNCHER, *SDK, *CLIENT})
    files = {}

    def member(name, size, mode):
        require(name in expected and name not in files and 0 < size <= 32 * 1024**2, "Unexpected archive member")
        require(mode == (0o755 if name in (exe, LAUNCHER) else 0o644), "Incorrect file permissions")

    if path.suffix == ".zip":
        with zipfile.ZipFile(path) as archive:
            for item in archive.infolist():
                mode = item.external_attr >> 16
                require(stat.S_ISREG(mode), "Invalid ZIP entry")
                member(item.filename, item.file_size, stat.S_IMODE(mode))
                files[item.filename] = archive.read(item)
    else:
        with tarfile.open(path, "r:gz") as archive:
            for item in archive:
                require(item.isreg(), "Invalid TAR entry")
                member(item.name, item.size, item.mode)
                files[item.name] = archive.extractfile(item).read()
    require(files.keys() == expected, "Incomplete archive")
    metadata = json.loads(files["package.json"])
    require(metadata["source"] == source and metadata["platform"] == platform, "Wrong provenance")
    require(metadata["sha256"] == {k: digest(v) for k, v in files.items() if k != "package.json"},
            "Payload hash mismatch")
    require(metadata["libraries"] and metadata["compiler"] and metadata["cmake"] and metadata["ninja"]
            and metadata["configuration"] == "Release", "Incomplete build provenance")
    for name in LEGAL:
        require(files[name] == (ROOT / name).read_bytes(), f"Wrong {name}")
    if platform.startswith("windows-"):
        require(metadata.get("launcher_libraries") and {"winhttp.dll", "credui.dll"} <= set(metadata["libraries"]),
                "Missing Windows client dependencies")
        verify_windows(files, platform)
    check_machine(files[exe], platform)
    return files


def package(platform):
    validate_lock()
    source = identity()
    version = source["version"]
    name = archive_name(version, platform)
    exe = executable(platform)
    compiler, cmake, config, built = (BUILD / "toolchain.txt").read_text().splitlines()
    require(config == "Release" and built == version, "Reconfigure the Release preset for this version")
    PACKAGES.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=PACKAGES) as temp:
        stage = Path(temp) / "stage"
        subprocess.run(["cmake", "--install", BUILD, "--prefix", stage], check=True)
        windows = platform.startswith("windows-")
        expected = {*LEGAL, exe}
        if windows:
            expected.update({LAUNCHER, *SDK})
        files = {p.relative_to(stage).as_posix(): p.read_bytes() for p in sorted(stage.rglob("*")) if p.is_file()}
        require(files.keys() == expected, "Unexpected installation contents")
        if windows:
            files.update({name: (ROOT / name).read_bytes() for name in CLIENT})
        metadata = dict(source=source, platform=platform, compiler=compiler, cmake=cmake, configuration=config,
                        ninja=subprocess.check_output(["ninja", "--version"], text=True).strip(),
                        libraries=libraries(stage / exe, platform), sha256={k: digest(v) for k, v in files.items()})
        if windows:
            metadata["launcher_libraries"] = libraries(stage / LAUNCHER, platform)
        files["package.json"] = (json.dumps(metadata, sort_keys=True, indent=2) + "\n").encode()
        path = Path(temp) / name
        write_archive(path, files, exe)
        payload = verify(path, platform, source)
        clean = Path(temp) / "clean install"
        clean.mkdir()
        for filename, data in payload.items():
            (clean / filename).parent.mkdir(parents=True, exist_ok=True)
            (clean / filename).write_bytes(data)
        (clean / exe).chmod(0o755)
        subprocess.run([sys.executable, ROOT / "tests/content.py", clean / exe, version], cwd=clean,
                       check=True, timeout=60)
        if windows:
            require(b"achievements" in subprocess.check_output([clean / exe, "--help"], cwd=clean, timeout=10),
                    "Client has no account command")
            subprocess.run([clean / LAUNCHER, "--self-test"], cwd=clean, check=True, timeout=20)
            subprocess.run([sys.executable, "-I", ROOT / "tests/installed_client.py", clean],
                           cwd=clean, check=True, timeout=90)
        for asset in (name, name + ".sha256"):
            (Path(temp) / asset).replace(PACKAGES / asset)
    print(f"Verified {name} from {source['commit']}")


if __name__ == "__main__":
    package(sys.argv[1])
