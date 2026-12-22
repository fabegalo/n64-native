#pragma once

#include "recomp.h"
#include "sha256.hpp"
#include "rdram.hpp"
#include "memory.hpp"
#ifdef N64_ORIGINAL_GPU
#include "original_gpu.hpp"
#include "rdp_queue.hpp"
#endif
#include "rsp.hpp"
#include "si.hpp"
#include "host.hpp"

#include <algorithm>
#include <cstdlib>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <iostream>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string_view>
#include <vector>
#if defined(_M_X64) || defined(__SSE2__)
#include <emmintrin.h>
#endif

#if defined(_MSC_VER)
#define N64_NOINLINE __declspec(noinline)
#define N64_INLINE __forceinline
#else
#define N64_NOINLINE __attribute__((noinline))
#define N64_INLINE inline __attribute__((always_inline))
#endif

namespace n64 {
struct ExceptionVector {};

inline uint32_t big_endian_word(const uint8_t* bytes) {
    uint32_t word;
    std::memcpy(&word, bytes, 4);
    if constexpr (std::endian::native == std::endian::big) return word;
#if defined(_MSC_VER)
    return _byteswap_ulong(word);
#else
    return __builtin_bswap32(word);
#endif
}

struct Halt {
    const char* reason;
    uint32_t detail;
};

struct Machine : recomp_context, Memory {
    static constexpr uint32_t sp_base = 0x04000000;
    static constexpr uint32_t absent = 0x00800000;
    static constexpr uint32_t max_steps = 2'000'000;
    uint32_t boot_steps = 80'000'000;
    enum : uint8_t { present = 1, code = 2, written = 4, invalidated = 8,
                     executed = 16, stale = 32, pif_token = 64, variant_byte = 128 };
    std::vector<uint8_t> flags;
    std::vector<uint8_t> cartridge;
    std::vector<uint8_t> sram;
    bool boot = false;
    struct {
        uint32_t dram = 0, bus = 0, length = 0, remaining = 0, transferred = 0;
        uint32_t sram_reads = 0, sram_writes = 0;
        bool media = false, to_cart = false;
        bool interrupt = false;
        std::array<uint32_t, 8> timing{};
    } pi;
    struct {
        struct Transfer { uint32_t address = 0, remaining = 0; };
        Transfer queue[2]{};
        unsigned count = 0, samples = 0, nonzero = 0;
        uint32_t rate = 0, bits = 0;
        uint64_t phase = 0;
        bool enabled = false, carry = false;
        Sha256 pcm;
    } ai;
    uint32_t mi_mask = 0;
    Serial si;
    Host* host = nullptr;
    bool dp_interrupt = false, ai_interrupt = false, pif_terminated = false;
    uint32_t pif_gprs = 0;
    uint64_t dp_clock_start = 0;
    uint32_t dp_tmem_busy = 0;
    uint32_t dp_start = 0, dp_end = 0, dp_current = 0;
    bool dp_start_valid = false, dp_xbus = false;
#ifdef N64_ORIGINAL_GPU
    std::unique_ptr<OriginalGpu> gpu;
    VulkanWindow* display = nullptr;
    RdpQueue dp_queue;
    void flush_dp();
    void queue_dp(std::span<const uint32_t>);
    uint32_t dp_commands = 0, dp_syncs = 0, dp_changes = 0;
    unsigned scans = 0, scan_width = 0, scan_height = 0;
    std::vector<uint8_t> scan;
    // `scan` waits for collect_scan() after a deferred scanout.
    bool scan_pending = false;
    uint64_t deferred_scans = 0, scan_write_waits = 0;
#ifdef N64_ORIGINAL_GPU
    void finish_scan() {
        gpu->finish_scanout();
        dp_queue.scanned.reset();
    }
    void collect_scan() {
        if (!scan_pending) return;
        scan_pending = false;
        gpu->scanout_pixels(scan);
        dp_queue.scanned.reset();
    }
#endif
#endif
    uint32_t app_entry = 0, app_size = 0;
    uint64_t app_started = 0;
    struct Module {
        uint32_t base, size;
        std::string_view hash;
        std::vector<uint8_t> code;
        bool identity_valid = false;
        std::optional<uint32_t> first_word{};
        // A raw PI image has no known text boundary and may hold its own
        // data. Only its fetched words bind; enter() compares every fetch.
        // A text overlay binds every byte of its verified text.
        bool retained = false, holds_data = false;
        // Counts identity losses. A fetch line of this overlay records it.
        uint64_t epoch = 0;
    };
    std::vector<Module> modules;
    std::vector<Module> variants;
    Module* running_variant = nullptr;
    // One plus the index of running_variant in variants, or zero.
    uint32_t running_slot = 0;
    struct VerifiedSpan {
        uint32_t address = 0, count = 0;
        uint64_t generation = 0;
        const Module* owner = nullptr;
        uint32_t slot = 0;
    };
    bool allow_overlay_spans = false;
    uint64_t overlay_words = 0;
    static constexpr unsigned code_page = 4096;
    std::array<uint64_t, ram_size/code_page> generations{};
    std::vector<VerifiedSpan> spans = std::vector<VerifiedSpan>(4096);
    bool enter_span(uint32_t address, unsigned count, uint32_t reads, uint32_t completed, uint32_t last);
    uint64_t module_start = 0;
    uint32_t modules_checked = 0;
    struct Source { uint32_t begin, end, destination; };
    std::array<Source, 16> dma_sources{};
    // A TLB refill may execute a page long after its transfer has left
    // the recent DMA history. Zero means no complete source, else offset+1.
    std::array<uint32_t, ram_size/code_page> pi_page_sources{};
    uint32_t source_count = 0;
    std::array<uint32_t, 14> vi{};
    uint32_t vi_fields = 0;
    uint64_t count_epoch = 0;
    uint64_t vi_phase = 0;
    bool vi_interrupt = false;
    unsigned vi_mask = 0;
    uint32_t pc = 0, known = 1, pending = 0;
    uint64_t retired = 0;
    uint32_t resume_pc = 0;
    uint32_t stores = 0, zero_words = 0, first_zero = 0, zero_end = 0;
    bool started = false;
    std::array<uint8_t, 32> partial{};
    // enter() resets these four together.
    uint8_t pending_bytes = 15;
    bool pending_pif = false, store_pif = false, store_known = true;
    uint32_t unknown_stores = 0, tlb_writes = 0;
    using Field = std::optional<uint32_t>;
    struct Entry {
        Field mask, hi, even, odd;
    };
    std::array<Entry, 32> tlb{};
    Entry latch;
    bool unknown_asid = false;
    Field index_register, count_write, compare, software_interrupts;
    Field fcsr, epc, bad_vaddr;
    uint32_t vector_base = 0x80000180;
    uint32_t vector_source = 0, cause = 0, fp_faults = 0, interrupts_taken = 0, returns = 0;
    bool in_slot = false;
    uint64_t fp_known = 0;
    uint32_t absent_reads = 0, absent_writes = 0, opaque_loads = 0;
    uint32_t discarded_words = 0, cache_ops = 0;
    bool hi_known = false, lo_known = false;
    std::optional<bool> timer_pending;
    std::array<Field, 5> ri{};
    Rdram rdram;
    Rsp sp;
    Field tag_lo, tag_hi;
    Field mi_repeat_length, dram_delay, dram_id, dram_refresh_row;
    uint32_t mapped_start = 0, mapped_size = 0, mapped_physical = 0, fetch_size = 0;
    std::vector<uint8_t> relocated;
    uint32_t relocated_base = 0;

    Machine() : recomp_context{}, flags(memory_size) {}
    Machine(Machine&&) = delete; // A running RSP worker holds this machine's address.

    [[noreturn]] void halt(const char* why, uint32_t detail = 0) const {
        throw Halt{why, detail};
    }

    void observe([[maybe_unused]] uint32_t at, [[maybe_unused]] uint32_t length = 1) {
#ifdef N64_ORIGINAL_GPU
        if (at >= ram_size || !length) return;
        const auto end = at + std::min(length, ram_size-at);
        for (auto i = at/RdpQueue::page; i <= (end-1)/RdpQueue::page; ++i)
            if (dp_queue.writes[i]) return flush_dp();
#endif
    }

    void check_store(uint32_t offset) {
#ifdef N64_ORIGINAL_GPU
        if (dp_queue.conflict(offset)) {
            flush_dp();
            if (dp_queue.scanned[offset/RdpQueue::page]) {
                finish_scan();
                ++scan_write_waits;
            }
        }
#endif
        const bool fetched = flags[offset & ~3u] & executed;
        if (running_variant && 0x80000000u + offset - running_variant->base < running_variant->size &&
            (fetched || !running_variant->holds_data))
            halt("write to executing overlay", offset);
        if (flags[offset] & variant_byte)
            for (auto& variant : variants)
                if (0x80000000u + offset - variant.base < variant.size) {
                    if (fetched || !variant.holds_data) {
                        variant.identity_valid = false;
                        ++variant.epoch;
                    }
                    else variant.retained |= variant.identity_valid;
                }
        if (!(flags[offset] & code)) return;
        if (offset < ram_size) ++generations[offset/code_page];
        const uint32_t word = offset & ~3u;
        const bool completed_ipl = app_started && word + 0x80000000u - relocated_base < relocated.size();
        // A caller may reclaim a returned module's memory. Invalidate the
        // old translation and reject any later fetch from the changed word.
        auto* owner = loaded_module(0x80000000u + word);
        const bool released = owner && !owner->code.empty() && pc - owner->base >= owner->size;
        if ((flags[word] & executed) && !completed_ipl && !released && (offset < ram_size || pc >= 0xa4000000))
            memory_fault("write to translated code", offset);
        // Static reachability includes calls into future overlays. Poison a
        // speculative word as soon as its physical backing changes.
        if (!(flags[word] & stale)) ++discarded_words;
        flags[word] |= stale;
    }

    void mark_byte(uint32_t offset, uint8_t state) {
        flags[offset] = (flags[offset] & (stale | variant_byte)) | state;
    }

    void step_rsp();
    // One generated IMEM page of one task image; true continues a chain.
    template<unsigned page> bool rsp_page(uint32_t address);
    // Whether a chain may enter the bound task word at pc (generated).
    bool rsp_chainable(uint32_t pc) const;

