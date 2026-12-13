#pragma once

#include "memory.hpp"
#include "original_gpu.hpp"
#include "sha256.hpp"

#include <bitset>
#include <cstring>
#include <stdexcept>

namespace n64 {
// Offline only. A record covers one original submission or one VI read.
// Page sets come from the renderer, not from guessed framebuffer dimensions.
struct RdpJournal {
    // Set by the preparation probe on its owning thread before constructing
    // the renderer. Worker callbacks use the captured per-instance pointer.
    inline static thread_local RdpJournal* recording = nullptr;
    static constexpr unsigned page_size = 4096;
    static constexpr unsigned line_size = 64;
    using Pages = std::bitset<Memory::ram_size / page_size>;
    struct Line {
        uint32_t address;
        std::array<uint8_t, line_size> bytes;
    };
    struct Record {
        Pages reads, writes;
        std::vector<uint32_t> commands;
        std::vector<Line> changes;
        std::array<uint32_t, 14> vi{};
        std::string digest;
    };
    std::vector<Record> records;
    // Comparison data only. The renderer always imports the machine's RAM.
    std::vector<uint8_t> previous = std::vector<uint8_t>(Memory::ram_size);
    size_t remaining = 384u << 20;
    bool incomplete = false;

    void account(size_t size) {
        if (incomplete || size > remaining) throw std::runtime_error("RDP journal budget exceeded");
        remaining -= size;
    }

    void submit(std::span<const uint32_t> words) {
        if (words.empty()) throw std::runtime_error("Empty RDP submission");
        account(sizeof(Record) + words.size_bytes());
        records.emplace_back().commands.assign(words.begin(), words.end());
    }

    void scan(const std::array<uint32_t, 14>& vi) {
        account(sizeof(Record) + 64);
        records.emplace_back().vi = vi;
    }

    static std::string hash(std::span<const uint8_t> bytes) {
        Sha256 digest;
        digest.update(bytes);
        return digest.finish();
    }

    // Called before the first conversion of each imported page. Retain
    // changes since the previous read or completed GPU write, in bus order.
    void access(unsigned page, const uint8_t* data, bool write, bool first) {
        auto& record = records.back();
        (write ? record.writes : record.reads).set(page);
        if (!first) return;
        const auto base = page * page_size;
        auto* old = previous.data() + base;
        if (!std::memcmp(old, data, page_size)) return;
        for (unsigned i = 0; i < page_size; i += line_size) {
            if (!std::memcmp(old + i, data + i, line_size)) continue;
            // This callback can run on the renderer worker. Report exhaustion
            // to the submitting thread rather than throwing across the queue.
            if (sizeof(Line) > remaining) {
                incomplete = true;
                return;
            }
            remaining -= sizeof(Line);
            auto& line = record.changes.emplace_back();
            line.address = base + i;
            std::memcpy(line.bytes.data(), data + i, line_size);
        }
        std::memcpy(old, data, page_size);
    }

    void written(unsigned page, const uint8_t* data) {
        std::memcpy(previous.data() + page * page_size, data, page_size);
    }

    // Replay has the complete access history. Never infer future live GPU
    // accesses from an earlier run, even when the command words match.
    size_t replay(Memory& memory, OriginalGpu& gpu) const {
        if (incomplete) throw std::runtime_error("Incomplete RDP journal");
        Pages reads, writes;
        std::vector<uint32_t> batch;
        size_t groups = 0;
        auto flush = [&] {
            if (batch.empty()) return;
            gpu.submit(batch);
            ++groups;
            batch.clear();
            reads.reset();
            writes.reset();
        };
        for (const auto& record : records) {
            if (record.commands.empty() || (record.reads & writes).any() || (record.writes & reads).any() ||
                batch.size() + record.commands.size() > 16384) flush();
            for (const auto& line : record.changes) {
                if (line.address > Memory::ram_size - line_size || line.address % line_size)
                    throw std::runtime_error("Invalid RDP journal address");
                const auto page = line.address / page_size;
                if (reads[page] || writes[page]) flush();
                std::memcpy(memory.ram.data() + line.address, line.bytes.data(), line_size);
            }
            if (record.commands.empty()) {
                unsigned width = 0, height = 0;
                if (hash(gpu.scanout(record.vi, width, height)) != record.digest)
                    throw std::runtime_error("VI replay mismatch");
                continue;
            }
            reads |= record.reads;
            writes |= record.writes;
            auto commands = std::span(record.commands);
            while (!commands.empty()) {
                const auto op = (commands.front() >> 24) & 63;
                const auto count = command_words(op);
                if (!count || count > commands.size()) throw std::runtime_error("Invalid RDP journal command");
                batch.insert(batch.end(), commands.begin(), commands.begin() + count);
                commands = commands.subspan(count);
                if (op == 0x29) {
                    flush();
                    if (!commands.empty()) {
                        reads = record.reads;
                        writes = record.writes;
                    }
                }
            }
        }
        flush();
        if (std::memcmp(previous.data(), memory.ram.data(), Memory::ram_size))
            throw std::runtime_error("RDP replay memory mismatch");
        return groups;
    }
};
}
