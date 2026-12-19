#include "machine.hpp"
#include <semaphore>
#include <thread>

#ifdef N64_ORIGINAL_GPU
void n64::Machine::flush_dp() {
    if (dp_queue.pending.empty()) return;
    // RDP output never overtakes a field's VI reads, which also keeps the
    // reported RDP writes clear of the scanned pages.
    if (dp_queue.scanned.any()) finish_scan();
    dp_queue.reads.reset();
    dp_queue.release_targets();
    gpu->submit(dp_queue.pending, [](void* opaque, uint32_t at) {
        auto& machine = *static_cast<Machine*>(opaque);
        machine.check_store(at);
        machine.mark_byte(at, present | written);
        ++machine.dp_changes;
    }, this);
    dp_queue.pending.clear();
}

void n64::Machine::queue_dp(std::span<const uint32_t> words) {
    if (dp_queue.pending.size()+words.size() > RdpQueue::capacity) flush_dp();
    while (!words.empty()) {
        // A reclaimed code word can still carry stale after its last code
        // byte is gone. mark_byte preserves that bit and check_store has
        // no code to invalidate. All other flags still require a fence.
        constexpr uint8_t optional = written | stale;
        const auto prefix = dp_queue.immediate(words, flags, present | optional, optional);
        if ((dp_queue.reads & dp_queue.writes).any()) {
            dp_queue.pending.insert(dp_queue.pending.end(), words.begin(), words.begin()+prefix);
            flush_dp();
            words = words.subspan(prefix);
            continue;
        }
        if (prefix) {
            dp_queue.pending.insert(dp_queue.pending.end(), words.begin(), words.begin()+prefix);
            if (prefix == words.size()) return flush_dp();
            const auto trailing_reads = dp_queue.reads;
            flush_dp();
            dp_queue.reads = trailing_reads;
            words = words.subspan(prefix);
        }
        dp_queue.pending.insert(dp_queue.pending.end(), words.begin(), words.end());
        if (dp_queue.pending.size() >= RdpQueue::capacity) flush_dp();
        return;
    }
}
#endif

void n64::Machine::copy_sp_beat(uint32_t dest, uint32_t src) {
    // The DMA registers align both ends to eight bytes. An aligned beat
    // cannot straddle a texture page, and SP memory never aliases RDRAM.
    constexpr uint64_t bytes = 0x0101010101010101ull;
    uint64_t state;
    std::memcpy(&state, flags.data()+dest, 8);
    bool ordered = (dest < ram_size && running_variant) || (state & (bytes * (code | variant_byte)));
#ifdef N64_ORIGINAL_GPU
    if (dp_queue.output(src)) flush_dp();
    ordered |= dp_queue.conflict(dest);
#endif
    if (ordered) {
        for (unsigned i = 0; i < 8; ++i) {
            check_store(dest+i);
            guest_byte(dest+i) = guest_byte(src+i);
            mark_byte(dest+i, flags[src+i] & present ? present | written : invalidated);
        }
        return;
    }
    uint64_t valid;
    std::memcpy(&valid, flags.data()+src, 8);
    valid &= bytes * present;
    state = (state & (bytes * stale)) | (valid * (present | written)) | ((bytes ^ valid) * invalidated);
    // Each aligned DMA beat crosses between native RDRAM and big-endian
    // SP memory. The word conversion is its own inverse in either direction.
    const uint32_t words[]{big_endian_word(ram.data()+src), big_endian_word(ram.data()+src+4)};
    std::memcpy(ram.data()+dest, words, sizeof words);
    std::memcpy(flags.data()+dest, &state, 8);
}

