#include "n64/cartridge.hpp"
#include "sha256.hpp"
#include "../platform/path.hpp"

#include <algorithm>
#include <array>
#include <fstream>
#include <stdexcept>

namespace n64 {
namespace fs = std::filesystem;
namespace {
using Byte = std::uint8_t;

std::uint32_t word(const Byte* p) {
    return (std::uint32_t{p[0]} << 24) | (std::uint32_t{p[1]} << 16) |
           (std::uint32_t{p[2]} << 8) | p[3];
}

std::string display_text(std::span<const Byte> field) {
    while (!field.empty() && (field.back() == ' ' || field.back() == 0))
        field = field.first(field.size() - 1);
    std::string text;
    for (Byte b : field)
        text += b >= 32 && b <= 126 ? static_cast<char>(b) : '?';
    return text;
}

std::string region(Byte code) {
    switch (code) {
    case 'A': return "North America / Japan";
    case 'B': return "Brazil";
    case 'C': return "China";
    case 'D': return "Germany";
    case 'E': return "North America";
    case 'F': return "France";
    case 'G': return "Gateway 64 NTSC";
    case 'H': return "Netherlands";
    case 'I': return "Italy";
    case 'J': return "Japan";
    case 'K': return "Korea";
    case 'L': return "Gateway 64 PAL";
    case 'N': return "Canada";
    case 'P': return "Europe";
    case 'S': return "Spain";
    case 'U': return "Australia";
    case 'X': case 'Y': return "Europe / Australia";
    default: return "Unknown";
    }
}
} // namespace

Cartridge inspect(const fs::path& input) {
    const auto source = io_path(input);
    if (!fs::is_regular_file(source))
        throw std::runtime_error("Expected a regular cartridge file");
    const auto size = fs::file_size(source);
    if (size < 64)
        throw std::runtime_error("Truncated 64-byte cartridge header");
    if (size % 4 != 0)
        throw std::runtime_error("Cartridge must contain complete 32-bit words");
    if (size > 256ull * 1024 * 1024)
        throw std::runtime_error("Images above the 256 MiB inspection limit are unsupported");

    const auto modified = fs::last_write_time(source);
    std::ifstream file(source, std::ios::binary);
    if (!file)
        throw std::runtime_error("Cannot open cartridge for reading");

    Sha256 raw, canonical;
    std::array<Byte, 64 * 1024> buffer;
    Cartridge cart{};
    cart.size = size;
    std::size_t unit = 1;
    for (std::uintmax_t offset = 0; offset < size;) {
        const auto n = static_cast<std::size_t>(std::min<std::uintmax_t>(buffer.size(), size - offset));
        if (!file.read(reinterpret_cast<char*>(buffer.data()), static_cast<std::streamsize>(n)))
            throw std::runtime_error("Incomplete cartridge read");
        auto bytes = std::span(buffer).first(n);
        raw.update(bytes);
        if (offset == 0) {
            switch (word(bytes.data())) {
            case 0x80371240: cart.format = "Z64"; break;
            case 0x37804012: cart.format = "V64"; unit = 2; break;
            case 0x40123780: cart.format = "N64"; unit = 4; break;
            default: throw std::runtime_error("Unsupported cartridge signature or byte order");
            }
        }
        if (unit != 1) {
            for (std::size_t i = 0; i < n; i += unit)
                std::reverse(bytes.data() + i, bytes.data() + i + unit);
            canonical.update(bytes);
        }
        if (offset == 0) {
            cart.title = display_text(bytes.subspan(0x20, 20));
            cart.game_code = display_text(bytes.subspan(0x3b, 4));
            cart.country_code = bytes[0x3e];
            cart.region = region(cart.country_code);
            cart.revision = bytes[0x3f];
            cart.entry_point = word(bytes.data() + 0x08);
            cart.crc1 = word(bytes.data() + 0x10);
            cart.crc2 = word(bytes.data() + 0x14);
        }
        offset += n;
    }
    if (file.peek() != std::char_traits<char>::eof() || file.bad() ||
        fs::file_size(source) != size || fs::last_write_time(source) != modified)
        throw std::runtime_error("Cartridge changed or failed during inspection");
    cart.source_sha256 = raw.finish();
    cart.sha256 = unit == 1 ? cart.source_sha256 : canonical.finish();
    return cart;
}
} // namespace n64
