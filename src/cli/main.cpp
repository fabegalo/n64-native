#include "n64/cartridge.hpp"

#include <iostream>

#ifdef _WIN32
int wmain(int argc, wchar_t** argv) {
#else
int main(int argc, char** argv) {
#endif
    constexpr auto usage = "Usage: n64-native inspect ROM | import ROM CATALOG | list CATALOG | --version\n";
    try {
        const std::filesystem::path command = argc > 1 ? argv[1] : std::filesystem::path{};
        if (argc == 2 && command == "--version")
            std::cout << "n64-native " << N64_VERSION << '\n';
        else if (argc == 2 && command == "--help")
            std::cout << usage;
        else if (argc == 3 && command == "inspect")
            std::cout << n64::describe(n64::inspect(argv[2])) << '\n';
        else if (argc == 4 && command == "import")
            std::cout << n64::describe(n64::import_cartridge(argv[2], argv[3])) << '\n';
        else if (argc == 3 && command == "list") {
            for (const auto& id : n64::list_catalog(argv[2]))
                std::cout << id << '\n';
        } else {
            std::cerr << usage;
            return 2;
        }
        return std::cout.flush() ? 0 : 1;
    } catch (const std::exception& error) {
        std::cerr << "n64-native: " << error.what() << '\n';
        return 1;
    }
}
