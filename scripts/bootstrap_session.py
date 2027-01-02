"""Verify and build the approved SDL session dependency."""
import json
import subprocess
import sys

from bootstrap_cmake import ensure_cmake
from bootstrap_aot import LOCK, ROOT, TOOLS, fresh, materialize, sha

SOURCE = TOOLS / "sdl"
BUILD = TOOLS / "build/sdl"
LIB = BUILD / ("SDL3-static.lib" if sys.platform == "win32" else "libSDL3.a")
RECEIPT = SOURCE / "session.json" if sys.platform == "win32" else BUILD / "session.json"
WINDOWS_LIBS = ["setupapi.lib", "winmm.lib", "imm32.lib", "version.lib", "ole32.lib",
                "oleaut32.lib", "uuid.lib", "user32.lib", "gdi32.lib", "shell32.lib",
                "advapi32.lib", "cfgmgr32.lib"]


def identity():
    lock = json.loads(LOCK.read_bytes())
    return dict(source=lock["session_source"], cmake=lock["cmake"],
                bootstrap=sha(ROOT/"scripts/bootstrap_session.py"),
                library=sha(LIB), headers={p.name: sha(p) for p in sorted((SOURCE/"include/SDL3").glob("*.h"))},
                adapter=sha(ROOT/"src/runtime/sdl_session.hpp"), host=sha(ROOT/"src/runtime/host.hpp"))


def main():
    spec = json.loads(LOCK.read_bytes())["session_source"]
    if spec["project"] != "libsdl-org/SDL" or spec["license"] != "Zlib":
        raise ValueError("Invalid SDL source lock")
    materialize(spec, SOURCE)
    # Linux probes host APIs with hundreds of small CMake builds. On
    # Windows-mounted WSL checkouts those probes alone can exceed 180 s.
    cmake = ensure_cmake()
    subprocess.run([cmake, *fresh(BUILD), "-S", SOURCE, "-B", BUILD, "-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release",
                    "-DCMAKE_TRY_COMPILE_CONFIGURATION=Release", "-DCMAKE_MSVC_RUNTIME_LIBRARY=MultiThreaded",
                    "-DSDL_SHARED=OFF", "-DSDL_STATIC=ON", "-DSDL_TEST_LIBRARY=OFF", "-DSDL_TESTS=OFF",
                    "-DSDL_EXAMPLES=OFF"], check=True, timeout=600 if sys.platform == "linux" else 180)
    subprocess.run([cmake, "--build", BUILD, "--parallel", "4"], check=True, timeout=600)
    RECEIPT.write_text(json.dumps(identity(), sort_keys=True), encoding="ascii")
    print("Verified SDL session library", LIB)


if __name__ == "__main__":
    main()