    // The RSP may run chainable steps ahead of the CPU: they raise no
    // interrupt, start no DMA or RDP work and never read the CPU clock.
    // CPU boundaries up to rsp_ahead have already stepped the RSP clock. A
    // CPU access that can observe or change RSP state first restores the
    // snapshot taken at lead_start and replays the RSP to the current
    // boundary, so every observation matches lockstep execution.
    bool allow_lead = true;
    // Experimental host execution only. Neither scheduling nor diagnostic
    // counters are part of guest state or a checkpoint.
    bool allow_rsp_hle = false, worker_pending = false;
    uint64_t hle_groups = 0, worker_jobs = 0, worker_boundaries = 0, worker_aborts = 0;
    void enable_parallel_rsp();
    void finish_parallel_rsp();
    uint64_t lead_syncs = 0;
    static constexpr uint64_t lead_budget = 4096;
    uint64_t rsp_ahead = 0, lead_start = 0, lead_fence = 0;
    // A stop between a boundary's retirement and its RSP clock step leaves
    // that boundary unapplied.
    bool rsp_open = false;
    bool lead_logging = false;
    std::array<uint64_t, 4> lead_dirty{};
    std::vector<uint8_t> lead_core = std::vector<uint8_t>(sizeof(Rsp));
    std::vector<uint8_t> lead_bytes = std::vector<uint8_t>(2*4096);
    struct LeadAbort {};
    void lead_rsp();
    N64_NOINLINE void sync_rsp();
    uint64_t run_lead(uint64_t budget);
    void lead_restore();
    // Record a DMEM block before a leading RSP step changes it.
    N64_INLINE void lead_save(unsigned address, unsigned size) {
        if (!lead_logging) return;
        const unsigned last = ((address + size - 1) & 4095) >> 4;
        for (unsigned b = (address & 4095) >> 4;; b = (b + 1) & 255) {
            if (!(lead_dirty[b >> 6] >> (b & 63) & 1)) {
                lead_dirty[b >> 6] |= 1ull << (b & 63);
                std::memcpy(lead_bytes.data() + b*16, ram.data() + ram_size + b*16, 16);
                std::memcpy(lead_bytes.data() + 4096 + b*16, flags.data() + ram_size + b*16, 16);
            }
            if (b == last) break;
        }
    }
    // RSP steps a register span already performed for its leading CPU
    // instructions. enter() skips exactly that many RSP clock updates.
    uint32_t rsp_credit = 0;
    // A chain may advance the RSP clock up to tick_limit. Each step costs
    // one tick; open_chain() converts a CPU boundary budget at the current
    // phase into that limit, and close_chain() returns the boundaries the
    // ticks consumed and settles the phase. The opener guarantees that the
    // RSP runs without single-step or DMA; chainable steps keep it so.
    uint64_t tick_limit = 0, chain_ticks = 0;
    unsigned chain_phase = 0;
    void open_chain(uint64_t boundaries, unsigned pending) {
        chain_ticks = sp.ticks + pending;
        chain_phase = sp.phase;
        tick_limit = chain_ticks + (sp.phase + 2*boundaries) / 3;
    }
    uint64_t close_chain() {
        const uint64_t steps = sp.ticks - chain_ticks;
        const uint64_t used = steps ? (3*steps - chain_phase + 1) / 2 : 0;
        if (steps) sp.phase = unsigned(chain_phase + 2*used - 3*steps);
        tick_limit = 0;
        return used;
    }
    // The next word, after a step that may have branched or ended a delay
    // slot.
    N64_INLINE bool chain_rsp(unsigned next_pc, unsigned image) {
        if (sp.ticks >= tick_limit || sp.pc != next_pc || sp.bubble ||
            sp.variant[next_pc/4] != image || !image) return false;
        ++sp.retired;
        ++sp.task_instructions;
        ++sp.ticks;
        return true;
    }
    // The next word after a sequential step outside any delay slot: pc is
    // already next_pc without a bubble.
    N64_INLINE bool chain_seq(unsigned next_pc, unsigned image) {
        if (sp.ticks >= tick_limit || sp.variant[next_pc/4] != image) return false;
        ++sp.retired;
        ++sp.task_instructions;
        ++sp.ticks;
        return true;
    }

    // A stalled step inside a chain spends one tick without retiring.
    N64_INLINE bool stall_rsp() {
        if (sp.ticks >= tick_limit) return false;
        ++sp.ticks;
        return true;
    }

    // After a taken branch's delay slot: the bubble tick, then the target's.
    N64_INLINE bool chain_jump(unsigned target, unsigned image) {
        if (sp.ticks + 2 > tick_limit || sp.pc != target || !sp.bubble ||
            sp.variant[target/4] != image || !image) return false;
        ++sp.retired;
        ++sp.task_instructions;
        sp.ticks += 2;
        sp.bubble = false;
        return true;
    }

    void ai_write(uint32_t pa, uint32_t value) {
        switch (pa) {
        case 0x04500000:
            if (ai.count < 2) ai.queue[ai.count].address = value & 0xfffff8;
            break;
        case 0x04500004:
            if (ai.count < 2) {
                if (!ai.count) ai_interrupt = true;
                ai.queue[ai.count++].remaining = value & 0x3fff8;
            }
            break;
        case 0x04500008: ai.enabled = value & 1; break;
        case 0x0450000c: ai_interrupt = false; break;
        case 0x04500010: ai.rate = value & 0x3fff; ai.phase = 0; break;
        case 0x04500014: ai.bits = value & 15; break;
        }
    }

    void ai_tick() {
        // One signed 16-bit stereo pair per DAC period on the NTSC clock.
        ai.phase += 48'681'818;
        const uint64_t period = (ai.rate + 1) * 93'750'000ull;
        if (ai.phase < period) return;
        ai.phase -= period;
        if (ai.count && ai.enabled) ai_sample();
    }

    N64_NOINLINE void ai_sample() {
        auto& transfer = ai.queue[0];
        if (transfer.remaining) {
            // The address carry across an 8 KiB boundary is delayed until
            // the next sample, even when that sample starts a new buffer.
            auto address = (transfer.address + (ai.carry ? 8192 : 0)) & 0xffffff;
            if (address >= ram_size) halt("AI outside RDRAM", address);
            observe(address, 4);
            for (unsigned i = 0; i < 4; ++i) require_byte(address+i);
            std::array<uint8_t, 4> pair;
            read_bytes(address, pair);
            ai.pcm.update(pair);
            if (host) host->audio(pair, 48'681'818 / (ai.rate+1));
            if (pair[0] | pair[1] | pair[2] | pair[3]) ++ai.nonzero;
            ++ai.samples;
            ai.carry = (address & 8191) == 8188;
            transfer.address = (address & ~8191u) | ((address + 4) & 8191);
            transfer.remaining -= 4;
        }
        if (!transfer.remaining && --ai.count) {
            transfer = ai.queue[1];
            ai_interrupt = true;
        }
    }

    void submit_dp() {
#ifdef N64_ORIGINAL_GPU
        if (dp_xbus || dp_end < dp_current || dp_end > ram_size)
            halt("unsupported DP range", dp_current);
        observe(dp_current, dp_end-dp_current);
        std::vector<uint32_t> words;
        auto cursor = dp_current;
        unsigned syncs = 0, commands = 0;
        while (cursor != dp_end) {
            require_byte(cursor);
            const unsigned op = guest_byte(cursor) & 63;
            const auto size = command_words(op) * 4;
            if (!size) halt("unsupported RDP command", op);
            if (dp_end - cursor < size) break; // More data may arrive on the next END write.
            const auto end = cursor + size;
            while (cursor != end) {
                words.push_back(checked_word(cursor));
                cursor += 4;
            }
            ++commands;
            if (op == 0x29) ++syncs;
        }
        if (words.empty()) return;
        if (!gpu) gpu = std::make_unique<OriginalGpu>(*this, display);
        queue_dp(words);
        dp_current = cursor;
        dp_commands += commands;
        dp_syncs += syncs;
        if (syncs) dp_interrupt = true;
#else
        halt("unsubmitted RDP commands", dp_current);
#endif
    }

    N64_INLINE uint32_t interrupts() const {
        return (sp.interrupt ? 1u : 0u) | (si.interrupt ? 2u : 0u)
             | (ai_interrupt ? 4u : 0u) | (vi_interrupt ? 8u : 0u)
             | (pi.interrupt ? 16u : 0u) | (dp_interrupt ? 32u : 0u);
    }

    void vi_tick() {
        if (!(vi[7] & 4095)) return;
        // Fractional line phase for the NTSC diagnostic clock. No scanout
        // or field presentation is inferred from register writes alone.
        const auto period = (uint64_t(vi[7] & 4095) + 1) * 93'750'000;
        vi_phase += 48'681'818;
        if (vi_phase < period) return;
        vi_phase -= period;
        vi_line();
    }

    // Lines of the field in progress, then of the last completed field. A
    // field starting at half-line 0 or 1 ends at V_SYNC: with V_SYNC 525,
    // progressive fields have 263 lines and interlaced ones 263 and 262.
    uint32_t field_lines = 0, last_field_lines = 0;

    N64_NOINLINE void vi_line() {
        ++field_lines;
        vi[4] += 2;
        if (vi[4] >= vi[6]) {
            ++vi_fields;
            last_field_lines = field_lines;
            field_lines = 0;
            vi[4] = vi[0] & 0x40 ? vi_fields & 1 : 0;
#ifdef N64_ORIGINAL_GPU
            if (gpu && (vi_mask & 0x36c7) == 0x36c7) {
                flush_dp();
                if (gpu->defers_scanout() && !(host && host->wants_pixels())) {
                    // Writes to the scanned pages wait for the field's VI reads.
                    finish_scan();
                    uint32_t offset, length;
                    gpu->start_scanout(vi, scan_width, scan_height, offset, length);
                    const uint64_t end = uint64_t(offset) + length;
                    for (uint64_t at = offset & ~uint64_t(RdpQueue::page-1); at < end; at += RdpQueue::page)
                        dp_queue.scanned.set(unsigned(at / RdpQueue::page) % dp_queue.scanned.size());
                    scan_pending = true;
                    scan.clear();
                    ++deferred_scans;
                } else scan = gpu->scanout(vi, scan_width, scan_height);
                const auto period = (uint64_t(vi[7] & 4095)+1)*last_field_lines*1'000'000'000ull/48'681'818;
                if (scan_width && scan_height) {
                    ++scans;
                    if (host) host->frame(scan, scan_width, scan_height, period);
                } else if (host && scans) host->blank_field(period);
            }
#endif
        }
        if ((vi[4] >> 1) == (vi[3] >> 1)) vi_interrupt = true;
    }

    uint32_t checked_word(uint32_t index) const {
        uint32_t state;
        std::memcpy(&state, flags.data()+index, 4);
        if ((state & 0x01010101u) != 0x01010101u)
            for (unsigned i = 0; i < 4; ++i) require_byte(index+i);
        if (index < ram_size && !(index & 3)) return native_word(index);
        return uint32_t(guest_byte(index)) << 24 | guest_byte(index+1) << 16 |
               guest_byte(index+2) << 8 | guest_byte(index+3);
    }

    // Every RSP step fetches one aligned IMEM word in guest byte order.
    N64_INLINE uint32_t sp_fetch(uint32_t address) const {
        const auto index = ram_size + dmem_size + address;
        uint32_t state;
        std::memcpy(&state, flags.data()+index, 4);
        if ((state & 0x01010101u) != 0x01010101u || (address & 3)) return checked_word(index);
        return big_endian_word(ram.data()+index);
    }

    bool match_task(unsigned id, unsigned start, std::initializer_list<uint32_t> words) {
        if (sp.image_base[sp.pc/4] != start || sp.image_end[sp.pc/4] != start + 4*words.size())
            return false;
        // A DMA can include mutable data after the microcode. Bind only
        // identical words from this transfer. A changed word stays unbound
        // until its own fetch finds an exact offline translation.
        if (sp.pc < start || sp.pc >= start + 4*words.size() ||
            sp_fetch(sp.pc) != words.begin()[(sp.pc-start)/4]) return false;
        auto address = start;
        for (auto word : words) {
            const auto i = address/4;
            if (!sp.variant[i] && sp.image_base[i] == start &&
                sp.image_end[i] == start + 4*words.size() && sp_fetch(address) == word)
                sp.variant[i] = uint8_t(id);
            address += 4;
        }
        ++sp.image_matches;
        return true;
    }

    // DMEM never aliases RDRAM or the RDP queue. Absent bytes fault in
    // order; protected bytes take the ordered check_store path.
    uint32_t sp_load(uint32_t address, unsigned size) const {
        address &= 4095;
        if (address + size <= 4096) [[likely]] {
            const auto at = ram_size + address;
            uint32_t state = 0, word = 0;
            const uint32_t mask = 0x01010101u*present >> (32 - 8*size);
            if (size == 4) std::memcpy(&state, flags.data()+at, 4), std::memcpy(&word, ram.data()+at, 4);
            else if (size == 2) std::memcpy(&state, flags.data()+at, 2), std::memcpy(&word, ram.data()+at, 2);
            else state = flags[at], word = ram[at];
            if ((state & mask) == mask) [[likely]]
                return big_endian_word(reinterpret_cast<const uint8_t*>(&word)) >> (32 - 8*size);
        }
        uint32_t word = 0;
        uint8_t known = present;
        for (unsigned i = 0; i < size; ++i) {
            const auto index = ram_size + ((address + i) & 4095);
            known &= flags[index];
            word = (word << 8) | guest_byte(index);
        }
        if (!(known & present))
            for (unsigned i = 0; i < size; ++i) require_byte(ram_size + ((address + i) & 4095));
        return word;
    }