void n64::Machine::idle() {
    if (worker_pending) finish_parallel_rsp();
    // Called only after a verified self-branch with an empty delay slot.
    // Every active RSP/DMA step retains its clock and precise exception PC.
    if (!app_started || vector_source || in_slot || pending || !started) return;
    if ((status_reg & 7) == 1 && (status_reg & pending_ip())) return;
    uint64_t ticks = event_free() & ~1ull;
    if (!ticks) return;
    constexpr uint64_t frequency = 48'681'818;
    const bool audio = ai.rate || ai.count;
    const bool video = vi[6] && (vi[7] & 4095);
    const auto advance = [&](uint64_t n) {
        retired += n;
        if (pi.remaining) pi.remaining -= uint32_t(n);
        if (si.remaining) si.remaining -= uint32_t(n);
        if (audio) ai.phase += n*frequency;
        if (video) vi_phase += n*frequency;
    };
    if (sp.halted && !sp.dma.remaining) {
        advance(ticks);
        return;
    }
    if (retired < rsp_ahead) {
        // An even count keeps the loop at its branch.
        const uint64_t ahead = std::min(ticks, rsp_ahead - retired) & ~1ull;
        advance(ahead);
        ticks -= ahead;
        if (!ticks || retired < rsp_ahead) return;
    }
    const auto slot = pc;
    if (slot < 0x80000004u || slot >= 0x80000000u + ram_size ||
        slot - relocated_base < relocated.size() || slot - 4 - relocated_base < relocated.size()) return;
    // Only the RSP can raise an interrupt inside the bounded interval.
    // Count, AI and VI were bounded above. SP can signal MI directly or
    // through a DP FullSync, but cannot change the CPU or MI masks.
    const auto mask = (status_reg & 0x407) == 0x401 ? mi_mask : 0u;
    while (ticks) {
        if (sp.halted && !sp.dma.remaining) {
            advance(ticks);
            break;
        }
        const unsigned distance = sp.phase ? 1 : 2;
        if (ticks < distance) {
            advance(ticks);
            sp.phase += 2*unsigned(ticks);
            break;
        }
        advance(distance);
        ticks -= distance;
        in_slot = !(ticks & 1);
        pc = in_slot ? slot : slot-4;
        sp.phase = sp.phase + 2*distance - 3;
        // Chained RSP steps only advance the RSP clock. Settle the CPU clock
        // once afterwards; chained steps never read it (no COP0 accesses).
        open_chain(sp.halted || sp.dma.remaining || sp.single ? 0 : ticks, !sp.halted);
        const auto settle = [&] {
            const auto used = close_chain();
            advance(used);
            ticks -= used;
            in_slot = !(ticks & 1);
            pc = in_slot ? slot : slot-4;
        };
        try {
            sp_tick();
        } catch (...) {
            settle();
            throw;
        }
        settle();
        if ((sp.interrupt && (mask & 1)) || (dp_interrupt && (mask & 32))) exception(0);
    }
    pc = slot;
    in_slot = false;
}

