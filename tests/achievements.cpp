#include "achievements.hpp"
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace {
void check(bool ok, const char* why) {
    if (!ok) {
        std::fprintf(stderr, "%s\n", why);
        std::abort();
    }
}
struct Output final : n64::Host {
    int images{}, blanks{}, polls{}, samples{};
    bool poll(n64::Serial& si) override {
        ++polls;
        si.ports[0].buttons = 0x8000;
        return polls == 1;
    }
    bool wants_pixels() const override { return false; }
    void frame(std::span<const uint8_t> pixels, unsigned w, unsigned h, uint64_t period) override {
        check(pixels.empty() && w == 640 && h == 240 && period == 17, "Vulkan frame changed");
        ++images;
    }
    void blank_field(uint64_t period) override {
        check(period == 18, "Blank field timing changed");
        ++blanks;
    }
    void audio(std::span<const uint8_t> pair, unsigned hz) override {
        check(pair.size() == 4 && pair[2] == 0x11 && hz == 32000, "Audio changed");
        ++samples;
    }
};
unsigned starts{}, fields{}, closed{};
const uint8_t *expected_rom{}, *expected_memory{};
}

// Link only recording doubles against the public SDK header. No real client,
// credentials, platform services or network code participates in this test.
namespace native_ra {
struct Session::State {};
Session::Session() noexcept = default;
Session::~Session() { ++closed; }
void Session::start(Console console, const char* name, const uint8_t* rom, std::size_t bytes) noexcept {
    check(++starts == 1 && fields == 0, "Repeated game identification");
    check(console == Console::N64 && !std::strcmp(name, "cartridge.z64"), "Wrong console or byte order");
    check(rom == expected_rom && bytes == 0x4000 && rom[0] == 0x80 && rom[bytes-1] == 0xcc,
          "Expected verified cartridge without PIF prefix");
}
void Session::frame(Memory memory) noexcept {
    check(starts == 1 && memory.main == expected_memory && memory.size == 0x400000,
          "Wrong RAM or RAM copy");
    check(!memory.extra && !memory.extra_size, "Unexpected extra memory");
    check(memory.main[0] == 0x78 && memory.main[1] == 0x56 && memory.main[2] == 0x34 &&
          memory.main[3] == 0x12 && memory.main[0x3fffff] == 0xaa, "Incorrect word order");
    check(memory.main[4] == fields, "Stale RDRAM value");
    ++fields;
}
} // namespace native_ra

int main() {
    n64::Memory memory;
    const uint8_t big_endian[]{0x12,0x34,0x56,0x78};
    memory.write_bytes(0, big_endian);
    memory.guest_byte(0x3ffffc) = 0xaa;
    expected_memory = memory.ram.data();
    std::vector<uint8_t> cartridge;
    Output output;
    {
        n64::AchievementHost host(output, memory, cartridge);
        check(!host.wants_pixels(), "Forced Vulkan readback");
        n64::Serial si;
        check(host.poll(si) && si.ports[0].buttons == 0x8000 && !host.poll(si), "Control forwarding failed");
        const uint8_t samples[]{1,2,0x11,4};
        host.audio(samples, 32000);
        check(!starts && !fields, "Started before the first presentation");
        cartridge.resize(0x4000);
        cartridge[0] = 0x80;
        cartridge.back() = 0xcc;
        expected_rom = cartridge.data();
        host.frame({},640,240,17);
        memory.guest_byte(7) = 1;
        host.blank_field(18);
        memory.guest_byte(7) = 2;
        host.frame({},640,240,17);
        check(fields == 3 && output.images == 2 && output.blanks == 1 && output.samples == 1 &&
              output.polls == 2, "Unexpected presentation cadence");
    }
    check(closed == 1, "Client lifetime");
    std::puts("N64: one Z64 identity, 2 visible + 1 blank field, 4 MiB LE RDRAM, control/audio forwarded");
}