    void sp_store(unsigned address, uint32_t value, unsigned size) {
        if (const auto at = ram_size + (address & 4095); size == 4 && at <= memory_size - dmem_size - 4) {
            uint32_t state;
            std::memcpy(&state, flags.data()+at, 4);
            if (!(state & 0x01010101u*(code | variant_byte))) [[likely]] {
                lead_save(address, 4);
                const auto word = big_endian_word(reinterpret_cast<const uint8_t*>(&value));
                state = (state & 0x01010101u*stale) | 0x01010101u*(present | written);
                std::memcpy(ram.data()+at, &word, 4);
                std::memcpy(flags.data()+at, &state, 4);
                return;
            }
        }
        uint8_t marks = 0;
        for (unsigned i = 0; i < size; ++i) marks |= flags[ram_size + ((address+i) & 4095)];
        if (lead_logging) {
            if (marks & (code | variant_byte)) throw LeadAbort{};
            lead_save(address, size);
        }
        for (unsigned i = 0; i < size; ++i) {
            const auto index = ram_size + ((address+i) & 4095);
            if (marks & (code | variant_byte)) check_store(index);
            guest_byte(index) = uint8_t(value >> (8*(size-1-i)));
            mark_byte(index, present | written);
        }
    }

    template<bool store> void sp_transfer(unsigned reg, unsigned address, unsigned element, unsigned size) {
        if (size == 16) size -= address & 15;
        if constexpr (!store) size = std::min(size, 16-element);
#if defined(_M_X64) || defined(__SSE2__)
        // A transfer inside DMEM whose loaded bytes are all present, or whose
        // stored bytes are all unprotected, moves through a big-endian image
        // of the register. Stores wrap around the register's 16 bytes.
        const auto at = ram_size + (address & 4095);
        // A masked SIMD load before the first DMEM byte would still read
        // RDRAM concurrently with the CPU. Use the byte path at that edge.
        if (allow_fast_transfer && size && (address & 4095) + size <= 4096 &&
            (store || (address & 4095) >= element)) {
            const unsigned mask = (1u << size) - 1;
            const auto bits = _mm_loadu_si128(reinterpret_cast<const __m128i*>(flags.data()+at));
            auto* lanes = reinterpret_cast<__m128i*>(sp.v[reg].data());
            const auto swap = [](__m128i x) {
                return _mm_or_si128(_mm_slli_epi16(x, 8), _mm_srli_epi16(x, 8));
            };
            // Each path builds its bytes in registers: an unaligned reload
            // of bytes stored just before cannot be forwarded from the stores.
            // Byte i of a window is selected when first <= i < last.
            alignas(16) static constexpr uint8_t edges[48]{
                0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0, 255,255,255,255,255,255,255,255,
                255,255,255,255,255,255,255,255, 0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0};
            const auto window = [](unsigned first, unsigned last) {
                return _mm_and_si128(_mm_loadu_si128(reinterpret_cast<const __m128i*>(edges+16-first)),
                                     _mm_loadu_si128(reinterpret_cast<const __m128i*>(edges+32-last)));
            };
            const auto blend = [](__m128i select, __m128i a, __m128i b) {
                return _mm_or_si128(_mm_and_si128(select, a), _mm_andnot_si128(select, b));
            };
            if constexpr (store) {
                const auto protected_bytes = _mm_and_si128(bits, _mm_set1_epi8(char(code | variant_byte)));
                if ((unsigned(_mm_movemask_epi8(_mm_cmpeq_epi8(protected_bytes, _mm_setzero_si128()))) & mask) == mask) {
                    lead_save(address, size);
                    alignas(16) uint64_t half[2];
                    _mm_store_si128(reinterpret_cast<__m128i*>(half), swap(_mm_loadu_si128(lanes)));
                    // Rotate the register's big-endian bytes so that byte i
                    // holds byte (element + i) & 15.
                    auto low = half[element >> 3 & 1], high = half[~element >> 3 & 1];
                    if (const unsigned shift = 8*(element & 7)) {
                        const auto next = low >> shift | high << (64-shift);
                        high = high >> shift | low << (64-shift);
                        low = next;
                    }
                    // Bytes past the transfer are rewritten with their own values.
                    const auto select = window(0, size);
                    auto* data = reinterpret_cast<__m128i*>(ram.data()+at);
                    auto* state = reinterpret_cast<__m128i*>(flags.data()+at);
                    _mm_storeu_si128(data, blend(select, _mm_set_epi64x(int64_t(high), int64_t(low)),
                                                 _mm_loadu_si128(data)));
                    _mm_storeu_si128(state, blend(select, _mm_or_si128(_mm_and_si128(bits, _mm_set1_epi8(stale)),
                                                                       _mm_set1_epi8(present | written)), bits));
                    return;
                }
            } else if ((unsigned(_mm_movemask_epi8(_mm_slli_epi16(bits, 7))) & mask) == mask) {
                const auto current = swap(_mm_loadu_si128(lanes));
                // Byte i of the window is DMEM byte i - element. The bytes
                // read before it lie inside ram and are never selected.
                const auto loaded = _mm_loadu_si128(reinterpret_cast<const __m128i*>(ram.data()+at-element));
                _mm_storeu_si128(lanes, swap(blend(window(element, element+size), loaded, current)));
                return;
            }
        }
#endif
        uint8_t marks = 0, known = present;
        for (unsigned i = 0; i < size; ++i) {
            const auto state = flags[ram_size + ((address+i) & 4095)];
            marks |= state;
            known &= state;
        }
        if (store && lead_logging && size) {
            if (marks & (code | variant_byte)) throw LeadAbort{};
            lead_save(address, size);
        }
        for (unsigned i = 0; i < size; ++i) {
            const auto byte = (element+i) & 15;
            auto& lane = sp.v[reg][byte/2];
            const auto shift = byte & 1 ? 0 : 8;
            const auto index = ram_size + ((address+i) & 4095);
            if constexpr (store) {
                if (marks & (code | variant_byte)) check_store(index);
                guest_byte(index) = uint8_t(lane >> shift);
                mark_byte(index, present | written);
            } else {
                if (!(known & present)) require_byte(index);
                lane = uint16_t((lane & ~(255u << shift)) | (guest_byte(index) << shift));
            }
        }
    }

    void sp_load_right(unsigned reg, unsigned address, unsigned element) {
        const unsigned end = address & 15;
        if (end <= element) return;
        const unsigned count = end - element;
        sp_transfer<false>(reg, address - end, 16 - count, count);
    }

    template<bool store> void sp_packed(unsigned reg, unsigned address, unsigned shift) {
        for (unsigned i = 0; i < 8; ++i) {
            if constexpr (store) sp_store(address+i, sp.v[reg][i] >> shift, 1);
            else sp.v[reg][i] = uint16_t(sp_load(address+i, 1) << shift);
        }
    }

    // Only an RSP instruction may abort speculative execution. CPU reads of
    // DP registers use sp_read directly, with independent CPU ownership.
    uint32_t rsp_cop0_read(unsigned reg) {
        if (worker_pending && reg >= 8) throw LeadAbort{};
        return sp_read(reg);
    }

    uint32_t sp_read(unsigned reg) {
        switch (reg) {
        case 0: return sp.dma.local;
        case 1: return sp.dma.dram;
        case 4: return sp.halted | (sp.broken << 1) | ((sp.dma.remaining != 0) << 2) |
                       ((sp.queued.remaining != 0) << 3) |
                       (sp.single << 5) | (sp.on_break << 6) | (sp.signals << 7);
        case 5: return sp.queued.remaining != 0;
        case 6: return sp.dma.remaining != 0;
        case 7: {
            bool previous = sp.semaphore;
            sp.semaphore = true;
            return previous;
        }
        case 8: return dp_start;
        case 9: return dp_end;
        case 10: return dp_current;
        case 11: return (1u << 7) | (dp_start_valid << 10) | dp_xbus;
        case 12: return uint32_t((uint64_t(retired - dp_clock_start) * 2 / 3) & 0xffffff);
        default: halt("unsupported RSP register read", reg);
        }
    }

    void sp_write(unsigned reg, uint32_t value) {
        auto& request = sp.queued;
        if (reg < 4 && request.remaining) halt("full SP DMA queue", reg);
        switch (reg) {
        case 0: request.local = value & 0x1ff8; break;
        case 1: request.dram = value & 0xfffff8; break;
        case 2: case 3:
            request.to_ram = reg == 3;
            request.load_start = request.local & 4095;
            request.remaining = request.length = (value & 0xff8) + 8;
            request.rows = 1 + ((value >> 12) & 255);
            request.skip = (value >> 20) & 0xff8;
            if (!sp.dma.remaining) sp.start_dma();
            break;
        case 4: sp.control(value); break;
        case 7: sp.semaphore = false; break;
        case 8:
            if (!dp_start_valid) dp_start = value & 0xfffff8;
            dp_start_valid = true;
            break;
        case 9:
            dp_end = value & 0xfffff8;
            if (dp_start_valid) dp_current = dp_start;
            dp_start_valid = false;
            if (dp_current != dp_end) submit_dp();
            break;
        case 11:
            // CMD and PIPE counter clears are idempotent in the synchronous
            // command consumer. Counter reads still require a timing model.
            if (value & ~0x3c3u) halt("unsupported DP control", value);
            if (value & 1) dp_xbus = false;
            if (value & 2) dp_xbus = true;
            if (value & 0x40) dp_tmem_busy = 0;
            if (value & 0x200) dp_clock_start = retired;
            break;
        default: halt("unsupported RSP register write", reg);
        }
    }

    void sp_tick() {
        auto& dma = sp.dma;
        if (dma.remaining) {
            if (dma.dram > ram_size - 8) halt("SP DMA outside RDRAM", dma.dram);
            if (!dma.to_ram && dma.local >= 4096 && app_started) {
                if (dma.rows != 1 || dma.load_start + dma.length > 4096)
                    halt("unsupported IMEM DMA extent", dma.local);
                for (unsigned i = (dma.local & 4095)/4; i < (dma.local & 4095)/4 + 2; ++i) {
                    sp.variant[i] = 0;
                    sp.image_base[i] = uint16_t(dma.load_start);
                    sp.image_end[i] = uint16_t(dma.load_start + dma.length);
                }
            }
            const auto mem = ram_size + dma.local;
            copy_sp_beat(dma.to_ram ? dma.dram : mem, dma.to_ram ? mem : dma.dram);
            dma.local = (dma.local & 4096) | ((dma.local + 8) & 4095);
            dma.dram += 8;
            dma.remaining -= 8;
            if (!dma.remaining) {
                if (--dma.rows) {
                    dma.remaining = dma.length;
                    dma.dram += dma.skip;
                } else {
                    ++sp.transfers;
                    if (sp.queued.remaining) sp.start_dma();
                }
            }
        }
        if (!sp.halted) {
            ++sp.ticks;
            if (sp.bubble) sp.bubble = false;
            else step_rsp();
        }
    }

    void copy_sp_beat(uint32_t dest, uint32_t src);

    // Whether the next RSP step may raise an interrupt: BREAK, or a COP0
    // write (SP status, DP end and its FullSync). Unknown words count too.
    bool rsp_may_signal() const {
        if (sp.halted || sp.bubble) return false;
        const auto index = ram_size + dmem_size + (sp.pc & 4092);
        uint32_t state;
        std::memcpy(&state, flags.data()+index, 4);
        if ((state & 0x01010101u) != 0x01010101u) return true;
        const auto word = sp_fetch(sp.pc & 4092);
        return (word >> 26 == 16 && (word >> 21 & 31) == 4) || (word >> 26 == 0 && (word & 63) == 13);
    }

    N64_INLINE uint32_t pending_ip() const {
        return software_interrupts.value_or(0) | ((interrupts() & mi_mask) ? 0x400u : 0u)
             | (timer_pending.value_or(false) ? 0x8000u : 0u);
    }

