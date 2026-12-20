#include "machine.hpp"
#include "rdp_queue.hpp"
#include "rsp_multiply.hpp"
#include <chrono>
#include <random>
#include <utility>

template<unsigned op, size_t... elements>
void multiply_cases(std::index_sequence<elements...>) {
    using Multiply = void (*)(n64::Rsp&, unsigned, unsigned, unsigned);
    constexpr Multiply run[]{n64::rsp_multiply<op, elements>...};
    std::mt19937 random(0x6400+op);
    n64::Rsp scalar, packed;
    for (unsigned i = 0; i < 1024 + 4*16; ++i) {
        for (unsigned j = 0; j < 8; ++j) {
            constexpr uint16_t edge[]{0, 1, 0x7fff, 0x8000, 0xffff, 0x8001, 2, 0x4000};
            scalar.v[0][j] = i < 128 ? edge[j] : uint16_t(random());
            scalar.v[1][j] = i < 128 ? edge[(j+i/16)%8] : uint16_t(random());
            // Exercise both mixed-sign extrema and the largest positive
            // VMUDH product in every lane, including broadcast selectors.
            if (i >= 1024) {
                const unsigned group = (i-1024)/16;
                scalar.v[0][j] = group < 2 ? 0xffff : 0x8000;
                scalar.v[1][j] = group == 0 ? 0x7fff : group == 2 ? 0xffff : 0x8000;
            }
            constexpr int64_t sign = 1ll << 47;
            scalar.accumulator[j] = i < 128 ? (j & 1 ? -sign : sign-1) :
                int64_t((uint64_t(random()) << 16) | (random() & 65535))-sign;
        }
        packed.v = scalar.v;
        packed.accumulator = scalar.accumulator;
        const unsigned d = i%3, e = i%16;
        scalar.vector_op<op>(d, 0, 1, e);
        run[e](packed, d, 0, 1);
        if (scalar.v != packed.v || scalar.accumulator != packed.accumulator)
            throw std::runtime_error("RSP multiply mismatch at op " + std::to_string(op) +
                                     " element " + std::to_string(e));
    }
}

template<size_t... ops>
void verify_multiply(std::index_sequence<ops...>) {
    (multiply_cases<ops>(std::make_index_sequence<16>{}), ...);
}

// Variant 3 words read and write DMEM. Every 50th word signals (BREAK or
// an interrupt) and never chains; every 17th word is the delay slot of a
// taken forward branch.
bool n64::Machine::rsp_chainable(uint32_t pc) const {
    if (sp.variant[pc/4] == 4) return pc < 3200;
    return sp.variant[pc/4] == 3 && (pc/4) % 50 != 49;
}

void lead_step(n64::Machine& m) {
    auto& sp = m.sp;
    for (;;) {
        if (sp.ticks % 7 == 3) {
            if (m.stall_rsp()) continue;
            return;
        }
        const auto pc = sp.pc;
        if ((pc/4) % 50 == 49) {
            sp.pc = (pc + 4) & 4095;
            ++sp.retired;
            ++sp.task_instructions;
            if ((pc/200) % 2) sp.halted = sp.broken = true;
            sp.interrupt = true;
            return;
        }
        const uint32_t value = m.sp_load((pc*3) & 4092, 4) + sp.get(1);
        m.sp_store(uint32_t(pc*5 + sp.retired) & 4092, value, 4);
        sp.put(1, value*2654435761u + 1);
        if ((pc/4) % 17 == 16) {
            sp.pc = (pc + 64) & 4095;
            sp.bubble = true;
            if (m.rsp_chainable(sp.pc) && m.chain_jump(sp.pc, 3)) continue;
        } else {
            sp.pc = (pc + 4) & 4095;
            if (m.rsp_chainable(sp.pc) && m.chain_rsp(sp.pc, 3)) continue;
        }
        ++sp.retired;
        ++sp.task_instructions;
        return;
    }
}

void n64::Machine::step_rsp() {
    if (sp.variant[sp.pc/4] == 4) {
        if (sp.pc == 3200) {
            sp.halted = sp.interrupt = true;
        } else {
            if (sp.signals && sp.pc == 1200) sp.put(1, rsp_cop0_read(8));
            sp.put(1, sp.get(1)*37 + sp.pc);
            sp_store(sp.pc, sp.get(1), 4);
        }
        sp.pc += 4;
        ++sp.retired;
        ++sp.task_instructions;
        return;
    }
    if (sp.variant[sp.pc/4] == 3) return lead_step(*this);
    for (;;) {
        sp.put(1, uint32_t((sp.retired+1)*37));
        if (sp.variant[0] == 2 && sp.ticks % 4 == 1) {
            // A stalled step retires nothing and retries on the next tick.
            if (stall_rsp()) continue;
            return;
        }
        if (sp.variant[0] == 2 && (sp.retired+1) % 3 == 2) {
            // A delay slot whose branch, taken, returns to the slot's own branch.
            sp.pc = (sp.pc - 4) & 4095;
            sp.bubble = true;
            if (sp.retired+1 < 10 && chain_jump(sp.pc, 2)) continue;
        } else if (sp.variant[0]) {
            sp.pc += 4;
            if (sp.retired+1 < 10 && chain_rsp(sp.pc, sp.variant[0])) continue;
        }
        ++sp.retired;
        ++sp.task_instructions;
        if (sp.retired == 10) sp.interrupt = true;
        if (sp.retired == 13) dp_interrupt = true;
        if (sp.retired == 20) sp.halted = true;
        return;
    }
}

// Drive a long DMEM-writing task through a CPU observation before, at
// and after the prefix. A DP read forces an abort only on the worker.
auto parallel_trace(bool parallel, bool abort, unsigned observe_at) {
    n64::Machine m;
    if (parallel) m.enable_parallel_rsp();
    m.allow_lead = parallel;
    m.app_started = 1;
    constexpr uint32_t base = 0x80001000;
    m.modules.push_back({base, 16, {}, std::vector<uint8_t>(16)});
    std::fill_n(m.flags.begin()+0x1000, 16, uint8_t(m.present | m.code));
    m.sp.variant.fill(4);
    m.sp.signals = abort;
    m.sp.halted = false;
    m.sp.put(1, 3);
    m.dp_start = 177;
    uint32_t observed = 0;
    for (unsigned i = 0; i < 1400; ++i) {
        m.enter(base+4*(i%4), 0, 0);
        if (m.worker_pending && m.read<uint32_t>(0xffffffffa4100000ull) != m.dp_start)
            throw std::runtime_error("CPU DP read changed while the worker ran");
        if (i == observe_at) {
            observed = m.read<uint32_t>(0xffffffffa4080000ull);
            m.write<uint32_t>(0xffffffffa40004f0ull, 42);
        }
    }
    m.sync_rsp();
    if (parallel && (!m.worker_jobs || (!abort && !m.worker_boundaries) ||
                     (abort && !m.worker_aborts)))
        throw std::runtime_error("Missing RSP worker coverage");
    n64::Sha256 hash;
    hash.update(m.ram.subspan(m.ram_size, 4096));
    hash.update(std::span(m.flags).subspan(m.ram_size, 4096));
    return std::pair{std::vector<uint64_t>{observed, m.sp.pc, m.sp.get(1), m.sp.phase,
        m.sp.ticks, m.sp.retired, m.sp.interrupt, m.sp.halted, m.retired}, hash.finish()};
}

template<bool fractional>
void dot_cases() {
    std::mt19937 rng(0x6400);
    std::array<n64::DotTerm, 16> terms{};
    for (unsigned i = 0; i < terms.size(); ++i) terms[i] = {i, 16+i, i};
    for (unsigned test = 0; test < 256; ++test) {
        n64::Rsp sp;
        sp.halted = false;
        sp.variant.fill(2);
        sp.ticks = 8;
        for (auto& v : sp.v)
            for (auto& x : v) x = test == 0 ? 0x8000 : uint16_t(rng());
        auto ref = sp;
        for (unsigned i = 0; i < terms.size(); ++i) {
            if (!i) ref.vector_op<fractional ? 0 : 7, false>(0, i, 16+i, i);
            else ref.vector_op<fractional ? 8 : 15, false>(0, i, 16+i, i);
        }
        const auto run = [&](uint64_t limit) { return n64::rsp_dot<fractional>(sp, 2, 0, limit, 0, terms); };
        if (run(22)) throw std::runtime_error("HLE crossed tick limit");
        sp.variant[8] = 0;
        if (run(23)) throw std::runtime_error("HLE crossed unbound word");
        sp.variant[8] = 2;
        sp.vector_ready[6] = 15;
        if (run(23)) throw std::runtime_error("HLE crossed register hazard");
        sp.vector_ready[6] = 14;
        sp.next = 80;
        if (run(23)) throw std::runtime_error("HLE crossed taken branch");
        sp.next = 4;
        if (!run(23) || sp.v != ref.v || sp.accumulator != ref.accumulator ||
            sp.ticks != 23 || sp.vector_ready[0] != 27 || sp.pc != 64 || sp.next != 68 ||
            sp.retired != 16 || sp.task_instructions != 16)
            throw std::runtime_error("RSP dot product or clock mismatch");
    }
}

