#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <span>
#include <vector>

namespace n64 {
struct Memory;
// Sizes are in 32-bit words. Reserved opcodes must never reach the
// internal control commands of the renderer.
constexpr unsigned command_words(unsigned op) {
    if (op >= 8 && op <= 15)
        return 8 + ((op & 4) ? 16 : 0) + ((op & 2) ? 16 : 0) + ((op & 1) ? 4 : 0);
    if (op == 0x24 || op == 0x25) return 4;
    if (op == 0 || (op >= 0x26 && op <= 0x3f && op != 0x31)) return 2;
    return 0;
}
class OriginalGpu {
    struct Impl;
    std::unique_ptr<Impl> impl;
public:
    using ChangeCallback = void (*)(void*, uint32_t);
    explicit OriginalGpu(Memory&);
    ~OriginalGpu();
    void submit(std::span<const uint32_t> words, ChangeCallback changed = nullptr, void* opaque = nullptr);
    std::vector<uint8_t> scanout(const std::array<uint32_t, 14>& vi, unsigned& width, unsigned& height);
};
}