namespace {
N64_NOINLINE void verify_fetch(n64::Machine& s, uint32_t address) {
#ifdef N64_ORIGINAL_GPU
    // Deferred RDP output reaches only the pages it targets. The checks
    // below read and mark the fetched word and, once, a module image. A
    // fetch through another mapping retires all pending output first.
    if (s.dp_queue.writes.any()) {
        if (s.pc - s.mapped_start < s.mapped_size) s.observe(s.mapped_physical + (s.pc - s.mapped_start), 4);
        else if (s.pc - 0x80000000u < 0x20000000u) s.observe(s.pc - 0x80000000u, 4);
        else if (s.pc - 0xa0000000u < 0x20000000u) s.observe(s.pc - 0xa0000000u, 4);
        else s.flush_dp();
    }
#endif
    const bool mapped = s.pc - s.mapped_start < s.mapped_size;
    const uint32_t mapped_at = s.mapped_physical + (s.pc - s.mapped_start);
    if (mapped && s.physical(s.pc, false) != mapped_at) s.halt("changed code mapping", s.pc);
    if (!s.vector_source && s.pc - s.relocated_base < s.relocated.size()) {
        const uint32_t at = s.physical(s.pc, false);
        for (unsigned i = 0; i < 4; ++i) {
            s.require_byte(at + i);
            if (s.guest_byte(at+i) != s.relocated[s.pc - s.relocated_base + i]) s.halt("changed relocated code", s.pc);
            s.flags[at+i] |= s.code;
        }
    }
    if (s.running_variant) {
        const auto delta = address - s.running_variant->base;
        if (delta >= s.running_variant->size || s.physical(s.pc, false) != address - 0x80000000u)
            s.halt("invalid overlay fetch", address);
        for (unsigned i = 0; i < 4; ++i) {
            const auto at = address - 0x80000000u + i;
            s.require_byte(at);
            if (s.guest_byte(at) != s.running_variant->code[delta+i]) s.halt("changed overlay code", address);
        }
    } else if (auto* m = s.loaded_module(address)) {
        if (address < 0x80000000u) {
            // Refill pages can move or be evicted. Never retain a physical
            // binding or mark the recycled frame as permanently executable.
            const auto at = mapped ? mapped_at : s.physical(s.pc, false);
            if (at > s.ram_size-4 || m->code.size() != m->size || address-m->base > m->size-4)
                s.halt("invalid mapped module extent", address);
            uint32_t state;
            std::memcpy(&state, s.flags.data()+at, sizeof(state));
            constexpr uint32_t mask = (n64::Machine::present | n64::Machine::written) * 0x01010101u;
            if (!(at & 3) && (state & mask) == mask &&
                s.native_word(at) == n64::big_endian_word(m->code.data() + (address-m->base))) return;
            for (unsigned i = 0; i < 4; ++i) {
                s.require_byte(at+i);
                if (!(s.flags[at+i] & s.written) || s.guest_byte(at+i) != m->code[address-m->base+i])
                    s.halt("changed mapped module code", address);
            }
            return;
        }
        const auto start = m->base - 0x80000000u;
        if (m->code.empty()) {
            if (start >= s.ram_size || m->size > s.ram_size - start)
                s.halt("invalid module extent", m->base);
            s.observe(start, m->size);
            for (uint32_t i = 0; i < m->size; ++i) s.require_byte(start + i);
            auto bytes = s.snapshot(start, m->size);
            n64::Sha256 hash;
            hash.update(bytes);
            if (hash.finish() != m->hash) s.halt("module image mismatch", m->base);
            m->code.assign(bytes.begin(), bytes.end());
            if (!s.module_start) s.module_start = s.retired;
            ++s.modules_checked;
        }
        const auto at = s.physical(s.pc, false);
        for (unsigned i = 0; i < 4; ++i) {
            s.require_byte(at + i);
            if (s.guest_byte(at+i) != m->code[address - m->base + i]) s.halt("changed module code", s.pc);
            s.flags[at+i] |= s.code;
        }
    } else if (s.app_entry && (address - s.app_entry < s.app_size || s.pc - s.mapped_start < s.mapped_size)) {
        if (!s.app_started) {
            if (s.pc != s.app_entry || s.pi.transferred < s.app_size)
                s.halt("application before initial DMA", s.pc);
            s.app_started = s.retired;
        }
        // The TLB lookup above already verified this alias at this CPU
        // boundary. Never reuse the result across guest instructions.
        const auto at = mapped ? mapped_at : s.physical(s.pc, false);
        // Exception trampolines execute copied bytes at the vector while
        // their prepared identity is still the original cartridge address.
        const auto offset = mapped ? at - (s.app_entry - 0x80000000u) : address - s.app_entry;
        if (uint64_t(offset)+4 > s.app_size) s.halt("invalid application mapping", s.pc);
        for (unsigned i = 0; i < 4; ++i) {
            s.require_byte(at + i);
            if (s.guest_byte(at+i) != s.cartridge[s.dmem_size + offset + i])
                s.halt("changed application code", s.pc);
            s.flags[at+i] |= s.code;
        }
    }
    const uint32_t fetch = s.pc - s.mapped_start < s.mapped_size ? s.mapped_physical + (s.pc - s.mapped_start)
                         : s.pc >= 0xa4000000 && s.pc < 0xa4002000 ? s.ram_size + s.pc - 0xa4000000
                         : s.pc - 0x80000000u;
    if (fetch < s.memory_size) {
        if (!s.vector_source && (s.flags[fetch] & s.stale)) s.memory_fault("changed prepared word", fetch);
        s.flags[fetch] |= s.executed;
    }
    if (s.vector_source && s.pc == s.vector_base + 12) s.vector_source = 0;
}
}