struct IdleHost : n64::Host {
    n64::Machine& machine;
    uint32_t polls = 0;
    uint64_t blank_ns = 0;
    void blank_field(uint64_t period) override { blank_ns += period; }
    explicit IdleHost(n64::Machine& m) : machine(m) {}
    bool poll(n64::Serial&) override { ++polls; return machine.retired < 12345; }
    void frame(std::span<const uint8_t>, unsigned, unsigned, uint64_t) override {}
    void audio(std::span<const uint8_t>, unsigned) override {}
};

std::pair<std::vector<uint64_t>, std::string> idle_result(unsigned mode, bool batched, unsigned phase) {
    n64::Machine m;
    m.sp.phase = phase;
    IdleHost host(m);
    m.app_started = 1;
    m.boot = true;
    m.boot_steps = 12345;
    m.retired = mode == 5;
    m.count_write = 0xfffffff0;
    m.compare = 32;
    m.status_reg = mode == 4 || mode == 5 ? 0x8001 : mode == 6 ? 0x401 : 0;
    m.mi_mask = 8;
    if (mode == 1 || mode == 3 || mode >= 14) {
        m.ai.rate = 1519;
        m.ai.count = 1; m.ai.enabled = true;
        m.ai.queue[0] = {0x1ff8, 32};
        for (unsigned i = 0x1ff8; i < 0x2038; ++i) {
            m.guest_byte(i) = uint8_t(i*37);
            m.flags[i] = n64::Machine::present;
        }
    }
    if (mode == 2 || mode == 3 || mode == 6 || mode >= 14) {
        m.vi[3] = 2; m.vi[6] = 525; m.vi[7] = 3093;
    }
    if (mode == 7) m.host = &host;
    // Timer/SP interrupts occur while both DMA counters are still live.
    if (mode >= 14) {
        m.pi.remaining = 83;
        m.si.remaining = 99;
    }
    std::fill_n(m.flags.begin()+0x400, 8, uint8_t(n64::Machine::present | n64::Machine::code));
    if (mode == 8 || mode == 9 || mode >= 12) {
        m.sp.halted = false;
        m.mi_mask = 1;
        if (mode == 9) m.status_reg = 0x401;
        if (mode >= 14) {
            m.sp.variant.fill(mode >= 16 ? 2 : 1);
            m.status_reg = mode % 2 ? 0x8001 : 0x401;
            m.compare = 0xfffffff5;
        }
        if (mode == 13) {
            m.mi_mask = 32;
            m.status_reg = 0x401;
        }
        if (mode == 12) {
            m.sp.ticks = (1ull << 32) - 10;
            m.sp.last_load = m.sp.ticks + 9;
            m.sp.scalar_ready[1] = m.sp.ticks + 15;
            if (m.sp.scalar_ready[1] != (1ull << 32) + 5)
                throw std::runtime_error("RSP dependency deadline wrapped");
        }
    }
    if (mode == 10 || mode == 11) {
        m.sp.dma.local = 0;
        m.sp.dma.dram = mode == 10 ? 0x1000 : 0x3f8;
        m.sp.dma.length = m.sp.dma.remaining = 32;
        m.sp.dma.rows = 1;
        for (unsigned i = 0; i < 32; ++i) {
            m.guest_byte(m.ram_size+i) = uint8_t(i*17);
            m.flags[m.ram_size+i] = n64::Machine::present;
        }
    }
    unsigned stop = 0;
    try {
        for (;;) {
            m.enter(0x80000400, 0, 0);
            m.in_slot = true;
            m.enter(0x80000404, 0, 0);
            m.in_slot = false;
            if (batched) m.idle();
        }
    } catch (const n64::ExceptionVector&) { stop = 3; }
    catch (const n64::Halt& halt) {
        if (std::string_view(halt.reason) == "instruction limit") stop = 1;
        else if (std::string_view(halt.reason) == "session closed") stop = 2;
        else if (std::string_view(halt.reason) == "write to translated code") stop = 4;
        else throw std::runtime_error(halt.reason);
    }
    n64::Sha256 memory;
    if (mode == 12 && m.sp.ticks <= (1ull << 32))
        throw std::runtime_error("RSP session clock wrapped");
    memory.update(m.ram);
    memory.update(m.flags);
    return {{stop, m.retired, m.pi.remaining, m.si.remaining, m.pc, m.in_slot, m.started, m.known, m.pending,
            m.vi_phase, m.vi[4], m.vi_fields, m.vi_interrupt, m.ai.phase,
            m.ai.samples, m.ai.count, m.ai.queue[0].address, m.ai.queue[0].remaining,
            m.ai.carry, m.ai_interrupt, m.timer_pending.value_or(false), m.epc.value_or(0),
            m.status_reg, m.cause, m.interrupts_taken, host.polls, m.sp.retired,
            m.sp.phase, m.sp.ticks, m.sp.pc, m.sp.task_instructions, m.sp.interrupt,
            m.dp_interrupt, m.sp.halted, m.sp.r[1],
            m.sp.dma.local, m.sp.dma.dram, m.sp.dma.remaining, m.sp.transfers},
            m.ai.pcm.finish()+memory.finish()};
}

// The quiet enter() path must retire exactly like the checked path: device
// phases, DMA countdowns, Count interrupts, host polls, code generations and
// an MMIO write that unmasks a pending interrupt.
std::pair<std::vector<uint64_t>, std::string> quiet_result(unsigned mode, bool quiet) {
    n64::Machine m;
    m.allow_quiet = quiet;
    IdleHost host(m);
    constexpr uint32_t base = 0x80001000, at = 0x1000;
    m.app_started = 1;
    m.boot = true;
    m.boot_steps = 20000;
    m.modules.push_back({base, 64, {}, std::vector<uint8_t>(64)});
    std::fill_n(m.flags.begin()+at, 64, uint8_t(n64::Machine::present | n64::Machine::code));
    m.count_write = 0xffffff00u;
    m.compare = 0x1000;
    m.status_reg = mode & 1 ? 0x8001 : 0;
    if (mode & 2) {
        m.ai.rate = 1519;
        m.ai.count = 1; m.ai.enabled = true;
        m.ai.queue[0] = {0x1ff8, 32};
        for (unsigned i = 0x1ff8; i < 0x2038; ++i) {
            m.guest_byte(i) = uint8_t(i*37);
            m.flags[i] = n64::Machine::present;
        }
    }
    if (mode & 4) {
        m.vi[3] = 2; m.vi[6] = 525; m.vi[7] = 3093;
    }
    if (mode & 8) {
        // A cartridge read and a PIF read complete inside the run.
        m.cartridge.assign(m.dmem_size + 64, 0x5a);
        m.pi.bus = 0x10000000u + m.dmem_size;
        m.pi.dram = 0x3000;
        m.pi.length = 8;
        m.pi.remaining = 777;
        m.si.reading = true;
        m.si.dram = 0x4000;
        m.si.remaining = 1234;
    }
    if (mode & 16) m.host = &host;
    if (mode & 32) {
        m.status_reg = 0x401;
        m.vi_interrupt = true;
    }
    unsigned stop = 0;
    bool exercised = !quiet;
    try {
        for (unsigned i = 0;; ++i) {
            m.enter(base + 4*(i % 16), 0, 2u << (i % 3));
            if (i == 100 && m.quiet_until > m.retired + 1) exercised = true;
            // A partial result can carry PIF provenance. An instruction
            // without a destination must preserve it until a full overwrite.
            if (i == 101) {
                m.pending_pif = true;
                m.pending_bytes = 3;
            }
            if (i == 102) {
                if ((m.known & 8) || !(m.pif_gprs & 8) || m.partial[3] != 3)
                    throw std::runtime_error("Partial register result lost");
                m.pending = 0;
            }
            if (i == 103 && ((m.known & 8) || !(m.pif_gprs & 8)))
                throw std::runtime_error("Empty destination modified a register");
            if (i == 105 && (!(m.known & 8) || (m.pif_gprs & 8)))
                throw std::runtime_error("Full register result kept PIF provenance");
            if (i == 3000) ++m.generations[at / m.code_page];
            if (mode & 32 && i == 5000) m.write<uint32_t>(0xffffffffa430000cull, 0x80);
        }
    } catch (const n64::ExceptionVector&) { stop = 3; }
    catch (const n64::Halt& halt) {
        if (std::string_view(halt.reason) == "instruction limit") stop = 1;
        else if (std::string_view(halt.reason) == "session closed") stop = 2;
        else throw std::runtime_error(halt.reason);
    }
    if (!exercised) throw std::runtime_error("Quiet enter path was not exercised");
    n64::Sha256 memory;
    memory.update(m.ram);
    memory.update(m.flags);
    return {{stop, m.retired, m.pi.remaining, m.si.remaining, m.pc, m.known, m.pending,
            m.vi_phase, m.vi[4], m.vi_fields, m.vi_interrupt, m.ai.phase, m.ai.samples, m.ai.count,
            m.ai_interrupt, m.timer_pending.value_or(false), m.epc.value_or(0), m.cause,
            m.interrupts_taken, host.polls, m.pi.interrupt, m.si.interrupt},
            m.ai.pcm.finish()+memory.finish()};
}

