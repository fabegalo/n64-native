#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace n64 {
struct Cartridge {
    std::string format;
    std::uintmax_t size;
    std::string title;
    std::string game_code;
    std::uint8_t country_code;
    std::string region;
    std::uint8_t revision;
    std::uint32_t entry_point;
    std::uint32_t crc1, crc2;
    std::string source_sha256;
    std::string sha256;
};

Cartridge inspect(const std::filesystem::path& source);
std::string describe(const Cartridge& cartridge);
Cartridge import_cartridge(const std::filesystem::path& source, const std::filesystem::path& catalog);
std::vector<std::string> list_catalog(const std::filesystem::path& catalog);
} // namespace n64
