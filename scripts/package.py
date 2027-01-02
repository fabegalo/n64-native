"""Produce and independently read back one native Release archive."""
import configparser
import hashlib
import io
import json
import os
from pathlib import Path
import re
import shutil
import stat
import struct
import subprocess
import sys
import tarfile
import tempfile
import urllib.request
import zipfile
import zlib

from bootstrap_aot import validate_sources
from bootstrap_cmake import VERSION as CMAKE_VERSION, ensure_cmake
from compute_version import ROOT, current, git

PLATFORMS = tuple(f"{os_name}-{cpu}" for os_name in ("windows", "linux", "macos") for cpu in ("x64", "arm64"))
LEGAL = ("LICENSE", "THIRD_PARTY_NOTICES.md", "deps.lock.json")
PACKAGES = ROOT / ".local/packages"
BUILD = ROOT / ".local/build/release"
REPOSITORY = "fabegalo/n64-native"
LAUNCHER = "n64-launcher.exe"
# The Qt launcher's own installed files; package() deploys its Qt and C++ runtime next to it.
LAUNCHER_FILES = ("launcher/probe.py",)
# Members windeployqt and the redistributable C++ runtime may add. Their exact set depends on
# the Qt kit, so the archive check accepts only these shapes and requires the core below.
QT_RUNTIME = re.compile(r"Qt6\w+\.dll|(msvcp140|vcruntime140|concrt140|vccorlib140)(_\w+)?\.dll"
                        r"|(generic|iconengines|imageformats|networkinformation|platforminputcontexts|platforms"
                        r"|qmltooling|styles|tls)/[\w.-]+\.dll|qml/[\w.+@/-]+|licenses/(Qt/[\w.+/-]+|Microsoft/Redist\.txt)")
QT_CORE = ("Qt6Network.dll", "tls/qschannelbackend.dll",
           "Qt6Core.dll", "Qt6Gui.dll", "Qt6Qml.dll", "Qt6Quick.dll", "Qt6QuickControls2.dll", "Qt6Svg.dll",
           "imageformats/qwebp.dll", "platforms/qwindows.dll", "platforms/qoffscreen.dll", "msvcp140.dll", "vcruntime140.dll",
           "licenses/Qt/SOURCES.txt", "licenses/Microsoft/Redist.txt")
QT_CACHE = ROOT / ".local/qt/sources"
SDK = ("sdk/native_achievements.hpp", "sdk/NativeAchievements.lib", "sdk/content.lib",
       "LICENSE-rcheevos.txt", "LICENSE-native-achievements.txt")
