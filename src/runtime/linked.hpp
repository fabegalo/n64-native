#pragma once

#include "machine.hpp"

namespace n64 {
// Resolve only existing AOT units. An unchanged word filters possible bases.
// Every relocation and the hash of the entire original text must then agree.
struct LinkedText {
    struct Fixup { uint32_t at, word, kind, offset; };
    unsigned unit;
    uint32_t size, anchor, word;
    std::string_view digest;
    std::span<const Fixup> checks;

    bool matches(std::span<const uint8_t> live, uint32_t base) const {
        std::vector<uint8_t> original(live.begin(), live.end());
        for (auto f : checks) {
            const auto target = base + f.offset;
            uint32_t expected = f.word;
            if (f.kind == 4)
                expected = (expected & 0xfc000000u) | ((target >> 2) & 0x3ffffffu);
            else
                expected = (expected & 0xffff0000u) |
                    (f.kind == 5 ? (target + 0x8000u) >> 16 : target & 0xffffu);
            for (unsigned i = 0; i < 4; ++i) {
                const auto shift = 24 - i*8;
                if (live[f.at+i] != uint8_t(expected >> shift)) return false;
                original[f.at+i] = uint8_t(f.word >> shift);
            }
        }
        Sha256 hash;
        hash.update(original);
        return hash.finish() == digest;
    }
};

struct Bindings {
    std::vector<unsigned> units;

    unsigned select(Machine& m, uint32_t next) const {
        const auto id = m.select_variant(next);
        const auto fixed = m.variants.size() - units.size();
        return id <= fixed ? id : units[id-fixed-1];
    }

    bool bind(Machine& m, uint32_t pc, uint32_t lower, std::span<const LinkedText> catalog) {
        constexpr uint32_t origin = 0x80000000u;
        if (!m.app_started || m.running_variant || (pc & 3) || pc < lower ||
            pc-origin >= Machine::ram_size || units.size() >= 256) return false;
        unsigned unit = 0;
        uint32_t start = 0, size = 0;
        size_t budget = 16u << 20;
        for (const auto& entry : catalog) {
            const auto end = std::min(pc, origin + Machine::ram_size - entry.size);
            for (auto base = std::max(lower, pc-entry.size+4); base <= end; base += 4) {
                auto live = m.ram.subspan(base-origin, entry.size);
                const auto* p = live.data() + entry.anchor;
                if ((uint32_t(p[0]) << 24 | p[1] << 16 | p[2] << 8 | p[3]) != entry.word) continue;
                if (budget < entry.size) return false;
                budget -= entry.size;
                if (!entry.matches(live, base)) continue;
                auto flags = m.flags.begin() + (base-origin);
                if (!std::all_of(flags, flags+entry.size, [](uint8_t f) { return f & Machine::present; }))
                    continue;
                if (unit) return false;
                unit = entry.unit;
                start = base-origin;
                size = entry.size;
            }
        }
        if (!unit) return false;
        auto bytes = m.ram.subspan(start, size);
        m.variants.push_back({origin+start, size, {}, {bytes.begin(), bytes.end()}, true});
        for (auto i = start; i < start+size; ++i) m.flags[i] |= Machine::variant_byte;
        units.push_back(unit);
        return true;
    }
};
} // namespace n64