struct LeadHost : n64::Host {
    n64::Machine& machine;
    explicit LeadHost(n64::Machine& m) : machine(m) {}
    bool poll(n64::Serial&) override { return machine.retired < 1'500'000; }
    void frame(std::span<const uint8_t>, unsigned, unsigned, uint64_t) override {}
    void audio(std::span<const uint8_t>, unsigned) override {}
};

// The RSP lead must match lockstep RSP execution: CPU DMEM reads and writes,
// SP register accesses, interrupts taken from leading tasks (entries that
// retire nothing), restarts, idle batching and the final report boundary.
std::pair<std::vector<uint64_t>, std::string> lead_result(bool lead, uint32_t mix) {
    n64::Machine m;
    m.allow_lead = lead;
    LeadHost host(m);
    m.host = &host;
    constexpr uint32_t base = 0x80001000;
    m.app_started = 1;
    m.modules.push_back({0x80000180, 16, {}, std::vector<uint8_t>(16)});
    m.modules.push_back({base, 64, {}, std::vector<uint8_t>(64)});
    constexpr auto code = uint8_t(n64::Machine::present | n64::Machine::code);
    std::fill_n(m.flags.begin()+0x180, 16, code);
    std::fill_n(m.flags.begin()+0x400, 8, code);
    std::fill_n(m.flags.begin()+0x1000, 64, code);
    m.status_reg = 0x401;
    m.mi_mask = 1;
    for (unsigned i = 0; i < 4096; ++i) {
        m.guest_byte(m.ram_size+i) = uint8_t(i*29+3);
        m.flags[m.ram_size+i] = n64::Machine::present;
    }
    m.sp.variant.fill(3);
    m.sp.halted = false;
    m.sp.put(1, 7);
    uint64_t seen = 0, ahead = 0, stop = 0;
    try {
        for (uint32_t i = 0;; ++i) {
            try {
                // A wait loop spins until the next interrupt.
                if (i % 9001 == 8000 && !m.sp.halted)
                    for (;;) {
                        m.enter(0x80000400, 0, 0);
                        m.in_slot = true;
                        m.enter(0x80000404, 0, 0);
                        m.in_slot = false;
                        m.idle();
                    }
                m.enter(base + 4*(i % 16), 0, 0);
                ahead += m.retired < m.rsp_ahead;
                if (i % (97 + mix) == 5) seen = seen*31 + m.read<uint32_t>(0xffffffffa4000000ull + (i*8 & 4092));
                if (i % (389 + mix) == 7) m.write<uint32_t>(0xffffffffa4000000ull + (i*12 & 4092), i);
                if (i % 53 == 3) seen = seen*31 + m.read<uint32_t>(0xffffffffa4040010ull);
                if (i % (1201 + mix) == 11) seen = seen*31 + m.read<uint32_t>(0xffffffffa4080000ull);
                if (m.sp.halted && i % 31 == mix % 31) m.write<uint32_t>(0xffffffffa4040010ull, 1 | 4);
            } catch (const n64::ExceptionVector&) {
                m.enter(0x80000180, 0, 0);
                m.enter(0x80000184, 0, 0);
                m.write<uint32_t>(0xffffffffa4040010ull, 8);
                m.enter(0x80000188, 0, 0);
                m.exception_return();
            }
        }
    } catch (const n64::Halt& halt) {
        if (std::string_view(halt.reason) != "session closed") throw std::runtime_error(halt.reason);
        stop = 1;
    }
    m.sync_rsp();
    if (lead && (!ahead || !m.lead_syncs)) throw std::runtime_error("RSP lead was not exercised");
    n64::Sha256 memory;
    memory.update(m.ram);
    memory.update(m.flags);
    return {{stop, m.retired, m.pc, m.interrupts_taken, m.returns, seen, m.sp.retired, m.sp.ticks,
            m.sp.pc, m.sp.phase, m.sp.r[1], m.sp.interrupt, m.sp.halted, m.sp.broken,
            m.sp.task_instructions, m.sp.bubble, m.sp.next}, memory.finish()};
}

// A plain RDRAM store must leave bytes, flags and counters exactly as the
// ordered per-byte path does, for every byte state, width and lane.
// Vector DMEM transfers must match the per-byte path for every size,
// element, alignment, wrap and byte state.
// SSE2 vector ops must match the per-lane definition for every element,
// carry, comparison and accumulator state.
template<unsigned op, size_t... elements>
void immediate_op(n64::Rsp& r, unsigned d, unsigned s, unsigned t, unsigned e, std::index_sequence<elements...>) {
    using Run = void (n64::Rsp::*)(unsigned, unsigned, unsigned);
    constexpr Run run[]{&n64::Rsp::vector_imm<op, elements>...};
    (r.*run[e])(d, s, t);
}

// Form 0 is the per-lane definition, 1 the SSE2 op with a run-time element
// and 2 the translated form with an immediate element.
template<unsigned op> std::string simd_result(int form) {
    n64::Sha256 out;
    std::mt19937 rng(op);
    n64::Rsp r;
    constexpr uint16_t edge[]{0, 1, 0x7fff, 0x8000, 0x8001, 0xffff, 0x7ffe, 2};
    for (unsigned n = 0; n < 4000; ++n) {
        for (auto& v : r.v)
            for (auto& lane : v) lane = rng() & 1 ? edge[rng() % 8] : uint16_t(rng());
        for (auto& a : r.accumulator) a = int64_t(uint64_t(rng()) << 32 | rng()) >> 16;
        r.carry = uint16_t(rng());
        r.comparisons = uint16_t(rng());
        const unsigned d = rng() % 32, s = rng() % 32, t = n % 3 ? rng() % 32 : d, e = rng() % 16;
        if (form == 2) immediate_op<op>(r, d, s, t, e, std::make_index_sequence<16>{});
        else if (form) r.vector_op<op>(d, s, t, e);
        else r.vector_op<op, false>(d, s, t, e);
        out.update(std::span(reinterpret_cast<const uint8_t*>(r.v[d].data()), 16));
        out.update(std::span(reinterpret_cast<const uint8_t*>(r.accumulator.data()), 64));
        const uint16_t state[]{r.carry, r.comparisons};
        out.update(std::span(reinterpret_cast<const uint8_t*>(state), sizeof state));
    }
    return out.finish();
}

template<unsigned... ops> void simd_ops() {
    ((simd_result<ops>(1) != simd_result<ops>(0) || simd_result<ops>(2) != simd_result<ops>(0)
        ? throw std::runtime_error("SSE2 RSP vector op " + std::to_string(ops)) : void()), ...);
}

std::string transfer_result(bool fast) {
    n64::Sha256 out;
    std::mt19937 rng(11);
    n64::Machine m;
    m.allow_fast_transfer = fast;
    m.app_started = 1;
    const auto base = n64::Machine::ram_size;
    constexpr uint8_t states[]{n64::Machine::present, n64::Machine::present | n64::Machine::written,
        n64::Machine::present | n64::Machine::stale, n64::Machine::present | n64::Machine::code,
        n64::Machine::present | n64::Machine::variant_byte, n64::Machine::invalidated, 0};
    const auto reset = [&] {
        for (unsigned i = 0; i < 4096; ++i) {
            m.guest_byte(base+i) = uint8_t(rng());
            const auto pick = rng() % 64;
            m.flags[base+i] = pick < 58 ? states[pick % 3] : states[3 + pick % 4];
        }
        for (auto& v : m.sp.v)
            for (auto& lane : v) lane = uint16_t(rng());
    };
    reset();
    constexpr unsigned sizes[]{1, 2, 4, 8, 16, 3, 7};
    for (unsigned n = 0; n < 200000; ++n) {
        if (n % 20000 == 0) reset();
        const unsigned reg = rng() % 32, address = rng() % 4096, element = rng() % 16;
        const unsigned size = sizes[rng() % 7];
        try {
            if (rng() & 1) m.sp_transfer<true>(reg, address, element, size);
            else m.sp_transfer<false>(reg, address, element, size);
        } catch (const n64::Halt& h) {
            const std::string_view why(h.reason);
            out.update(std::span(reinterpret_cast<const uint8_t*>(why.data()), why.size()));
            out.update(std::span(reinterpret_cast<const uint8_t*>(&h.detail), sizeof h.detail));
        }
        out.update(std::span(reinterpret_cast<const uint8_t*>(m.sp.v[reg].data()), 16));
    }
    out.update(std::span(m.ram).subspan(base, 4096));
    out.update(std::span(m.flags).subspan(base, 4096));
    out.update(std::span(reinterpret_cast<const uint8_t*>(m.generations.data()), 16));
    return out.finish();
}