// Only emitted for non-trapping register operations. A failed guard must
// leave the instruction-by-instruction path at the original boundary.
bool n64::Machine::enter_span(uint32_t address, unsigned count, uint32_t reads,
                              uint32_t completed, uint32_t last) {
    if (worker_pending && retired >= rsp_ahead) finish_parallel_rsp();
    const auto at = address - 0x80000000u;
    if (!started || !app_started || resume_pc || vector_source || in_slot ||
        (running_variant && (!allow_overlay_spans || !running_slot || running_variant->holds_data ||
                             !running_variant->identity_valid)) ||
        mapped_size || at >= ram_size || (address & 3) || count < 3 ||
        count > (code_page - at%code_page)/4 || pending_bytes != 15 || pending_pif ||
        (reads & ~(known | pending)) || rsp_credit ||
        (retired < rsp_ahead && retired + count > rsp_ahead) ||
        (pi.remaining && pi.remaining <= count) || (si.remaining && si.remaining <= count))
        return false;
    if (host ? count >= 4096 - (retired & 4095) : retired+count >= (boot ? boot_steps : max_steps))
        return false;
    if ((status_reg & 7) == 1 && (status_reg & pending_ip())) return false;
    if (count_write && compare) {
        const auto elapsed = retired - count_epoch;
        const auto distance = uint32_t(*compare - uint32_t(*count_write + elapsed/2));
        if (distance && distance <= (count + (elapsed & 1))/2) return false;
    }
    const auto delta = count * 48'681'818ull;
    const bool audio = ai.rate || ai.count;
    const bool video = vi[6] && (vi[7] & 4095);
    if ((audio && ai.phase+delta >= (ai.rate+1)*93'750'000ull) ||
        (video && vi_phase+delta >= (uint64_t(vi[7] & 4095)+1)*93'750'000)) return false;

    // A linked translation can move or be replaced at the same address.
    // Use its stable slot and epoch, never a pointer into the growing vector.
    const auto generation = running_variant ? running_variant->epoch : generations[at/code_page];
    auto& span = spans[(at >> 2) % spans.size()];
    const auto* owner = running_variant ? nullptr : loaded_module(address);
    if (span.address != address || span.count != count || span.generation != generation ||
        span.owner != owner || span.slot != running_slot) {
        // The first execution must establish code and executed flags in order.
        // Every writer of a code byte goes through check_store, including SP DMA.
        for (unsigned i = 0; i < count*4; i += 4) {
            if ((!running_variant && loaded_module(address+i) != owner) ||
                address+i-relocated_base < relocated.size() ||
                (flags[at+i] & (executed | stale)) != executed) return false;
            uint32_t state;
            std::memcpy(&state, flags.data()+at+i, 4);
            const auto mask = (present | (running_variant ? variant_byte : code))*0x01010101u;
            if ((state & mask) != mask) return false;
        }
        const auto* backing = running_variant ? running_variant : owner;
        const auto offset = address - (backing ? backing->base : app_entry);
        const uint8_t* expected;
        if (backing) {
            if (uint64_t(offset)+4*count > backing->code.size()) return false;
            expected = backing->code.data()+offset;
        } else {
            if (!app_entry || uint64_t(offset)+4*count > app_size ||
                uint64_t(offset)+4*count+dmem_size > cartridge.size()) return false;
            expected = cartridge.data()+dmem_size+offset;
        }
        if (!matches_bytes(at, expected, 4*count)) return false;
        span = {address, count, generation, owner, running_slot};
    }
    // Register operations cannot observe the RSP, and no PI, SI, AI, VI,
    // Count or host event falls inside the span. Step the RSP clock at each
    // CPU boundary first. Stop before an RSP step that can raise an
    // interrupt; enter() then repeats only the remaining boundaries.
    if ((!sp.halted || sp.dma.remaining) && retired >= rsp_ahead) {
        const uint64_t base = retired;
        const uint32_t origin = pc;
        for (unsigned k = 0; k < count && (!sp.halted || sp.dma.remaining); ++k) {
            if (sp.phase && rsp_may_signal()) {
                retired = base;
                pc = origin;
                rsp_credit = k;
                return false;
            }
            retired = base + k + 1;
            pc = address + 4*k;
            sp.phase += 2;
            if (sp.phase >= 3) {
                sp.phase -= 3;
                sp_tick();
            }
        }
        retired = base;
        pc = origin;
    }
    if (running_variant) overlay_words += count;
    retired += count;
    if (pi.remaining) pi.remaining -= count;
    if (si.remaining) si.remaining -= count;
    if (audio) ai.phase += delta;
    if (video) vi_phase += delta;
    known |= pending | completed;
    pif_gprs &= ~(pending | completed);
    pending = last;
    store_pif = false;
    store_known = true;
    pc = address + 4*(count-1);
    return true;
}

