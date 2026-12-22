# Status

## Local evidence · 2026-12-13

Windows x64 is the local reference. MSVC 19.52, CMake 3.31.6, Ninja 1.13.1 and Python 3.13 exercised the Release CLI. Since 2026-12-22 Windows builds use only the pinned LLVM 23.1.7. All 67 native AOT cases, including Original GPU, and the 11 registered tests passed with it. Earlier Windows results below used MSVC. Tests cover synthetic headers, cross-order SHA-256, malformed files, Unicode and long paths, catalog integrity, version replay and archive gates. Packaging repeats CLI checks from a clean extraction.

| Target | Local evidence | Interactive console | Distribution-qualified | Gameplay |
|---|---|---|---|---|
| Windows x64 | CLI, CPU/RSP AOT, Vulkan RDP/VI and SDL title session tested | Title, file selection and save creation | Clean package, launcher preparation and session checked 2026-12-22 | Scripted input only (CZLE, NFXE, NTKE) |
| Windows ARM64 | Planned, CI target | No | No | No |
| Linux x64 | Ubuntu WSL, Release CLI, AOT framebuffer, SRAM and EEPROM restart, llvmpipe RDP/VI and hidden SDL X11 resize | No | No | No |
| Linux ARM64 | Planned, separate CI target | No | No | No |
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

## Current local evidence · Windows x64 · 2026-12-18

CZLE rev 2, RTX 4070, Release, Original GPU, visible SDL Vulkan window, WASAPI and scripted port 1. No physical gamepad was detected. On top of `5cd64a7`, `04e46d1` provides opt-in vector reductions and linked register spans (B, `N64_RSP_HLE=1` and `N64_OVERLAY_SPANS=1`). A used the same binary with both disabled. The coordinated worker stayed off after the short test showed higher CPU cost. A temporary Host replayed Start at 900, A at 1,100 and 1,300 then 20 of every 60 scans from 1,500, X=65 at offsets 420–509 of every 600 scans from 9,000. Each process received the same SRAM copy (`e4ca343d…`). Preparation, startup, profiling and pixel readback are excluded from timed pairs.

| Pair order | A seconds / external CPU | B seconds / external CPU |
| --- | ---: | ---: |
| A B | 598.920 / 94.90% | 572.801 / 89.77% |
| B A | 385.042 / 90.73% | 600.844 / 91.57% |
| A B | 421.573 / 62.07% | 379.834 / 68.57% |

The original clock advanced 330.942 s over 19,799 intervals. External CPU estimates subtract idle and probe CPU time from system time. Host contention varied within each pair. Neither improvement nor sustained real time was established. Experiments remain disabled by default.

| Mode / scan endpoints | Speed | VI P50 / P95 / P99 ms | End lag s | Lost periods | Median queued bytes | Short requests |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| A 1–19,800 | 78.50% | 18.89 / 58.38 / 102.16 | 90.631 | 5,496 | 20,756 | 12,056 |
| B 1–19,800 | 57.78% | 17.27 / 96.51 / 158.22 | 241.858 | 14,618 | 3,608 | 29,993 |
| A 4,200–6,000 | 38.52% | 36.74 / 106.59 / 146.44 | 48.019 | 2,386 | 1,052 | 6,393 |
| B 4,200–6,000 | 37.64% | 35.83 / 104.50 / 144.43 | 49.853 | 2,523 | 1,052 | 6,584 |
| A 4,800–5,400 | 33.67% | 46.92 / 106.83 / 132.27 | 19.755 | 976 | 28 | 2,635 |
| B 4,800–5,400 | 27.46% | 59.42 / 120.79 / 173.22 | 26.489 | 1,375 | 28 | 3,337 |
| A 9,600–11,400 | 63.76% | 24.16 / 54.63 / 118.15 | 17.103 | 1,005 | 1,052 | 2,651 |
| B 9,600–11,400 | 86.50% | 18.53 / 39.03 / 46.37 | 4.694 | 282 | 2,076 | 972 |

Each cell is the median of three per-run statistics. Intervals end after SDL pacing. Lost periods sum `max(0, floor(interval / VI period) - 1)`. Short requests count SDL get callbacks requiring additional input after the first scan in the range. Device underruns were not directly measured. Overlapping ranges are independent. A separate 500 ms pause at scan 1,500 yielded 11 intervals over two periods, zero short requests and 20.063 s for 20.058 s in scans 1,801–3,000.