// Every CPU read width, lane and byte state, during and after RDRAM
// calibration, gives the same value, halt and machine state on both paths.
std::string read_result(bool fast) {
    n64::Sha256 out;
    constexpr uint8_t states[]{0, n64::Machine::present, n64::Machine::present | n64::Machine::written,
        n64::Machine::present | n64::Machine::stale, n64::Machine::invalidated,
        n64::Machine::present | n64::Machine::code, n64::Machine::pif_token,
        n64::Machine::present | n64::Machine::pif_token, n64::Machine::present | n64::Machine::executed};
    for (unsigned mode : {0u, 1u, 2u})
        for (unsigned width : {1u, 2u, 4u, 8u})
            for (unsigned lane = 0; lane < 8; lane += width)
                for (unsigned k = 0; k < width; ++k)
                for (uint8_t state : states)
                    for (bool pending : {false, true}) {
                        n64::Machine m;
                        m.allow_fast_read = fast;
                        m.app_started = 1;
                        if (mode) {
                            m.rdram.broadcast_id(0);
                            // Calibrated (current 63) or sampled through a mask (current 11).
                            m.rdram.broadcast_mode(mode == 1 ? 0x02000000u : 0x02c08000u);
                        }
                        for (unsigned i = 0; i < 16; ++i) {
                            m.guest_byte(0x2000+i) = uint8_t(0x11*i + 3);
                            m.flags[0x2000+i] = i == lane+k ? state : n64::Machine::present;
                        }
                        if (pending) m.pending = 4;
                        const auto at = 0xffffffff80002000ull + lane;
                        uint64_t value = 0;
                        try {
                            if (width == 1) value = m.read<int8_t>(at);
                            if (width == 2) value = m.read<uint16_t>(at);
                            if (width == 4) value = uint32_t(m.read<int32_t>(at));
                            if (width == 8) value = m.read<uint64_t>(at);
                        } catch (const n64::Halt& h) { const std::string_view why(h.reason); out.update(std::span(reinterpret_cast<const uint8_t*>(why.data()), why.size())); }
                        out.update(std::span(reinterpret_cast<const uint8_t*>(&value), 8));
                        const uint64_t counters[]{m.pending_bytes, m.pending_pif, m.opaque_loads, m.absent_reads};
                        out.update(std::span(reinterpret_cast<const uint8_t*>(counters), sizeof counters));
                    }
    return out.finish();
}

std::string store_result(bool fast) {
    n64::Sha256 out;
    constexpr uint8_t states[]{0, n64::Machine::present, n64::Machine::present | n64::Machine::written,
        n64::Machine::present | n64::Machine::stale, n64::Machine::invalidated,
        n64::Machine::present | n64::Machine::code, n64::Machine::present | n64::Machine::variant_byte,
        n64::Machine::pif_token, n64::Machine::present | n64::Machine::executed};
    for (unsigned width : {1u, 2u, 4u, 8u})
        for (unsigned lane = 0; lane < 8; lane += width)
            for (uint8_t state : states) {
                n64::Machine m;
                m.allow_fast_store = fast;
                m.app_started = 1;
                for (unsigned i = 0; i < 16; ++i) {
                    m.guest_byte(0x2000+i) = uint8_t(0x11*i);
                    m.flags[0x2000+i] = i == lane ? state : n64::Machine::present;
                }
                const auto at = 0xffffffff80002000ull + lane;
                const uint64_t value = width == 4 ? 0 : 0x8899aabbccddeeffull;
                try {
                    if (width == 1) m.write<uint8_t>(at, uint8_t(value));
                    if (width == 2) m.write<uint16_t>(at, uint16_t(value));
                    if (width == 4) m.write<uint32_t>(at, uint32_t(value));
                    if (width == 8) m.write<uint64_t>(at, value);
                } catch (const n64::Halt& h) { const std::string_view why(h.reason); out.update(std::span(reinterpret_cast<const uint8_t*>(why.data()), why.size())); }
                out.update(std::span(m.ram).subspan(0x2000, 16));
                out.update(std::span(m.flags).subspan(0x2000, 16));
                const uint32_t counters[]{m.stores, m.zero_words, m.first_zero, m.zero_end, m.discarded_words};
                out.update(std::span(reinterpret_cast<const uint8_t*>(counters), sizeof counters));
                out.update(std::span(reinterpret_cast<const uint8_t*>(m.generations.data()), 16));
            }
    return out.finish();
}

void overlay_span() {
    n64::Machine m;
    m.app_started = 1;
    constexpr uint32_t base = 0x80001000, at = 4096;
    m.variants.push_back({base, 16, {}, std::vector<uint8_t>(16), true});
    std::fill_n(m.flags.begin()+at, 16, uint8_t(m.present | m.variant_byte));
    if (m.select_variant(base) != 1) throw std::runtime_error("Missing span variant");
    const auto run = [&] { return m.enter_span(base, 4, 0, 0, 0); };
    for (unsigned i = 0; i < 4; ++i) m.enter(base + i*4, 0, 0);
    if (run()) throw std::runtime_error("Overlay grouping was not opt-in");
    m.allow_overlay_spans = true;
    if (!run() || !run() || m.overlay_words != 8) throw std::runtime_error("Missing verified overlay span");
    m.running_variant->holds_data = true;
    if (run()) throw std::runtime_error("Raw PI image used a text span");
    m.running_variant->holds_data = false;
    m.select_variant(0x80000400);
    m.check_store(at+8);
    m.guest_byte(at+8) = 42;
    m.mark_byte(at+8, m.present | m.written);
    m.variants.push_back({base, 16, {}, m.snapshot(at, 16), true});
    if (m.select_variant(base) != 2 || run()) throw std::runtime_error("Another overlay reused a span");
    m.enter(base+8, 0, 0);
    if (!run()) throw std::runtime_error("Reverified span refused");
    m.select_variant(0x80000400);
    m.check_store(at+4);
    m.mark_byte(at+4, m.present | m.written);
    if (m.select_variant(base) != 2 || run()) throw std::runtime_error("Stale overlay epoch reused a span");
}

void checked_span() {
    n64::Machine m;
    constexpr uint32_t base = 0x80001000, at = 0x1000;
    m.app_started = 1;
    m.modules.push_back({base, 16, {}, std::vector<uint8_t>(16)});
    std::fill_n(m.flags.begin()+at, 16, m.present);
    for (unsigned i = 0; i < 4; ++i) m.enter(base+4*i, 0, 2);
    const auto batch = [&] { return m.enter_span(base, 4, 2, 4|8, 16); };
    const auto first = m.retired;
    m.ai.rate = 1519;
    m.vi[6] = 525;
    m.vi[7] = 3093;
    if (!batch() || !batch() || m.retired != first+8 || m.pc != base+12 ||
        m.known != 31 || m.pending != 16 || m.ai.phase != 8*48681818ull || m.vi_phase != m.ai.phase)
        throw std::runtime_error("Incorrect cached CPU span");
    m.pi.remaining = 9;
    m.si.remaining = 8;
    if (!batch() || m.pi.remaining != 5 || m.si.remaining != 4 || batch())
        throw std::runtime_error("CPU span crossed or lost a DMA deadline");
    m.pi.remaining = 0;
    const auto stop = m.retired;
    m.si.remaining = 1;
    if (batch()) throw std::runtime_error("CPU span crossed SI");
    m.si.remaining = 0;
    m.count_epoch = m.retired - 11; // Count wraps on the next tick.
    m.count_write = 0xfffffffau;
    m.compare = 0;
    if (batch()) throw std::runtime_error("CPU span crossed Count wrap");
    m.compare.reset();
    m.vi_phase = 3094ull*93750000-4*48681818ull;
    if (batch()) throw std::runtime_error("CPU span crossed VI");
    m.vi_phase = 0;
    m.pc = base + 16;
    m.copy_sp_beat(at+8, m.ram_size);
    if (batch() || m.retired != stop || m.generations[1] == 0)
        throw std::runtime_error("SP DMA failed to invalidate cached CPU span");
}

