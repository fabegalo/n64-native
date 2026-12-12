#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <stdexcept>

namespace n64 {
struct Rsp {
    bool halted = true, broken = false, interrupt = false, single = false, on_break = false;
    bool semaphore = false;
    bool bubble = false;
    uint32_t ticks = 0, last_load = 0;
    std::array<uint32_t, 32> scalar_ready{}, vector_ready{};
    uint32_t pc = 0, next = 4, retired = 0, signals = 0, phase = 0;
    uint32_t local = 0, dram = 0, transfers = 0;
    // IMEM can hold a task loader and a separately replaced payload.
    std::array<uint16_t, 1024> image_base{}, image_end{};
    std::array<uint8_t, 1024> variant{};
    uint32_t load_start = 0, task_instructions = 0, image_matches = 0;
    uint32_t length = 0, remaining = 0, rows = 0, skip = 0;
    bool to_ram = false;
    std::array<uint32_t, 32> r{};
    uint32_t known = 1;
    using Vector = std::array<uint16_t, 8>;
    std::array<Vector, 32> v{};
    Vector accumulator{};
    uint16_t carry = 0;

    uint32_t get(unsigned i) const {
        if (!(known & (1u << i))) throw std::runtime_error("unknown RSP register");
        return r[i];
    }
    void put(unsigned i, uint32_t value) {
        if (i) {
            r[i] = value;
            known |= 1u << i;
        }
    }
    template<unsigned op> void vector_op(unsigned d, unsigned s, unsigned t, unsigned e) {
        const auto source = v[t]; // Broadcast may reuse an overwritten lane.
        uint16_t flags = 0;
        for (unsigned i = 0; i < 8; ++i) {
            const auto lane = e >= 8 ? e & 7 : e >= 4 ? (i & 4) | (e & 3) :
                              e >= 2 ? (i & 6) | (e & 1) : i;
            const auto x = v[s][i], y = source[lane];
            if constexpr (op == 0x11) {
                const int difference = int16_t(x) - int16_t(y) - ((carry >> i) & 1);
                accumulator[i] = uint16_t(difference);
                v[d][i] = uint16_t(std::clamp(difference, -32768, 32767));
            } else if constexpr (op == 0x14) {
                const unsigned sum = x + y;
                flags |= uint16_t((sum >> 16) << i);
                v[d][i] = accumulator[i] = uint16_t(sum);
            } else {
                static_assert(op == 0x2c || op == 0x2d);
                v[d][i] = accumulator[i] = uint16_t(x ^ y ^ (op == 0x2d ? 0xffff : 0));
            }
        }
        if constexpr (op == 0x11 || op == 0x14) carry = flags;
    }
    void control(uint32_t value) {
        const auto pair = [value](bool& target, unsigned shift) {
            const unsigned cmd = (value >> shift) & 3;
            if (cmd == 1 || cmd == 2) target = cmd == 2;
        };
        pair(halted, 0);
        if (value & 4) broken = false;
        pair(interrupt, 3);
        pair(single, 5);
        pair(on_break, 7);
        for (unsigned i = 0; i < 8; ++i) {
            bool bit = (signals >> i) & 1;
            pair(bit, 9 + 2*i);
            signals = (signals & ~(1u << i)) | (uint32_t(bit) << i);
        }
    }
};
} // namespace n64
