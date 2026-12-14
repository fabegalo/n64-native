#pragma once

#include <cstdint>
#include <memory>
#include <bit>
#include <cstring>
#include <span>
#include <vector>

namespace n64 {
// Keep the contiguous checked CPU/SP address space. Only the RDRAM prefix
// may be imported by a GPU. The allocation cannot move during a session.
struct Memory {
    static constexpr uint32_t ram_size = 4 * 1024 * 1024;
    static constexpr uint32_t dmem_size = 4096;
    static constexpr uint32_t memory_size = ram_size + 2 * dmem_size;
    static constexpr uint32_t alignment = 65536;
private:
    std::vector<uint8_t> allocation;
public:
    std::span<uint8_t> ram;
    // Only RDRAM uses the renderer's native 32-bit words. Metadata,
    // cartridge, DMEM and IMEM are indexed in guest byte order.
    static constexpr unsigned lane = std::endian::native == std::endian::little ? 3 : 0;
    uint8_t& guest_byte(uint32_t at) const {
        return ram[at < ram_size ? at ^ lane : at];
    }
    uint32_t native_word(uint32_t at) const {
        uint32_t word;
        std::memcpy(&word, ram.data()+at, 4);
        return word;
    }
    bool matches_bytes(uint32_t at, const uint8_t* expected, size_t count) const {
        for (size_t i = 0; i < count; ++i)
            if (guest_byte(at+uint32_t(i)) != expected[i]) return false;
        return true;
    }
    void read_bytes(uint32_t at, std::span<uint8_t> out) const {
        for (auto& b : out) b = guest_byte(at++);
    }
    void write_bytes(uint32_t at, std::span<const uint8_t> in) {
        for (auto b : in) guest_byte(at++) = b;
    }
    std::vector<uint8_t> snapshot(uint32_t at, uint32_t count) const {
        std::vector<uint8_t> bytes(count);
        read_bytes(at, bytes);
        return bytes;
    }
    Memory() : allocation(memory_size + alignment - 1) {
        void* data = allocation.data();
        auto space = allocation.size();
        ram = {static_cast<uint8_t*>(std::align(alignment, memory_size, data, space)), memory_size};
    }
    Memory(const Memory&) = delete;
    Memory& operator=(const Memory&) = delete;
};
} // namespace n64
