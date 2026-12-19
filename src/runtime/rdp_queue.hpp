#pragma once

#include "original_gpu.hpp"
#include "memory.hpp"
#include <algorithm>
#include <bitset>
#include <array>
#include <stdexcept>

namespace n64 {
// Pending commands own their words. No asynchronous host access to imported
// memory escapes submit(). Track dependencies until the next timeline wait.
struct RdpQueue {
    static constexpr unsigned page = 4096, capacity = 1u << 18;
    std::bitset<Memory::ram_size/page> reads, writes;
    // Valid only while writes[i] is set. A later target on the same page
    // can extend beyond the bytes checked for an earlier draw.
    std::bitset<Memory::ram_size/page> partial;
    // Pages an unfinished VI scanout reads. Only writes to them must wait.
    std::bitset<Memory::ram_size/page> scanned;
    std::vector<uint32_t> pending;
    uint32_t texture = 0, width = 0, size = 0;

    uint32_t color = 0, depth = 0, stride = 0, bytes = 0, height = 0;
    bool depth_bound = false;
    // Valid only for this pending batch and the current color/depth bounds.
    // CPU/DMA writes to those pages flush it, as do overlapping TMEM reads.
    bool targets_checked = false;

    void release_targets() {
        writes.reset();
        targets_checked = false;
    }

    bool output(uint32_t address) const {
        return address < Memory::ram_size && writes[address/page];
    }

    // Renderer::update_deduced_height clamps every primitive to scissor.yhi.
    // Reject wrapped or misaligned targets. Only merge writes without code
    // side effects. Optional bits are set or preserved by RDP output.
    // A batch marks net changes, like one submission does,
    // so cold data rewritten with equal values stays unmarked.
    bool target(uint32_t address, unsigned length, std::span<const uint8_t> flags,
                uint8_t ready, uint8_t optional) {
        if (!length || (address & 7) || length > Memory::ram_size ||
            address > Memory::ram_size-length) return false;
        const uint64_t all = 0x0101010101010101ull;
        // Keep page-wide hazards but inspect only the target's aligned
        // beats. Executable bytes can precede the framebuffer on page zero.
        const auto end = (address + length + 7u) & ~7u;
        for (auto i = address/page; i <= (end-1)/page; ++i) {
            if (reads[i]) return false;
            if (writes[i] && !partial[i]) continue;
            const auto first = std::max(address, i*page);
            const auto last = std::min(end, (i+1)*page);
            for (unsigned at = first; at < last; at += 8) {
                uint64_t state;
                std::memcpy(&state, flags.data()+at, 8);
                if ((state | all*optional) != all*ready) return false;
            }
            partial.set(i, last - first != page);
            writes.set(i);
        }
        return true;
    }

    bool conflict(uint32_t address) const {
        return address < Memory::ram_size &&
               (reads[address/page] || writes[address/page] || scanned[address/page]);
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
    size_t immediate(std::span<const uint32_t> words, std::span<const uint8_t> flags = {},
                     uint8_t ready = 0, uint8_t optional = 0) {
        const auto total = words.size();
        size_t fence = 0;
        bool load = false;
        while (!words.empty()) {
            const auto a = words.front(), op = a >> 24 & 63;
            const auto count = command_words(op);
            if (!count || count > words.size()) throw std::runtime_error("Invalid RDP extent");
            if (op == 0x3f) {
                targets_checked = false;
                color = words[1] & 0xffffff;
                stride = (a & 1023) + 1;
                bytes = (1u << ((a >> 19) & 3)) / 2;
            } else if (op == 0x3e) {
                targets_checked = false;
                depth = words[1] & 0xffffff;
                depth_bound = true;
            } else if (op == 0x2d) {
                targets_checked = false;
                height = ((words[1] & 4095) + 3) / 4;
            } else if (op == 0x3d) {
                texture = words[1] & 0xffffff;
                width = (a & 1023) + 1;
                size = (a >> 19) & 3;
            } else if (op == 0x30 || op == 0x33 || op == 0x34) {
                load = true;
                track(op, a, words[1]);
                if ((reads & writes).any()) {
                    // Finish framebuffer feedback before the TMEM load.
                    // The caller retries this command after the barrier.
                    return total - words.size();
                }
            } else if ((op >= 8 && op <= 15) || op == 0x24 || op == 0x25 || op == 0x36 || op == 0x29) {
                if (op != 0x29 && !fence && ready && flags.size() >= Memory::ram_size &&
                    depth_bound && bytes >= 2 &&
                    (targets_checked ||
                     (target(color, stride*height*bytes, flags, ready, optional) &&
                      target(depth, stride*height*2, flags, ready, optional)))) {
                    targets_checked = true;
                    words = words.subspan(count);
                    continue;
                }
                release_targets();
                fence = total - words.size() + count;
                load = false;
                reads.reset();
            }
            words = words.subspan(count);
        }
        // Commands after the last fence that neither draw nor load only set
        // RDP state: they wait in the queue even when it is empty.
        return writes.any() || load || !fence ? fence : total;
    }
};
} // namespace n64
