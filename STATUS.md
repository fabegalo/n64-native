# Status

## Local evidence · 2026-12-13

Windows x64 is the local reference. MSVC 19.52, CMake 3.31.6, Ninja 1.13.1 and Python 3.13 exercised the Release CLI. Tests cover synthetic headers, cross-order SHA-256, malformed files, Unicode and long paths, catalog integrity, version replay and archive gates. Packaging repeats CLI checks from a clean extraction.

| Target | Local evidence | Interactive console | Distribution-qualified | Gameplay |
|---|---|---|---|---|
| Windows x64 | CLI, CPU/RSP AOT, Vulkan RDP/VI and SDL title session tested | Title, file selection and save creation | No | Scripted input only (CZLE, NFXE) |
| Windows ARM64 | Planned, CI target | No | No | No |
| Linux x64 / ARM64 | Planned, separate CI targets | No | No | No |
| macOS Intel / Apple Silicon | Planned, separate CI targets | No | No | No |
| Steam Deck | Planned via Linux x64, no hardware check | No | No | No |

For hosted compilation and test results, use the [CI run for the exact commit](https://github.com/fabegalo/n64-native/actions/workflows/ci.yml). The table records local evidence only. Synthetic PE, ELF and Mach-O checks exercise package validation independently of the native builds.

## Ocarina of Time · CZLE revision 2 · Windows x64

The verified local NTSC IPL2 bytes and original cartridge IPL3 took the CPU to the application after 26,101,129 instructions. The first decompressed module ran after 50,433,523. A cold preparation through the first SI access took 31 offline passes. Subsequent runs used private observations, rebuilt the translated code and checked the loaded bytes. No game-specific source, ELF or symbol map was used.

At `660ddec` and `5591d5a` the Nintendo 64 logo was visible on VI scan 83 at 185,000,000 CPU instructions. The 640 × 240 RGBA readback matched SHA-256 `97b3da7cf289f4823e10c5ac4e84f87c1f867b190ad2829f0921cf3813d45b7c`. The logo faded out by scan 228.

After the first SRAM access the guest replaced a 2,320-byte overlay with a 304-byte one. The CPU executed the second variant inside the 176-byte overlap. A later 135,616-byte text section matched after 3,090 declared fixups.

At `2b1483b` a headless run and independent cache replay with isolated empty saves matched through 800,000,000 CPU and 67,143,626 RSP instructions, 12 verified CPU modules, 261,683 RDP commands and 476 VI scans. The last scan shows Hyrule Field and the moon. Of 254,666 stereo pairs, 84,133 contained signal. The warm replay took 149.05 seconds for 8.53 seconds of the diagnostic console clock. This is far below real time.

At `f38b77b` the SDL session displayed the original title, accepted Start, opened file selection and created an empty-slot save through the original name-entry UI. Normal window closure published 32 KiB of SRAM matching the runtime hash. The session reached 14 verified modules and 2,661 VI scans. Gameplay and live audio fidelity remain unverified.

The same 800-million-instruction diagnostic matched the entire earlier execution report after GPU page tracking and smaller RSP dispatch functions. Warm wall time including preparation checks and native process CPU time were respectively 32.15/24.88 seconds at `dc8b5f3`, 22.65/18.84 at `c35b5e7` and 19.90/14.20 at `1a07bcc`. Host scheduling varies. This measures startup and title playback. Real-time interactive gameplay with unchanged logic, audio and effects remains unproven.

On CZLE revision 2, scripted controller input from the created save passed the castle transition at VI scan 5,802 and reached Link's house. Windows x64 Vulkan replays with virtual SDL devices matched the previous execution report through 19,800 VI scans and 31,081,283,584 CPU instructions, including final scan, PCM and SRAM hashes. The run took 1,056.95 seconds at `173fe4e` and 1,765.58 seconds with AOT block guards under heavy host load for 331.53 seconds of console time. Alternating short tests averaged 17.90/16.33 seconds before/after, then 27.07/27.16 seconds with over 15 of 16 logical processors busy. Sustained speedup and real-time gameplay remain unproven. Offline preparation observed 25 CPU mappings, including the same overlay relocated to multiple bases.

An offline recovery test withheld one verified overlay from a temporary catalog. At CPU instruction 550,062,750 the first executable stopped. The next executable replayed 9,780 RDP/VI records in 942 batches and completed 800 million instructions. The native report, SRAM output and VI bytes matched a full boot. Batching draws and texture loads here uses recorded dependencies. Live execution still fences memory commands.

## Super Mario 64 NSME rev 0 and Star Fox 64 NFXE rev 1 · Windows x64 · 2026-12-14

Cold TLB and RDRAM state, guest TLB exceptions, raw PI images, refill-mapped pages, DDIV and 4 Kbit Joybus EEPROM let both cartridges boot from the original IPL3 with the verified NTSC PIF. Headless Original GPU runs on the RTX 4070 reached the 800,000,000-instruction diagnostic limit without an unsupported boundary. NSME showed the title, then the Mario head screen after 390 VI scans. NFXE showed the STARFOX intro title after 463 scans. With empty saves, NSME wrote 96 EEPROM blocks and NFXE wrote 64. Each restart read 64 blocks from the published 512-byte file and wrote none. Input, gameplay, audio fidelity and real-time speed remain unverified.

At `ef83c74` the CZLE rev 2 800,000,000-instruction Original GPU diagnostic with an isolated empty save again matched the `2b1483b` record: 67,143,626 RSP instructions, 261,683 RDP commands, 476 VI scans, 12 modules and 84,133 of 254,666 stereo pairs with signal. Reading the 32 KiB save created at `f38b77b` instead gave 67,163,440 RSP instructions, 261,564 RDP commands, 84,360 signal pairs and a different PCM hash with the same final pixels. With that save `be42308` matched every behavioral field. Only `opaque_loads` fell from 22 to 10 because cold RDRAM now starts as known zero bytes. Diagnostic counters depend on the selected save.

At `b651f4b`, RDP draws batch over cold-boot target bytes that lack only the written mark. NFXE's 800,000,000-instruction diagnostic fell from 94,059 renderer waits (16.5 s) to 356 (0.2 s) with identical pixels, PCM, CPU, RSP, interrupt and DMA fields; only the net changed-byte counter differed. Headless native processes then ran that diagnostic at 120.7% (NFXE) and 101.0% (CZLE) of console time, including Vulkan start-up.

A headless scratch harness replayed the CZLE 19,800-scan scripted route from a copy of the created save with VI readback (Ryzen 7 5700X3D, RTX 4070). It matched the recorded 31,081,283,584 CPU instructions and three SRAM reads without a write. The native process took 388.6 s for 330.6 s of console time (85.1%). Intervals stayed between 7.5 and 9.9 s per 600 scans except the opening nightmare (scans 4,200–6,000, about 45%), the forest flyover (10,200–11,400, about 55%) and Link's house (16,200–18,600, about 83%). A main-thread sample over the first 6,000 scans attributed 32% to RSP stepping, 28% to per-instruction CPU entry and fetch checks, 13% to CPU memory access and 10% to GPU waits. Generated guest code itself was negligible and no line exceeded 4%.

At `007791c` the RSP translator handles JALR. Scripted Start presses took NFXE through the title to the Lylat map and the Corneria mission screen at scan 4,221. It then stops at an unresolved native target, 0x8018f880. The loaded PI image is still in the recent source ring but no longer matches the cartridge as a whole, so no raw image evidence is produced.

## Real-time measurements · Windows x64 · 2026-12-15

Ryzen 7 5700X3D, RTX 4070, driver 617.42. Each CZLE run started from the same copy of the created save. At `fe28cc0` every 19,800-scan route matched 31,081,283,584 CPU and 4,652,099,141 RSP instructions, 16,119,486 RDP commands, 197,238 interrupts, PCM `9ef7aa76…`, SRAM `e4ca343d…` and the final scan hash. Headless runs of the first 6,000 scans took at most 9.72 s per 600 scans (scans 4,800–5,400).

With a visible Vulkan window, SDL audio on the default device and virtual input, the route took 335.18 s for 330.61 s of console time (98.6%). After start-up every interval of 600 scans took 10.01–10.05 s except scans 4,200–5,400 (10.22 and 10.21 s). Lateness against the console clock peaked at 567 ms and then held at about 360 ms. In 4,800–5,400 the main thread used 7.95 s of user time windowed and 8.06 s headless. The windowed excess was spent waiting.

During headless and windowed runs `nvidia-smi` reported P8, 210 MHz graphics and 405 MHz memory clocks with reason Idle, at 10–35% utilization. paraLLEl-RDP timestamps averaged 1.2 ms of GPU work per frame context. Synchronous waits for RDP results took about 10% of headless main-thread samples in the heavy interval. Hypothesis, not tested: a higher GPU clock would shorten these waits. Locking clocks needs administrator rights.

Rejected after A/B runs with identical reports: launching RDP work asynchronously (CPU reads, SP DMA and scanout needed the results within the same frame, no wall-time gain), single-threaded paraLLEl command processing (1 s more main-thread time per 6,000 scans) and a separate path for whole vector quads and doublewords (2.5% slower).

Tracking the exact byte extents of queued RDP targets (`d2ae1ad`, reverted in `0a2f848`) halved synchronous RDP waits in the first 6,000 CZLE scans, from 5,633 to 2,776, and kept every report identical. In windowed runs it was slower: scans 4,800–6,000 took 14.5–20.2 s per 10 s interval with it and 10.4–11.0 s without it. Queued work then retires in larger batches at idle GPU clocks, which may explain this; that is a hypothesis. `26cf65d` passes RSP vector elements as immediates. Windowed timing at the same code varies by up to 30% between runs, so only the deterministic wait counts are reliable.

At `fe28cc0` the 9,000-scan NFXE route with scripted input matched 14,249,107,456 CPU and 3,883,003,863 RSP instructions and 10,875,868 RDP commands, at 133.2% of console time headless. Frames every 300 scans showed the Corneria briefing, Mission No. 1, the launch and flight with HUD, a score of 001, radio messages and shield damage. Execution no longer stopped at 0x8018f880. Windowed play, audio and physical controllers remain unverified for NFXE.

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

On CZLE rev 2 (Windows x64, RTX 4070), the 19,800-scan scripted route took 1,102.63 s at `7da4086`, 1,139.48 s with revised readback and 952.32 s with direct Vulkan presentation (hidden SDL window, virtual audio). The last run reached 34.8% of the diagnostic clock. The runs matched at 165 sampled CPU boundaries and on PCM, SRAM and all common final state fields. Readback runs also matched the final pixels. Host load varied and direct presentation had no pixel capture. The route read SRAM three times without a write.

With native-word RDRAM, dependency batching, local AOT register spans and bounded DMA/VI deadlines, the same route took 692.00 s (47.9%). RDP waits fell from 1,412,765 (412.76 s) to 19,965 (19.16 s). Final CPU and RSP retirement counts, FullSync count, PCM and SRAM hashes matched. The changed-byte counter measures net differences per submission and differed. The direct run did not compare pixels or all intermediate states. A separate 800-million-instruction readback matched final pixels and all reported fields except that counter. A live SDL session confirmed gamepad and audio but recorded no SRAM write.

Windowed CZLE with inlined register retirement, word SP DMA and revised SSE2 multiplies took 331.178 s for 330.942 s from first to last scan (19,800 scans). After reducing SDL audio batches from 1,024 to 256 stereo pairs, two runs with competing workloads took 352.309 and 360.844 s. All three execution reports matched. Load varied too much to attribute the speed difference to batching. After a controlled 500 ms pause at scan 1,500, intervals over two field periods in scans 1,801–3,000 fell from 132 to 2 with smaller batches. High SDL thread priority did not eliminate drops.

Profile CPU and RSP work in scans 4,200–6,000 and 9,600–11,400 under comparable load. In scans 4,800–5,400 the main thread alone used 13.03 and 12.84 CPU seconds for 10.03 console seconds. Check individual field intervals as well as total speed. Play CZLE and NFXE with a physical controller and real audio. Verify in-game SRAM write and restart. Reset, Turok 3, other revisions and platforms remain unverified.
