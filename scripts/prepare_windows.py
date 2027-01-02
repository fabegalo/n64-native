"""First-use Windows setup for the packaged launcher. Never invoked by an import."""
import ctypes
import json
import os
from pathlib import Path
import platform
import runpy
import shutil
import subprocess
import sys
import tempfile


ROOT = Path(__file__).resolve().parents[1]
SYSTEM = Path(os.environ.get("SystemRoot", "C:/Windows")) / "System32"
LOCATOR = (Path(os.environ.get("ProgramFiles(x86)", "C:/Program Files (x86)"))
           / "Microsoft Visual Studio/Installer/vswhere.exe")
ARCH = "arm64" if platform.machine().lower() == "arm64" else "amd64"
VC = "Microsoft.VisualStudio.Component.VC.Tools." + ("ARM64" if ARCH == "arm64" else "x86.x64")
# Visual Studio distributes Ninja in its CMake component. CMake itself is provisioned privately.
NINJA_COMPONENT = "Microsoft.VisualStudio.Component.VC.CMake.Project"
SDK = "Microsoft.VisualStudio.Component.Windows11SDK.26100"
URL = "https://aka.ms/vs/stable/vs_buildtools.exe"


def prepend(path):
    os.environ["PATH"] = str(path) + os.pathsep + os.environ.get("PATH", "")


def ready():
    return (os.environ.get("INCLUDE") and os.environ.get("LIB")
            and all(shutil.which(tool) for tool in ("rc", "ninja")))


def configure():
    if ready():
        return True
    if not LOCATOR.is_file():
        return False
    locations = subprocess.check_output(
        [LOCATOR, "-products", "*", "-requires", VC, "-property", "installationPath", "-utf8"],
        encoding="utf-8-sig", timeout=20)
    original = os.environ.copy()
    for location in locations.splitlines():
        script = Path(location) / "Common7/Tools/VsDevCmd.bat"
        if not script.is_file() or not script.is_absolute():
            continue
        env = dict(original, NATIVE_VS_SETUP=str(script))
        # No user-supplied cartridge paths or launch arguments pass through the shell.
        cmd = (f'cmd.exe /d /u /s /c ""%NATIVE_VS_SETUP%" -no_logo -arch={ARCH} '
               f'-host_arch={ARCH} >nul 2>&1 && set"')
        result = subprocess.run(cmd, executable=str(SYSTEM / "cmd.exe"), cwd=SYSTEM,
                                env=env, stdout=subprocess.PIPE, timeout=90)
        if result.returncode:
            continue
        for line in result.stdout.decode("utf-16le").splitlines():
            name, separator, value = line.partition("=")
            if name and separator and name != "NATIVE_VS_SETUP":
                os.environ[name] = value
        tools = Path(location) / "Common7/IDE/CommonExtensions/Microsoft/CMake"
        prepend(tools / "Ninja")
        if ready():
            return True
        os.environ.clear()
        os.environ.update(original)
    return False


def consent(text):
    # Explicit approval before an installer can request elevation or install components.
    if ctypes.windll.user32.MessageBoxW(None, text, "Native Projects", 0x00010024) != 6:
        raise RuntimeError("Setup canceled. Choose Prepare to retry.")


def verify_installer(path):
    check = """
$ErrorActionPreference = 'Stop'
$signature = Get-AuthenticodeSignature -LiteralPath $env:NATIVE_INSTALLER
$info = [Diagnostics.FileVersionInfo]::GetVersionInfo($env:NATIVE_INSTALLER)
if ($signature.Status -ne 'Valid' -or
    $signature.SignerCertificate.Subject -notmatch '(^|,\\s*)O=Microsoft Corporation(,|$)' -or
    $info.ProductName -ne 'Microsoft Visual Studio BuildTools' -or $info.FileMajorPart -ne 18) {
    throw 'Unexpected or unsigned Microsoft installer.'
}
"""
    subprocess.run([SYSTEM / "WindowsPowerShell/v1.0/powershell.exe", "-NoProfile",
                    "-NonInteractive", "-Command", check], cwd=SYSTEM, check=True,
                   env=dict(os.environ, NATIVE_INSTALLER=str(path),
                            PSModulePath=str(SYSTEM / "WindowsPowerShell/v1.0/Modules")), timeout=120)


def installer_arguments(components):
    args = ["--wait"]
    if LOCATOR.is_file():
        rows = json.loads(subprocess.check_output(
            [LOCATOR, "-latest", "-products", "Microsoft.VisualStudio.Product.BuildTools",
             "-version", "[18.0,19.0)", "-format", "json", "-utf8"], timeout=15).decode("utf-8-sig"))
        if rows and rows[0].get("channelId") == "VisualStudio.18.Release":
            # A fresh install cannot add a missing component to an existing instance.
            args = ["modify", "--installPath", rows[0]["installationPath"],
                    "--channelId", rows[0]["channelId"], *args]
    for component in components:
        args.extend(("--add", component))
    return args


def run_installer(installer, components):
    # Leave Microsoft's own consent UI intact. The user never needs to find
    # the installer or select workloads. No automatic restart or forced close.
    command = """
$ErrorActionPreference = 'Stop'
$process = Start-Process -FilePath $env:NATIVE_INSTALLER -ArgumentList $env:NATIVE_ARGUMENTS -WindowStyle Normal -Wait -PassThru
exit $process.ExitCode
"""
    return subprocess.run([SYSTEM / "WindowsPowerShell/v1.0/powershell.exe", "-NoProfile",
                           "-NonInteractive", "-Command", command], cwd=installer.parent,
                          env=dict(os.environ, NATIVE_INSTALLER=str(installer),
                                   NATIVE_ARGUMENTS=subprocess.list2cmdline(installer_arguments(components)),
                                   PSModulePath=str(SYSTEM / "WindowsPowerShell/v1.0/Modules"))).returncode


def install():
    consent("Install the required Microsoft C++ Build Tools, Windows SDK and Ninja (Visual Studio CMake component)? "
            "This can download several GB. Windows may request administrator approval.")
    print("Downloading and verifying Microsoft C++ Build Tools...", flush=True)
    with tempfile.TemporaryDirectory(prefix="native-build-") as work:
        installer = Path(work) / "vs_buildtools.exe"
        subprocess.run([SYSTEM / "curl.exe", "--silent", "--show-error", "--fail", "--location",
                        "--proto", "=https", "--proto-redir", "=https", "--max-filesize", "16777216",
                        "--max-time", "120", "--retry", "2", "--output", installer, URL],
                       cwd=SYSTEM, check=True)
        verify_installer(installer)
        print("Installing the selected build components...", flush=True)
        rc = run_installer(installer, [VC, SDK, NINJA_COMPONENT])
        if rc == 3010:
            raise RuntimeError("Restart Windows before preparing the game.")
        if rc:
            raise RuntimeError(f"Microsoft setup returned {rc}. Choose Prepare to retry.")


def main():
    if sys.platform != "win32":
        raise RuntimeError("This setup is for Windows packages only")
    if not configure():
        install()
        if not configure():
            raise RuntimeError("Build tools are still unavailable. Restart the launcher and retry.")
    from client_tools import ensure_tools
    ensure_tools()
    sys.argv.pop(0)
    runpy.run_path(sys.argv[0], run_name="__main__")


if __name__ == "__main__":
    main()
