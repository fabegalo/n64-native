#include "n64/cartridge.hpp"
#include "sha256.hpp"
#include "../platform/path.hpp"

#include <algorithm>
#include <fstream>
#include <iomanip>
#include <random>
#include <sstream>
#include <stdexcept>

namespace n64 {
namespace fs = std::filesystem;
namespace {
std::string quote(const std::string& value) {
    std::ostringstream out;
    out << '"' << std::hex << std::setfill('0');
    for (unsigned char c : value) {
        if (c < 32)
            out << "\\u" << std::setw(4) << unsigned(c);
        else {
            if (c == '\\' || c == '"')
                out << '\\';
            out << static_cast<char>(c);
        }
    }
    out << '"';
    return out.str();
}

std::string digest(const std::string& record) {
    Sha256 hash;
    hash.update({reinterpret_cast<const std::uint8_t*>(record.data()), record.size()});
    return hash.finish();
}

bool is_id(const std::string& name) {
    return name.size() == 64 && name.find_first_not_of("0123456789abcdef") == std::string::npos;
}

void check_record(const fs::path& path, const std::string& id) {
    if (!fs::is_regular_file(fs::symlink_status(path)))
        throw std::runtime_error("Invalid catalog record");
    const auto size = fs::file_size(path);
    if (size > 1024 * 1024)
        throw std::runtime_error("Catalog record too large");
    std::ifstream file(path, std::ios::binary);
    std::string record(static_cast<std::size_t>(size), '\0');
    if (!file.read(record.data(), static_cast<std::streamsize>(record.size())) ||
        file.peek() != std::char_traits<char>::eof() || file.bad() || digest(record) != path.stem().string() ||
        !record.starts_with("{\"schema\":1,\"sha256\":\"" + id + "\","))
        throw std::runtime_error("Damaged or misplaced catalog record");
}
} // namespace

std::string describe(const Cartridge& cart) {
    std::ostringstream out;
    out << "{\"schema\":1,\"sha256\":" << quote(cart.sha256)
        << ",\"source_sha256\":" << quote(cart.source_sha256)
        << ",\"format\":" << quote(cart.format) << ",\"size\":" << cart.size
        << ",\"title\":" << quote(cart.title) << ",\"game_code\":" << quote(cart.game_code)
        << ",\"country_code\":" << unsigned(cart.country_code) << ",\"region\":" << quote(cart.region)
        << ",\"revision\":" << unsigned(cart.revision) << std::hex << std::setfill('0')
        << ",\"entry_point\":\"0x" << std::setw(8) << cart.entry_point
        << "\",\"crc1\":\"0x" << std::setw(8) << cart.crc1
        << "\",\"crc2\":\"0x" << std::setw(8) << cart.crc2 << "\"}";
    return out.str();
}

Cartridge import_cartridge(const fs::path& source, const fs::path& catalog) {
    const auto path = fs::canonical(io_path(source));
    const auto cart = inspect(path);
    const auto utf8 = path.u8string();
    std::string record = describe(cart);
    record.pop_back();
    record += ",\"path\":" + quote(std::string(utf8.begin(), utf8.end())) + "}\n";
    if (catalog.empty())
        throw std::runtime_error("Catalog path cannot be empty");
    const auto dir = io_path(catalog) / cart.sha256;
    fs::create_directories(dir);
    if (!fs::is_directory(fs::symlink_status(dir)))
        throw std::runtime_error("Expected a catalog directory, not a link");
    const auto target = dir / (digest(record) + ".json");
    if (fs::exists(fs::symlink_status(target))) {
        check_record(target, cart.sha256);
        return cart;
    }

    // Only complete records enter the index. Parallel imports of the same bytes converge.
    const auto stage = dir / (".import-" + std::to_string(std::random_device{}()));
    if (!fs::create_directory(stage))
        throw std::runtime_error("Unable to reserve catalog staging directory");
    const auto temp = stage / "record";
    try {
        std::ofstream file(temp, std::ios::binary);
        file << record;
        file.close();
        if (!file)
            throw std::runtime_error("Cannot write catalog record");
        std::error_code error;
        fs::rename(temp, target, error);
        if (error) {
            if (!fs::exists(target))
                throw fs::filesystem_error("Cannot publish catalog record", error);
            check_record(target, cart.sha256);
            fs::remove(temp);
        }
        fs::remove(stage);
    } catch (...) {
        std::error_code ignored;
        fs::remove(temp, ignored);
        fs::remove(stage, ignored);
        throw;
    }
    return cart;
}

std::vector<std::string> list_catalog(const fs::path& catalog) {
    std::vector<std::string> ids;
    for (const auto& dir : fs::directory_iterator(io_path(catalog))) {
        if (!fs::is_directory(dir.symlink_status()))
            continue;
        const auto id = dir.path().filename().string();
        if (!is_id(id))
            continue;
        bool found = false;
        for (const auto& entry : fs::directory_iterator(dir)) {
            if (entry.path().extension() == ".json") {
                check_record(entry.path(), id);
                found = true;
            }
        }
        if (found)
            ids.push_back(id);
    }
    std::sort(ids.begin(), ids.end());
    return ids;
}
} // namespace n64
