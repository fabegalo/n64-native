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
    struct Eeprom {
        std::array<uint8_t, 512> bytes{};
        bool installed = false;
        uint64_t ready = 0;
        uint32_t reads = 0, writes = 0;
    } eeprom;
    bool configured = false, reading = false, interrupt = false;
    uint32_t dram = 0, remaining = 0, transfers = 0, polls = 0, identities = 0;

    uint32_t status() const {
        return (interrupt ? 0x1000u : 0u) | (remaining ? (reading ? 0x101u : 0x401u) : 0u);
    }

    // SI write latency and serial bit duration are diagnostic clock estimates.
    static constexpr unsigned transfer_clocks = 4065;
    uint32_t read_clocks = transfer_clocks;

    // A standard controller with no Pak acknowledges the transaction
    // with the complement of the 32-byte data CRC (polynomial 0x85).
    static uint8_t absent_pak_crc(const uint8_t* data) {
        uint8_t crc = 0;
        for (unsigned i = 0; i < 32; ++i) {
            crc ^= data[i];
            for (unsigned bit = 0; bit < 8; ++bit)
                crc = uint8_t((crc << 1) ^ ((crc & 0x80) ? 0x85 : 0));
        }
        return uint8_t(~crc);
    }

    // Validate the whole command list before updating any reply. Byte 63
    // holds the PIF control flags and cannot belong to a packet.
    const char* commands(bool reply, uint64_t now = 0) {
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
            if (port == ports.size() && eeprom.installed) {
                if (pos + 2 > 63) return "truncated EEPROM command";
                const auto rx = pif[pos] & 63;
                const auto op = pif[pos+1];
                const bool identify = op == 0 || op == 255;
                if (!(identify && tx == 1 && rx == 3) && !(op == 4 && tx == 2 && rx == 8) &&
                    !(op == 5 && tx == 10 && rx == 1)) return "unsupported EEPROM command";
                if (pos + 1 + tx + rx > 63) return "truncated EEPROM transfer";
                const auto offset = identify ? 0u : unsigned(pif[pos+2])*8;
                if (offset >= eeprom.bytes.size()) return "EEPROM block outside cartridge";
                clocks += (2 + 8*(tx+rx)) * 375;
                if (reply) {
                    const bool busy = now < eeprom.ready;
                    auto* out = pif.data()+pos+1+tx;
                    pif[pos] = uint8_t(rx);
                    if (identify) {
                        out[0] = 0;
                        out[1] = 0x80;
                        out[2] = busy ? 0x80 : 0;
                    } else if (op == 4) {
                        for (unsigned i = 0; i < 8; ++i)
                            out[i] = busy ? 0xff : eeprom.bytes[offset+i];
                        ++eeprom.reads;
                    } else {
                        out[0] = busy ? 0x80 : 0;
                        if (!busy) {
                            for (unsigned i = 0; i < 8; ++i) eeprom.bytes[offset+i] = pif[pos+3+i];
                            eeprom.ready = now + 6 * 93'750;
                            ++eeprom.writes;
                        }
                    }
                }
                ++port;
                pos += 1 + tx + rx;
                continue;
            }
            if (port >= ports.size()) return "unsupported cartridge Joybus channel";
            if (pos + 2 > 63) return "unsupported Joybus request";
            const unsigned length = pif[pos] & 63;
            const auto op = pif[pos+1];
            if (op == 2 || op == 3) {
                const bool read = op == 2;
                if (tx != (read ? 3 : 35) || length != (read ? 33 : 1) ||
                    pos + 1 + tx + length > 63) return "invalid Pak transfer extent";
                const bool connected = ports[port++].present;
                clocks += (2 + 8 * (tx + (connected ? length : 0))) * 375;
                if (reply) {
                    pif[pos] = uint8_t(length | (connected ? 0 : 0x80));
                    if (connected) {
                        auto* data = pif.data() + pos + 4;
                        if (read)
                            for (unsigned i = 0; i < 32; ++i) data[i] = 0;
                        data[32] = absent_pak_crc(data);
                    }
                }
                pos += 1 + tx + length;
                // Some accessory lists leave one alignment byte before FE.
                // FE as a receive length would need 62 more bytes, so no
                // complete channel can follow here. Keep the valid reply.
                if (pos + 1 < 63 && pif[pos+1] == 0xfe && pif[pos] < 0xfd) break;
                continue;
            }
            if (tx != 1) return "unsupported Joybus request";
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