// Register spans step an active RSP before their CPU boundaries. Stop
// before an RSP word that can interrupt. The trace must match per-instruction
// execution, including the interrupted boundary and the RSP clock.
std::vector<uint64_t> rsp_span_trace(bool grouped, uint32_t status) {
    n64::Machine m;
    constexpr uint32_t base = 0x80001000, at = 0x1000;
    m.app_started = 1;
    m.modules.push_back({base, 16, {}, std::vector<uint8_t>(16)});
    std::fill_n(m.flags.begin()+at, 16, m.present);
    const auto imem = m.ram_size + m.dmem_size;
    std::fill_n(m.flags.begin()+imem, 4096, m.present);
    const auto word = [&](unsigned index, uint32_t value) {
        for (unsigned i = 0; i < 4; ++i) m.guest_byte(imem + 4*index + i) = uint8_t(value >> (24 - 8*i));
    };
    word(9, 0x0000000d);  // BREAK at the step that raises SP
    word(12, 0x40825800); // MTC0 at the step that raises DP
    for (unsigned i = 0; i < 4; ++i) m.enter(base+4*i, 0, 0);
    m.sp.halted = false;
    m.sp.variant[0] = 1;
    m.status_reg = status;
    m.mi_mask = 33;
    std::vector<uint64_t> trace;
    uint64_t spans = 0, partial = 0;
    while (m.retired < 120) {
        try {
            if (grouped && m.enter_span(base, 4, 0, 0, 0)) {
                ++spans;
                continue;
            }
            if (m.rsp_credit) ++partial;
            for (unsigned i = 0; i < 4; ++i) m.enter(base+4*i, 0, 0);
        } catch (const n64::ExceptionVector&) {
            trace.insert(trace.end(), {m.retired, uint64_t(m.epc.value_or(0)), m.sp.retired, uint64_t(m.sp.phase), uint64_t(m.status_reg)});
            m.status_reg &= ~2u;
            m.sp.interrupt = m.dp_interrupt = false;
        }
    }
    trace.insert(trace.end(), {m.retired, uint64_t(m.pc), m.sp.retired, m.sp.ticks, uint64_t(m.sp.phase),
                               uint64_t(m.sp.halted), uint64_t(m.interrupts_taken), uint64_t(m.rsp_credit)});
    if (grouped && (!spans || (status == 0x401 && !partial)))
        throw std::runtime_error("RSP span test did not exercise both paths");
    return trace;
}

void checked_fetch(bool overlay, bool resident = false) {
    n64::Machine m;
    // These edits bypass check_store, which every guest writer uses, so
    // only the checked fetch path can see them.
    m.allow_quiet = false;
    constexpr uint32_t base = 0x80001000, at = 0x1000;
    m.app_started = 1;
    auto& images = overlay ? m.variants : m.modules;
    if (resident) {
        m.app_entry = base;
        m.app_size = 4;
        m.cartridge.resize(m.dmem_size+4);
    } else images.push_back({base, 4, {}, std::vector<uint8_t>(4)});
    if (overlay) m.running_variant = &images.front();
    std::fill_n(m.flags.begin()+at, 4, n64::Machine::present);
    m.enter(base, 0, 0);
    const auto flags = m.flags;
    m.enter(base, 0, 0);
    if (m.flags != flags || m.retired != 1) throw std::runtime_error("Repeated fetch changed state");
    auto reject = [&](std::string_view reason, uint32_t detail) {
        try { m.enter(base, 0, 0); }
        catch (const n64::Halt& h) {
            if (h.reason == reason && h.detail == detail) return;
        }
        throw std::runtime_error("Incorrect instruction fetch diagnostic");
    };
    for (unsigned i = 0; i < 4; ++i) {
        m.guest_byte(at+i) = 1;
        reject(resident ? "changed application code" : overlay ? "changed overlay code" : "changed module code", base);
        m.guest_byte(at+i) = 0;
        m.flags[at+i] &= ~n64::Machine::present;
        reject("unknown RDRAM byte", at+i);
        m.flags[at+i] = flags[at+i];
    }
    m.flags[at] |= n64::Machine::stale;
    reject("changed prepared word", at);
}

void sp_memory() {
    n64::Machine m;
    const auto last = m.ram_size + m.dmem_size - 16;
    for (unsigned i = 0; i < 16; ++i) {
        m.guest_byte(last+i) = uint8_t(i+1);
        m.flags[last+i] = m.present | m.stale;
    }
    m.sp_transfer<false>(2, 0x1ff0, 0, 16);
    for (unsigned i = 0; i < 8; ++i)
        if (m.sp.v[2][i] != 0x102 + i*0x202) throw std::runtime_error("LQV lane order");
    std::fill_n(m.ram.begin()+last, 16, 0);
    m.sp_transfer<true>(2, 0xff0, 0, 16);
    for (unsigned i = 0; i < 16; ++i)
        if (m.guest_byte(last+i) != i+1 || m.flags[last+i] != (m.stale | m.present | m.written))
            throw std::runtime_error("SQV data or flags");
    for (unsigned i = 0; i < 16; ++i) {
        m.flags[last+i] = 0;
        try {
            m.sp_transfer<false>(2, 0xff0, 0, 16);
            throw std::runtime_error("LQV accepted missing byte");
        } catch (const n64::Halt& h) {
            if (h.detail != m.sp_base+0xff0+i) throw std::runtime_error("LQV fault order");
        }
        m.flags[last+i] = m.present;
    }
    constexpr auto imem = m.ram_size + m.dmem_size;
    for (unsigned i = 0; i < 8; ++i) m.guest_byte(imem+i) = uint8_t(0x81+i);
    for (unsigned mask = 0; mask < 256; ++mask) {
        for (unsigned i = 0; i < 8; ++i) {
            m.flags[imem+i] = uint8_t(m.written | ((mask >> i) & 1));
            m.flags[0xff8+i] = uint8_t(m.present | m.stale);
        }
        m.copy_sp_beat(0xff8, imem);
        for (unsigned i = 0; i < 8; ++i) {
            const auto expected = m.stale | ((mask >> i) & 1 ? m.present | m.written : m.invalidated);
            if (m.guest_byte(0xff8+i) != m.guest_byte(imem+i) || m.flags[0xff8+i] != expected)
                throw std::runtime_error("SP DMA lost per-byte state");
        }
        try {
            if (m.sp_fetch(0) != 0x81828384u || (mask & 15) != 15)
                throw std::runtime_error("Incorrect IMEM word");
        } catch (const n64::Halt& h) {
            if ((mask & 15) == 15 || h.detail != m.sp_base+m.dmem_size+std::countr_one(mask))
                throw std::runtime_error("Incorrect IMEM fault order");
        }
    }
    if (m.native_word(0xff8) != 0x81828384 || m.read<uint16_t>(0xffffffffa0000ffaull) != 0x8384 ||
        m.read<uint8_t>(0xffffffff80000ffbull) != 0x84)
        throw std::runtime_error("Native RDRAM or KSEG lane mismatch");
    m.copy_sp_beat(m.ram_size, 0xff8);
    if (m.sp_load(0, 4) != 0x81828384 || m.sp_load(4, 4) != 0x85868788)
        throw std::runtime_error("RDRAM to DMEM beat order");
    m.flags[0xffb] &= ~m.present;
    try { m.read<uint32_t>(0xffffffff80000ff8ull); }
    catch (const n64::Halt& h) {
        if (h.detail == 0xffb && std::string_view(h.reason) == "unknown RDRAM byte") return;
    }
    throw std::runtime_error("Missing RDRAM fault");
}

