# Status

## Local evidence · 2026-12-12

Windows x64 is the local reference. MSVC 19.52, CMake 3.31.6, Ninja 1.13.1 and Python 3.13 exercised the Release CLI. Tests cover synthetic headers, cross-order SHA-256, malformed files, Unicode and long paths, catalog integrity, version replay and archive gates. Packaging repeats CLI checks from a clean extraction.

| Target | Local evidence | Interactive console | Distribution-qualified | Gameplay |
|---|---|---|---|---|
| Windows x64 | CLI and headless VR4300 AOT tested | No | No | No |
| Windows ARM64 | Planned, CI target | No | No | No |
| Linux x64 / ARM64 | Planned, separate CI targets | No | No | No |
| macOS Intel / Apple Silicon | Planned, separate CI targets | No | No | No |
| Steam Deck | Planned via Linux x64, no hardware check | No | No | No |

For hosted compilation and test results, use the [CI run for the exact commit](https://github.com/fabegalo/n64-native/actions/workflows/ci.yml). The table records local evidence only. Synthetic PE, ELF and Mach-O checks exercise package validation independently of the native builds.

## Native diagnostics at `fea18be`

The original `bands.s` payload reached its breakpoint after 922,575 retired instructions. CPU results, three VI registers and all 76,800 RGBA5551 pixels in RDRAM matched an independent calculation. The assembled ELF matched the stripped payload. The homebrew and all eight cartridge runs reproduced their results from the verified cache.

Each cell gives retired instructions and the first unresolved effect for an independent run. The [diagnostic entry and partial cold PIF handoff](docs/architecture.md#preparation-experiment-and-failure-conditions) exercise different starting states. None of the supplied games completed boot.

| Cartridge and revision | Application entry | Original IPL3 |
|---|---|---|
| Super Mario 64 · NSME 0 | 115,041 · CP0 Status read | 32,164 · MI revision |
| Star Fox 64 · NFXE 1 | 397,125 · unknown RDRAM at `0x00300000` | 32,068 · MI revision |
| Ocarina of Time · CZLE 2 | 11,923 · expansion memory at `0x00400000` | 1 · unknown SP IMEM at `0x04001000` |
| Turok 3 · NTKE 0 | 729 · PI status after a verified TLB transfer | 32,164 · MI revision |

## Next action

Validate MI revisions and RDRAM initialization against hardware evidence, then verify the SP IMEM state inherited from IPL2. Connect the original IPL3 load and application transfer within the same machine. GPU output, timed VI and AI, controls, saves, reset and session supervision remain open.
