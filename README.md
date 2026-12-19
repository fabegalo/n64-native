<div align="center">
  <img src="docs/assets/n64-native-banner.webp" alt="Concept art of Nintendo 64 cartridge software becoming native processor code; not a gameplay screenshot" width="100%" />

# n64-native

**An open research platform for running original Nintendo 64 software through static MIPS recompilation.**

[English](README.md) · [Português (Brasil)](README.pt-BR.md) · [Architecture](docs/architecture.md) · [Contributing](CONTRIBUTING.md)

</div>

> **Experimental.** The CLI identifies and catalogs cartridges. A separate headless tool runs a subset of VR4300 and RSP code, including cartridge boot and early game tasks. Scripted input reaches gameplay in Ocarina of Time and Star Fox 64; play with a physical controller remains unverified. There is no public release.

## What is n64-native?

The goal is a shared ahead-of-time (AOT) pipeline for user-supplied software. Analyze VR4300 code and data, compile verified functions for the host and run them against a single compatibility runtime. The project follows [x360-native](https://github.com/fabegalo/x360-native) and the cartridge lifecycle of the native family. Each new title should exercise the same implementation.

## Current status

| Target | Evidence |
|---|---|
| Windows x64 | Release CLI, clean installation tests and headless AOT diagnostics. |
| Linux x64 | Release CLI, headless AOT and software Vulkan tests under Ubuntu on WSL. |
| Windows ARM64, Linux ARM64, macOS Intel/Apple Silicon | Native CI targets. Check the [exact run](https://github.com/fabegalo/n64-native/actions/workflows/ci.yml) for build and test results. |
| Steam Deck | Linux x64 target. No device session verified. |

[Project status](STATUS.md) separates compilation, automated tests, interactive operation, distribution qualification and gameplay. No commercial compatibility or performance is claimed.

## Build from source

Use a full Git checkout, CMake 3.25+, Ninja, Python 3.9+ and a C++20 compiler. Python uses only its standard library for versioning, tests and packaging. The CLI has no third-party runtime dependency. The audited references are not bundled.

**Windows** with Visual Studio C++ Build Tools and the Windows SDK, from PowerShell at the repository root

```powershell
.\scripts\devshell.cmd cmake --preset release
.\scripts\devshell.cmd cmake --build --preset release
ctest --preset release
.\.local\build\release\n64-native.exe --version
```

**Linux or macOS** with a recent GCC or Clang

```sh
cmake --preset release
cmake --build --preset release
ctest --preset release
./.local/build/release/n64-native --version
```

## Use your own files

Run the binary above with the following arguments. Replace `game.z64` with a file you are authorized to use.

```text
n64-native inspect game.z64
n64-native import game.z64 .local/catalog
n64-native list .local/catalog
```

- `inspect` prints JSON with byte order, size, title, game code, country byte, region, revision, entry address, declared CRC words and two SHA-256 digests. `source_sha256` identifies the file. `sha256` identifies the normalized big-endian image.
- `import` prints the same information and stores a small JSON record with the absolute path. Keep that directory private. Originals stay read-only and no ROM copy is written.
- `list` checks record integrity and prints each normalized identity once. Records retain historical paths. Reinspect before relying on the current source. Exit codes are 0 for success, 1 for input or storage errors and 2 for invalid usage.

### Compatibility and limits

The inspector recognizes standard Z64, V64 and N64 signatures regardless of extension. It accepts regular files from 64 bytes through 256 MiB in complete four-byte words. This inspection limit allows synthetic headers. It does not establish a valid boot image. Non-ASCII display bytes become `?`. Unknown country codes retain their numeric value. Archives, CRC verification, CIC identification, save detection, complete code maps and automatic dependency discovery remain open.

## Try the offline compiler

On Linux x64, use a separate Linux checkout and the Release build above. Run `python3 scripts/bootstrap_aot.py` followed by `python3 tests/native_aot.py Native.test_homebrew Native.test_sram_dma_and_restart Native.test_eeprom_dma_and_restart`. For the Windows commands below, use `python3` in place of `.\scripts\devshell.cmd python` on Linux. Keep build directories and compiler receipts local to each host.

After the Release build, run these from the checkout. The first command downloads and verifies pinned sources and builds N64Recomp locally. The second runs the original homebrew and checks every framebuffer byte.

```powershell
.\scripts\devshell.cmd python scripts/bootstrap_aot.py
.\scripts\devshell.cmd python tests/native_aot.py
python scripts/aot.py analyze game.z64
.\scripts\devshell.cmd python scripts/aot.py prepare game.z64
.\scripts\devshell.cmd python scripts/aot.py run game.z64
.\scripts\devshell.cmd python scripts/aot.py run game.z64 --ipl3
.\scripts\devshell.cmd python scripts/aot.py run game.z64 --ipl3 --pif "path\to\pif.bin" --passes 48
```

The default [diagnostic](docs/architecture.md#preparation-experiment-and-failure-conditions) assumes the initial load at the header entry. `--ipl3` starts the original boot code after a partial cold PIF handoff. An optional `--pif` supplies the IMEM bytes from your verified 1,984-byte NTSC or MPAL dump. Only NTSC has been exercised with a cartridge. The diagnostic runs without a display.

Exit 3 identifies an execution boundary. A breakpoint exits 0 and requires an independent check of the result. When `new_mapping_for_next_preparation` appears, a later run can compile the observed code and restart from the beginning. `--passes` limits automatic attempts to 1–64, default 1. A cold run may take several minutes. Use trusted inputs and keep `.local/aot/` private. The cache contains native translations and observed microcode.

IPL3 observations survive host rebuilds for the same cartridge, PIF handoff and save hardware. Preparation checks their digest and rebuilds the module map from cartridge bytes. Native objects and checkpoints retain their own compiler, code and runtime checks.

`python scripts/aot.py analyze game.z64 --ipl3` reports the offline `overlay_inventory` for supported compressed file tables. The `rom` field is a physical cartridge offset and `link` is the original link address. Neither proves a guest load. After verified loads, compare `linked_loads` with `linked_units` to see how many allocations share a native translation.

Add `--precompile-overlays` to both `prepare` and `run` with `--ipl3` to build the supported inventory once the application mapping is known. This increases initial build time and disk use. The offline build accepts up to 1,024 descriptors and 4 MiB of text. `inventory_images` counts candidates. Each new allocation still requires a full text and relocation check in guest memory. A missing or ambiguous match stops at an explicit boundary.

On Windows x64, add `--checkpoints` to an offline `run --ipl3 --original-gpu --passes 2` or longer discovery run to test restoring a verified CPU overlay boundary. This option keeps one temporary, same-build checkpoint and replays GPU commands with recorded memory dependencies. A restored final pass must match a full boot byte for byte. The Windows Compression API packs complete records in chunks of up to 24 MiB, with a 608 MiB limit on the compressed journal. The option is unavailable with `--play`.

### Optional Original GPU diagnostic

Windows x64 currently requires the locked `glslc` from Vulkan SDK 1.4.363.0 and a Vulkan device with direct host memory import. After the offline compiler setup, build the local paraLLEl-RDP library and run the hardware checks. This path is headless. Graphics commands, completed full syncs and VI readbacks are reported separately.

Linux x64 also requires direct Vulkan host memory import. Generate `.local/aot/gpu/shaders/slangmosh.hpp` with the Windows setup below and place just that file at the same relative path in the Linux checkout. Run `python3 scripts/bootstrap_gpu.py` to verify its pinned SHA-256 and build the Linux renderer. Test it with `cmake --build --preset release --target n64-rdp-test` and `./.local/build/release/n64-rdp-test`.

```powershell
.\scripts\devshell.cmd python scripts/bootstrap_gpu.py
.\scripts\devshell.cmd cmake --build --preset release --target n64-vulkan-memory n64-rdp-test
.\.local\build\release\n64-vulkan-memory.exe
.\.local\build\release\n64-rdp-test.exe
.\scripts\devshell.cmd python tests/native_aot.py --original-gpu
.\scripts\devshell.cmd python scripts/aot.py run game.z64 --ipl3 --pif "path\to\pif.bin" --original-gpu --passes 48
```

Use `--steps` with `run --ipl3` to set a diagnostic limit of 1 to 800,000,000 instructions. The default is 80,000,000. Add `--save-scan` with `--original-gpu` to verify the last VI readback and save its unscaled RGB pixels as a private PNG under `.local/aot/`. A scanout can be blank. Reaching the instruction limit still exits 3.

Verified 32 KiB SRAM boards use raw files under `.local/saves/<normalized-sha256>.sra`. A new board starts zeroed. Verified 4 Kbit EEPROM boards use 512-byte `.eep` files that start erased to `0xff`. The diagnostic publishes completed guest writes atomically after a terminal run. Offline discovery retries leave the file untouched. Unknown boards stop explicitly.

### Interactive session

After both offline compiler and Original GPU setup, build the pinned SDL adapter with `scripts/devshell.cmd python scripts/bootstrap_session.py`. Then use `scripts/devshell.cmd python scripts/aot.py run game.z64 --ipl3 --pif "path/to/pif.bin" --original-gpu --play`. On Linux x64, run the same scripts with `python3` after installing the SDL build prerequisites for your window and audio systems. A session stops explicitly on unprepared code or unsupported hardware.

The window presents VI output and AI stereo audio. Use arrows for the stick, Z/X for A/B, Space for Z, Enter for Start, Q/E for L/R, WASD for the D-pad and IJKL for the C buttons. Standard SDL gamepads use the left stick, south/west buttons, left trigger, Start, shoulders, D-pad and right stick. Closing the window ends the session and preserves completed SRAM and EEPROM writes.

## Contributing and license

See [contributing](CONTRIBUTING.md), [security](SECURITY.md), [BSD-3-Clause](LICENSE) and [third-party notices](THIRD_PARTY_NOTICES.md). Never submit proprietary game data, firmware, keys, saves or translated commercial code. Nintendo 64 is a trademark of Nintendo. This independent project has no Nintendo affiliation or endorsement.

Thanks to the authors of N64Recomp, N64ModernRuntime, RT64, RecompFrontend, Turok 2 Recompiled, Zelda64Recomp, ares, Mupen64Plus, paraLLEl-RDP, paraLLEl-RSP, simple64 and libdragon. [Source review and limitations](docs/architecture.md#source-and-license-review).