namespace {
N64_INLINE void retire_gpr(n64::Machine& m) {
    // Most instructions produce either a complete register or no result.
    // A zero destination mask makes the same updates a no-op in both maps.
    const auto mask = m.pending;
    if (m.pending_bytes == 15 && !m.pending_pif) [[likely]] {
        m.known |= mask;
        m.pif_gprs &= ~mask;
    } else if (mask) {
        m.pif_gprs = m.pending_pif ? m.pif_gprs | mask : m.pif_gprs & ~mask;
        m.known = m.pending_bytes == 15 ? m.known | mask : m.known & ~mask;
        if (m.pending_bytes != 15)
            m.partial[std::countr_zero(mask)] = m.pending_bytes;
    }
}
}

void n64::Machine::enter(uint32_t address, uint32_t reads, uint32_t writes) {
    // Inside a quiet window a verified fetch line stands in for every check
    // below; event_free() bounded the device, limit and poll boundaries.
    const auto at = address - 0x80000000u;
    const auto& line = fetch_lines[(at >> 2) & (fetch_line_count-1)];
    if (retired + 1 < quiet_until && line.address == address && line.owner == running_slot &&
        line.generation == (running_variant ? running_variant->epoch : generations[at / code_page]) &&
        !resume_pc) [[likely]] {
        ++retired;
        retire_gpr(*this);
        pc = address;
        if (pi.remaining) --pi.remaining;
        if (si.remaining) --si.remaining;
        if (quiet_audio) ai.phase += 48'681'818;
        if (quiet_video) vi_phase += 48'681'818;
        if (reads & ~known)
            halt("unknown initial GPR", std::countr_zero(reads & ~known));
        pending = writes;
        pending_pif = store_pif = false;
        pending_bytes = 15;
        store_known = true;
        return;
    }
    enter_slow(address, reads, writes);
}

