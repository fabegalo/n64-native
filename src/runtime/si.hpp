#pragma once

#include <array>
#include <cstdint>

namespace n64 {
// The headless profile has one idle standard controller without a Pak.
// Joybus polls sample the port state on each read, including repeated DMA.
struct Serial {
    struct Port {
        bool present = false;
        uint16_t buttons = 0;
        int8_t x = 0, y = 0;
    };
    std::array<Port, 4> ports{{{true}, {}, {}, {}}};
    std::array<uint8_t, 64> pif{};
    bool configured = false, reading = false, interrupt = false;
    uint32_t dram = 0, remaining = 0, transfers = 0, polls = 0, identities = 0;

    uint32_t status() const {
        return (interrupt ? 0x1000u : 0u) | (remaining ? (reading ? 0x101u : 0x401u) : 0u);
    }

    // SI write latency and serial bit duration are diagnostic clock estimates.
    static constexpr unsigned transfer_clocks = 4065;
    uint32_t read_clocks = transfer_clocks;

    // Validate the whole command list before updating any reply. Byte 63
    // holds the PIF control flags and cannot belong to a packet.
    const char* commands(bool reply) {
        unsigned port = 0, pos = 0;
        unsigned clocks = transfer_clocks;
        while (pos < 63) {
            const auto tx = pif[pos++];
            if (tx == 0xfe) break;
            if (tx == 0xff) continue;
            if (tx == 0) {
                ++port;
                continue;
            }
            if (port >= ports.size()) return "unsupported cartridge Joybus channel";
            if (tx != 1 || pos + 2 > 63) return "unsupported Joybus request";
            const unsigned length = pif[pos] & 63;
            const auto op = pif[pos+1];
            if (op != 0 && op != 1 && op != 255) return "unsupported controller command";
            if (length != (op == 1 ? 4 : 3) || pos + 2 + length > 63)
                return "invalid controller response extent";
            const auto& pad = ports[port++];
            clocks += (10 + (pad.present ? length * 8 : 0)) * 375;
            if (reply) {
                pif[pos] = uint8_t(length | (pad.present ? 0 : 0x80));
                if (pad.present) {
                    auto* out = pif.data() + pos + 2;
                    if (op == 1) {
                        out[0] = uint8_t(pad.buttons >> 8);
                        out[1] = uint8_t(pad.buttons);
                        out[2] = uint8_t(pad.x);
                        out[3] = uint8_t(pad.y);
                        ++polls;
                    } else {
                        out[0] = 5;
                        out[1] = 0;
                        out[2] = 2;
                        ++identities;
                    }
                }
            }
            pos += 2 + length;
        }
        read_clocks = clocks;
        return nullptr;
    }
};
} // namespace n64
