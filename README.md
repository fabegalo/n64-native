<div align="center">
  <img src="docs/assets/n64-native-banner.webp" alt="Concept art of Nintendo 64 cartridge software becoming native processor code; not a gameplay screenshot" width="100%" />

# n64-native

**An open research platform for running original Nintendo 64 software through static MIPS recompilation.**

[English](README.md) · [Português (Brasil)](README.pt-BR.md) · [Architecture](docs/architecture.md) · [Contributing](CONTRIBUTING.md)

</div>

> **Experimental.** The CLI identifies and catalogs cartridges. A separate development tool compiles and runs limited VR4300 code, including the start of IPL3. Full boot and gameplay remain unverified. There is no public release.

## What is n64-native?

The goal is a shared ahead-of-time (AOT) pipeline for user-supplied software. Analyze VR4300 code and data, compile verified functions for the host and run them against a single compatibility runtime. The project follows [x360-native](https://github.com/fabegalo/x360-native) and the cartridge lifecycle of the native family. Each new title should exercise the same implementation.

## Current status

| Target | Evidence |
|---|---|
| Windows x64 | Release CLI, clean installation tests and headless AOT diagnostics. |
| Windows ARM64, Linux x64/ARM64, macOS Intel/Apple Silicon | Native CI targets. Check the [exact run](https://github.com/fabegalo/n64-native/actions/workflows/ci.yml) for build and test results. |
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

## Try the offline compiler on Windows x64

After the Release build, run these from the checkout. The first command downloads and verifies pinned sources and builds N64Recomp locally. The second runs the original homebrew and checks every framebuffer byte.

```powershell
.\scripts\devshell.cmd python scripts/bootstrap_aot.py
.\scripts\devshell.cmd python tests/native_aot.py
python scripts/aot.py analyze game.z64
.\scripts\devshell.cmd python scripts/aot.py prepare game.z64
.\scripts\devshell.cmd python scripts/aot.py run game.z64
.\scripts\devshell.cmd python scripts/aot.py run game.z64 --ipl3
```

The default [diagnostic](docs/architecture.md#preparation-experiment-and-failure-conditions) assumes the initial load at the header entry. `--ipl3` starts from a partial cold PIF handoff instead. Exit 3 identifies an execution boundary. A breakpoint exits 0 and requires an independent check of the result. If `new_mapping_for_next_preparation` appears, the next run can prepare the observed page before starting again. Keep the trusted local build and cache under `.local/aot/` private. Only run trusted inputs.

## Contributing and license

See [contributing](CONTRIBUTING.md), [security](SECURITY.md), [BSD-3-Clause](LICENSE) and [third-party notices](THIRD_PARTY_NOTICES.md). Never submit proprietary game data, firmware, keys, saves or translated commercial code. Nintendo 64 is a trademark of Nintendo. This independent project has no Nintendo affiliation or endorsement.

Thanks to the authors of N64Recomp, N64ModernRuntime, RT64, RecompFrontend, Turok 2 Recompiled, Zelda64Recomp, ares, Mupen64Plus, paraLLEl-RDP, paraLLEl-RSP, simple64 and libdragon. [Source review and limitations](docs/architecture.md#source-and-license-review).
