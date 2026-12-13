#pragma once

#include "memory.hpp"
#include "original_gpu.hpp"
#include "sha256.hpp"

// Only built by the Windows offline Original GPU probe.
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <compressapi.h>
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
    static constexpr size_t window = 24u << 20;
    static constexpr size_t max_bytes = 608u << 20;
    size_t remaining = window;
    size_t packed_bytes = 0;
    std::vector<std::vector<uint8_t>> chunks;
    bool incomplete = false;

    void account(size_t size) {
        if (incomplete || size > remaining) throw std::runtime_error("RDP journal budget exceeded");
        remaining -= size;
    }

    // A chunk contains complete records. Only the owner thread may close it.
    // Leave room for a command list and a full RDRAM import on the next call.
    void begin(size_t extra) {
        if (remaining < (10u << 20)) pack();
        account(sizeof(Record) + extra);
    }

    // Same ABI as the rest of the private checkpoint. Never persist a vector
    // or string object. Validate lengths before allocating on restore.
    size_t transfer(std::span<uint8_t> bytes, bool read) {
        const size_t capacity = bytes.size();
        remaining = window;
        auto copy = [&](void* data, size_t size) {
            if (size > bytes.size()) throw std::runtime_error("Invalid journal record length");
            if (!size) return;
            if (read) std::memcpy(data, bytes.data(), size);
            else std::memcpy(bytes.data(), data, size);
            bytes = bytes.subspan(size);
        };
        auto array = [&](auto& items) {
            uint32_t n = uint32_t(items.size());
            copy(&n, sizeof(n));
            account(size_t(n) * sizeof(items[0]));
            if (read) items.resize(n);
            copy(items.data(), size_t(n) * sizeof(items[0]));
        };
        uint32_t count = uint32_t(records.size());
        copy(&count, sizeof(count));
        account(size_t(count) * sizeof(Record));
        if (read) records.resize(count);
        for (auto& record : records) {
            copy(&record.reads, sizeof(Pages));
            copy(&record.writes, sizeof(Pages));
            copy(&record.vi, sizeof(record.vi));
            array(record.commands);
            array(record.changes);
            array(record.digest);
        }
        if (read && (!bytes.empty() || !count)) throw std::runtime_error("Invalid journal chunk");
        return capacity - bytes.size();
    }

    void reserve_chunk(size_t size) {
        if (!size || size > window + 65536 || size > max_bytes - packed_bytes || chunks.size() >= 1024)
            throw std::runtime_error("Invalid compressed journal extent");
        packed_bytes += size;
    }

    void pack() {
        if (records.empty()) return;
        std::vector<uint8_t> raw(window);
        size_t written = 0;
        const auto size = transfer(raw, false);
        std::vector<uint8_t> packed(size + 65536);
        COMPRESSOR_HANDLE compressor{};
        if (!CreateCompressor(COMPRESS_ALGORITHM_XPRESS_HUFF, nullptr, &compressor))
            throw std::runtime_error("Cannot create journal compressor");
        const bool ok = Compress(compressor, raw.data(), size, packed.data(), packed.size(), &written);
        CloseCompressor(compressor);
        if (!ok) throw std::runtime_error("Cannot compress RDP journal");
        reserve_chunk(written);
        chunks.emplace_back(packed.begin(), packed.begin() + written);
        records.clear();
        remaining = window;
    }

    void unpack(std::span<uint8_t> packed) {
        std::vector<uint8_t> raw(window);
        size_t size = 0;
        DECOMPRESSOR_HANDLE decoder{};
        if (!CreateDecompressor(COMPRESS_ALGORITHM_XPRESS_HUFF, nullptr, &decoder))
            throw std::runtime_error("Cannot create journal decompressor");
        const bool ok = Decompress(decoder, packed.data(), packed.size(), raw.data(), raw.size(), &size);
        CloseDecompressor(decoder);
        if (!ok) throw std::runtime_error("Cannot decompress RDP journal");
        transfer(std::span(raw).first(size), true);
    }

    void submit(std::span<const uint32_t> words) {
        if (words.empty()) throw std::runtime_error("Empty RDP submission");
        begin(words.size_bytes());
        records.emplace_back().commands.assign(words.begin(), words.end());
    }

    void scan(const std::array<uint32_t, 14>& vi) {
        begin(64);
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
    size_t replay_chunk(Memory& memory, OriginalGpu& gpu) const {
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
        return groups;
    }

    size_t replay(Memory& memory, OriginalGpu& gpu) {
        if (incomplete || !records.empty()) throw std::runtime_error("Unsealed RDP journal");
        size_t groups = 0;
        for (auto& chunk : chunks) {
            unpack(chunk);
            groups += replay_chunk(memory, gpu);
            records.clear();
        }
        chunks.clear();
        if (std::memcmp(previous.data(), memory.ram.data(), Memory::ram_size))
            throw std::runtime_error("RDP replay memory mismatch");
        return groups;
    }
};
}
