#include "machine.hpp"
#include <charconv>
#ifdef N64_ACHIEVEMENTS
#include "achievements.hpp"
#include <optional>
#endif
#ifdef N64_SDL
#include "sdl_session.hpp"
#endif

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

#ifdef N64_CHECKPOINT
#include "checkpoint.hpp"
static n64::RdpJournal journal;
static const char* recording;
static const char* restoring;
#endif
#include "program.inc"

int main(int argc, char** argv) {
    uint32_t steps = 0;
    if (argc >= 3 && std::string_view(argv[1]) == "--steps") {
        const std::string_view value(argv[2]);
        auto end = value.data() + value.size();
        const auto parsed = std::from_chars(value.data(), end, steps);
        if (parsed.ec != std::errc{} || parsed.ptr != end || !steps || steps > 800'000'000) return 2;
        argc -= 2;
        argv += 2;
    }
    const std::string_view mode = argc == 2 ? argv[1] : "";
    const bool capture = mode == "--vi-bytes";
#ifdef N64_ORIGINAL_GPU
    const bool scan = mode == "--vi-scan";
#else
    const bool scan = false;
#endif
    // Interactive sessions stop on host events, not a diagnostic budget.
#ifdef N64_ACHIEVEMENTS
    const bool achievements = mode == "--play-achievements";
    const bool play = (mode == "--play" || achievements) && !steps;
#else
    const bool play = mode == "--play" && !steps;
#endif
#if !defined(N64_SDL) || !defined(N64_ORIGINAL_GPU)
    if (play) return 2;
#endif
    if (!capture && !scan && !play && argc != 1) return 2;
#ifdef _WIN32
    if (_setmode(_fileno(stdin), _O_BINARY) == -1 || _setmode(_fileno(stdout), _O_BINARY) == -1)
        return 1;
#endif
    try {
#ifdef N64_CHECKPOINT
        recording = std::getenv("N64_RECORD");
        restoring = std::getenv("N64_RESTORE");
        if (play || (recording && restoring)) return 2;
        if (recording) n64::RdpJournal::recording = &journal;
#endif
#ifdef N64_SDL
        std::unique_ptr<n64::SdlSession> session;
#endif
        n64::Machine state;
        const auto experiment = [](const char* name) {
            const auto* value = std::getenv(name);
            return value && std::string_view(value) == "1";
        };
        state.allow_rsp_hle = experiment("N64_RSP_HLE");
        state.allow_overlay_spans = experiment("N64_OVERLAY_SPANS");
        const bool parallel = experiment("N64_RSP_PARALLEL");
        if (parallel) state.enable_parallel_rsp();
#ifdef N64_EEPROM_SIZE
        auto& eeprom = state.si.eeprom;
        static_assert(N64_EEPROM_SIZE == std::tuple_size_v<decltype(eeprom.bytes)>);
        eeprom.installed = true;
        if (!std::cin.read(reinterpret_cast<char*>(eeprom.bytes.data()), eeprom.bytes.size())) return 1;
#endif
#ifdef N64_SDL
#ifdef N64_ACHIEVEMENTS
        std::optional<n64::AchievementHost> tracking;
#endif
        if (play) {
            session = std::make_unique<n64::SdlSession>(false, true);
            state.host = session.get();
#ifdef N64_ACHIEVEMENTS
            if (achievements)
                state.host = &tracking.emplace(*session, state, state.cartridge);
#endif
            if (session->presents_vulkan()) state.display = session.get();
        }
#endif
#ifdef N64_SRAM_SIZE
        state.sram.resize(N64_SRAM_SIZE);
        if (!std::cin.read(reinterpret_cast<char*>(state.sram.data()), state.sram.size())) return 1;
#endif
        if (steps) state.boot_steps = steps;
        try {
            execute(state);
            throw std::runtime_error("missing native exit");
        } catch (const n64::Halt& halt) {
            // Report the RSP at the CPU boundary of the stop.
            state.sync_rsp();
            if (state.allow_overlay_spans)
                std::cerr << "Overlay span instructions " << state.overlay_words << '\n';
            if (parallel || state.allow_rsp_hle)
                std::cerr << "RSP experiments: HLE groups " << state.hle_groups
                          << ", worker jobs " << state.worker_jobs
                          << ", advanced boundaries " << state.worker_boundaries
                          << ", rollbacks " << state.worker_aborts << '\n';
#ifdef N64_ORIGINAL_GPU
            state.flush_dp();
            if (state.gpu) state.collect_scan();
#endif
            if (std::string_view(halt.reason).find("result out of range") != std::string_view::npos) {
                const std::array<fpr*, 32> regs{&state.f0, &state.f1, &state.f2, &state.f3, &state.f4, &state.f5, &state.f6, &state.f7, &state.f8, &state.f9, &state.f10, &state.f11, &state.f12, &state.f13, &state.f14, &state.f15, &state.f16, &state.f17, &state.f18, &state.f19, &state.f20, &state.f21, &state.f22, &state.f23, &state.f24, &state.f25, &state.f26, &state.f27, &state.f28, &state.f29, &state.f30, &state.f31};
                std::cerr << "Floating operands";
                for (unsigned reg = 0; reg < regs.size(); ++reg) {
                    const auto slot = state.fp_slot<32>(reg);
                    if (state.fp_known & (1ull << slot))
                        std::cerr << " f" << std::dec << reg << "=0x" << std::hex
                                  << uint32_t(state.get_fp<32>(reg, *regs[reg], *regs[reg & ~1u]));
                }
                std::cerr << std::dec << '\n';
            }
            if (capture) {
                const auto data = state.vi_bytes();
                if (std::string_view(halt.reason) != "breakpoint" || data.empty()) return 3;
                std::cout.write(reinterpret_cast<const char*>(data.data()), data.size());
                return std::cout ? 0 : 1;
            }
#ifdef N64_CHECKPOINT
            if (recording && std::string_view(halt.reason) == "unresolved native target") {
                auto target = halt.detail;
                n64::offline::transfer(state, target, journal, recording, false);
            }
#endif
            state.report(halt);
            if (state.si.eeprom.writes)
                std::cout.write(reinterpret_cast<const char*>(state.si.eeprom.bytes.data()), state.si.eeprom.bytes.size());
            if (state.pi.sram_writes)
                std::cout.write(reinterpret_cast<const char*>(state.sram.data()), state.sram.size());
#ifdef N64_ORIGINAL_GPU
            if (scan && !state.scan.empty())
                std::cout.write(reinterpret_cast<const char*>(state.scan.data()), state.scan.size());
#endif
            if (!std::cout) return 1;
            return std::string_view(halt.reason) == "breakpoint" ||
                   std::string_view(halt.reason) == "session closed" ? 0 : 3;
        }
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
