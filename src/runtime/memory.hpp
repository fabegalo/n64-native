#pragma once

#include <cstdint>
#include <memory>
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
    Memory() : allocation(memory_size + alignment - 1) {
        void* data = allocation.data();
        auto space = allocation.size();
        ram = {static_cast<uint8_t*>(std::align(alignment, memory_size, data, space)), memory_size};
    }
    Memory(const Memory&) = delete;
    Memory& operator=(const Memory&) = delete;
};
} // namespace n64
