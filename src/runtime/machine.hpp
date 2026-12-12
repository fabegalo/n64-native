#pragma once

#include "recomp.h"
#include "sha256.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <iostream>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string_view>
#include <vector>

#if defined(_MSC_VER)
#define N64_NOINLINE __declspec(noinline)
#else
#define N64_NOINLINE __attribute__((noinline))
#endif

namespace n64 {
struct Halt {
    const char* reason;
    uint32_t detail;
};

struct Machine : recomp_context {
    static constexpr uint32_t ram_size = 4 * 1024 * 1024;
    static constexpr uint32_t sp_base = 0x04000000;
    static constexpr uint32_t dmem_size = 4096;
    static constexpr uint32_t memory_size = ram_size + 2 * dmem_size;
    static constexpr uint32_t max_steps = 2'000'000;
    enum : uint8_t { present = 1, code = 2, written = 4 };
    std::vector<uint8_t> ram, flags;
    std::array<uint32_t, 3> vi{};
    unsigned vi_mask = 0;
    uint32_t pc = 0, retired = 0, known = 1, pending = 0;
    uint32_t stores = 0, zero_words = 0, first_zero = 0, zero_end = 0;
    bool started = false, store_known = true;
    std::array<uint8_t, 32> partial{};
    uint8_t pending_bytes = 15;
    uint32_t unknown_stores = 0, tlb_writes = 0;
    using Field = std::optional<uint32_t>;
    struct Entry {
        Field mask, hi, even, odd;
    };
    std::array<Entry, 32> tlb{};
    Entry latch;
    Field index_register, count_write, compare, software_interrupts;
    std::optional<bool> timer_pending;
    std::array<Field, 4> ri{};
    Field mi_repeat_length, dram_delay, dram_id, dram_refresh_row;
    uint32_t mapped_start = 0, mapped_size = 0, mapped_physical = 0, fetch_size = 0;

    Machine() : recomp_context{}, ram(memory_size), flags(memory_size) {}

    [[noreturn]] void halt(const char* why, uint32_t detail = 0) const {
        throw Halt{why, detail};
    }

    N64_NOINLINE void enter(uint32_t address, uint32_t reads, uint32_t writes) {
        if (started) {
            ++retired;
            known = pending_bytes == 15 ? known | pending : known & ~pending;
            if (pending && pending_bytes != 15)
                partial[std::countr_zero(pending)] = pending_bytes;
        }
        started = true;
        pc = address;
        if (retired == max_steps)
            halt("instruction limit");
        if (pc - mapped_start < mapped_size && physical(pc, false) != mapped_physical + (pc - mapped_start))
            halt("changed code mapping", pc);
        if (reads & ~known)
            halt("unknown initial GPR", std::countr_zero(reads & ~known));
        pending = writes;
        pending_bytes = 15;
        store_known = true;
    }

    void store_source(unsigned reg) { store_known = (known & (1u << reg)) != 0; }

    gpr read_entry_hi() {
        if (!latch.hi) pending_bytes = 0;
        // The backing bits of an unknown register are never observable as guest data.
        return gpr(int32_t(latch.hi.value_or(0)));
    }

    void write_cp0(unsigned rd, unsigned reg, gpr value) {
        const auto field = [&](uint32_t mask) -> Field {
            if (!(known & (1u << reg))) return std::nullopt;
            return uint32_t(value) & mask;
        };
        switch (rd) {
        case 0: index_register = field(0x3f); break;
        case 2: latch.even = field(0x03ffffff); break;
        case 3: latch.odd = field(0x03ffffff); break;
        case 5: latch.mask = field(0x01ffe000); break;
        // Record writes only. A timed Count read requires a guest event timeline.
        case 9: count_write = field(0xffffffff); break;
        case 10: latch.hi = field(0xffffe0ff); break;
        case 11:
            compare = field(0xffffffff);
            timer_pending = false;
            break;
        case 13: software_interrupts = field(0x300); break;
        default: halt("unsupported CP0 register", rd);
        }
    }

    void tlb_write() {
        if (!index_register || !latch.hi || !latch.even || !latch.odd)
            halt("incomplete indexed TLB write");
        if (!latch.mask && ((*latch.even | *latch.odd) & 2))
            halt("unknown PageMask");
        tlb[*index_register & 31] = latch;
        ++tlb_writes;
    }