A separate profile sampled the main thread 19,979 times across 4,200–6,000 and 9,600–11,400. RSP pages accounted for 17.6%, CPU entry 11.5%, vector multiplies 5.1%, SP transfers 5.0% and SP DMA beat copies 1.1%. External samples (11.5%) include driver calls. In 4,800–5,400, 18.91 process CPU seconds and 19.048 wall seconds elapsed for 10.029 console seconds. Audio batch submission took 1.8 ms there. RDP idle waits across the whole profile took 13.29 s. CPU demand and host contention both matter.

All six reports matched, including 31,081,283,584 CPU and 4,652,099,141 RSP instructions, 6,952 FullSyncs, 197,238 interrupts, DMA, PCM and SRAM. Separate A/B readbacks matched final RGBA (`20e5f44c…`) and all reported fields. All 19,799 adjacent VI pixel buffers differed, with 6,950 framebuffer address changes (595, 200 and 600 in the three ranges). Neither count identifies unique game renders. No frame skipping was used.

**Persistence.** The initial route made three SRAM reads and no writes. Leaving Link's house stopped at `0x801f339c` on scan 22,747. Verified offline discovery and `--precompile-overlays` (468 images) passed that transition. `fe9fbf6` applied bounded publication retries to generated sources after Windows denied a rename. In Kokiri Forest, Link collected one rupee and the original Start → B → Yes menu displayed “Game saved.” Two SRAM writes, normal close at scan 25,843 and a fresh process with the isolated 32 KiB image (`b39070fb…`) restored Link at home with 01 rupee at scan 2,800. A separate blank boot displayed three empty slots. Personal SRAM remained unchanged.

**Headless control.** At 800 million CPU instructions (476 scans), the cached `5cd64a7` probe, A, each experiment individually and all three combined matched every reported field and final pixels (`2dd58d5f…`). This checks equivalence at the diagnostic limit only.

**NFXE rev 1.** A visible Original GPU session with SDL readback and WASAPI reached Corneria with programmed Start, A and horizontal stick input. At scan 7,200 the aircraft position differed and the HUD showed 004 versus 000 with neutral input from scan 4,500. The scripted run reached 009 and 4,648,849 nonzero stereo pairs by scan 9,000. Direct Vulkan matched common state and PCM in 202.188 s for 150.419 s (74.40%, 1,489 lost periods, 83.88% external CPU). No physical input or listening test was performed.

## Historical window diagnostics

On CZLE rev 2 (Windows x64, RTX 4070), the 19,800-scan scripted route took 1,102.63 s at `7da4086`, 1,139.48 s with revised readback and 952.32 s with direct Vulkan presentation (hidden SDL window, virtual audio). The last run reached 34.8% of the diagnostic clock. The runs matched at 165 sampled CPU boundaries and on PCM, SRAM and all common final state fields. Readback runs also matched the final pixels. Host load varied and direct presentation had no pixel capture. The route read SRAM three times without a write.

With native-word RDRAM, dependency batching, local AOT register spans and bounded DMA/VI deadlines, the same route took 692.00 s (47.9%). RDP waits fell from 1,412,765 (412.76 s) to 19,965 (19.16 s). Final CPU and RSP retirement counts, FullSync count, PCM and SRAM hashes matched. The changed-byte counter measures net differences per submission and differed. The direct run did not compare pixels or all intermediate states. A separate 800-million-instruction readback matched final pixels and all reported fields except that counter. A live SDL session confirmed gamepad and audio but recorded no SRAM write.

Windowed CZLE with inlined register retirement, word SP DMA and revised SSE2 multiplies took 331.178 s for 330.942 s from first to last scan (19,800 scans). After reducing SDL audio batches from 1,024 to 256 stereo pairs, two runs with competing workloads took 352.309 and 360.844 s. All three execution reports matched. Load varied too much to attribute the speed difference to batching. After a controlled 500 ms pause at scan 1,500, intervals over two field periods in scans 1,801–3,000 fell from 132 to 2 with smaller batches. High SDL thread priority did not eliminate drops.

