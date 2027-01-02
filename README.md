# n64-native

[Português (Brasil)](README.pt-BR.md) · [Setup guide](https://fabegalo.github.io/native-projects/tutorials/#n64-native)

n64-native recompiles MIPS code from Nintendo 64 cartridges to run the original software on a PC.

<p align="center">
  <img src="docs/assets/ocarina-of-time.png" width="320" height="240" alt="Link and Navi inside his house in Kokiri Forest" />
  <img src="docs/launcher-library.png" width="380" alt="Nintendo 64 library with four cartridge covers" /><br />
  <sub>Ocarina of Time · Link’s house and the Windows launcher library.</sub>
</p>

## What runs today

The command-line tool inspects cartridges and builds a local catalog. The offline compiler and runtime handle execution. On Windows x64, scripted controller input reached gameplay in *Ocarina of Time* and *Star Fox 64*. The first 6,000 fields of *Ocarina of Time* ran at full speed in a window with sound on an idle Ryzen 7 5700X3D and RTX 4070. Other programs using the CPU can slow a session. Physical controller play and longer real-time sessions remain unverified. See [results by title and platform](STATUS.md).

[Super Mario 64 title screen](docs/assets/super-mario-64.png) after 800 million CPU instructions.

## Windows package

Extract the package to a writable folder and open **n64-launcher.exe**. It keeps a library of your cartridges and optional PIF dumps, prepares them and starts sessions; library, preparations and saves stay in the package's `.local` folder. The first preparation downloads and builds verified dependencies, then follows the game's startup to find and translate its code. This can take more than ten minutes. A session that reaches code not found yet stops and asks you to prepare again. On Windows x64, Python and GPU shaders are bundled. The first preparation obtains missing portable Git, CMake and LLVM tools and asks you to approve setup of missing Microsoft components. A GPU with direct host memory import is required.

The launcher looks up missing covers on Libretro and caches them for offline use. Local images take priority. Disable downloads in **Settings**.

Windows packages include RetroAchievements. Sign in under **Settings → RetroAchievements → Account** or with `n64-native.exe achievements`. Interactive sessions use the saved account in casual mode. Sign out to disable the service.

## Build from source

Start with a full Git checkout, Ninja, Python 3.9.17+ and a C++20 compiler. The commands below download Kitware CMake and CTest 4.5.2 under `.local/toolchains` and verify the archive against `deps.lock.json`. For offline setup, place the matching official archive in that folder first. Replace `game.z64` with an authorized local cartridge image in Z64, V64 or N64 format.

**Windows** · Use PowerShell. The first command installs the pinned LLVM under `.local/`. Visual Studio C++ Build Tools and the Windows SDK supply only the C++ library and system headers.

```powershell
python scripts/bootstrap_llvm.py
.\scripts\devshell.cmd cmake --preset release
.\scripts\devshell.cmd cmake --build --preset release
.\scripts\devshell.cmd ctest --preset release
.\.local\build\release\n64-native.exe inspect game.z64
```

**Linux or macOS** with a recent GCC or Clang

```sh
python3 scripts/bootstrap_cmake.py --run cmake --preset release
python3 scripts/bootstrap_cmake.py --run cmake --build --preset release
python3 scripts/bootstrap_cmake.py --run ctest --preset release
./.local/build/release/n64-native inspect game.z64
```

The desktop launcher requires Qt 6.12.1 (LGPL-3.0). Run `python scripts/bootstrap_qt.py windows-x64` with the matching `windows`, `linux` or `macos` platform and `x64` or `arm64` CPU. Pass `QT_PREFIX` as `-DCMAKE_PREFIX_PATH` and, on Windows ARM64, `QT_HOST` as `-DQT_HOST_PATH`. Reconfigure with `--fresh` when switching kits. Use `-DN64_LAUNCHER=ON` to require the launcher or `OFF` to skip it. Only Windows packages include it.

`inspect` reports the cartridge header and file identity as JSON. Use `import game.z64 .local/catalog` with the same executable to catalog the file, then `list .local/catalog` to see the entries. Keep this folder private because the catalog records absolute paths. The cartridge stays read-only.

## Run a cartridge

Start with the offline compiler. For an interactive window, prepare the Original GPU Vulkan renderer and SDL adapter in that order. Use your own cartridge and PIF files. Keep the native code cache and saves under `.local/` private.

<details>
<summary>Compiler setup, boot options and diagnostics</summary>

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

</details>

<details>
<summary>Optional Original GPU diagnostic</summary>

Windows x64 currently requires the locked `glslc` from Vulkan SDK 1.4.363.0 and a Vulkan device with direct host memory import. After the offline compiler setup, build the local paraLLEl-RDP library and run the hardware checks. This path is headless. Graphics commands, completed full syncs and VI readbacks are reported separately.

Linux x64 also requires direct Vulkan host memory import. Generate `.local/aot/gpu/shaders/slangmosh.hpp` with the Windows setup below and place just that file at the same relative path in the Linux checkout. Run `python3 scripts/bootstrap_gpu.py` to verify its pinned SHA-256 and build the Linux renderer. Test it with `python3 scripts/bootstrap_cmake.py --run cmake --build --preset release --target n64-rdp-test` and `./.local/build/release/n64-rdp-test`.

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

</details>

<details>
<summary>Interactive session</summary>

After both offline compiler and Original GPU setup, build the pinned SDL adapter with `scripts/devshell.cmd python scripts/bootstrap_session.py`. Then use `scripts/devshell.cmd python scripts/aot.py run game.z64 --ipl3 --pif "path/to/pif.bin" --original-gpu --play`. On Linux x64, run the same scripts with `python3` after installing the SDL build prerequisites for your window and audio systems. A session stops explicitly on unprepared code or unsupported hardware.

The window presents VI output and AI stereo audio. Use arrows for the stick, Z/X for A/B, Space for Z, Enter for Start, Q/E for L/R, WASD for the D-pad and IJKL for the C buttons. Standard SDL gamepads use the left stick, south/west buttons, left trigger, Start, shoulders, D-pad and right stick. Closing the window ends the session and preserves completed SRAM and EEPROM writes.

**RetroAchievements.** For Qt launcher builds on Windows, Linux or macOS, run `scripts/bootstrap_achievements.py` with the [pinned adapter](https://github.com/fabegalo/native-achievements/tree/42862c413ccb1176c8495c46a29fd45ae7f65c5a) and rcheevos checkouts. Configure the Release preset with `-DNativeAchievements_DIR:PATH=.local/achievements/sdk`. The Windows bootstrap builds both CRT variants. Use `--no-achievements` for offline play.

</details>

## Documentation and credits

[Architecture](docs/architecture.md) · [Contributing](CONTRIBUTING.md) · [Security](SECURITY.md) · [BSD-3-Clause license](LICENSE) · [Third-party notices](THIRD_PARTY_NOTICES.md)

Thanks to the authors of N64Recomp, N64ModernRuntime, RT64, RecompFrontend, Turok 2 Recompiled, Zelda64Recomp, ares, Mupen64Plus, paraLLEl-RDP, paraLLEl-RSP, simple64 and libdragon. [Source review and limitations](docs/architecture.md#source-and-license-review). This project is independent of Nintendo.
