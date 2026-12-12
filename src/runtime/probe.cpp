#include "machine.hpp"
#include <charconv>

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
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
    const bool capture = argc == 2 && std::string_view(argv[1]) == "--vi-bytes";
#ifdef N64_ORIGINAL_GPU
    const bool scan = argc == 2 && std::string_view(argv[1]) == "--vi-scan";
#else
    const bool scan = false;
#endif
    if (!capture && !scan && argc != 1) return 2;
#ifdef _WIN32
    if (_setmode(_fileno(stdin), _O_BINARY) == -1 ||
        ((capture || scan) && _setmode(_fileno(stdout), _O_BINARY) == -1))
        return 1;
#endif
    try {
        n64::Machine state;
        if (steps) state.boot_steps = steps;
        try {
            execute(state);
            throw std::runtime_error("missing native exit");
        } catch (const n64::Halt& halt) {
#ifdef N64_ORIGINAL_GPU
            if (scan) {
                state.report(halt);
                if (!state.scan.empty())
                    std::cout.write(reinterpret_cast<const char*>(state.scan.data()), state.scan.size());
                if (!std::cout) return 1;
                return std::string_view(halt.reason) == "breakpoint" ? 0 : 3;
            }
#endif
            if (capture) {
                const auto data = state.vi_bytes();
                if (std::string_view(halt.reason) != "breakpoint" || data.empty()) return 3;
                std::cout.write(reinterpret_cast<const char*>(data.data()), data.size());
                return std::cout ? 0 : 1;
            }
            state.report(halt);
            return std::string_view(halt.reason) == "breakpoint" ? 0 : 3;
        }
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
