"""Private Git for applying the checked source patches outside a checkout."""
import hashlib
import json
import os
from pathlib import Path
import shutil
import tempfile
import urllib.request
import zipfile

ROOT = Path(__file__).resolve().parents[1]
TOOLS = ROOT / ".local" / "toolchains"
GIT = TOOLS / "mingit-2.56.1.2"
SPEC = json.loads((ROOT / "deps.lock.json").read_bytes())["client_tools"]["mingit"]
URL, SHA256 = SPEC["url"], SPEC["sha256"]


def ensure_tools():
    if shutil.which("git.exe"):
        return
    if not (GIT / "cmd/git.exe").is_file():
        print("Downloading the verified portable Git tools…", flush=True)
        TOOLS.mkdir(parents=True, exist_ok=True)
        with tempfile.TemporaryDirectory(dir=TOOLS) as temp:
            archive, stage = Path(temp) / "git.zip", Path(temp) / "git"
            with urllib.request.urlopen(URL, timeout=120) as src, archive.open("xb") as out:
                shutil.copyfileobj(src, out)
            if hashlib.sha256(archive.read_bytes()).hexdigest() != SHA256:
                raise ValueError("MinGit archive checksum mismatch")
            with zipfile.ZipFile(archive) as files:
                files.extractall(stage)
            if not (stage / "cmd/git.exe").is_file():
                raise ValueError("MinGit archive is incomplete")
            stage.rename(GIT)
    os.environ["PATH"] = str(GIT / "cmd") + os.pathsep + os.environ.get("PATH", "")
