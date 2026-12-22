"""Prove the installed Windows code can resolve and link the bundled SDK, and the launcher's probe
reads cartridges through the installed CLI, in isolation."""
import json
import os
from pathlib import Path
from unittest.mock import patch
import subprocess
import sys

root = Path(sys.argv[1]).resolve()
sys.path.insert(0, str(root / "scripts"))
import aot
import client
import bootstrap_gpu
import bootstrap_session

if aot.ROOT != root or not aot.INSTALLED or not aot.achievements_enabled(True, None):
    raise RuntimeError("Unexpected client root or default mode")
folder, library, identity = aot.achievements_sdk()
if folder != root/"sdk" or library.parent != folder or aot.CLI != root/"n64-native.exe":
    raise RuntimeError("Client depends on external development paths")

# Exercise the same compiler, CRT and link inputs as a locally prepared game.
source = root/"sdk_check.cpp"
source.write_text("""
#include <native_achievements.hpp>
#include "sha256.hpp"
int main() {
    native_ra::Session session;
    session.stop();
    return n64::Sha256{}.finish().size() == 64 ? 0 : 1;
}
""", encoding="ascii")
subprocess.run(["clang-cl", *aot.FLAGS, "/Isrc/content", "/Isdk", source, library, aot.CONTENT,
                "winhttp.lib", "credui.lib", "user32.lib", "advapi32.lib", "shell32.lib", "gdi32.lib"],
               check=True, cwd=root, timeout=45)
subprocess.run([root/"sdk_check.exe"], check=True, cwd=root, timeout=10)

# The launcher identifies files through the installed CLI, never a development build.
cartridge = root/"probe_check.z64"
cartridge.write_bytes((0x80371240).to_bytes(4, "big") + bytes(0x1c) + b"PROBE CHECK".ljust(20) + bytes(4096 - 0x34))
env = {k: v for k, v in os.environ.items() if k != "N64_NATIVE_CLI"}
record = json.loads(subprocess.run([sys.executable, "-I", root/"launcher/probe.py", cartridge], env=env, cwd=root,
                                   check=True, capture_output=True, timeout=30).stdout)
if not record["ok"] or record["system"] != "n64" or record["headerTitle"] != "PROBE CHECK":
    raise RuntimeError(f"Installed launcher probe failed: {record}")

original = aot.sha
with patch.object(aot, "sha", side_effect=lambda path: "0" * 64 if path == library else original(path)):
    try:
        aot.achievements_sdk()
    except ValueError:
        pass
    else:
        raise RuntimeError("Changed SDK accepted")