# Only preparation sources belong here. Never walk user directories or a build tree.
CLIENT = ("scripts/prepare_windows.py", "scripts/client_tools.py", "scripts/rdp/slangmosh.hpp.zlib",
          "scripts/rdp/LICENSE", "CMakeLists.txt", "CMakePresets.json", "cmake/renderer.cmake", "scripts/devshell.cmd",
          "src/content/sha256.hpp", "src/runtime/machine.cpp", "src/runtime/original_gpu.cpp", "src/runtime/probe.cpp",
          "patches/granite-memory-type.patch", "patches/n64recomp-msvc-multiply.patch",
          "patches/parallel-rdp-rdram-access.patch",
          *(f"scripts/{name}.py" for name in ("aot", "bootstrap_aot", "bootstrap_cmake",
                                              "bootstrap_gpu", "bootstrap_llvm", "bootstrap_session",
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
    cmake = lock["cmake"]
    require(cmake["license"] == "BSD-3-Clause" and re.fullmatch(r"\d+\.\d+\.\d+", cmake["version"])
            and set(cmake["sha256"]) == {"windows-x86_64.zip", "windows-arm64.zip", "linux-x86_64.tar.gz",
                                         "linux-aarch64.tar.gz", "macos-universal.tar.gz"}
            and all(re.fullmatch("[a-f0-9]{64}", value) for value in cmake["sha256"].values()),
            "Invalid CMake pins")
    llvm = lock["llvm"]
    require(llvm["license"] == "Apache-2.0 WITH LLVM-exception" and set(llvm["hosts"]) == {"windows-x64", "windows-arm64"}
            and f"llvm-{llvm['version']}-windows-" in (ROOT / "scripts/devshell.cmd").read_text("utf-8")
            and all(spec["url"].startswith("https://github.com/llvm/llvm-project/releases/download/")
                    and re.fullmatch("[a-f0-9]{64}", spec["sha256"]) for spec in llvm["hosts"].values())
            and set(llvm["hosts"]["windows-x64"]["tools"]) == set(llvm["tools"]), "Invalid LLVM pins")
    qt = lock["launcher_qt"]
    archives = [spec for kit in qt["kits"].values() for spec in kit.values()]
    version = qt["version"]
    modules = {"qtbase", "qtdeclarative", "qtsvg", "qtimageformats"}
    kits = {"windows-x64", "windows-arm64", "linux-x64", "linux-arm64", "macos"}
    require(qt["license"] == "LGPL-3.0-only" and set(qt["kits"]) == kits
            and set(qt["sources"]) == modules
            and all(set(kit) == modules | ({"icu"} if name.startswith("linux-") else set())
                    for name, kit in qt["kits"].items())
            and all(spec["url"].endswith(f"/{module}-everywhere-src-{version}.tar.xz")
                    for module, spec in qt["sources"].items())
            and all(spec["size"] > 0 and f"/{version}-" in spec["url"] for spec in archives)
            and all(spec["url"].startswith("https://download.qt.io/") and re.fullmatch("[a-f0-9]{64}", spec["sha256"])
                    for spec in archives + list(qt["sources"].values())), "Invalid Qt pins")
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
            # Qt and the C++ runtime travel in the package; the rest comes from Windows.
            allowed.update({"shell32.dll", "ole32.dll", "gdi32.dll", "winhttp.dll"})
            require("winhttp.dll" in libs, "Launcher missing achievement support")
            require("qt6core.dll" in libs, "Launcher does not link Qt")
            packaged = re.compile(r"qt6\w+\.dll|(msvcp140|vcruntime140)(_\w+)?\.dll")
        else:
            allowed.update({"winhttp.dll", "credui.dll"})
            require({"winhttp.dll", "credui.dll"} <= set(libs), "CLI missing achievement support")
            packaged = re.compile("(?!)")
        valid = all(x in allowed or x.startswith("api-ms-win-") or packaged.fullmatch(x) for x in libs)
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
    for key, data in client_runtime(platform).items():
        require(files[key] == data, "Unexpected embedded Python payload")
    lock = json.loads(files["deps.lock.json"])
    require(digest(zlib.decompress(files["scripts/rdp/slangmosh.hpp.zlib"]))
            == lock["original_gpu_shader_header_sha256"], "Mismatched GPU shader payload")
    require(digest(files["scripts/rdp/LICENSE"].replace(b"\r\n", b"\n"))
            == lock["original_gpu_sources"][0]["license_sha256"], "Mismatched GPU shader license")
    pins = achievement_pins()
    for key, filename in (("adapter", "LICENSE-native-achievements.txt"), ("rcheevos", "LICENSE-rcheevos.txt")):
        require(digest(files[filename].replace(b"\r\n", b"\n")) == pins[key]["license_sha256"], "Wrong SDK license")
    require(digest(files["sdk/native_achievements.hpp"].replace(b"\r\n", b"\n")) == pins["adapter"]["header_sha256"],
            "Unexpected SDK interface")
    for lib in ("sdk/NativeAchievements.lib", "sdk/content.lib"):
        require(files[lib].startswith(b"!<arch>\n"), "Invalid client static library")
    for name in CLIENT + LAUNCHER_FILES:
        require(files[name] == (ROOT / name).read_bytes(), f"Wrong client input {name}")
    require(all(name in files for name in QT_CORE), "Incomplete Qt runtime")
    check_machine(files["Qt6Core.dll"], platform)
    sources = files["licenses/Qt/SOURCES.txt"].decode("utf-8")
    pins = json.loads((ROOT / "deps.lock.json").read_bytes())["launcher_qt"]["sources"]
    require(all(spec["sha256"] in sources and spec["url"] in sources for spec in pins.values()),
            "Qt source offer does not match the lock")


def verify(path, platform, source):
    require(path.name == archive_name(source["version"], platform), "Wrong archive name")
    checksum = path.with_name(path.name + ".sha256").read_bytes()
    require(checksum == f"{digest(path.read_bytes())}  {path.name}\n".encode(), "Archive checksum mismatch")
    exe = executable(platform)
    expected = {*LEGAL, exe, "package.json"}
    windows = platform.startswith("windows-")
    if windows:
        expected.update({LAUNCHER, *SDK, *CLIENT, *LAUNCHER_FILES, *client_runtime(platform)})
    files = {}

    def member(name, size, mode):
        runtime = windows and ".." not in name.split("/") and QT_RUNTIME.fullmatch(name)
        require((name in expected or runtime) and name not in files and 0 < size <= 32 * 1024**2,
                "Unexpected archive member")
        expected.add(name)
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
    require(metadata["libraries"] and metadata["compiler"] and metadata["cmake"] == CMAKE_VERSION and metadata["ninja"]
            and metadata["configuration"] == "Release", "Incomplete build provenance")
    for name in LEGAL:
        require(files[name] == (ROOT / name).read_bytes(), f"Wrong {name}")
    if platform.startswith("windows-"):
        require("winhttp.dll" in metadata.get("launcher_libraries", ()) and {"winhttp.dll", "credui.dll"} <= set(metadata["libraries"]),
                "Missing Windows client dependencies")
        require(metadata.get("qt") == json.loads(files["deps.lock.json"])["launcher_qt"]["version"],
                "Wrong Qt version in package metadata")
        verify_windows(files, platform)
    check_machine(files[exe], platform)
    return files


def cache_values():
    values = {}
    for line in (BUILD / "CMakeCache.txt").read_text("utf-8", "replace").splitlines():
        match = re.match(r"([\w-]+):[A-Z]+=(.*)", line)
        if match:
            values[match[1]] = match[2]
    return values


def cached(spec):
    """A pinned Qt source archive, downloaded once and always SHA-256 verified."""
    path = QT_CACHE / spec["url"].rsplit("/", 1)[1]
    if not path.is_file() or digest(path.read_bytes()) != spec["sha256"]:
        QT_CACHE.mkdir(parents=True, exist_ok=True)
        partial = path.with_name(path.name + ".part")
        with urllib.request.urlopen(spec["url"], timeout=120) as response, partial.open("wb") as stream:
            shutil.copyfileobj(response, stream, 1 << 20)
        require(digest(partial.read_bytes()) == spec["sha256"], f"Tool archive does not match its pin: {path.name}")
        partial.replace(path)
    return path


def client_runtime(platform):
    lock = json.loads((ROOT / "deps.lock.json").read_bytes())
    pins = lock["client_tools"]["python"][platform]
    require(pins["url"].startswith("https://www.python.org/ftp/python/"), "Invalid Python source")
    files = {}
    with zipfile.ZipFile(cached(pins)) as archive:
        for name in archive.namelist():
            require(name and "/" not in name and "\\" not in name and ":" not in name
                    and name not in (".", ".."), "Invalid embedded Python path")
            if platform == "windows-arm64" and name == "vcruntime140_1.dll":
                continue
            data = archive.read(name)
            if name.endswith("._pth"):
                data = data.rstrip() + b"\n../../scripts\n"
            files["tools/python/" + name] = data
    check_machine(files["tools/python/python.exe"], platform)
    require(files["tools/python/LICENSE.txt"], "Missing Python license")
    return files


def qt_licenses(stage):
    """LGPL-3.0 terms, third-party attributions and the corresponding source offer of the shipped Qt."""
    pins = json.loads((ROOT / "deps.lock.json").read_bytes())["launcher_qt"]
    lines = [f"Qt {pins['version']} is used under the LGPL-3.0, dynamically linked and replaceable.",
             "Complete corresponding sources (SHA-256 verified when this package was built):", ""]
    for module, spec in pins["sources"].items():
        target = stage / "licenses/Qt" / module
        attributions = []
        with tarfile.open(cached(spec)) as archive:
            for item in archive:
                parts = Path(item.name).parts[1:]
                if not item.isfile() or ".." in parts:
                    continue
                if len(parts) == 2 and parts[0] == "LICENSES":
                    target.mkdir(parents=True, exist_ok=True)
                    (target / parts[1]).write_bytes(archive.extractfile(item).read())
                elif parts[-1] == "qt_attribution.json":
                    attributions.append(f"== {'/'.join(parts)} ==\n" + archive.extractfile(item).read().decode("utf-8"))
        if attributions:
            target.mkdir(parents=True, exist_ok=True)
            (target / "ATTRIBUTIONS.txt").write_text("\n".join(sorted(attributions)), encoding="utf-8", newline="\n")
        lines.append(f"{spec['url']}\n  sha256 {spec['sha256']}")
    (stage / "licenses/Qt/SOURCES.txt").write_text("\n".join(lines) + "\n", encoding="utf-8", newline="\n")
    return pins["version"]


def deploy_qt(stage, platform):
    """Qt runtime (windeployqt), the redistributable C++ runtime and their license texts."""
    values = cache_values()
    require(values.get("N64_LAUNCHER") == "ON" and values.get("Qt6_DIR"), "Configure the Release preset with -DN64_LAUNCHER=ON")
    qt = Path(values["Qt6_DIR"]).parents[2]
    host = Path(values.get("QT_HOST_PATH") or qt)
    arguments = []
    with tempfile.TemporaryDirectory() as directory:
        if values.get("QT_HOST_PATH"):
            # Cross-compiled Qt (ARM64): the x64 host tool reads the target prefix through qtpaths.
            conf = configparser.ConfigParser()
            conf.optionxform = str
            conf.read(qt / "bin/target_qt.conf")
            if not conf.has_section("Paths"):
                conf.add_section("Paths")
            conf["Paths"]["Prefix"] = qt.as_posix()
            conf["Paths"]["HostPrefix"] = host.as_posix()
            with (Path(directory) / "target_qt.conf").open("w", encoding="utf-8") as stream:
                conf.write(stream, space_around_delimiters=False)
            wrapper = Path(directory) / "qtpaths.cmd"
            wrapper.write_text(f'@echo off\n"{host / "bin/qtpaths.exe"}" -qtconf "{Path(directory) / "target_qt.conf"}" %*\n')
            arguments = ["--qtpaths", str(wrapper)]
        subprocess.run([host / "bin/windeployqt.exe", *arguments, "--release", "--no-translations",
                        "--no-system-d3d-compiler", "--no-system-dxc-compiler", "--no-opengl-sw", "--no-compiler-runtime",
                        "--include-plugins", "qoffscreen", "--qmldir", ROOT / "launcher/qml", "--dir", stage,
                        stage / LAUNCHER], check=True, stdout=subprocess.DEVNULL)
    architecture = "arm64" if platform.endswith("arm64") else "x64"
    vswhere = Path(os.environ.get("ProgramFiles(x86)", r"C:\Program Files (x86)")) / "Microsoft Visual Studio/Installer/vswhere.exe"
    install = Path(os.environ.get("VSINSTALLDIR") or subprocess.check_output(
        [vswhere, "-latest", "-products", "*", "-property", "installationPath"], text=True).splitlines()[0].strip())
    crts = sorted((install / "VC/Redist/MSVC").glob(f"*/{architecture}/Microsoft.VC*.CRT"))
    require(crts, "Microsoft C++ redistributable runtime not found")
    for dll in crts[-1].glob("*.dll"):
        shutil.copy2(dll, stage / dll.name.lower())
    redist = sorted(install.glob("Licenses/*/Redist.txt")) or sorted(
        r for path in subprocess.check_output([vswhere, "-products", "*", "-property", "installationPath"],
                                              text=True).splitlines() for r in Path(path.strip()).glob("Licenses/*/Redist.txt"))
    require(redist, "Microsoft redistribution terms not found")
    (stage / "licenses/Microsoft").mkdir(parents=True, exist_ok=True)
    shutil.copy2(redist[0], stage / "licenses/Microsoft/Redist.txt")
    return qt_licenses(stage)


def package(platform):
    validate_lock()
    source = identity()
    version = source["version"]
    name = archive_name(version, platform)
    exe = executable(platform)
    compiler, cmake, config, built = (BUILD / "toolchain.txt").read_text().splitlines()
    require(cmake == CMAKE_VERSION, f"Reconfigure the Release preset with CMake {CMAKE_VERSION}")
    require(config == "Release" and built == version, "Reconfigure the Release preset for this version")
    PACKAGES.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=PACKAGES) as temp:
        stage = Path(temp) / "stage"
        subprocess.run([ensure_cmake(), "--install", BUILD, "--prefix", stage], check=True)
        windows = platform.startswith("windows-")
        expected = {*LEGAL, exe}
        if windows:
            expected.update({LAUNCHER, *SDK, *LAUNCHER_FILES})
        installed = {p.relative_to(stage).as_posix() for p in stage.rglob("*") if p.is_file()}
        require(installed == expected, "Unexpected installation contents")
        if windows:
            qt_version = deploy_qt(stage, platform)
        files = {p.relative_to(stage).as_posix(): p.read_bytes() for p in sorted(stage.rglob("*")) if p.is_file()}
        require(all(name in expected or QT_RUNTIME.fullmatch(name) for name in files), "Unexpected Qt deployment")
        if windows:
            files.update({name: (ROOT / name).read_bytes() for name in CLIENT})
            files.update(client_runtime(platform))
        metadata = dict(source=source, platform=platform, compiler=compiler, cmake=cmake, configuration=config,
                        ninja=subprocess.check_output(["ninja", "--version"], text=True).strip(),
                        libraries=libraries(stage / exe, platform), sha256={k: digest(v) for k, v in files.items()})
        if windows:
            metadata.update(launcher_libraries=libraries(stage / LAUNCHER, platform), qt=qt_version)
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