    uint32_t physical(uint32_t va, bool store, uint32_t* page_size = nullptr) const {
        if (va >= 0x80000000u && va < 0xc0000000u)
            return va & 0x1fffffffu;
        Field result;
        for (const auto& item : tlb) {
            if (!item.mask || !item.hi) continue;
            const auto pair = *item.mask | 0x1fffu;
            if ((va ^ *item.hi) & ~pair) continue;
            if (!(*item.even & *item.odd & 1)) {
                if (!latch.hi) halt("unknown address space ID", va);
                if ((*latch.hi ^ *item.hi) & 255) continue;
            }
            const auto size = (pair + 1) / 2;
            if (!std::has_single_bit(size) || std::countr_zero(size) % 2)
                halt("unsupported PageMask", *item.mask);
            const auto lo = va & size ? *item.odd : *item.even;
            if (!(lo & 2)) halt("invalid TLB entry", va);
            if (store && !(lo & 4)) halt("TLB modification", va);
            if (result) halt("ambiguous TLB translation", va);
            result = ((lo >> 6 << 12) & ~(size - 1)) | (va & (size - 1));
            if (page_size) *page_size = size;
        }
        if (!result) halt("unresolved TLB address", va);
        return *result;
    }

    [[noreturn]] void unprepared() {
        const auto pa = physical(pc, false, &fetch_size);
        halt("unprepared physical code", pa);
    }

    gpr check_add(gpr left, int32_t right) const {
        const int64_t result = int64_t(int32_t(left)) + right;
        if (result > INT32_MAX || result < INT32_MIN)
            halt("integer overflow");
        return gpr(result);
    }

    void load(uint32_t entry, uint32_t size, const char* expected) {
        const bool ipl3 = entry == 0xa4000040;
        const auto start = ipl3 ? ram_size : entry - 0x80000000u;
        if (ipl3 ? size != dmem_size : (start >= ram_size || size > ram_size - start))
            throw std::runtime_error("invalid handoff extent");
        auto data = std::span(ram).subspan(start, size);
        if (!std::cin.read(reinterpret_cast<char*>(data.data()), size) || std::cin.peek() != EOF)
            throw std::runtime_error("incorrect handoff byte count");
        Sha256 hash;
        hash.update(data);
        if (hash.finish() != expected)
            throw std::runtime_error("handoff hash mismatch");
        std::fill_n(flags.begin() + start, size, present);
        if (ipl3) {
            // Cold cartridge handoff. Leave TV type, CIC state, PIF version
            // and the previous contents of IMEM unknown until verified.
            r19 = 0;
            r21 = 0;
            r29 = gpr(int32_t(0xa4001ff0u));
            known |= (1u << 19) | (1u << 21) | (1u << 29);
            ri[3] = 0; // RI_SELECT on cold power-on only.
        }
    }

    N64_NOINLINE void protect(uint32_t address, uint32_t size) {
        const uint32_t start = translate(gpr(int32_t(address)), 4, false);
        if (start >= memory_size || size > memory_size - start)
            throw std::runtime_error("invalid code extent");
        for (uint32_t i = start; i < start + size; ++i)
            flags[i] |= code;
    }

    uint32_t translate(gpr address, unsigned width, bool store) const {
        const uint32_t va = uint32_t(address);
        if (address != gpr(int32_t(va)))
            halt("unsupported 64-bit address", va);
        if (va % width)
            halt("unaligned access", va);
        const auto pa = physical(va, store);
        if (pa < ram_size || (width == 4 && pa >= 0x04400000 && pa <= 0x04400008))
            return pa;
        if (pa >= sp_base && pa < sp_base + 2 * dmem_size)
            return ram_size + (pa - sp_base);
        if (pa < 2 * ram_size) halt("unmodeled expansion memory", pa);
        if (pa == 0x04600010) halt("unmodeled PI status", pa);
        if (width == 4 && pa >= 0x04700000 && pa <= 0x0470000c) return pa;
        if (width == 4 && store && pa == 0x04300000) return pa;
        if (pa == 0x04300004) halt("unknown MI revision", pa);
        if (width == 4 && store && (pa == 0x03f80004 || pa == 0x03f80008 || pa == 0x03f80014))
            return pa;
        if (pa >= 0x03f00000 && pa < sp_base) halt("unmodeled RDRAM device register", pa);
        halt("unimplemented physical address", pa);
    }

