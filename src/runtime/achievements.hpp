#pragma once

#include "host.hpp"
#include "memory.hpp"
#include <native_achievements.hpp>

namespace n64 {
// Attach only to an explicitly selected interactive session. The machine
// loads and verifies the full canonical cartridge before presenting a field.
class AchievementHost final : public Host {
    Host& output;
    const Memory& memory;
    const std::vector<uint8_t>& cartridge;
    native_ra::Session client;
    bool started = false;

    void field() noexcept {
        if (!started) {
            client.start(native_ra::Console::N64, "cartridge.z64", cartridge.data(), cartridge.size());
            started = true;
        }
        // RA follows the native little-endian RDRAM words exposed by
        // Mupen64Plus. Exclude the adjacent RSP DMEM/IMEM and absent Pak.
        static_assert(std::endian::native == std::endian::little);
        client.frame({memory.ram.data(), Memory::ram_size});
    }

public:
    AchievementHost(Host& output_, const Memory& memory_, const std::vector<uint8_t>& cartridge_)
        : output(output_), memory(memory_), cartridge(cartridge_) {}

    bool poll(Serial& si) override { return output.poll(si); }
    void audio(std::span<const uint8_t> pair, unsigned hz) override { output.audio(pair, hz); }
    bool wants_pixels() const override { return output.wants_pixels(); }

    void frame(std::span<const uint8_t> pixels, unsigned w, unsigned h, uint64_t period) override {
        field();
        output.frame(pixels, w, h, period);
    }
    void blank_field(uint64_t period) override {
        field();
        output.blank_field(period);
    }
};
} // namespace n64
