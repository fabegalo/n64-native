"""Prove the installed Windows code can resolve and link the bundled SDK in isolation."""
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
subprocess.run(["cl", *aot.FLAGS, "/Isrc/content", "/Isdk", source, library, aot.CONTENT,
                "winhttp.lib", "credui.lib", "user32.lib", "advapi32.lib", "shell32.lib", "gdi32.lib"],
               check=True, cwd=root, timeout=45)
subprocess.run([root/"sdk_check.exe"], check=True, cwd=root, timeout=10)

original = aot.sha
with patch.object(aot, "sha", side_effect=lambda path: "0" * 64 if path == library else original(path)):
    try:
        aot.achievements_sdk()
    except ValueError:
        pass
    else:
        raise RuntimeError("Changed SDK accepted")