void n64::Machine::enter_slow(uint32_t address, uint32_t reads, uint32_t writes) {
    if (worker_pending) finish_parallel_rsp();
    if (resume_pc && address != resume_pc) halt("invalid block resume", address);
    resume_pc = 0;
    const bool retiring = started;
    rsp_open = retiring;
    if (started) {
        ++retired;
        retire_gpr(*this);
    }
    started = true;
    if (address - vector_source >= 16) vector_source = 0;
    pc = vector_source ? vector_base + (address - vector_source) : address;
    if (!host && retired == (boot ? boot_steps : max_steps))
        halt("instruction limit");
    if (host && !(retired & 4095) && !host->poll(si)) halt("session closed");
    if (pi.remaining && !--pi.remaining) complete_pi();
    if (si.remaining && !--si.remaining) complete_si();
    if (ai.rate || ai.count) ai_tick();
    if (vi[6]) vi_tick();
    if (count_write && compare && retired != count_epoch &&
        !(retired - count_epoch & 1) && uint32_t(*count_write + (retired-count_epoch)/2) == *compare)
        timer_pending = true;
    if (rsp_credit) --rsp_credit;
    else if (retired < rsp_ahead + retiring) {
        // An entry that retires nothing (an exception vector) still steps
        // the RSP clock: it consumes the next lead boundary.
        if (!retiring) {
            --rsp_ahead;
            --lead_start;
        }
    } else if (!sp.halted || sp.dma.remaining) {
        sp.phase += 2;
        if (sp.phase >= 3) {
            sp.phase -= 3;
            sp_tick();
            if (allow_lead && app_started && !sp.halted && !sp.dma.remaining && !sp.single &&
                sp.retired > lead_fence)
                lead_rsp();
        }
    }
    rsp_open = false;
    if (app_started && (status_reg & 7) == 1 && (status_reg & pending_ip())) exception(0);
    // Once a direct fetch has marked this word, verify all four bytes and
    // flags together. First use, aliases and faults follow the ordered path.
    const auto at = address - 0x80000000u;
    const auto* m = running_variant ? running_variant : loaded_module(address);
    const auto checked = [&] {
        if (vector_source || at > ram_size-4 || address - mapped_start < mapped_size ||
            address - relocated_base < relocated.size())
            return false;
        const uint8_t* expected;
        if (m) {
            if (m->code.size() < 4 || address - m->base > m->code.size()-4) return false;
            expected = m->code.data()+(address-m->base);
        } else {
            const auto offset = address - app_entry;
            if (!app_started || !app_entry || app_size < 4 || offset > app_size-4 ||
                cartridge.size() < dmem_size+4ull+offset) return false;
            expected = cartridge.data()+dmem_size+offset;
        }
        uint32_t bits;
        std::memcpy(&bits, flags.data()+at, 4);
        const uint32_t mask = (running_variant ? present : present | code) * 0x01010101u;
        return (bits & mask) == mask && (flags[at] & (executed | stale)) == executed &&
               native_word(at) == big_endian_word(expected);
    };
    const bool direct = checked();
    if (!direct) {
        if (worker_pending) finish_parallel_rsp();
        verify_fetch(*this, address);
    }
    if (reads & ~known)
        halt("unknown initial GPR", std::countr_zero(reads & ~known));
    pending = writes;
    pending_pif = store_pif = false;
    pending_bytes = 15;
    store_known = true;
    const bool rsp_quiet = sp.halted && !sp.dma.remaining;
    if (direct && allow_quiet && !rsp_credit && (rsp_quiet || retired < rsp_ahead)) {
        fetch_lines[(at >> 2) & (fetch_line_count-1)] =
            {address, running_slot, running_variant ? running_variant->epoch : generations[at / code_page]};
        // A fetch line miss inside the window met no event. Keep its bound.
        if (retired >= quiet_until) {
            quiet_until = retired + (rsp_quiet ? event_free() : std::min(event_free(), rsp_ahead - retired)) + 1;
            quiet_audio = ai.rate || ai.count;
            quiet_video = vi[6] && (vi[7] & 4095);
        }
    } else quiet_until = 0;
}

// Advance the RSP over at most `budget` CPU boundaries while each step is
// chainable. Returns the boundaries consumed; the RSP clock includes them.
uint64_t n64::Machine::run_lead(uint64_t budget) {
    uint64_t left = budget;
    for (;;) {
        const unsigned distance = sp.phase ? 1 : 2;
        if (left < distance || sp.halted || sp.dma.remaining || sp.single) break;
        if (!sp.bubble && !rsp_chainable(sp.pc)) break;
        left -= distance;
        sp.phase = sp.phase + 2*distance - 3;
        ++sp.ticks;
        if (sp.bubble) {
            sp.bubble = false;
            continue;
        }
        open_chain(left, 0);
        step_rsp();
        left -= close_chain();
    }
    return budget - left;
}

namespace {
constexpr size_t rsp_head = offsetof(n64::Rsp, image_base);
constexpr size_t rsp_tail = offsetof(n64::Rsp, task_instructions);
}