void floating_zero_divisors() {
    n64::Machine m;
    for (unsigned a : {0u, 1u}) for (unsigned b : {0u, 1u}) {
        m.fcsr = 0x01801804;
        if (m.calculate_fp<3, 16>(0x3f800000u | (a << 31), b << 31) !=
                (0x7f800000u | ((a ^ b) << 31)) || m.fcsr != 0x01808824)
            throw std::runtime_error("DIV.S masked Z sign, cause or sticky bits");
        m.fcsr = 3;
        if (m.calculate_fp<3, 17>(0x3ff0000000000000ull | (uint64_t(a) << 63), uint64_t(b) << 63) !=
                (0x7ff0000000000000ull | (uint64_t(a ^ b) << 63)) || m.fcsr != 0x8023)
            throw std::runtime_error("DIV.D masked Z sign or flags");
    }
    m.fcsr = 0x400;
    if (m.calculate_fp<3, 16>(0, 0x80000000u) != 0x7fbfffffu || m.fcsr != 0x10440 ||
        m.calculate_fp<3, 17>(0x8000000000000000ull, 0) != 0x7ff7ffffffffffffull || m.fcsr != 0x10440)
        throw std::runtime_error("Zero over zero must raise V instead of Z");
    if (m.calculate_fp<3, 16>(0x7f800000u, 0x80000000u) != 0xff800000u || m.fcsr != 0x440)
        throw std::runtime_error("Infinite dividend raised Z or cleared sticky flags");

    for (bool invalid : {false, true}) {
        m.app_started = 1;
        m.pc = 0x80000404;
        m.in_slot = true;
        m.status_reg = 0x20000000;
        m.fcsr = 0xc04;
        uint64_t destination = 42;
        try {
            destination = m.calculate_fp<3, 16>(invalid ? 0 : 0x3f800000u, 0);
            throw std::runtime_error("Enabled COP1 exception did not trap");
        } catch (const n64::ExceptionVector&) {
            if (destination != 42 || m.fcsr != (invalid ? 0x10c04u : 0x8c04u) ||
                m.cause != 0x8000003cu || m.epc != 0x80000400u || m.status_reg != 0x20000002 ||
                m.vector_base != 0x80000180u || m.fp_faults != (invalid ? 2u : 1u))
                throw std::runtime_error("Incorrect floating-point trap in branch delay slot");
        }
    }
}

void pi_page_history() {
    n64::Machine m;
    m.record_pi_source(0, 0x4000, 2048);
    if (m.pi_page_sources[4]) throw std::runtime_error("Partial PI page accepted");
    m.record_pi_source(2048, 0x4800, 6144);
    for (unsigned i = 0; i <= m.dma_sources.size(); ++i)
        m.record_pi_source(0x8000, 0x9000, 8);
    if (m.pi_page_sources[4] != 1 || m.pi_page_sources[5] != 4097)
        throw std::runtime_error("PI source lost after DMA history wrapped");
    m.record_pi_source(0x3000, 0x4ff8, 16);
    if (m.pi_page_sources[4] || m.pi_page_sources[5])
        throw std::runtime_error("Overlapping DMA retained a displaced page");
}