In scans 4,800–5,400 the main thread alone previously used 13.03 and 12.84 CPU seconds for 10.03 console seconds.

## Cross-platform validation · 2026-12-19

[CI run 50517519673](https://github.com/fabegalo/n64-native/actions/runs/50517519673) at `2903f1b` verified Release CLI packages, clean installations, runtime tests, AOT framebuffer bytes and SRAM/EEPROM restart on Windows, Linux and macOS x64 and ARM64. The nine GPU, SDL and checkpoint cases omitted from Windows x64 CI passed separately on local Windows x64. The packages contain the CLI. Distribution qualification and gameplay remain open on all six targets.

**NSME rev 0, headless Original GPU.** The working tree leading to `2903f1b` used the `0.20.3-dev` CLI, the verified NTSC PIF handoff, prior validated boot mappings and a fresh isolated EEPROM per limit. Windows x64 (MSVC, hardware Vulkan) and Ubuntu x64 WSL (Clang 21 as `c++`, llvmpipe) matched at 100 and 800 million CPU instructions. The latter reached 115,142,892 RSP instructions, 193,931 RDP commands, 154 FullSyncs and 317 VI scans. The final scan (`9ff6bde4…`), PCM (`39deadb2…`), EEPROM after 96 writes (`ed22a78d…`) and complete sorted JSON execution report (`ac85ffd7…`) matched. Both stopped at the instruction limit. Intermediate frames, controller input and real-time performance were not compared.

On Windows x64, checking only the aligned framebuffer range for protected bytes and allowing preserved stale markers reduced NSME rev 0 RDP waits from 106,898 to 422. Ignoring stale markers alone left all 106,898 waits. Without profiling, the 800-million-instruction headless Vulkan run took 29.06 s at `d12981e` and 5.48 / 5.55 s with batching, excluding preparation. At 350, 600 and 800 million instructions only `rdp_changed_bytes` differed because it counts net changes per submission. PCM and EEPROM matched throughout these checks. Scan hashes matched at 350 and 800 million, with no scan hash at 600 million. Interactive speed remains unverified.

**Visible Windows x64 SDL Vulkan, WASAPI, isolated saves.** After `d465be5`, blank fields advance the presentation deadline. Between the first and 600th visible scans, NSME rev 0 had 37 blank fields and NFXE rev 1 had 14. NFXE and CZLE rev 2 took 10.246 and 10.012 seconds, matching guest time. NSME took 14.149 seconds for 10.631 guest seconds. Under 73–80% total CPU load, alternating NSME runs before/after the mapped fetch change took 13.31/13.19 then 12.03/12.97 seconds. No consistent speedup there. All three 600-scan guest reports matched their respective baselines, including PCM. Direct presentation did not capture pixels. No physical input or listening test.

**PI boundary regression checks, Windows x64.** At `d37864d`, a BNEL not taken at the end of a PI page stopped on the next page's annulled BREAK. A separate branch missed its slot in the mapped application. Both synthetic programs now reach their expected breakpoints. A taken BEQL still executes BREAK at the page boundary. Interactive probes reject a diagnostic step limit before accepting input.

NSME rev 0 with the verified NTSC PIF, existing boot observations, Vulkan and isolated EEPROM matched all 70 report fields at 800 million instructions, including 317 VI scans and the final 640×240 image, PCM and EEPROM hashes. The 350-million report also matched. All 24 compiled objects in the preparation receipt at `407804a` matched `d37864d` byte for byte. The mapped fetch mask now uses class-qualified constants for Apple Clang. Parsing the mode once keeps interactive and bounded runs mutually exclusive. In an alternating 800-million-instruction check, the two runs at `d37864d` took 5.37 and 5.32 s, compared with 5.43 and 5.35 s after both corrections. No demonstrated speedup. This headless check does not establish interactive speed or physical controller behavior.

**NTKE rev 0.** Verified cross-page delay slots, PI provenance beyond the recent transfer history and absent-Pak handling reached visible video. At the same 124,215,760 instructions, mapped fetch checks reduced time between the first and 37th scans from 1.014 to 0.878 seconds for 0.602 guest seconds. All 65 report fields matched. At `97bf747`, ten discovery passes starting with 33 PI pages left one 36.4 MiB executable. The 250-million-instruction replay matched all 65 fields, including the Controller Pak menu image. Without input the same build reached 800 million instructions, 468 VI scans and 470,258 RDP commands. An isolated virtual pad pressed down (Y = -70, scans 260-264) and A (310-316) to continue without saving. Two more PI pages and a replay reached the copyright screen, 718,164 RDP commands and 56,393 stereo pairs with signal at scan 468.

At `abb0e15`, Turok 3 reached Chapter 1 with Danielle through the original menus. `DIV.S` at VI 625 previously stopped on 1 / +0 with Z masked. [VR4300 sections 8.2.3–4](https://hack64.net/docs/VR43XX.pdf#page=240) and [COP1 hardware tests](https://github.com/lemmy-64/n64-systemtest/blob/main/src/tests/cop1/mod.rs#L948-L955) distinguish signed infinity from invalid 0/0. Six additional verified PI pages brought the local inventory to 48. The standard 800-million-instruction replay without input matched all 65 previous report fields.

A headless Windows x64 Vulkan session continued the no-Pak route with 12-scan presses of Start at 540, 780, 960, 1,800 and 2,400 and A at 1,200, 1,380, 1,560 and 2,040. First-person play appeared by scan 2,520. C-Up for 120 scans at 3,060 advanced toward the seats and triggered an objective. Stick X = 38 at 3,240 for 48 scans turned the camera and Z at 3,420 for 36 scans swung the axe. An idle control matched all ten sampled 160 × 120 images through 3,060 and diverged at 3,120. In that control, Start at 3,660 and 3,840 paused and resumed play. The run closed at scan 4,200 with 5,162,016 RDP commands. It took 176.59 seconds of runtime for about 70 guest seconds under shared host load. Physical controls, live audio, Pak persistence and sustained play remain unverified.

## Real pace and installed package · Windows x64 · 2026-12-22

Ryzen 7 5700X3D, RTX 4070, LLVM 23.1.7, Original GPU, visible SDL Vulkan window, WASAPI, scripted input, runtime at `8081387`. Speed is console time over wall time. Host load is total CPU use including the game.

| Title | VI scans | Speed | Slowest 600 scans | VI P95 there | Host load |
|---|---:|---:|---:|---:|---|
| CZLE rev 2 | 6,000 | 100.0% | 99.8% (4,201-4,801) | 23.7 ms | Not recorded, no competing compiler |
| NFXE rev 1 | 3,600 | 100.0% | 100.0% | 19.7 ms (last 600) | 38-64% |
| NSME rev 0 | 3,600 | 99.3% | 94.9% (1,801-2,401) | 32.1 ms | 27-75% |

There is little margin. With other builds running, the same CZLE route fell to 84.4% overall and 43.8% in scans 4,801-5,401, and NFXE to 81.9%. Headless, CZLE took 59.15 s for 90.24 s of console time over 5,400 scans, with at least 106.8% in every interval. Arithmetic RSP waits and deferred device clocks reduced process CPU time from 62.88 to 57.76 s there (minimum of two paired runs) and kept instruction, RDP, interrupt and PCM results identical. Longer routes, physical controllers and listening tests were not repeated.

**Installed package.** `0.25.3-dev` from `3d7c75d` was extracted outside the checkout. The launcher imported NSME and an NTSC PIF, prepared the game in one job (920 s with other work running, 898 MB installed) and left no save. A session then showed the title and the attract demo, wrote the 512-byte EEPROM and closed normally. The compiler was copied with `bootstrap_llvm.py --from`. Only CI has exercised its download. Two defects found this way were fixed: `core.autocrlf=true` broke the source patch outside a repository, and preparation covered only the boot code.

## Next action

On Ubuntu WSL, hidden SDL Vulkan presentation passed on X11 but timed out on Wayland. Check surface visibility and presentation before claiming interactive support. Investigate large CPU compilation units on GCC 15.2, which exceeded the 600 s limit for NSME rev 0. Clang completed the same workload.

Profile instruction dispatch inside the busiest RSP pages and CPU entry checks at matched host load. Verify unchanged exception and DMA boundaries before enabling any faster path. Repeat CZLE and NFXE with a physical controller, check audio at the output device and distinguish game renders from VI pixel noise. Reset, sustained NTKE gameplay, other revisions and platforms remain unverified.
