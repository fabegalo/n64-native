# Status

## Local evidence · 2026-12-12

Windows x64 is the local reference. MSVC 19.52, CMake 3.31.6, Ninja 1.13.1 and Python 3.13 exercised the Release CLI. Tests cover synthetic headers, cross-order SHA-256, malformed files, Unicode and long paths, catalog integrity, version replay and archive gates. Packaging repeats CLI checks from a clean extraction.

| Target | Local evidence | Interactive console | Distribution-qualified | Gameplay |
|---|---|---|---|---|
| Windows x64 | CLI, headless CPU/RSP AOT and Vulkan RDP/VI diagnostics tested | No | No | No |
| Windows ARM64 | Planned, CI target | No | No | No |
| Linux x64 / ARM64 | Planned, separate CI targets | No | No | No |
| macOS Intel / Apple Silicon | Planned, separate CI targets | No | No | No |
| Steam Deck | Planned via Linux x64, no hardware check | No | No | No |

For hosted compilation and test results, use the [CI run for the exact commit](https://github.com/fabegalo/n64-native/actions/workflows/ci.yml). The table records local evidence only. Synthetic PE, ELF and Mach-O checks exercise package validation independently of the native builds.

## Ocarina of Time · CZLE revision 2 · Windows x64

The verified local NTSC IPL2 bytes and original cartridge IPL3 took the CPU to the application after 26,101,129 instructions. The first decompressed module ran after 50,433,523. A cold preparation through the first SI access took 31 offline passes. Subsequent runs used private observations, rebuilt the translated code and checked the loaded bytes. No game-specific source, ELF or symbol map was used.

At `660ddec` and `5591d5a` the Nintendo 64 logo was visible on VI scan 83 at 185,000,000 CPU instructions. The 640 × 240 RGBA readback matched SHA-256 `97b3da7cf289f4823e10c5ac4e84f87c1f867b190ad2829f0921cf3813d45b7c`. The logo faded out by scan 228.

After the first SRAM access the guest replaced a 2,320-byte overlay with a 304-byte one. The CPU executed the second variant inside the 176-byte overlap. A later 135,616-byte text section matched after 3,090 declared fixups.

At `5591d5a` execution and cache replay with separate empty save directories agreed through 453,214,658 CPU and 16,969,060 RSP instructions. The game reached seven verified modules, one SRAM read and one write, 255 idle controller polls, 74,460 RDP commands, 231 FullSyncs and 254 VI scans. A third run stopped at the same instruction count and matched the VI, PCM and SRAM hashes. The final scan contained only RGB values 0 and 1. All 136,272 stereo pairs were silent. These headless diagnostics use an instruction clock. Title screen, live input, audio playback and gameplay are unverified.

## Original GPU at `4f875b0`

The RTX 4070 imported the same 4 MiB RDRAM allocation as the CPU. A Vulkan transfer preserved the SP boundary. The paraLLEl-RDP test matched all 76,800 alternating RGBA5551 pixels, then two 640 × 240 VI readbacks reflected a CPU write between scans. A separate AOT test transferred the task into IMEM, submitted six commands through the RSP and rejected a reserved opcode.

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

Prepare the newly observed indirect call from `0x8008C304` to `0x8008C550` offline and verify execution through the next graphics submission. Validate the next scene, audio, input response and frame timing. Reset, session supervision, other cartridge revisions and platforms still need independent validation.
