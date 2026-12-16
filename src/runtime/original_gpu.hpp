#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <span>
#include <vector>

struct VkInstance_T;
struct VkSurfaceKHR_T;
namespace n64 {
struct VulkanWindow {
    virtual ~VulkanWindow() = default;
    virtual const char* const* extensions(uint32_t& count) = 0;
    virtual VkSurfaceKHR_T* create_surface(VkInstance_T*) = 0;
    virtual void drawable_size(unsigned& width, unsigned& height) = 0;
};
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
    explicit OriginalGpu(Memory&, VulkanWindow* = nullptr);
    ~OriginalGpu();
    void submit(std::span<const uint32_t> words, ChangeCallback changed = nullptr, void* opaque = nullptr);
    std::vector<uint8_t> scanout(const std::array<uint32_t, 14>& vi, unsigned& width, unsigned& height);
    // With a coherent RDRAM import, a field's scanout can finish later. The
    // GPU still reads RDRAM bytes [offset, offset+length), modulo its size,
    // after start_scanout returns: they must not change before finish_scanout.
    bool defers_scanout() const;
    void start_scanout(const std::array<uint32_t, 14>& vi, unsigned& width, unsigned& height,
                       uint32_t& offset, uint32_t& length);
    // The bytes start_scanout would read for these registers.
    static void scan_range(const std::array<uint32_t, 14>& vi, uint32_t& offset, uint32_t& length);
    void finish_scanout();
    // The last started field's read-back pixels, or none for a blank or
    // presented field. Finishes that scanout first.
    void scanout_pixels(std::vector<uint8_t>& pixels);
};
}