    [[noreturn]] void exception(uint32_t reason, bool refill = false) {
        quiet_until = 0;
        if (!app_started || (status_reg & 0x400006)) halt("unsupported exception state", status_reg);
        epc = pc - (in_slot ? 4 : 0);
        cause = reason | (in_slot ? 0x80000000u : 0u);
        status_reg |= 2;
        started = in_slot = false; // The interrupted instruction did not retire.
        if (!reason) ++interrupts_taken;
        else if ((reason & 0x7c) == (11u << 2) || (reason & 0x7c) == (15u << 2)) ++fp_faults;
        pending = 0;
        vector_base = refill ? 0x80000000 : 0x80000180;
        throw ExceptionVector{};
    }

    void check_fp() {
        if (!(status_reg & 0x20000000)) exception((1u << 28) | (11u << 2));
    }

    uint32_t select_vector(std::initializer_list<uint32_t> candidates) {
        // Only reuse a position-independent, non-linking 16-byte trampoline
        // when the guest has actually installed those exact instructions.
        const auto at = vector_base - 0x80000000u;
        observe(at, 16);
        for (unsigned i = 0; i < 16; ++i) require_byte(at + i);
        for (auto candidate : candidates) {
            const auto source = cartridge.begin() + dmem_size + (candidate - app_entry);
            if (matches_bytes(at, &*source, 16))
                return vector_source = candidate;
        }
        halt("unprepared exception vector", vector_base);
    }

    unsigned select_variant(uint32_t address) {
        quiet_until = 0;
        running_variant = nullptr;
        running_slot = 0;
        if (!app_started) return 0;
        unsigned selected = 0, kept = 0;
        bool covered = false;
        for (unsigned i = 0; i < variants.size(); ++i) {
            auto& m = variants[i];
            if (address - m.base >= m.size) continue;
            covered = true;
            if (m.identity_valid && m.retained) {
                // Its unfetched bytes changed. A complete match below is
                // stronger evidence; otherwise only the fetched code binds.
                if (kept) halt("ambiguous overlay identity", address);
                kept = i+1;
                continue;
            }
            if (m.identity_valid) {
                if (selected) halt("ambiguous overlay identity", address);
                running_variant = &m;
                selected = i+1;
                continue;
            }
            const auto start = m.base - 0x80000000u;
            if (start >= ram_size || m.size > ram_size-start) halt("invalid overlay extent", m.base);
            observe(start, m.size);
            std::vector<uint8_t> bytes;
            if (m.code.empty()) {
                // Overlapping allocations can share an entry point. Reject a
                // different prefix cheaply, but always verify the complete match.
                if (m.first_word && m.size >= 4) {
                    const auto prefix = native_word(start);
                    if (prefix != *m.first_word) continue;
                }
                bytes = snapshot(start, m.size);
                Sha256 hash;
                hash.update(bytes);
                if (hash.finish() != m.hash) continue;
            } else if (!matches_bytes(start, m.code.data(), m.size)) continue;
            if (!std::all_of(flags.begin()+start, flags.begin()+start+m.size,
                             [](uint8_t f) { return f & present; })) continue;
            if (selected) halt("ambiguous overlay identity", address);
            if (m.code.empty()) {
                m.code.assign(bytes.begin(), bytes.end());
                for (uint32_t at = start; at < start + m.size; ++at) flags[at] |= variant_byte;
                if (!module_start) module_start = retired;
                ++modules_checked;
            }
            running_variant = &m;
            m.identity_valid = true;
            m.retained = false;
            selected = i+1;
        }
        if (kept) {
            if (selected) {
                variants[kept-1].identity_valid = variants[kept-1].retained = false;
                ++variants[kept-1].epoch;
            } else {
                running_variant = &variants[kept-1];
                selected = kept;
            }
        }
        if (covered && !selected) halt("unresolved native target", address);
        running_slot = running_variant ? uint32_t(running_variant - variants.data()) + 1 : 0;
        return selected;
    }

    // Prepared modules never overlap, so the last hit is the only match.
    uint32_t last_module = 0;
    // enter() skips its per-boundary checks while retired+1 < quiet_until:
    // the RSP is halted, no device event is due, and every MMIO access,
    // COP0 write, exception, return or overlay switch ends the window.
    // A fetch line proves the word passed the direct fetch check at its
    // page generation; every code writer bumps that generation.
    uint64_t quiet_until = 0;
    bool quiet_audio = false, quiet_video = false;
    // The PI, SI, AI and VI clocks stand at CPU boundary `settled`. A quiet
    // window lets them fall behind; settle() advances them before any use.
    uint64_t settled = 0;
    void settle() {
        const auto n = retired - settled;
        if (!n) return;
        settled = retired;
        if (pi.remaining) pi.remaining -= uint32_t(n);
        if (si.remaining) si.remaining -= uint32_t(n);
        if (quiet_audio) ai.phase += n*48'681'818;
        if (quiet_video) vi_phase += n*48'681'818;
    }
    // Sixteen bytes: the owner is a variant slot, so 65,536 lines cover
    // 256 KiB of code in the space 16,384 pointer lines took before.
    struct FetchLine { uint32_t address = 0, owner = 0; uint64_t generation = 0; };
    bool allow_quiet = true;
    bool allow_fast_store = true;
    bool allow_fast_read = true;
    bool allow_fast_transfer = true;
    static constexpr uint32_t fetch_line_count = 65536;
    std::vector<FetchLine> fetch_lines = std::vector<FetchLine>(fetch_line_count);
    Module* loaded_module(uint32_t address) {
        if (!app_started || modules.empty() || address < modules.front().base) return nullptr;
        if (last_module < modules.size() && address - modules[last_module].base < modules[last_module].size)
            return &modules[last_module];
        for (uint32_t i = 0; i < modules.size(); ++i)
            if (address - modules[i].base < modules[i].size) {
                last_module = i;
                return &modules[i];
            }
        return nullptr;
    }

    void idle();

    N64_NOINLINE void enter(uint32_t address, uint32_t reads, uint32_t writes);
    N64_NOINLINE void enter_slow(uint32_t address, uint32_t reads, uint32_t writes);

    // CPU boundaries that pass without a device event, instruction limit or
    // host poll. enter() handles the boundary after them.
    uint64_t event_free() const {
        uint64_t ticks;
        if (host) ticks = 4095 - (retired & 4095);
        else {
            const uint64_t limit = boot ? boot_steps : max_steps;
            if (retired >= limit - 1) return 0;
            ticks = limit - retired - 1;
        }
        // PI/SI count down once per CPU boundary. Leave the completion
        // boundary itself to enter(), including its device and interrupt order.
        if (pi.remaining) ticks = std::min<uint64_t>(ticks, pi.remaining-1);
        if (si.remaining) ticks = std::min<uint64_t>(ticks, si.remaining-1);
        constexpr uint64_t frequency = 48'681'818;
        const auto before = [&](uint64_t phase, uint64_t period) {
            ticks = std::min(ticks, phase < period ? (period-1-phase)/frequency : 0);
        };
        if (ai.rate || ai.count) before(ai.phase, (ai.rate+1)*93'750'000ull);
        if (vi[6] && (vi[7] & 4095)) before(vi_phase, (uint64_t(vi[7] & 4095)+1)*93'750'000);
        if (count_write && compare) {
            const auto elapsed = retired - count_epoch;
            uint64_t distance = uint32_t(*compare - uint32_t(*count_write + elapsed/2));
            if (!distance) distance = 1ull << 32;
            ticks = std::min(ticks, 2*distance - (elapsed & 1) - 1);
        }
        return ticks;
    }

    void store_source(unsigned reg) {
        store_known = (known & (1u << reg)) != 0;
        store_pif = (pif_gprs & (1u << reg)) != 0;
    }

    // A PIF status read contains opaque bytes. Preserve the read/modify/write
    // dependency across word spills without exposing invented register bits.
    void before_ori(unsigned source, unsigned immediate) {
        if (known & (1u << source)) return;
        if (!(pif_gprs & (1u << source)) || immediate != 8 || pif_terminated)
            halt("unknown ORI source", source);
        pending_pif = true;
        pending_bytes = 0;
    }

    void move_source(unsigned reg) {
        if (!(known & (1u << reg))) {
            pending_bytes = partial[reg];
            pending_pif = (pif_gprs & (1u << reg)) != 0;
        }
    }

    uint8_t valid_bytes(unsigned reg) const {
        return known & (1u << reg) ? 15 : partial[reg];
    }

    void mask_source(unsigned reg, unsigned mask) {
        pending_bytes = valid_bytes(reg) | 12 | ((mask & 255) ? 0 : 1) | ((mask >> 8) ? 0 : 2);
    }

    void or_sources(unsigned left, unsigned right) {
        pending_bytes = valid_bytes(left) & valid_bytes(right);
    }

    template<class Word> void divide(Word a, Word b) {
        if (!b) halt("zero divisor");
        lo = gpr(int32_t(int64_t(a) / b));
        hi = gpr(int32_t(int64_t(a) % b));
        hi_known = lo_known = true;
    }

    uint32_t exception_return() {
        quiet_until = 0;
        if (!epc || (status_reg & 6) != 2) halt("unsupported exception return");
        if (*epc & 3) halt("unaligned EPC", *epc);
        status_reg &= ~2u;
        ++returns;
        return *epc;
    }

    void cache_hit(gpr address, unsigned operation) {
        const auto offset = translate(address, 1, false);
        if (offset >= ram_size) halt("cache operation outside RDRAM", offset);
        if ((operation == 8 || operation == 9) && (tag_lo != 0 || tag_hi != 0))
            halt("unsupported cache tag state", operation);
        // In the coherent CPU-only probe writes already reach backing memory.
        // Invalidation cannot make a stale instruction executable again.
        ++cache_ops;
    }

    gpr product(bool high) const {
        if (!(high ? hi_known : lo_known)) halt("unknown HI/LO");
        return high ? hi : lo;
    }

    gpr optional_word(Field value) {
        if (!value) pending_bytes = 0;
        return gpr(int32_t(value.value_or(0)));
    }

    gpr read_cp0(unsigned rd) {
        if (rd == 0) return optional_word(index_register);
        if (rd == 2) return optional_word(latch.even);
        if (rd == 3) return optional_word(latch.odd);
        if (rd == 5) return optional_word(latch.mask);
        if (rd == 8) return optional_word(bad_vaddr);
        if (rd == 9 && count_write) return gpr(int32_t(*count_write + (retired-count_epoch)/2));
        if (rd == 10) {
            if (unknown_asid) pending_bytes = 14;
            return optional_word(latch.hi);
        }
        if (rd == 11) return optional_word(compare);
        if (rd == 12) return gpr(int32_t(status_reg));
        if (rd == 13) {
            if (!software_interrupts) halt("unknown interrupt state");
            return gpr(int32_t(cause | pending_ip()));
        }
        if (rd == 14) return optional_word(epc);
        halt("unsupported CP0 read", rd);
    }

    gpr fpu_control(bool write, gpr value) {
        if (!(status_reg & 0x20000000)) halt("COP1 disabled");
        if (!write) return optional_word(fcsr);
        // CTC1 may restore sticky flags and masked causes. An enabled
        // cause or the unimplemented-operation bit would trap immediately.
        if ((value & 0x20000) || ((value >> 5) & value & 0x0f80))
            halt("unsupported FPU exception cause", uint32_t(value));
        fcsr = uint32_t(value) & 0x0183ffffu;
        return 0;
    }

    template<unsigned width> unsigned fp_slot(unsigned reg) const {
        if (!(status_reg & 0x20000000)) halt("COP1 disabled");
        if (!mips3_float_mode && width == 64 && (reg & 1)) halt("odd COP1 pair", reg);
        return mips3_float_mode ? 2 * reg : 2 * (reg & ~1u) + (reg & 1);
    }

    bool fp_condition() const {
        if (!fcsr || !(status_reg & 0x20000000)) halt("unknown FPU condition");
        return (*fcsr & 0x800000) != 0;
    }

    float finite_single(uint32_t bits) const {
        const auto magnitude = bits & 0x7fffffffu;
        if (!fcsr || (magnitude && (magnitude < 0x00800000 || magnitude > 0x7f800000)))
            halt("unmodeled floating operand", bits);
        return std::bit_cast<float>(bits);
    }