    [[noreturn]] void memory_fault(const char* why, uint32_t offset) const {
        halt(why, offset < ram_size ? offset : sp_base + offset - ram_size);
    }

    void require_byte(uint32_t offset) const {
        if (!(flags[offset] & present))
            memory_fault(offset < ram_size ? "unknown RDRAM byte" : "unknown SP memory byte", offset);
    }

    template<class T> T read(gpr address) const {
        auto pa = translate(address, sizeof(T), false);
        if (pa >= 0x04700000) {
            const auto index = (pa - 0x04700000) / 4;
            if (index == 2 || !ri[index]) halt("unknown RI register", pa);
            return T(*ri[index]);
        }
        if (pa >= memory_size) {
            const auto index = (pa - 0x04400000) / 4;
            if (!(vi_mask & (1u << index)))
                halt("unknown VI register", pa);
            return T(vi[index]);
        }
        uint32_t result = 0;
        for (unsigned i = 0; i < sizeof(T); ++i) {
            require_byte(pa+i);
            result = (result << 8) | ram[pa+i];
        }
        return T(result);
    }

    // Big-endian LWL/LWR and SWL/SWR touch only the selected part of one word.
    template<bool store, bool left> gpr partial_word(gpr address, unsigned reg, gpr value) {
        const uint32_t pa = translate(address, 1, store);
        const unsigned offset = pa & 3, count = left ? 4 - offset : offset + 1;
        const auto first = left ? pa : pa - offset;
        if constexpr (store) {
            for (unsigned i = 0; i < count; ++i)
                if (flags[first+i] & code) memory_fault("write to translated code", first+i);
            ++stores;
        } else if (!(known & (1u << reg))) {
            pending_bytes = partial[reg];
        }
        uint32_t word = uint32_t(value);
        for (unsigned i = 0; i < count; ++i) {
            const auto byte = left ? 3 - i : count - 1 - i;
            const auto shift = byte * 8;
            if constexpr (store) {
                ram[first+i] = uint8_t(word >> shift);
                flags[first+i] = present | written;
            } else {
                require_byte(first+i);
                word = (word & ~(255u << shift)) | (uint32_t(ram[first+i]) << shift);
                pending_bytes |= uint8_t(1u << byte);
            }
        }
        return gpr(int32_t(word));
    }

    template<class T> void write(gpr address, T value) {
        const auto pa = translate(address, sizeof(T), true);
        if (pa >= memory_size) {
            if (!store_known) halt("unknown MMIO store", pa);
            if (pa >= 0x04700000) {
                ri[(pa - 0x04700000) / 4] = uint32_t(value);
                return;
            }
            if (pa == 0x04300000) {
                if ((uint32_t(value) & ~0x7fu) != 0x100) halt("unmodeled MI command", uint32_t(value));
                mi_repeat_length = (uint32_t(value) & 0x7f) + 1;
                return;
            }
            if (pa < sp_base) {
                // Only the initial broadcast sequence is independent of chip selection.
                if (!ri[2] || ri[3] != 0x14) halt("unconfigured RDRAM interface", pa);
                if (pa == 0x03f80008 && !dram_delay && mi_repeat_length == 16) {
                    dram_delay = std::rotl(uint32_t(value), 16) & 0x38381838u;
                    mi_repeat_length.reset();
                    return;
                }
                if (!dram_delay || ((*dram_delay >> 3) & 7) != 1 || mi_repeat_length)
                    halt("unmodeled RDRAM delay", pa);
                if (pa == 0x03f80004) dram_id = uint32_t(value);
                else if (pa == 0x03f80014) dram_refresh_row = uint32_t(value);
                else halt("unmodeled RDRAM reconfiguration", pa);
                return;
            }
            const auto index = (pa - 0x04400000) / 4;
            constexpr uint32_t mask[]{0xffffffff, 0xffffff, 0xfff};
            vi[index] = uint32_t(value) & mask[index];
            vi_mask |= 1u << index;
            return;
        }
        for (unsigned i = 0; i < sizeof(T); ++i)
            if (flags[pa+i] & code)
                memory_fault("write to translated code", pa+i);
        if (!store_known) {
            // A stack spill may preserve an unknown incoming register. Invalidate
            // the exact bytes and stop on any read that depends on their value.
            std::fill_n(flags.begin() + pa, sizeof(T), 0);
            ++stores;
            ++unknown_stores;
            return;
        }
        for (unsigned i = 0; i < sizeof(T); ++i) {
            ram[pa+i] = uint8_t(uint32_t(value) >> ((sizeof(T) - 1 - i) * 8));
            flags[pa+i] = present | written;
        }
        ++stores;
        if (pa < ram_size && sizeof(T) == 4 && value == 0) {
            if (!zero_words)
                first_zero = zero_end = pa;
            if (pa == zero_end)
                zero_end += 4;
            ++zero_words;
        }
    }

