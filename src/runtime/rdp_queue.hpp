#pragma once

#include "original_gpu.hpp"
#include "memory.hpp"
#include <algorithm>
#include <bitset>
#include <utility>
#include <vector>
#include <array>
#include <stdexcept>

namespace n64 {
// Pending commands own their words. No asynchronous host access to imported
// memory escapes submit(). Track dependencies until the next timeline wait.
struct RdpQueue {
    static constexpr unsigned page = 4096, capacity = 1u << 18;
    std::bitset<Memory::ram_size/page> reads, writes;
    // Byte extents of the queued draw targets; the page bits filter them.
    // A verified page had every flag checked by target() and no other byte
    // of it was used since, so a later target may skip it.
    std::vector<std::pair<uint32_t, uint32_t>> extents;
    std::bitset<Memory::ram_size/page> verified;
    // Pages an unfinished VI scanout reads. Only writes to them must wait.
    std::bitset<Memory::ram_size/page> scanned;
    std::vector<uint32_t> pending;
    uint32_t texture = 0, width = 0, size = 0;

    uint32_t color = 0, depth = 0, stride = 0, bytes = 0, height = 0;
    bool depth_bound = false;

    void clear_writes() {
        writes.reset();
        verified.reset();
        extents.clear();
    }

    // Whether a queued draw may write a byte of [address, address+length).
    // Another byte of a target page is used now: target() checks that page
    // again before it merges more output into it.
    bool written(uint32_t address, uint32_t length = 1) {
        if (address >= Memory::ram_size || !length) return false;
        const auto end = address + std::min(length, Memory::ram_size-address);
        bool hit = false;
        for (auto i = address/page; i <= (end-1)/page; ++i) hit |= writes[i];
        if (!hit) return false;
        for (const auto& [first, last] : extents)
            if (address < last && first < end) return true;
        for (auto i = address/page; i <= (end-1)/page; ++i) verified.reset(i);
        return false;
    }

    bool output(uint32_t address) { return written(address); }

    // Renderer::update_deduced_height clamps every primitive to scissor.yhi.
    // Reject wrapped or misaligned targets. Only merge writes without code
    // side effects: each byte is `ready` or lacks only the `mark` bits that
    // RDP output sets. A batch marks net changes, like one submission does,
    // so cold data rewritten with equal values stays unmarked.
    bool target(uint32_t address, unsigned length, std::span<const uint8_t> flags,
                uint8_t ready, uint8_t mark) {
        if (!length || (address & 7) || length > Memory::ram_size ||
            address > Memory::ram_size-length) return false;
        const uint64_t all = 0x0101010101010101ull;
        for (auto i = address/page; i <= (address+length-1)/page; ++i) {
            if (reads[i]) return false;
            if (writes[i] && verified[i]) continue;
            for (unsigned at = i*page; at < (i+1)*page; at += 8) {
                uint64_t state;
                std::memcpy(&state, flags.data()+at, 8);
                if ((state | all*mark) != all*ready) return false;
            }
            writes.set(i);
            verified.set(i);
        }
        if (std::find(extents.begin(), extents.end(), std::pair(address, address+length)) == extents.end())
            extents.emplace_back(address, address+length);
        return true;
    }

    bool conflict(uint32_t address, uint32_t length = 1) {
        return address < Memory::ram_size &&
               (reads[address/page] || scanned[address/page] || written(address, length));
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
                     uint8_t ready = 0, uint8_t mark = 0) {
        const auto total = words.size();
        size_t fence = 0;
        bool load = false;
        while (!words.empty()) {
            const auto a = words.front(), op = a >> 24 & 63;
            const auto count = command_words(op);
            if (!count || count > words.size()) throw std::runtime_error("Invalid RDP extent");
            if (op == 0x3f) {
                color = words[1] & 0xffffff;
                stride = (a & 1023) + 1;
                bytes = (1u << ((a >> 19) & 3)) / 2;
            } else if (op == 0x3e) {
                depth = words[1] & 0xffffff;
                depth_bound = true;
            } else if (op == 0x2d) {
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
                    target(color, stride*height*bytes, flags, ready, mark) &&
                    target(depth, stride*height*2, flags, ready, mark)) {
                    words = words.subspan(count);
                    continue;
                }
                clear_writes();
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