    template<unsigned format> double operand(uint64_t bits) const {
        if constexpr (format == 20) return int32_t(bits);
        if constexpr (format == 16) return finite_single(uint32_t(bits));
        const auto magnitude = bits & 0x7fffffffffffffffull;
        if (!fcsr || (magnitude && (magnitude < (1ull << 52) || magnitude > (0x7ffull << 52))))
            halt("unmodeled double operand");
        return std::bit_cast<double>(bits);
    }

    template<unsigned width, bool negate> uint64_t change_sign(uint64_t bits) {
        constexpr uint64_t sign = 1ull << (width - 1);
        operand<width == 32 ? 16 : 17>(bits);
        *fcsr &= ~0x3f000u;
        return negate ? bits ^ sign : bits & ~sign;
    }

    template<unsigned op, unsigned format> void compare_fp(uint64_t a, uint64_t b) {
        const auto x = operand<format>(a), y = operand<format>(b);
        const bool result = op == 0x32 ? x == y : op == 0x3c ? x < y : x <= y;
        *fcsr = (*fcsr & ~0x83f000u) | (uint32_t(result) << 23);
    }

    template<unsigned op, unsigned format> uint64_t calculate_fp(uint64_t a, uint64_t b = 0) {
        if (!fcsr) halt("unknown FPU control");
        const unsigned mode = *fcsr & 3;
        *fcsr &= ~0x3f000u;
        const auto inexact = [&] {
            if (*fcsr & 0x80) halt("enabled inexact exception");
            *fcsr |= 0x1004;
        };
        const double x = operand<format>(a);
        if constexpr (op == 36 || op == 13) {
            if (op == 36 && mode != 1) halt("unsupported word rounding mode", mode);
            const auto value = std::trunc(x);
            if (value < INT32_MIN || value > INT32_MAX) halt("floating conversion out of range");
            if (value != x) inexact();
            return uint32_t(int32_t(value));
        }
        if constexpr (op == 33) return std::bit_cast<uint64_t>(x);
        const double y = operand<format>(b);
        constexpr bool wide = format == 17 && op <= 4;
        const auto infinity = [](bool negative) -> uint64_t {
            if constexpr (wide) return 0x7ff0000000000000ull | (uint64_t(negative) << 63);
            else return 0x7f800000u | (uint32_t(negative) << 31);
        };
        if constexpr (op == 3) {
            // VR4300 sections 8.2.3-4. Only a finite nonzero dividend raises Z.
            // Trap before committing either the destination or a sticky flag.
            if (!y) {
                if (std::isfinite(x)) {
                    const unsigned enable = x ? 0x400u : 0x800u; // Z or V
                    *fcsr |= enable << 5;
                    if (*fcsr & enable) exception(15u << 2);
                    *fcsr |= enable >> 5;
                    if (!x) return wide ? 0x7ff7ffffffffffffull : 0x7fbfffffu;
                }
                return infinity(std::signbit(x) != std::signbit(y));
            }
        }
        if (mode != 0) halt("unsupported floating rounding mode", mode);
        double value = x;
        bool rounded = false;
        const bool finite_inputs = std::isfinite(x) && std::isfinite(y);
        if constexpr (op == 4) {
            if (x < 0) halt("negative square root");
            value = std::sqrt(x);
            if (std::isfinite(x)) rounded = std::fma(value, value, -x) != 0;
        } else if constexpr (op == 3) {
            value = x / y;
            if (finite_inputs && x && !value) halt("floating underflow");
            if (finite_inputs && std::isfinite(value)) rounded = std::fma(value, y, -x) != 0;
        } else if constexpr (op == 2) {
            value = x * y;
            if (finite_inputs && x && y && !value) halt("floating underflow");
            if (finite_inputs && std::isfinite(value)) rounded = std::fma(x, y, -value) != 0;
        } else if constexpr (op == 0 || op == 1) {
            const auto addend = op == 0 ? y : -y;
            value = x + addend;
            const double residual = std::abs(x) >= std::abs(y) ? (value-x)-addend : (value-addend)-x;
            if (finite_inputs && std::isfinite(value)) rounded = residual != 0;
        }
        if (std::isnan(value)) halt("invalid floating arithmetic");
        const auto overflow = [&]() {
            *fcsr |= 0x5000;
            if (*fcsr & 0x280) halt("enabled overflow or inexact exception");
            *fcsr |= 0x14;
            return infinity(std::signbit(value));
        };
        if (std::isinf(value)) return finite_inputs ? overflow() : infinity(std::signbit(value));
        if constexpr (format == 17 && op <= 4) {
            if (value && std::abs(value) < std::numeric_limits<double>::min())
                halt("double result out of range");
            if (rounded) inexact();
            return std::bit_cast<uint64_t>(value);
        }
        const double largest = std::numeric_limits<float>::max();
        if (std::abs(value) > largest) {
            // Round-to-nearest overflows at the midpoint above FLT_MAX.
            if (std::abs(value) >= largest + std::ldexp(1.0, 103)) return overflow();
            inexact();
            return 0x7f7fffffu | (uint32_t(std::signbit(value)) << 31);
        }
        const float result = float(value);
        // VR4300 detects tininess after rounding. FS with masked U/I
        // flushes to signed zero in round-to-nearest and records both causes.
        if (value && std::abs(result) < std::numeric_limits<float>::min()) {
            if (!(*fcsr & 0x1000000) || (*fcsr & 0x180))
                halt("unsupported single underflow");
            *fcsr |= 0x300c;
            return std::signbit(value) ? 0x80000000u : 0u;
        }
        if (rounded || double(result) != value) inexact();
        return std::bit_cast<uint32_t>(result);
    }

    template<unsigned width> void set_fp(unsigned reg, fpr& exact, fpr& pair, uint64_t value) {
        const auto slot = fp_slot<width>(reg);
        auto& bits = (mips3_float_mode ? exact : pair).u64;
        if constexpr (width == 64) bits = value;
        else {
            const unsigned shift = 32 * (slot & 1);
            bits = (bits & ~(0xffffffffull << shift)) | (uint64_t(uint32_t(value)) << shift);
        }
        fp_known |= (width == 64 ? 3ull : 1ull) << slot;
    }

    template<unsigned width> uint64_t get_fp(unsigned reg, fpr& exact, fpr& pair) const {
        const auto slot = fp_slot<width>(reg);
        const uint64_t mask = (width == 64 ? 3ull : 1ull) << slot;
        if ((fp_known & mask) != mask) halt("unknown floating-point register", reg);
        return (mips3_float_mode ? exact : pair).u64 >> (32 * (slot & 1));
    }

    void write_cp0(unsigned rd, unsigned reg, gpr value) {
        quiet_until = 0;
        const auto field = [&](uint32_t mask) -> Field {
            if (!(known & (1u << reg))) return std::nullopt;
            return uint32_t(value) & mask;
        };
        switch (rd) {
        case 0: index_register = field(0x3f); break;
        case 2: latch.even = field(0x03ffffff); break;
        case 3: latch.odd = field(0x03ffffff); break;
        case 5: latch.mask = field(0x01ffe000); break;
        case 9: count_write = field(0xffffffff); count_epoch = retired; break;
        case 10:
            unknown_asid = valid_bytes(reg) == 14;
            latch.hi = unknown_asid ? Field(uint32_t(value) & 0xffffe000u) : field(0xffffe0ff);
            break;
        case 11:
            compare = field(0xffffffff);
            timer_pending = false;
            break;
        case 12:
            if (!field(0xffffffff)) halt("unknown CP0 status");
            if (value & 0x02000018u) halt("unsupported CPU mode", uint32_t(value));
            status_reg = uint32_t(value) & 0xff57ffffu;
            mips3_float_mode = uint8_t(status_reg >> 26 & 1);
            break;
        case 13: software_interrupts = field(0x300); break;
        case 14: epc = field(0xffffffff); break;
        case 28: tag_lo = field(0xffffffff); break;
        case 29: tag_hi = field(0xffffffff); break;
        default: halt("unsupported CP0 register", rd);
        }
    }

    void tlb_write() {
        if (!index_register || !latch.hi || unknown_asid || !latch.even || !latch.odd)
            halt("incomplete indexed TLB write");
        if (!latch.mask && ((*latch.even | *latch.odd) & 2))
            halt("unknown PageMask");
        tlb[*index_register & 31] = latch;
        ++tlb_writes;
    }

    void tlb_read() {
        if (!index_register || *index_register >= tlb.size()) halt("unknown TLB index");
        latch = tlb[*index_register];
        unknown_asid = false;
    }

    bool matches(const Entry& item, uint32_t va) const {
        // Even a 16 MiB page pair cannot ignore the upper seven VPN bits.
        if ((va ^ *item.hi) & 0xfe000000u) return false;
        if (!item.mask) halt("unknown TLB PageMask", va);
        if ((va ^ *item.hi) & ~(*item.mask | 0x1fffu)) return false;
        if (*item.even & *item.odd & 1) return true;
        if (!latch.hi || unknown_asid) halt("unknown address space ID", va);
        return !((*latch.hi ^ *item.hi) & 255);
    }

    void tlb_probe() {
        if (!latch.hi) halt("unknown TLB probe address");
        Field found;
        for (uint32_t i = 0; i < tlb.size(); ++i) {
            const auto& item = tlb[i];
            // Cold boot has no installed translations. A TLBWI with V=0
            // still installs a tag and must remain visible to TLBP.
            if (!item.hi) continue;
            if (!matches(item, *latch.hi)) continue;
            if (found) halt("ambiguous TLB probe", *latch.hi);
            found = i;
        }
        index_register = found.value_or(0x80000000u);
    }

    [[noreturn]] void tlb_fault(uint32_t va, unsigned code, bool refill, const char* diagnostic) {
        // Only the 32-bit, non-nested cartridge exception path is implemented.
        if (!app_started || (status_reg & 0x4000e6)) halt(diagnostic, va);
        bad_vaddr = va;
        unknown_asid |= !latch.hi;
        latch.hi = (va & 0xffffe000u) | (latch.hi.value_or(0) & 255);
        exception(code << 2, refill);
    }

    uint32_t physical(uint32_t va, bool store, uint32_t* page_size = nullptr) {
        if (va >= 0x80000000u && va < 0xc0000000u)
            return va & 0x1fffffffu;
        Field result;
        for (const auto& item : tlb) {
            if (!item.hi) continue;
            if (!matches(item, va)) continue;
            const auto pair = *item.mask | 0x1fffu;
            const auto size = (pair + 1) / 2;
            if (!std::has_single_bit(size) || std::countr_zero(size) % 2)
                halt("unsupported PageMask", *item.mask);
            const auto lo = va & size ? *item.odd : *item.even;
            if (!(lo & 2)) tlb_fault(va, store ? 3 : 2, false, "invalid TLB entry");
            if (store && !(lo & 4)) tlb_fault(va, 1, false, "TLB modification");
            if (result) halt("ambiguous TLB translation", va);
            result = ((lo >> 6 << 12) & ~(size - 1)) | (va & (size - 1));
            if (page_size) *page_size = size;
        }
        if (!result) tlb_fault(va, store ? 3 : 2, true, "unresolved TLB address");
        return *result;
    }

    [[noreturn]] void unprepared() {
        const auto pa = physical(pc, false, &fetch_size);
        halt("unprepared physical code", pa);
    }

    gpr check_add(gpr left, int64_t right) const {
        const int64_t result = int64_t(int32_t(left)) + right;
        if (result > INT32_MAX || result < INT32_MIN)
            halt("integer overflow");
        return gpr(result);
    }