void texture_dependencies() {
    n64::RdpQueue q;
    constexpr uint32_t upload[]{0x3d10000f, 0x1ff0, 0x34000000, 15u << 14};
    if (q.immediate(upload) || !q.conflict(0x1000) || !q.conflict(0x2000) || q.conflict(0x3000))
        throw std::runtime_error("Incorrect tile read dependencies");
    constexpr uint32_t block[]{0x3d10000f, 0x3ffff8, 0x33000000, 15u << 12};
    if (q.immediate(block) || !q.conflict(0) || !q.conflict(0x3fffff) ||
        q.conflict(0x400000) || !q.conflict(0x1000))
        throw std::runtime_error("Lost wrapped or earlier texture dependencies");
    constexpr uint32_t palette[]{0x3d1003ff, 0x8000, 0x30000008, (15u << 14) | 8};
    if (q.immediate(palette) || !q.conflict(0x9000))
        throw std::runtime_error("Missing palette dependency");
    constexpr uint32_t narrow[]{0x3d00000f, 0, 0x34000000, 15u << 14};
    if (q.immediate(narrow) || !q.reads.all()) throw std::runtime_error("Unsafe packed texture");
    constexpr uint32_t state[]{0x35100800, 0, 0x3c000000, 0, 0x27000000, 0};
    if (n64::RdpQueue{}.immediate(state)) throw std::runtime_error("RDP state retired alone");
    constexpr uint32_t draw[]{0x36000000, 0}, sync[]{0x29000000, 0};
    if (q.immediate(draw) != 2 || q.immediate(sync) != 2) throw std::runtime_error("Missing DP boundary");
    constexpr uint32_t mixed[]{0x3d10000f, 0x1000, 0x34000000, 15u << 14,
                               0x24000000, 0, 0, 0, 0x3d10000f, 0x8000, 0x34000000, 15u << 14};
    if (q.immediate(mixed) != 8 || q.conflict(0x1000) || !q.conflict(0x8000))
        throw std::runtime_error("Wrong texture dependencies after draw");
    {
        n64::RdpQueue edges;
        using M = n64::Machine;
        std::array<uint8_t, 2 * n64::RdpQueue::page> flags;
        flags.fill(M::present);
        flags[0x3ff] |= M::code;
        flags[0x1200] |= M::executed;
        const auto accepts = [&](unsigned first, unsigned length) {
            return edges.target(first, length, flags, M::present | M::written, M::written);
        };
        if (!accepts(0x400, 0xe00) || !edges.output(0) || !edges.output(0x1fff))
            throw std::runtime_error("Partial target lost page hazards");
        if (accepts(0x3f8, 8) || accepts(0x1000, 0x208) || accepts(0, 4096))
            throw std::runtime_error("Expanded target reused a partial page check");
        edges.release_targets();
        flags.fill(M::present);
        if (!accepts(0, 4096)) throw std::runtime_error("Full target refused");
        edges.release_targets();
        flags[0] |= M::code;
        if (accepts(0, 8)) throw std::runtime_error("Fence retained page validation");
    }
#ifdef N64_ORIGINAL_GPU
    n64::Machine m;
    m.gpu = std::make_unique<n64::OriginalGpu>(m);
    constexpr uint32_t tile[]{0x35100800, 0};
    m.queue_dp(tile);
    if (m.dp_queue.pending.size() != 2) throw std::runtime_error("RDP state was not queued");
    m.queue_dp(upload);
    m.check_store(0x3000);
    if (m.dp_queue.pending.empty()) throw std::runtime_error("Unexpected texture flush");
    m.check_store(0x2000);
    if (!m.dp_queue.pending.empty() || m.dp_queue.reads.any())
        throw std::runtime_error("Conflicting store passed a texture read");
    m.queue_dp(upload);
    m.queue_dp(sync);
    if (!m.dp_queue.pending.empty()) throw std::runtime_error("FullSync passed a texture read");
    constexpr uint32_t restart[]{0x29000000, 0, 0x3d10000f, 0x1ff0, 0x34000000, 15u << 14};
    m.queue_dp(restart);
    if (m.dp_queue.pending.size() != 4 || !m.dp_queue.conflict(0x2000))
        throw std::runtime_error("FullSync lost the trailing upload");
    m.check_store(0x2000);
    if (!m.dp_queue.pending.empty()) throw std::runtime_error("Trailing upload missed a store");

    constexpr uint32_t setup[]{0x3f10000f, 0x4000, 0x3e000000, 0x6000,
                               0x2d000000, (16 << 14) | (16 << 2), 0x2f300000, 0,
                               0x37000000, 0xf80107c1};
    constexpr uint32_t rect[]{0x36000000 | (15 << 14) | (15 << 2), 0};
    std::fill_n(m.flags.begin()+0x4000, 0x3000, uint8_t(m.present | m.written));
    m.flags[0x7000] |= m.code;
    m.flags[0x9000] |= m.code;
    for (const auto change : {0x3f10000fu, 0x3e000000u, 0x2d000000u}) {
        n64::RdpQueue batch;
        const auto queue = [&](std::span<const uint32_t> words) {
            return batch.immediate(words, m.flags, m.present | m.written, m.written);
        };
        if (queue(setup) || queue(rect) || queue(rect) || !batch.targets_checked)
            throw std::runtime_error("Stable draw bounds lost validation");
        const uint32_t update[]{change, change == 0x2d000000u ? 0x400u : 0x9000u};
        if (queue(update) || batch.targets_checked)
            throw std::runtime_error("Changed RDP bounds reused validation");
        if (queue(rect) != 2 || batch.targets_checked)
            throw std::runtime_error("Unsafe target escaped a draw fence");
    }
    m.queue_dp(setup);
    m.queue_dp(rect);
    m.queue_dp(rect);
    m.check_store(0x5000);
    if (m.dp_queue.pending.size() != std::size(setup) + 4 || !m.dp_queue.output(0x6000))
        throw std::runtime_error("Independent draws did not batch");
    if (m.read<uint32_t>(0xffffffffa0004000ull) != 0xf80107c1 || !m.dp_queue.pending.empty())
        throw std::runtime_error("KSEG1 read passed GPU writes");
    m.queue_dp(rect);
    m.copy_sp_beat(m.ram_size, 0x4000);
    if (m.sp_load(0, 4) != 0xf80107c1 || !m.dp_queue.pending.empty())
        throw std::runtime_error("SP DMA passed GPU writes");
    m.queue_dp(rect);
    constexpr uint32_t feedback[]{0x3d10000f, 0x4000, 0x34000000, 15u << 14};
    m.queue_dp(feedback);
    if (m.dp_queue.writes.any() || !m.dp_queue.conflict(0x4000) ||
        m.dp_queue.pending.size() != 2 || m.dp_queue.pending.front() != feedback[2])
        throw std::runtime_error("Framebuffer feedback crossed a TMEM dependency");
    m.queue_dp(sync);
    m.queue_dp(rect);
    m.check_store(0x6000);
    if (!m.dp_queue.pending.empty()) throw std::runtime_error("Depth store passed a draw");
    m.flags[0x4000] |= m.code;
    m.queue_dp(rect);
    if (!m.dp_queue.pending.empty() || !(m.flags[0x4000] & m.code))
        throw std::runtime_error("Protected or unchanged byte lost");
    constexpr uint32_t overwrite[]{0x37000000, 0x000107c1};
    m.queue_dp(overwrite);
    m.queue_dp(rect);
    if (!(m.flags[0x4000] & m.stale) || m.guest_byte(0x4000))
        throw std::runtime_error("GPU write missed AOT invalidation");
    // Reusing a former code page as a framebuffer must preserve the
    // invalidation marker without serializing every subsequent primitive.
    m.queue_dp(setup);
    m.queue_dp(rect);
    m.queue_dp(rect);
    if (m.dp_queue.pending.size() != std::size(setup) + 4)
        throw std::runtime_error("Reclaimed framebuffer forced a draw fence");
    m.queue_dp(sync);
    if (!m.dp_queue.pending.empty() || m.guest_byte(0x4000) != 0xf8 ||
        m.flags[0x4000] != (m.present | m.written | m.stale))
        throw std::runtime_error("FullSync lost reclaimed framebuffer state");
    m.flags[0x4001] |= m.code;
    m.queue_dp(rect);
    if (!m.dp_queue.pending.empty() || !(m.flags[0x4001] & m.code))
        throw std::runtime_error("Stale word masked a protected byte");
    // Restore the zero high byte before testing cold-boot net changes.
    m.queue_dp(overwrite);
    m.queue_dp(rect);
    m.flush_dp();
    std::fill_n(m.flags.begin()+0x4000, 0x3000, uint8_t(m.present));
    m.queue_dp(setup);
    m.queue_dp(rect);
    m.queue_dp(rect);
    if (m.dp_queue.pending.size() != std::size(setup) + 4) throw std::runtime_error("Cold target did not batch");
    m.flush_dp();
    if (m.guest_byte(0x4000) != 0xf8 || m.flags[0x4000] != (m.present | m.written) ||
        m.guest_byte(0x4001) != 0x01 || m.flags[0x4001] != m.present)
        throw std::runtime_error("Batched cold target marks");
    m.flags[0x4100] |= m.invalidated;
    m.queue_dp(rect);
    if (!m.dp_queue.pending.empty()) throw std::runtime_error("Invalidated byte joined a batch");

    // No scanout during VI blanking. Only fields after the first image
    // advance the presentation deadline, without counting another image.
    IdleHost host(m);
    m.host = &host;
    m.vi_mask = 0x36c7;
    m.vi[6] = 525;
    m.vi[7] = 3093;
    const auto field = [&] { for (unsigned line = 0; line < 263; ++line) m.vi_line(); };
    field();
    if (host.blank_ns || m.scans) throw std::runtime_error("Blank startup paced as video");
    m.scans = 1;
    field();
    field();
    if (m.scans != 1 || host.blank_ns != 2 * (3094ull * 263 * 1'000'000'000 / 48'681'818))
        throw std::runtime_error("Blank VI field lost its presentation period");
    m.finish_scan();
    m.host = nullptr;
#endif
}

void absent_pak_packets() {
    n64::Serial si;
    si.pif = {0xff, 35, 1, 3, 0x80, 1};
    for (unsigned i = 0; i < 32; ++i) si.pif[6+i] = uint8_t(i);
    si.pif[39] = 0x50;
    si.pif[40] = 0xfe;
    const auto request = si.pif;
    if (si.commands(false) || si.pif != request ||
        si.read_clocks != si.transfer_clocks + 290 * 375 || si.commands(true) ||
        si.pif[38] != 0xcc || si.pif[37] != 31 || si.pif[39] != 0x50 || si.pif[40] != 0xfe)
        throw std::runtime_error("Missing absent-Pak write acknowledgement");
    si.pif[39] = 0xfe;
    si.pif[1] = 3; si.pif[2] = 33; si.pif[3] = 2;
    if (si.commands(false) || si.commands(true) || si.pif[38] != 0xff ||
        !std::all_of(si.pif.begin()+6, si.pif.begin()+38, [](uint8_t b) { return b == 0; }))
        throw std::runtime_error("Absent Pak retained a write");
    si.ports[0].present = false;
    si.pif[6] = 42;
    if (si.commands(false) || si.commands(true) || si.pif[2] != 0xa1 || si.pif[6] != 42)
        throw std::runtime_error("Missing controller reported a Pak reply");
    si.pif[2] = 32;
    if (!si.commands(false)) throw std::runtime_error("Accepted short Pak read");
    si.pif.fill(0xff);
    si.pif[26] = 35; si.pif[27] = 1; si.pif[28] = 3;
    if (!si.commands(false)) throw std::runtime_error("Pak write crossed PIF control byte");
}

void eeprom_packets() {
    n64::Serial si;
    si.pif = {0,0,0,0, 1,3,0, 0,0,0, 0xfe};
    if (!si.commands(false)) throw std::runtime_error("Implicit EEPROM");
    si.eeprom.installed = true;
    si.eeprom.ready = 100;
    if (si.commands(false) || si.commands(true, 99) || si.pif[7] || si.pif[8] != 0x80 ||
        si.pif[9] != 0x80 || si.commands(true, 100) || si.pif[9])
        throw std::runtime_error("EEPROM identity or busy status");
    si.pif = {0,0,0,0, 10,1,5,64, 1,2,3,4,5,6,7,8, 0, 0xfe};
    if (!si.commands(false)) throw std::runtime_error("EEPROM block wrapped");
    si.pif[7] = 0;
    if (si.commands(false) || si.commands(true, 99) || si.pif[16] != 0x80 ||
        si.eeprom.writes || si.eeprom.bytes[0])
        throw std::runtime_error("Busy EEPROM write");
    si.pif[5] = 2;
    if (!si.commands(false)) throw std::runtime_error("Invalid EEPROM response length");
}

// A region marked plain must return every CPU word unchanged; any other
// region must alter some word.
void rdram_plain() {
    std::mt19937 rng(64);
    n64::Rdram r;
    for (unsigned n = 0; n < 20000; ++n) {
        switch (rng() % 4) {
        case 0: r.broadcast_id(uint32_t(rng() % 8) << 26); break;
        case 1: r.broadcast_mode(rng()); break;
        case 2: r.chips[rng() % 2].id = uint32_t(rng() % 8) << 26; r.refresh(); break;
        default: r.chips[rng() % 2].mode = rng() & (rng() & 1 ? 0xffffffffu : 0x02c0c0c0u); r.refresh(); break;
        }
        for (unsigned region = 0; region < 8; ++region) {
            const bool same = r.read(region * n64::Rdram::chip_size, 0xffffffffu) == 0xffffffffu;
            if (same != bool(r.plain >> region & 1)) throw std::runtime_error("RDRAM plain region mismatch");
        }
    }
}

// Host pacing uses the length of each completed field, not V_SYNC / 2.
void field_lines() {
    for (const uint32_t control : {0u, 0x40u}) {
        n64::Machine m;
        m.vi[0] = control;
        m.vi[6] = 525;
        m.vi[7] = 3093;
        std::vector<uint32_t> lengths;
        for (unsigned line = 0; lengths.size() < 4; ++line) {
            const auto fields = m.vi_fields;
            m.vi_line();
            if (m.vi_fields != fields) lengths.push_back(m.last_field_lines);
        }
        const std::vector<uint32_t> expected = control ? std::vector<uint32_t>{263, 262, 263, 262}
                                                       : std::vector<uint32_t>{263, 263, 263, 263};
        if (lengths != expected) throw std::runtime_error("VI field length");
    }
}

static void multiply_halves() {
    int64_t lo, hi;
    DMULT(INT64_MIN, -1, &lo, &hi);
    if (lo != INT64_MIN || hi != 0) throw std::runtime_error("DMULT minimum");
    DMULT(INT64_MIN, 3, &lo, &hi);
    if (lo != INT64_MIN || hi != -2) throw std::runtime_error("DMULT sign");
    uint64_t ulo, uhi;
    DMULTU(UINT64_MAX, UINT64_MAX, &ulo, &uhi);
    if (ulo != 1 || uhi != UINT64_MAX - 1) throw std::runtime_error("DMULTU carry");
}

int main() {
    try {
        multiply_halves();
        absent_pak_packets();
        eeprom_packets();
        field_lines();
        {
            n64::Machine machine;
            auto& sp = machine.sp;
            sp.image_end[0] = sp.image_end[1] = 8;
            const auto imem = machine.ram_size + machine.dmem_size;
            for (unsigned i = 0; i < 8; ++i) {
                machine.flags[imem+i] = machine.present;
                machine.guest_byte(imem+i) = 0;
            }
            machine.guest_byte(imem+7) = 13;
            if (!machine.match_task(1, 0, {0, 1}) || sp.variant[0] != 1 || sp.variant[1])
                throw std::runtime_error("IMEM bound a changed word");
            sp.pc = 4;
            if (machine.match_task(1, 0, {0, 1}) || !machine.match_task(2, 0, {42, 13}) ||
                sp.variant[0] != 1 || sp.variant[1] != 2)
                throw std::runtime_error("Incorrect IMEM revalidation");
            // Bound task words skip the fetch comparison, so a CPU store
            // must unbind exactly the IMEM words it touches.
            machine.write<uint32_t>(0xffffffffa4001004ull, 13);
            if (sp.variant[0] != 1 || sp.variant[1])
                throw std::runtime_error("CPU IMEM store kept its binding");
            machine.write<uint8_t>(0xffffffffa4001003ull, 0);
            if (sp.variant[0]) throw std::runtime_error("CPU IMEM byte store kept its binding");
            sp.variant[0] = sp.variant[1] = 1;
            machine.known = ~0u;
            machine.partial_word<true, true>(0xffffffffa4001006ull, 1, 0);
            if (sp.variant[0] != 1 || sp.variant[1]) throw std::runtime_error("CPU SWL kept its IMEM binding");
        }
        n64::Rsp scalar;
        scalar.put(2, 42);
        scalar.or_immediate(2, 1, 1);
        scalar.or_immediate(0, 1, 1);
        if (scalar.known != 1) throw std::runtime_error("Unknown RSP ORI became concrete");
        scalar.or_immediate(2, 0, 42);
        if (scalar.get(2) != 42) throw std::runtime_error("RSP ORI overwrite");
        verify_multiply(std::index_sequence<0, 1, 4, 5, 6, 7, 8, 9, 12, 13, 14, 15>{});
        dot_cases<false>();
        dot_cases<true>();
        for (bool abort : {false, true})
            for (unsigned at : {51u, 386u, 900u, 1300u})
                if (parallel_trace(true, abort, at) != parallel_trace(false, abort, at))
                    throw std::runtime_error("Parallel RSP differed from lockstep");
        floating_zero_divisors();
        pi_page_history();
        texture_dependencies();
        sp_memory();
        checked_fetch(false);
        checked_fetch(true);
        checked_fetch(false, true);
        checked_span();
        overlay_span();
        if (store_result(true) != store_result(false)) throw std::runtime_error("Plain RDRAM store changed state");
        if (read_result(true) != read_result(false)) throw std::runtime_error("RDRAM read fast path changed state");
        if (transfer_result(true) != transfer_result(false)) throw std::runtime_error("Vector DMEM transfer changed state");
        simd_ops<0x10, 0x11, 0x20, 0x21, 0x22, 0x23, 0x27, 0x28, 0x29, 0x2a, 0x2b, 0x2c, 0x2d>();
        rdram_plain();
        for (uint32_t mix : {0u, 3u, 17u})
            if (lead_result(true, mix) != lead_result(false, mix))
                throw std::runtime_error("RSP lead changed lockstep state in mix " + std::to_string(mix));
        for (unsigned mode = 0; mode < 64; ++mode)
            if (quiet_result(mode, true) != quiet_result(mode, false))
                throw std::runtime_error("Quiet enter changed events in case " + std::to_string(mode));
        for (uint32_t status : {0u, 0x401u})
            if (rsp_span_trace(false, status) != rsp_span_trace(true, status))
                throw std::runtime_error("RSP span changed CPU or RSP timing");
        for (unsigned mode = 0; mode < 18; ++mode)
            for (unsigned phase = 0; phase < (mode >= 8 ? 3u : 1u); ++phase)
                if (idle_result(mode, false, phase) != idle_result(mode, true, phase))
                    throw std::runtime_error("Idle batching changed events in case " + std::to_string(mode));
        n64::Machine busy;
        busy.app_started = 1; busy.started = true; busy.retired = 10;
        for (unsigned mode = 0; mode < 2; ++mode) {
            busy.pi.remaining = mode == 0;
            busy.si.remaining = mode == 1;
            busy.idle();
            if (busy.retired != 10) throw std::runtime_error("Idle batching skipped a live device");
        }
        busy.pi.remaining = 102;
        busy.si.remaining = 99;
        busy.idle();
        if (busy.retired != 108 || busy.pi.remaining != 4 || busy.si.remaining != 1)
            throw std::runtime_error("Idle batching crossed the earlier DMA deadline");
        std::cout << "Verified idle limits, host polls, AI/VI phases, Count wrap and precise interrupts\n";
        n64::Machine machine;
        machine.app_started = 1;
        constexpr uint32_t base = 0x80020000, length = 135616;
        std::fill_n(machine.flags.begin() + 0x20000, length, uint8_t(n64::Machine::present));
        std::fill_n(machine.ram.begin() + 0x20000, length, uint8_t(0));
        n64::Sha256 hash;
        hash.update(machine.snapshot(0x20000, length));
        const auto identity = hash.finish();
        machine.variants.push_back({base, length, identity, {}, false, 0});
        machine.variants.push_back({base, length, identity, {}, false, 1});
        const auto start = std::chrono::steady_clock::now();
        for (unsigned i = 0; i < 10000; ++i)
            if (machine.select_variant(base) != 1) throw std::runtime_error("Overlay selection failed");
        const auto elapsed = std::chrono::duration<double>(std::chrono::steady_clock::now()-start).count();
        bool rejected = false;
        machine.flags[0x20004] |= n64::Machine::executed;
        try { machine.check_store(0x20004); }
        catch (const n64::Halt& e) { rejected = std::string_view(e.reason) == "write to executing overlay"; }
        if (!rejected) throw std::runtime_error("Executing overlay was writable");
        machine.select_variant(0x80000400);
        machine.check_store(0x20004);
        machine.guest_byte(0x20004) = 1;
        machine.mark_byte(0x20004, n64::Machine::present | n64::Machine::written);
        rejected = false;
        try { machine.select_variant(base); }
        catch (const n64::Halt& e) { rejected = std::string_view(e.reason) == "unresolved native target"; }
        if (!rejected) throw std::runtime_error("Changed overlay was accepted");
        machine.select_variant(0x80000400);
        machine.check_store(0x20004);
        machine.guest_byte(0x20004) = 0;
        if (machine.select_variant(base) != 1) throw std::runtime_error("Restored overlay was rejected");
        // A text overlay binds every byte, fetched or not.
        rejected = false;
        try { machine.check_store(0x20010); }
        catch (const n64::Halt& e) { rejected = std::string_view(e.reason) == "write to executing overlay"; }
        if (!rejected) throw std::runtime_error("Executing text overlay was writable");
        machine.select_variant(0x80000400);
        machine.check_store(0x20010);
        if (machine.variants[0].identity_valid || machine.select_variant(base) != 1)
            throw std::runtime_error("Unfetched text write kept its binding");
        // A raw PI image carries its own data. Writing a byte that was never
        // fetched keeps the binding, even outside the running image.
        machine.variants[0].holds_data = true;
        machine.check_store(0x20010);
        machine.guest_byte(0x20010) = 7;
        machine.mark_byte(0x20010, n64::Machine::present | n64::Machine::written);
        machine.select_variant(0x80000400);
        machine.check_store(0x20014);
        machine.guest_byte(0x20014) = 9;
        machine.mark_byte(0x20014, n64::Machine::present | n64::Machine::written);
        if (!machine.variants[0].retained || machine.select_variant(base) != 1)
            throw std::runtime_error("Overlay data write unbound its code");
        // A complete match of another image outranks a retained identity.
        machine.select_variant(0x80000400);
        n64::Sha256 prefix;
        prefix.update(machine.snapshot(0x20000, 16));
        const auto smaller = prefix.finish();
        machine.variants.push_back({base, 16, smaller, {}, false, 0});
        if (machine.select_variant(base) != 3 || machine.variants[0].identity_valid)
            throw std::runtime_error("Retained overlay outranked a complete match");
        machine.select_variant(0x80000400);
        machine.variants.pop_back();
        machine.count_write = 0xfffffff0;
        machine.count_epoch = (1ull << 32) - 8;
        machine.retired = machine.count_epoch + 64;
        if (machine.read_cp0(9) != 16) throw std::runtime_error("CP0 Count failed across session rollover");
        std::cout << "Verified overlay identity, writes, restoration; 10000 selections " << elapsed << "s\n";
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