    std::span<const uint8_t> vi_bytes() const {
        if (vi_mask != 7 || vi[1] >= ram_size) return {};
        uint32_t end = vi[1];
        while (end < ram_size && flags[end] & written)
            ++end;
        return std::span(ram).subspan(vi[1], end - vi[1]);
    }

    void report(const Halt& stop) const {
        std::cout << "{\"reason\":\"" << stop.reason << "\",\"pc\":\"0x" << std::hex << pc
                  << "\",\"detail\":\"0x" << stop.detail << std::dec << "\",\"retired\":" << retired
                  << ",\"stores\":" << stores << ",\"zero_words\":" << zero_words
                  << ",\"unknown_stores\":" << unknown_stores << ",\"tlb_writes\":" << tlb_writes
                  << ",\"first_zero_run\":[" << first_zero << ',' << zero_end << ']';
        if (known & 4) std::cout << ",\"v0\":" << r2;
        if (known & 8) std::cout << ",\"v1\":" << r3;
        if (known & (1u << 29)) std::cout << ",\"sp\":" << uint32_t(r29);
        if (software_interrupts) std::cout << ",\"software_ip\":" << *software_interrupts;
        if (count_write) std::cout << ",\"count_write\":" << *count_write;
        if (compare) std::cout << ",\"compare\":" << *compare;
        if (ri[3]) std::cout << ",\"ri_select\":" << *ri[3];
        if (mi_repeat_length) std::cout << ",\"mi_repeat_length\":" << *mi_repeat_length;
        if (dram_delay) std::cout << ",\"dram_delay\":" << *dram_delay;
        if (dram_id) std::cout << ",\"dram_id\":" << *dram_id;
        if (dram_refresh_row) std::cout << ",\"dram_refresh_row\":" << *dram_refresh_row;
        if (fetch_size && pc < 0x80000000 && stop.detail < ram_size)
            std::cout << ",\"fetch_page\":[" << (pc & ~(fetch_size - 1)) << ','
                      << (stop.detail & ~(fetch_size - 1)) << ',' << fetch_size << ']';
        if (vi_mask == 7) {
            std::cout << ",\"vi\":{\"control\":" << vi[0] << ",\"origin\":" << vi[1]
                      << ",\"width\":" << vi[2] << '}';
            if (vi[1] < ram_size) {
                const auto data = vi_bytes();
                Sha256 hash;
                hash.update(data);
                std::cout << ",\"written_bytes_at_origin\":" << data.size()
                          << ",\"origin_sha256\":\"" << hash.finish() << '"';
            }
        }
        std::cout << "}\n";
    }
};

// Rebind the generated scalar lvalues to a checked big-endian guest bus.
template<class T> struct Access {
    Machine& state;
    gpr address;
    operator T() const { return state.read<T>(address); }
    void operator=(gpr value) const { state.write<T>(address, T(value)); }
};
} // namespace n64

#define MACHINE (*static_cast<n64::Machine*>(ctx))
#undef MEM_W
#undef MEM_H
#undef MEM_HU
#undef MEM_B
#undef MEM_BU
#define N64_ACCESS(T, offset, reg) (n64::Access<T>{MACHINE, gpr(reg) + gpr(offset)})
#define MEM_W(offset, reg) N64_ACCESS(int32_t, offset, reg)
#define MEM_H(offset, reg) N64_ACCESS(int16_t, offset, reg)
#define MEM_HU(offset, reg) N64_ACCESS(uint16_t, offset, reg)
#define MEM_B(offset, reg) N64_ACCESS(int8_t, offset, reg)
#define MEM_BU(offset, reg) N64_ACCESS(uint8_t, offset, reg)