    void load(uint32_t entry, uint32_t size, uint32_t extra, const char* expected) {
        const bool ipl3 = entry == 0xa4000040;
        boot = ipl3;
        // Memory's allocation is zero-initialized. Only cold boot supplies
        // initial data for installed RAM. No byte is code or DMA output yet.
        if (ipl3) std::fill_n(flags.begin(), ram_size, present);
        const auto start = ipl3 ? ram_size : entry - 0x80000000u;
        if (ipl3 ? (size != dmem_size && size != dmem_size + 0x648 && size != dmem_size + 0x64c)
                 : (start >= ram_size || size > ram_size - start))
            throw std::runtime_error("invalid handoff extent");
        std::vector<uint8_t> data(size);
        if (extra > (ipl3 ? 64u * 1024 * 1024 - dmem_size : dmem_size))
            throw std::runtime_error("invalid cartridge extent");
        const auto prefix = ipl3 ? dmem_size : 0u;
        cartridge.resize(prefix + extra);
        if (!std::cin.read(reinterpret_cast<char*>(data.data()), size) ||
            (extra && !std::cin.read(reinterpret_cast<char*>(cartridge.data() + prefix), extra)) ||
            std::cin.peek() != EOF)
            throw std::runtime_error("incorrect handoff byte count");
        write_bytes(start, data);
        if (ipl3) std::copy_n(data.begin(), prefix, cartridge.begin());
        Sha256 hash;
        hash.update(data);
        if (extra) hash.update(std::span(cartridge).subspan(prefix));
        if (hash.finish() != expected)
            throw std::runtime_error("handoff hash mismatch");
        std::fill_n(flags.begin() + start, size, present);
        // IPL1 enables CU0, CU1 and FR. The application probe assumes this same
        // cold handoff without claiming that the preceding IPL3 has executed.
        status_reg = 0x34000000;
        mips3_float_mode = 1;
        if (cartridge.size() >= 4) {
            pi.timing[0] = cartridge[3];
            pi.timing[1] = cartridge[2];
            pi.timing[2] = cartridge[1] & 15;
            pi.timing[3] = cartridge[1] >> 4 & 3;
        }
        if (ipl3) {
            // Only IPL2's copied range is defined in IMEM. The remaining SP
            // memory, CIC state and PIF revision are not inferred from the title.
            r19 = 0;
            r21 = 0;
            r29 = gpr(int32_t(0xa4001ff0u));
            known |= (1u << 19) | (1u << 21) | (1u << 29);
            if (size > dmem_size) {
                const bool mpal = size == dmem_size + 0x64c;
                r11 = gpr(int32_t(entry));
                r20 = mpal ? 2 : 1;
                r31 = gpr(int32_t(mpal ? 0xa4001554u : 0xa4001550u));
                known |= (1u << 11) | (1u << 20) | (1u << 31);
            }
            ri[3] = 0; // RI_SELECT on cold power-on only.
        }
    }

    void si_write(uint32_t pa, uint32_t value) {
        if (pa == 0x04800018) {
            si.interrupt = false;
            return;
        }
        if (si.remaining) halt("SI busy during register write", pa);
        if (pa == 0x04800000) {
            si.dram = value & 0xfffff8;
            return;
        }
        if (value != 0x1fc007c0) halt("unsupported SI PIF address", value);
        if (si.dram > ram_size - si.pif.size()) halt("SI outside RDRAM", si.dram);
        si.reading = pa == 0x04800004;
        if (si.reading && !si.configured) halt("uninitialized PIF RAM", si.dram);
        si.remaining = si.reading ? si.read_clocks : Serial::transfer_clocks;
    }

    void complete_si() {
        if (si.reading) {
            if (const auto* error = si.commands(true, retired)) halt(error, si.dram);
            for (unsigned i = 0; i < si.pif.size(); ++i) check_store(si.dram + i);
            write_bytes(si.dram, si.pif);
            for (unsigned i = 0; i < si.pif.size(); ++i) mark_byte(si.dram + i, present | written);
        } else {
            observe(si.dram, uint32_t(si.pif.size()));
            for (unsigned i = 0; i < si.pif.size(); ++i) require_byte(si.dram + i);
            read_bytes(si.dram, si.pif);
            if (si.pif.back() != 1) halt("unsupported PIF control flags", si.pif.back());
            if (const auto* error = si.commands(false)) halt(error, si.dram);
            si.pif.back() = 0;
            si.configured = true;
        }
        si.interrupt = true;
        ++si.transfers;
    }

    void begin_pi(uint32_t value, bool to_cart) {
        const uint32_t n = (value & 0xffffff) + 1;
        const bool media = pi.bus >= 0x08000000u && pi.bus < 0x10000000u;
        const uint32_t offset = pi.bus - (media ? 0x08000000u : 0x10000000u);
        // Cartridge reads use halfwords. RDRAM starts on a doubleword
        // boundary, and its address register advances past the last beat.
        if ((pi.dram & 7) || ((offset | n) & (to_cart ? 7u : 1u)))
            halt("unaligned PI transfer", pi.dram);
        if (pi.dram >= ram_size || n > ram_size - pi.dram) halt("PI outside RDRAM", pi.dram);
        if (media && sram.empty()) halt("unknown cartridge storage", pi.bus);
        if (!media && to_cart) halt("PI write outside SRAM", pi.bus);
        const auto size = media ? sram.size() : cartridge.size();
        if (offset >= size || n > size - offset)
            halt("PI outside cartridge window", pi.bus);
        pi.media = media;
        pi.to_cart = to_cart;
        pi.length = n;
        const auto timing = pi.timing.data() + (media ? 4 : 0);
        const auto page = 4u << timing[2];
        const auto pages = ((offset & (page-1)) + n + page - 1) / page;
        // Nominal bus timing for aligned reads. Timing is diagnostic until
        // CPU stall costs and contention with the other buses are validated.
        const uint64_t clocks = uint64_t(pages) * (15 + timing[0]) +
            uint64_t(n / 2) * (2 + timing[1] + timing[3]) + ((n+127)/128)*28;
        pi.remaining = uint32_t((clocks*3 + 1) / 2);
    }

    void record_pi_source(uint32_t pos, uint32_t dram, uint32_t length) {
        auto& last = dma_sources[(source_count-1) % dma_sources.size()];
        if (source_count && last.end == pos && last.destination + pos-last.begin == dram)
            last.end += length;
        else dma_sources[source_count++ % dma_sources.size()] = {pos, pos + length, dram};
        const auto& src = dma_sources[(source_count-1) % dma_sources.size()];
        for (auto at = dram & ~(code_page-1); at < dram + length; at += code_page) {
            pi_page_sources[at/code_page] = src.destination <= at && at+code_page <= dram+length
                ? src.begin + (at-src.destination) + 1 : 0;
        }
    }

    void complete_pi() {
        const auto offset = pi.bus - (pi.media ? 0x08000000u : 0x10000000u);
        if (!pi.media && app_started && offset >= dmem_size)
            record_pi_source(offset-dmem_size, pi.dram, pi.length);
        if (pi.to_cart) {
            observe(pi.dram, pi.length);
            for (uint32_t i = 0; i < pi.length; ++i) require_byte(pi.dram + i);
            read_bytes(pi.dram, std::span(sram).subspan(offset, pi.length));
            ++pi.sram_writes;
        } else {
            const auto& source = pi.media ? sram : cartridge;
            for (uint32_t i = 0; i < pi.length; ++i) check_store(pi.dram + i);
            write_bytes(pi.dram, std::span(source).subspan(offset, pi.length));
            for (uint32_t i = 0; i < pi.length; ++i) mark_byte(pi.dram + i, present | written);
            if (pi.media) ++pi.sram_reads;
        }
        pi.dram += (pi.length + 7) & ~7u;
        pi.bus += pi.length;
        pi.transferred += pi.length;
        pi.interrupt = true;
    }

    uint32_t pi_read(uint32_t pa) const {
        if (pa == 0x04600000) return pi.dram;
        if (pa == 0x04600004) return pi.bus;
        if (pa == 0x04600010) return (pi.remaining != 0) | (uint32_t(pi.interrupt) << 3);
        if (pa >= 0x04600014) return pi.timing[(pa - 0x04600014) / 4];
        halt("unmodeled PI read", pa);
    }

    void pi_write(uint32_t pa, uint32_t value) {
        if (pa == 0x04600010) {
            if (value & 1) pi.remaining = 0;
            if (value & 2) pi.interrupt = false;
            return;
        }
        if (pi.remaining) halt("PI busy during register write", pa);
        if (pa == 0x04600000) pi.dram = value & 0xfffffe;
        else if (pa == 0x04600004) pi.bus = value & ~1u;
        else if (pa == 0x04600008 || pa == 0x0460000c) begin_pi(value, pa == 0x04600008);
        else if (pa >= 0x04600014) {
            const unsigned index = (pa - 0x04600014) / 4;
            pi.timing[index] = value & (index % 4 == 2 ? 15 : index % 4 == 3 ? 3 : 255);
        } else halt("unmodeled PI write", pa);
    }

    N64_NOINLINE void protect(uint32_t address, uint32_t size) {
        const uint32_t start = translate(gpr(int32_t(address)), 4, false);
        if (start >= memory_size || size > memory_size - start)
            throw std::runtime_error("invalid code extent");
        observe(start, size);
        for (uint32_t i = start; i < start + size; ++i)
            flags[i] |= code;
    }

    void expect_copy(uint32_t address, uint32_t source, uint32_t size) {
        if (address < 0x80000000 || address - 0x80000000 > ram_size - dmem_size ||
            source > dmem_size || size > dmem_size - source || ((address | source | size) & 3))
            throw std::runtime_error("invalid IPL3 copy extent");
        relocated_base = address;
        auto first = ram.begin() + ram_size + source;
        relocated.assign(first, first + size);
    }

