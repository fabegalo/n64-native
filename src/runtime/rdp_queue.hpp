#pragma once

#include "original_gpu.hpp"
#include "memory.hpp"
#include <bitset>
#include <stdexcept>

namespace n64 {
// No framebuffer writes are outstanding between calls. Only the texture
// source and commands preceding the next draw can survive a DP END write.
struct RdpQueue {
    static constexpr unsigned page = 4096, capacity = 16384;
    std::bitset<Memory::ram_size/page> reads;
    std::vector<uint32_t> pending;
    uint32_t texture = 0, width = 0, size = 0;

    bool conflict(uint32_t address) const {
        return address < Memory::ram_size && reads[address/page];
    }

    void track(unsigned op, uint32_t a, uint32_t b) {
        // Match the renderer's TMEM upload extent. Block coordinates are
        // integer texels. Tile and palette coordinates have two fraction bits.
        const unsigned shift = op == 0x33 ? 0 : 2;
        const auto x = ((a >> 12) & 4095) >> shift, y = (a & 4095) >> shift;
        const auto last = ((b >> 12) & 4095) >> shift;
        const auto bottom = op == 0x33 ? y : (b & 4095) >> shift;
        if (!width || !size || last < x || bottom < y) {
            reads.set();
            return;
        }
        const uint32_t first = texture + ((y*width+x) << (size-1));
        const uint32_t bytes = (((bottom-y)*width + last-x+1) << (size-1));
        const uint32_t extent = (bytes+7) & ~7u;
        if (extent >= Memory::ram_size-128) {
            reads.set();
            return;
        }
        const auto begin = (first-64) & (Memory::ram_size-1);
        for (unsigned i = begin/page; i*page < begin+extent+128; ++i)
            reads.set(i % reads.size());
    }

    // Return the prefix that must retire now. A trailing upload can travel
    // with the next draw, even when this END also completed an earlier draw.
    size_t immediate(std::span<const uint32_t> words) {
        const auto total = words.size();
        size_t fence = 0;
        bool load = false;
        while (!words.empty()) {
            const auto a = words.front(), op = a >> 24 & 63;
            const auto count = command_words(op);
            if (!count || count > words.size()) throw std::runtime_error("Invalid RDP extent");
            if (op == 0x3d) {
                texture = words[1] & 0xffffff;
                width = (a & 1023) + 1;
                size = (a >> 19) & 3;
            } else if (op == 0x30 || op == 0x33 || op == 0x34) {
                load = true;
                track(op, a, words[1]);
            } else if ((op >= 8 && op <= 15) || op == 0x24 || op == 0x25 || op == 0x36 || op == 0x29) {
                fence = total - words.size() + count;
                load = false;
                reads.reset();
            }
            words = words.subspan(count);
        }
        return load || (!fence && !pending.empty()) ? fence : total;
    }
};
} // namespace n64
