# Status

## First milestone · 2026-12-12

Windows x64 is the local reference. MSVC 19.52, CMake 3.31.6, Ninja 1.13.1 and Python 3.13 exercised the Release CLI. Tests cover synthetic headers, cross-order SHA-256, malformed files, Unicode and long paths, catalog integrity, version replay and archive gates. The same CLI cases run again from a clean extraction. No original cartridge, firmware, GPU or controller session was used.

| Target | Local evidence | Interactive console | Distribution-qualified | Gameplay |
|---|---|---|---|---|
| Windows x64 | Compiled and tested, CLI only | No | No | No |
| Windows ARM64 | Planned, CI target | No | No | No |
| Linux x64 / ARM64 | Planned, separate CI targets | No | No | No |
| macOS Intel / Apple Silicon | Planned, separate CI targets | No | No | No |
| Steam Deck | Planned via Linux x64, no hardware check | No | No | No |

For hosted compilation and test results, use the [CI run for the exact commit](https://github.com/fabegalo/n64-native/actions/workflows/ci.yml). The table records local evidence only. Synthetic PE, ELF and Mach-O checks exercise package validation independently of the native builds.

## Next action

Obtain maintainer validation for the [integration experiment](docs/architecture.md#decisions-for-the-maintainer). First compare a controlled homebrew's known MIPS functions and expected CPU state against offline output. Preparation, system boot, execution, HLE, graphics, session supervision and device support remain open.