    uint32_t translate(gpr address, unsigned width, bool store) {
        const uint32_t va = uint32_t(address);
        if (address != gpr(int32_t(va)))
            halt("unsupported 64-bit address", va);
        if (va % width)
            halt("unaligned access", va);
        const auto pa = physical(va, store);
        if (pa < ram_size || (width == 4 && pa >= 0x04400000 && pa <= 0x04400034))
            return pa;
        if (pa >= sp_base && pa < sp_base + 2 * dmem_size) {
            if (worker_pending || retired < rsp_ahead) sync_rsp();
            return ram_size + (pa - sp_base);
        }
        if (width == 4 && pa >= 0x04100000 && pa <= 0x0410001c) {
            if (store && (worker_pending || retired < rsp_ahead)) sync_rsp();
            return pa;
        }
        if (width == 4 && ((pa >= 0x04040000 && pa <= 0x0404001c) || pa == 0x04080000)) {
            if ((store || pa != 0x04040010) && (worker_pending || retired < rsp_ahead)) sync_rsp();
            return pa;
        }
        // With the 4 MiB board profile no RDRAM chip selects this bank. Keep
        // the bus result distinct from both uninitialised RAM and SP storage.
        if (pa < 2 * ram_size && va >= 0xa0000000 && va < 0xc0000000 && width == 4)
            return absent;
        if (pa < 2 * ram_size) halt("unmodeled expansion access", pa);
        if (width == 4 && pa >= 0x04600000 && pa <= 0x04600030) return pa;
        if (!store && width == 4 && pa >= 0x06000000 && pa < 0x08000000) return pa;
        if (!store && width == 4 && pa >= 0x10000000 && pa < 0x1fc00000) return pa;
        if (!store && width == 4 && pa >= 0x1fd00000 && pa < 0x20000000) return pa;
        if (width == 4 && (pa == 0x04800018 || pa == 0x04800000 ||
                           (store && (pa == 0x04800004 || pa == 0x04800010)))) return pa;
        if (width == 4 && pa == 0x1fc007fc) return pa;
        if (width == 4 && ((store && pa >= 0x04500000 && pa <= 0x04500014) ||
                           pa == 0x04500004 || pa == 0x0450000c)) return pa;
        if (width == 4 && pa >= 0x04700000 && pa <= 0x04700010) return pa;
        if (width == 4 && store && pa == 0x04300000) return pa;
        if (pa == 0x04300004 && width == 4 && !store) return pa;
        if (pa == 0x04300008 && width == 4 && !store) return pa;
        if (pa == 0x0430000c && width == 4) return pa;
        if (width == 4 && store && (pa == 0x03f80004 || pa == 0x03f80008 ||
                                    pa == 0x03f8000c || pa == 0x03f80014))
            return pa;
        if (width == 4 && pa >= 0x03f00000 && pa < 0x03f80000 && rdram.configuring) return pa;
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

    template<class T> T read(gpr address) {
        auto pa = translate(address, sizeof(T), false);
        observe(pa, sizeof(T));
        if constexpr (sizeof(T) != 4) {
            // Narrow and doubleword RDRAM reads need only known bytes.
            if (pa < ram_size && pa + sizeof(T) <= ram_size && allow_fast_read) {
                uint64_t state = 0;
                std::memcpy(&state, flags.data()+pa, sizeof(T));
                if ((state & (0x0101010101010101ull >> (64 - 8*sizeof(T)))) ==
                    (0x0101010101010101ull >> (64 - 8*sizeof(T)))) {
                    uint64_t result = 0;
                    for (unsigned i = 0; i < sizeof(T); ++i) result = (result << 8) | guest_byte(pa+i);
                    return T(result);
                }
            }
        }
        if constexpr (sizeof(T) == 4) {
            if (pa < ram_size && (rdram.plain >> (pa / Rdram::chip_size) & 1) && allow_fast_read &&
                (flags[pa] & (present | pif_token)) == present)
                return T(checked_word(pa));
        }
        if (pa == absent) {
            ++absent_reads;
            return 0;
        }
        if (pa == 0x04300004) return T(0x02020102); // RCP 2.0
        if (pa == 0x04300008) return T(interrupts());
        if (pa == 0x04500004) return T(ai.queue[0].remaining);
        if (pa == 0x0450000c) return T(0x01100000u | (ai.enabled ? 0x02000000u : 0) |
                                      (ai.count ? 0x40000000u : 0) | (ai.count == 2 ? 0x80000001u : 0));
        // Cartridge-only board with no drive on PI domain 1 address 1.
        if (pa >= 0x06000000 && pa < 0x08000000) return T(0xffffffffu);
        if (pa == 0x0430000c) return T(mi_mask);
        if (pa == 0x1fc007fc) {
            if (pif_terminated) halt("unmodeled PIF command read", pa);
            pending_pif = true;
            pending_bytes = 0;
            return 0;
        }
        // PI domain 1, address 3. On this cartridge-only board no device
        // drives either halfword after the address phase.
        if (pa >= 0x1fd00000 && pa < 0x20000000) return T((pa & 0xffffu) * 0x10001u);
        if (pa >= 0x10000000) {
            const uint32_t i = pa - 0x10000000;
            if (i + 4 > cartridge.size()) halt("outside cartridge window", pa);
            return T(uint32_t(cartridge[i]) << 24 | uint32_t(cartridge[i+1]) << 16 |
                     uint32_t(cartridge[i+2]) << 8 | cartridge[i+3]);
        }
        if (pa == 0x04800000) return T(si.dram);
        if (pa == 0x04800018) return T(si.status());
        if (pa >= 0x04600000 && pa <= 0x04600030) return T(pi_read(pa));
        if (pa >= 0x04100000 && pa <= 0x0410001c) return T(sp_read(8 + (pa - 0x04100000) / 4));
        if (pa == 0x04080000) return T(sp.pc);
        if (pa >= 0x04040000 && pa <= 0x0404001c) return T(sp_read((pa - 0x04040000) / 4));
        if (pa >= 0x03f00000 && pa < 0x03f80000) {
            if (!rdram.selected) halt("RDRAM device read without MI selection", pa);
            auto* chip = rdram.device(pa);
            if (!chip) return 0;
            switch (pa & 1023) {
            case 0: return T(0xb4190010);
            case 4: return T(chip->id);
            case 12: return T(chip->mode ^ 0xc0c0c0c0u);
            case 24: return T(chip->interval);
            case 36: return T(0x500);
            default: halt("unmodeled RDRAM read", pa);
            }
        }
        if (pa >= 0x04700000) {
            const auto index = (pa - 0x04700000) / 4;
            if (index == 2 || !ri[index]) halt("unknown RI register", pa);
            return T(*ri[index]);
        }
        if (pa >= memory_size) {
            const auto index = (pa - 0x04400000) / 4;
            if (index == 4) return T(vi[4]);
            if (!(vi_mask & (1u << index)))
                halt("unknown VI register", pa);
            return T(vi[index]);
        }
        if (sizeof(T) == 4 && (flags[pa] & pif_token)) {
            for (unsigned i = 0; i < 4; ++i)
                if (!(flags[pa+i] & pif_token)) halt("partial PIF status spill", pa);
            pending_pif = true;
            pending_bytes = 0;
            return T(guest_byte(pa+3));
        }
        // A word copied out of untouched RDRAM can be carried opaquely. It
        // cannot drive address arithmetic, branching or device writes.
        if (sizeof(T) == 4 && pending &&
            ((pa < ram_size && !flags[pa] && !flags[pa+1] && !flags[pa+2] && !flags[pa+3]) ||
             (pa >= ram_size && flags[pa] == invalidated && flags[pa+1] == invalidated &&
              flags[pa+2] == invalidated && flags[pa+3] == invalidated))) {
            ++opaque_loads;
            pending_bytes = 0;
            return 0;
        }
        uint64_t result = 0;
        for (unsigned i = 0; i < sizeof(T); ++i) {
            require_byte(pa+i);
            result = (result << 8) | guest_byte(pa+i);
        }
        if (pa < ram_size && sizeof(T) == 4 && rdram.configuring)
            return T(rdram.read(pa, uint32_t(result)));
        return T(result);
    }

    // Big-endian LWL/LWR and SWL/SWR touch only the selected part of one word.
    // Bound RSP task words skip the fetch comparison, so every CPU store
    // into IMEM unbinds the words it touches.
    void unbind_imem(uint32_t pa, unsigned count) {
        if (pa - (ram_size + dmem_size) < dmem_size)
            for (unsigned i = 0; i < count; ++i) sp.variant[((pa + i - ram_size) & 4095)/4] = 0;
    }

    template<bool store, bool left> gpr partial_word(gpr address, unsigned reg, gpr value) {
        const uint32_t pa = translate(address, 1, store);
        const unsigned offset = pa & 3, count = left ? 4 - offset : offset + 1;
        const auto first = left ? pa : pa - offset;
        if constexpr (!store) observe(first, count);
        if constexpr (store) {
            for (unsigned i = 0; i < count; ++i)
                check_store(first+i);
            unbind_imem(first, count);
            ++stores;
        } else if (!(known & (1u << reg))) {
            pending_bytes = partial[reg];
        }
        uint32_t word = uint32_t(value);
        for (unsigned i = 0; i < count; ++i) {
            const auto byte = left ? 3 - i : count - 1 - i;
            const auto shift = byte * 8;
            if constexpr (store) {
                guest_byte(first+i) = uint8_t(word >> shift);
                mark_byte(first+i, present | written);
            } else {
                require_byte(first+i);
                word = (word & ~(255u << shift)) | (uint32_t(guest_byte(first+i)) << shift);
                pending_bytes |= uint8_t(1u << byte);
            }
        }
        return gpr(int32_t(word));
    }

    template<class T> void write(gpr address, T value) {
        const auto pa = translate(address, sizeof(T), true);
        if (pa == absent) {
            ++absent_writes;
            return;
        }
        if (pa >= memory_size) {
            settle();
            quiet_until = 0;
            if (pa == 0x1fc007fc) {
                if (pif_terminated || !store_pif || value != 8) halt("unsupported PIF command", pa);
                pif_terminated = true;
                return;
            }
            if (!store_known) halt("unknown MMIO store", pa);
            if (pa >= 0x04800000 && pa <= 0x04800018) {
                si_write(pa, uint32_t(value));
                return;
            }
            if (pa >= 0x04600000 && pa <= 0x04600030) {
                pi_write(pa, uint32_t(value));
                return;
            }
            if (pa == 0x0430000c) {
                for (unsigned i = 0; i < 6; ++i) {
                    if (value & (1u << (2*i))) mi_mask &= ~(1u << i);
                    if (value & (2u << (2*i))) mi_mask |= 1u << i;
                }
                return;
            }
            if (pa >= 0x04500000 && pa <= 0x04500014) {
                ai_write(pa, uint32_t(value));
                return;
            }
            if (pa >= 0x04100000 && pa <= 0x0410001c) {
                sp_write(8 + (pa - 0x04100000) / 4, uint32_t(value));
                return;
            }
            if (pa == 0x04080000) {
                if (!sp.halted) halt("SP PC write while running");
                sp.pc = uint32_t(value) & 4092;
                sp.next = (sp.pc + 4) & 4095;
                return;
            }
            if (pa >= 0x04040000 && pa <= 0x0404001c) {
                sp_write((pa - 0x04040000) / 4, uint32_t(value));
                return;
            }
            if (pa >= 0x04700000) {
                ri[(pa - 0x04700000) / 4] = uint32_t(value);
                return;
            }
            if (pa == 0x04300000) {
                if (value == 0x800) {
                    dp_interrupt = false;
                    return;
                }
                if (value == 0x1000 || value == 0x2000) {
                    rdram.selected = value == 0x2000;
                    return;
                }
                if (!value) {
                    mi_repeat_length.reset();
                    return;
                }
                if ((uint32_t(value) & ~0x7fu) != 0x100) halt("unmodeled MI command", uint32_t(value));
                mi_repeat_length = (uint32_t(value) & 0x7f) + 1;
                return;
            }
            if (pa < sp_base) {
                if (!ri[2] || ri[3] != 0x14) halt("unconfigured RDRAM interface", pa);
                if (pa == 0x03f80008 && !dram_delay && mi_repeat_length == 16) {
                    dram_delay = std::rotl(uint32_t(value), 16) & 0x38381838u;
                    mi_repeat_length.reset();
                    return;
                }
                if (!dram_delay || ((*dram_delay >> 3) & 7) != 1 || mi_repeat_length)
                    halt("unmodeled RDRAM delay", pa);
                if (pa < 0x03f80000) {
                    auto* chip = rdram.device(pa);
                    if (!chip) return;
                    switch (pa & 1023) {
                    case 4:
                        if (uint32_t(value) & 0x03ffffff) halt("unsupported RDRAM ID", uint32_t(value));
                        chip->id = uint32_t(value);
                        break;
                    case 12: chip->mode = uint32_t(value); break;
                    case 24: chip->interval = uint32_t(value); break;
                    default: halt("unmodeled RDRAM write", pa);
                    }
                    rdram.refresh();
                }
                else if (pa == 0x03f80004) {
                    if (uint32_t(value) & 0x03ffffff) halt("unsupported RDRAM ID", uint32_t(value));
                    dram_id = uint32_t(value);
                    rdram.broadcast_id(*dram_id);
                }
                else if (pa == 0x03f8000c) rdram.broadcast_mode(uint32_t(value));
                else if (pa == 0x03f80014) dram_refresh_row = uint32_t(value);
                else halt("unmodeled RDRAM reconfiguration", pa);
                return;
            }
            const auto index = (pa - 0x04400000) / 4;
            if (index == 4) {
                vi_interrupt = false;
                return;
            }
            constexpr uint32_t mask[]{0xffffffff, 0xffffff, 0xfff, 0x3ff, 0, 0x3fffffff,
                                      0x3ff, 0x1fffff, 0xfff0fff, 0x3ff03ff, 0x3ff03ff,
                                      0x3ff03ff, 0xfff0fff, 0xfff0fff};
            vi[index] = uint32_t(value) & mask[index];
            vi_mask |= 1u << index;
            return;
        }
        // A known value stored to RDRAM bytes without code, overlay, PIF or
        // pending RDP dependencies: check_store would only accept it.
        if (pa < ram_size && store_known && !(sizeof(T) == 4 && store_pif) && allow_fast_store) {
            constexpr uint64_t bytes = 0x0101010101010101ull >> (64 - 8*sizeof(T));
            uint64_t state = 0;
            std::memcpy(&state, flags.data()+pa, sizeof(T));
            if (!(state & bytes*(code | variant_byte | pif_token)) &&
#ifdef N64_ORIGINAL_GPU
                !dp_queue.conflict(pa) &&
#endif
                !(running_variant && 0x80000000u + pa - running_variant->base < running_variant->size)) {
                if constexpr (sizeof(T) == 4) {
                    const uint32_t word = uint32_t(value);
                    std::memcpy(ram.data()+pa, &word, 4);
                } else {
                    for (unsigned i = 0; i < sizeof(T); ++i)
                        guest_byte(pa+i) = uint8_t(uint64_t(value) >> ((sizeof(T) - 1 - i) * 8));
                }
                state = (state & bytes*stale) | bytes*(present | written);
                std::memcpy(flags.data()+pa, &state, sizeof(T));
                ++stores;
                if (sizeof(T) == 4 && value == 0) {
                    if (!zero_words)
                        first_zero = zero_end = pa;
                    if (pa == zero_end)
                        zero_end += 4;
                    ++zero_words;
                }
                return;
            }
        }
        for (unsigned i = 0; i < sizeof(T); ++i) check_store(pa+i);
        unbind_imem(pa, sizeof(T));
        if (sizeof(T) == 4 && store_pif) {
            for (unsigned i = 0; i < 4; ++i) mark_byte(pa+i, pif_token);
            guest_byte(pa+3) = uint8_t(value);
            ++stores;
            return;
        }
        if (!store_known) {
            // A stack spill may preserve an unknown incoming register. Invalidate
            // the exact bytes and stop on any read that depends on their value.
            for (unsigned i = 0; i < sizeof(T); ++i) mark_byte(pa+i, invalidated);
            ++stores;
            ++unknown_stores;
            return;
        }
        for (unsigned i = 0; i < sizeof(T); ++i) {
            guest_byte(pa+i) = uint8_t(uint64_t(value) >> ((sizeof(T) - 1 - i) * 8));
            mark_byte(pa+i, present | written);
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

    std::vector<uint8_t> vi_bytes() const {
        if ((vi_mask & 7) != 7 || vi[1] >= ram_size) return {};
        uint32_t end = vi[1];
        while (end < ram_size && flags[end] & written)
            ++end;
        return snapshot(vi[1], end - vi[1]);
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
        std::cout << ",\"absent_reads\":" << absent_reads << ",\"absent_writes\":" << absent_writes
                  << ",\"opaque_loads\":" << opaque_loads << ",\"cp0_status\":" << status_reg;
        if (fcsr) std::cout << ",\"fcsr\":" << *fcsr;
        if (si.eeprom.installed) {
            Sha256 hash;
            hash.update(si.eeprom.bytes);
            std::cout << ",\"eeprom_reads\":" << si.eeprom.reads << ",\"eeprom_writes\":" << si.eeprom.writes
                      << ",\"eeprom_sha256\":\"" << hash.finish() << '"';
        }
        if (!sram.empty()) {
            Sha256 hash;
            hash.update(sram);
            std::cout << ",\"sram_reads\":" << pi.sram_reads << ",\"sram_writes\":" << pi.sram_writes
                      << ",\"sram_sha256\":\"" << hash.finish() << '"';
        }
        if (ai.rate) std::cout << ",\"ai_dacrate\":" << ai.rate << ",\"ai_bitrate\":" << ai.bits;
        if (ai.samples) {
            auto hash = ai.pcm;
            std::cout << ",\"stereo_pairs\":" << ai.samples << ",\"nonzero_pairs\":" << ai.nonzero
                      << ",\"pcm_sha256\":\"" << hash.finish() << '"';
        }
        std::cout << ",\"invalidated_words\":" << discarded_words << ",\"cache_ops\":" << cache_ops;
        if (software_interrupts) std::cout << ",\"software_ip\":" << *software_interrupts;
        if (count_write) std::cout << ",\"count_write\":" << *count_write;
        if (compare) std::cout << ",\"compare\":" << *compare;
        if (ri[3]) std::cout << ",\"ri_select\":" << *ri[3];
        if (ri[4]) std::cout << ",\"ri_refresh\":" << *ri[4];
        std::cout << ",\"pi_bytes\":" << pi.transferred;
        std::cout << ",\"pif_terminated\":" << (pif_terminated ? "true" : "false");
        if (app_started) std::cout << ",\"application_start\":" << app_started;
        if (si.transfers) std::cout << ",\"si_dma\":" << si.transfers
                                    << ",\"pad_identifications\":" << si.identities
                                    << ",\"pad_polls\":" << si.polls;
        if (dp_end) std::cout << ",\"dp_current\":" << dp_current << ",\"dp_end\":" << dp_end
                              << ",\"dp_xbus\":" << (dp_xbus ? "true" : "false");
#ifdef N64_ORIGINAL_GPU
        if (gpu) std::cout << ",\"rdp_commands\":" << dp_commands << ",\"full_syncs\":" << dp_syncs
                           << ",\"rdp_changed_bytes\":" << dp_changes << ",\"vi_scans\":" << scans;
        if (deferred_scans) std::cout << ",\"deferred_scans\":" << deferred_scans
                                      << ",\"scan_write_waits\":" << scan_write_waits;
        if (!scan.empty()) {
            Sha256 hash;
            hash.update(scan);
            unsigned lit = 0;
            for (size_t i = 0; i < scan.size(); i += 4)
                if (scan[i] || scan[i+1] || scan[i+2]) ++lit;
            std::cout << ",\"scan_width\":" << scan_width << ",\"scan_height\":" << scan_height
                      << ",\"nonblack_pixels\":" << lit << ",\"scan_sha256\":\"" << hash.finish() << '"';
        }
#endif
        if (module_start) std::cout << ",\"module_execution\":" << module_start
                                    << ",\"modules_checked\":" << modules_checked;
        const bool indirect = std::string_view(stop.reason) == "unresolved native target";
        const auto target = (indirect ? stop.detail : pc) - 0x80000000u;
        if (((indirect && target >= app_entry - 0x80000000u + app_size) ||
             std::string_view(stop.reason) == "changed application code" ||
             std::string_view(stop.reason) == "unprepared physical code") &&
            target <= ram_size - 64 && source_count) {
            Sha256 hash;
            hash.update(snapshot(target, 64));
            std::cout << ",\"code_sha256\":\"" << hash.finish() << "\",\"dma_sources\":[";
            for (unsigned i = 0; i < std::min<size_t>(source_count, dma_sources.size()); ++i) {
                if (i) std::cout << ',';
                std::cout << '[' << dma_sources[i].begin << ',' << dma_sources[i].end << ']';
            }
            std::cout << ']';
            // Only expose an extent when an entire PI transfer still
            // matches the original cartridge, including the observed fetch.
            for (unsigned i = 0; i < std::min<size_t>(source_count, dma_sources.size()); ++i) {
                const auto& src = dma_sources[(source_count-1-i) % dma_sources.size()];
                const auto length = src.end-src.begin;
                if (target-src.destination >= length) continue;
                if (length <= 1024*1024 && src.destination <= ram_size-length &&
                    uint64_t(dmem_size)+src.end <= cartridge.size() &&
                    matches_bytes(src.destination, cartridge.data()+dmem_size+src.begin, length)) {
                    Sha256 raw;
                    raw.update(std::span(cartridge).subspan(dmem_size+src.begin, length));
                    std::cout << ",\"raw_load\":[" << 0x80000000u+src.destination << ',' << src.begin
                              << ',' << length << ",\"" << raw.finish() << "\"]";
                }
                break;
            }
            if (indirect) {
                // Private, bounded observation for recovering relocation fields.
                // Never expose it in diagnostic JSON or install bytes into RAM.
                auto begin = target, end = target;
                constexpr unsigned radius = 160 * 1024;
                while (begin && target - begin < radius && (flags[begin-1] & present)) --begin;
                while (end < ram_size && end - target < radius && (flags[end] & present)) ++end;
                std::cout << ",\"observed_start\":" << 0x80000000u + begin << ",\"observed_text\":\"";
                constexpr char digits[] = "0123456789abcdef";
                for (auto i = begin; i < end; ++i)
                    std::cout << digits[guest_byte(i) >> 4] << digits[guest_byte(i) & 15];
                std::cout << '"';
            }
        }
        if (returns || interrupts_taken || fp_faults)
            std::cout << ",\"eret\":" << returns << ",\"interrupts\":" << interrupts_taken
                      << ",\"fp_faults\":" << fp_faults << ",\"cause\":" << cause;
        std::cout << ",\"rsp_retired\":" << sp.retired << ",\"sp_dma\":" << sp.transfers
                  << ",\"rsp_pc\":" << sp.pc << ",\"rsp_break\":" << (sp.broken ? "true" : "false");
        if (app_started) std::cout << ",\"task_instructions\":" << sp.task_instructions
                                   << ",\"task_loads\":" << sp.image_matches;
        // An in-flight DMEM transfer cannot change the fetched IMEM task.
        if (std::string_view(stop.reason) == "unprepared RSP task" &&
            (!sp.dma.remaining || sp.dma.to_ram || sp.dma.local < dmem_size)) {
            const auto begin = sp.image_base[sp.pc/4], end = sp.image_end[sp.pc/4];
            const auto imem = flags.begin() + ram_size + dmem_size;
            if (std::all_of(imem + begin, imem + end, [](auto f) { return f & present; })) {
                std::cout << ",\"task_base\":" << begin << ",\"task_words\":[";
                for (unsigned i = begin; i < end; i += 4) {
                    if (i != begin) std::cout << ',';
                    std::cout << sp_fetch(i);
                }
                std::cout << ']';
            }
        }
        if (std::string_view(stop.reason) == "unprepared RSP code") {
            std::cout << ",\"observed_imem\":[";
            uint32_t pc = stop.detail;
            for (; pc < 4096; pc += 4) {
                const auto index = ram_size + dmem_size + pc;
                if (!(flags[index] & written) || !(flags[index+1] & written) ||
                    !(flags[index+2] & written) || !(flags[index+3] & written)) break;
                if (pc != stop.detail) std::cout << ',';
                std::cout << sp_fetch(pc);
            }
            std::cout << ']';
        }
        if (std::string_view(stop.reason) == "unprepared physical code" && stop.detail < ram_size) {
            // A refill can map a separate PI load, outside the initial
            // cartridge window. Require a complete, still-identical page.
            if (fetch_size == code_page && pc < 0x80000000u) {
                const auto base = stop.detail & ~(code_page-1);
                const auto recorded = pi_page_sources[base/code_page];
                const auto source = recorded-1;
                if (recorded && uint64_t(dmem_size)+source+code_page <= cartridge.size() &&
                    matches_bytes(base, cartridge.data()+dmem_size+source, code_page)) {
                    Sha256 digest;
                    digest.update(std::span(cartridge).subspan(dmem_size+source, code_page));
                    std::cout << ",\"pi_page\":[" << source << ",\"" << digest.finish() << "\"]";
                }
            }
            uint32_t end = stop.detail;
            while (end < ram_size && end - stop.detail < dmem_size && flags[end] & written) ++end;
            if (end > stop.detail) {
                Sha256 hash;
                hash.update(snapshot(stop.detail, end - stop.detail));
                std::cout << ",\"copy_bytes\":" << end - stop.detail << ",\"copy_sha256\":\"" << hash.finish() << '"';
            }
        }
        if (mi_repeat_length) std::cout << ",\"mi_repeat_length\":" << *mi_repeat_length;
        if (dram_delay) std::cout << ",\"dram_delay\":" << *dram_delay;
        if (dram_id) std::cout << ",\"dram_id\":" << *dram_id;
        if (dram_refresh_row) std::cout << ",\"dram_refresh_row\":" << *dram_refresh_row;
        if (fetch_size && pc < 0x80000000 && stop.detail < ram_size)
            std::cout << ",\"fetch_page\":[" << (pc & ~(fetch_size - 1)) << ','
                      << (stop.detail & ~(fetch_size - 1)) << ',' << fetch_size << ']';
        if (vi_fields) std::cout << ",\"vi_fields\":" << vi_fields;
        if ((vi_mask & 7) == 7) {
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

private:
    // Destroy the worker before any memory it can access, even on exceptions.
    struct RspWorker;
    struct StopWorker { void operator()(RspWorker*) const; };
    std::unique_ptr<RspWorker, StopWorker> worker;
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
