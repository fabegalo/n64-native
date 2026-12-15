#pragma once

#include <array>
#include <cstdint>

namespace n64 {
// Two 2 MiB devices on a 4 MiB RCP 2.0 board. The controller owns a
// single backing store. This describes layout and current calibration only.
struct Rdram {
    static constexpr uint32_t chip_size = 2u << 20;
    struct Chip {
        uint32_t id = 0, mode = 0, interval = 0;
        unsigned selection() const { return id >> 26; }
        bool enabled() const { return mode & (1u << 25); }

        // Six inverted control bits are distributed across three byte lanes.
        unsigned current() const {
            unsigned raw = 0;
            for (unsigned i = 0; i < 6; ++i)
                raw |= ((mode >> (6 + i / 3 + 8 * (i % 3))) & 1) << i;
            return 63 - raw;
        }

        uint32_t sample(uint32_t data) const {
            // Deterministic diagnostic curve in the reference model's range.
            // This is a digital approximation, not an electrical measurement.
            const auto c = current();
            if (c <= 8) return 0;
            if (c >= 14) return data;
            const auto bits = (c - 8) * 8 / 6;
            return data & (((1u << bits) - 1) * 0x01010101u);
        }
    };
    std::array<Chip, 2> chips{};
    bool selected = false;
    bool configuring = false;
    // Bit i: CPU word reads in chip region i (chip_size bytes) return the
    // stored data unchanged. Every writer of chip state calls refresh().
    uint8_t plain = 0xff;

    Chip* find(unsigned id) {
        for (auto& chip : chips) {
            if ((chip.selection() >> 1) == (id >> 1)) return &chip;
            if (!chip.enabled()) break;
        }
        return nullptr;
    }

    Chip* device(uint32_t pa) { return find((pa >> 10) & 0x1ff); }

    void broadcast_id(uint32_t id) {
        configuring = true;
        for (auto& chip : chips) chip.id = id;
        refresh();
    }

    void broadcast_mode(uint32_t value) {
        for (auto& chip : chips) chip.mode = value;
        refresh();
    }

    void refresh() {
        plain = 0;
        for (unsigned region = 0; region < 8; ++region) {
            const auto* chip = configuring ? find(region * 2) : nullptr;
            if (!configuring || (chip && chip->enabled() && chip->current() >= 14))
                plain |= uint8_t(1u << region);
        }
    }

    uint32_t read(uint32_t pa, uint32_t data) {
        if (!configuring) return data;
        auto* chip = find((pa / chip_size) * 2);
        return chip && chip->enabled() ? chip->sample(data) : 0;
    }
};
} // namespace n64