void n64::Machine::lead_restore() {
    auto* core = reinterpret_cast<uint8_t*>(&sp);
    std::memcpy(core, lead_core.data(), rsp_head);
    std::memcpy(core + rsp_tail, lead_core.data() + rsp_tail, sizeof(Rsp) - rsp_tail);
    for (unsigned word = 0; word < 4; ++word)
        for (auto bits = lead_dirty[word]; bits; bits &= bits - 1) {
            const unsigned b = word*64 + std::countr_zero(bits);
            std::memcpy(ram.data() + ram_size + b*16, lead_bytes.data() + b*16, 16);
            std::memcpy(flags.data() + ram_size + b*16, lead_bytes.data() + 4096 + b*16, 16);
        }
}

// Only a bound, non-signalling chain may run here. The host CPU owns
// RDRAM and all devices. The worker owns RSP execution registers and DMEM
// until done; interrupt/status bits and IMEM bindings remain read-only.
struct n64::Machine::RspWorker {
    static constexpr uint64_t prefix = 384;
    Machine& m;
    std::binary_semaphore start{0}, done{0};
    uint64_t budget = 0, used = 0;
    bool failed = false;
    std::thread thread;

    explicit RspWorker(Machine& machine) : m(machine), thread([this] {
        for (;;) {
            start.acquire();
            if (!budget) return;
            failed = false;
            try { used = m.run_lead(budget); }
            catch (...) { failed = true; }
            done.release();
        }
    }) {}

    ~RspWorker() {
        if (m.worker_pending) done.acquire();
        budget = 0;
        start.release();
        thread.join();
    }
};

void n64::Machine::StopWorker::operator()(RspWorker* p) const { delete p; }

void n64::Machine::enable_parallel_rsp() {
    if (!worker) worker.reset(new RspWorker(*this));
}

void n64::Machine::finish_parallel_rsp() {
    if (!worker_pending) return;
    worker->done.acquire();
    worker_pending = false;
    if (worker->failed) {
        // The CPU could only consume the already proven prefix. Restore
        // that prefix and let the ordinary path deliver any later fault.
        ++worker_aborts;
        tick_limit = 0;
        lead_restore();
        lead_dirty = {};
        const auto prefix = rsp_ahead - lead_start;
        if (run_lead(prefix) != prefix) throw std::logic_error("RSP prefix replay diverged");
    } else {
        rsp_ahead += worker->used;
        worker_boundaries += worker->used;
    }
    lead_logging = false;
}

void n64::Machine::lead_rsp() {
    if (!sp.bubble && !rsp_chainable(sp.pc)) return;
    auto* core = reinterpret_cast<const uint8_t*>(&sp);
    std::memcpy(lead_core.data(), core, rsp_head);
    std::memcpy(lead_core.data() + rsp_tail, core + rsp_tail, sizeof(Rsp) - rsp_tail);
    lead_dirty = {};
    lead_logging = true;
    uint64_t used;
    try {
        used = run_lead(worker ? RspWorker::prefix : lead_budget);
    } catch (...) {
        // A fault or a store that needs CPU context: run that step in
        // lockstep at its own boundary.
        lead_fence = sp.retired;
        tick_limit = 0;
        lead_logging = false;
        lead_restore();
        return;
    }
    lead_start = retired;
    rsp_ahead = retired + used;
    // Never promise the CPU a speculative deadline. A long chain already
    // covers a CPU window; overlap its continuation with that window only.
    if (worker && used + 1 >= RspWorker::prefix && (sp.bubble || rsp_chainable(sp.pc))) {
        worker->budget = lead_budget - used;
        worker_pending = true;
        ++worker_jobs;
        worker->start.release();
    } else lead_logging = false;
}

void n64::Machine::sync_rsp() {
    if (worker_pending) finish_parallel_rsp();
    const uint64_t target = retired - rsp_open;
    if (target >= rsp_ahead) return;
    quiet_until = 0;
    const auto done = target - lead_start;
    lead_restore();
    rsp_ahead = 0;
    // The replay repeats the same chainable steps over fewer boundaries.
    const auto used = run_lead(done);
    sp.phase += 2*unsigned(done - used);
    ++lead_syncs;
}
