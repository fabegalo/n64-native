#include "machine.hpp"

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

#include "program.inc"

int main(int argc, char** argv) {
    const bool capture = argc == 2 && std::string_view(argv[1]) == "--vi-bytes";
    if (!capture && argc != 1) return 2;
#ifdef _WIN32
    if (_setmode(_fileno(stdin), _O_BINARY) == -1 ||
        (capture && _setmode(_fileno(stdout), _O_BINARY) == -1))
        return 1;
#endif
    try {
        n64::Machine state;
        try {
            execute(state);
            throw std::runtime_error("missing native exit");
        } catch (const n64::Halt& halt) {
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
