#pragma once

#include <filesystem>

namespace n64 {
// Windows may still enforce MAX_PATH even when the caller supports long paths.
inline std::filesystem::path io_path(const std::filesystem::path& input) {
#ifdef _WIN32
    if (input.empty() || input.native().starts_with(LR"(\\?\)") || input.native().starts_with(LR"(\\.\)"))
        return input;
    const auto path = std::filesystem::absolute(input).lexically_normal().make_preferred().native();
    if (path.starts_with(LR"(\\)"))
        return LR"(\\?\UNC\)" + path.substr(2);
    return LR"(\\?\)" + path;
#else
    return input;
#endif
}
} // namespace n64
