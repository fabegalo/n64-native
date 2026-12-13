#include "machine.hpp"

void n64::Machine::idle() {
    // Called only after a verified self-branch with an empty delay slot.
    // Every active RSP/DMA step retains its clock and precise exception PC.
    if (!app_started || pi.remaining || si.remaining ||
        vector_source || in_slot || pending || !started) return;
    if ((status_reg & 7) == 1 && (status_reg & pending_ip())) return;
    uint64_t ticks;
    if (host) ticks = 4095 - (retired & 4095);
    else {
        const uint64_t limit = boot ? boot_steps : max_steps;
        if (retired >= limit - 1) return;
        ticks = limit - retired - 1;
    }
    constexpr uint64_t frequency = 48'681'818;
    const auto before = [&](uint64_t phase, uint64_t period) {
        ticks = std::min(ticks, phase < period ? (period-1-phase)/frequency : 0);
    };
    const bool audio = ai.rate || ai.count;
    const bool video = vi[6] && (vi[7] & 4095);
    if (audio) before(ai.phase, (ai.rate+1)*93'750'000ull);
    if (video) before(vi_phase, (uint64_t(vi[7] & 4095)+1)*93'750'000);
    if (count_write && compare) {
        const auto elapsed = retired - count_epoch;
        uint64_t distance = uint32_t(*compare - uint32_t(*count_write + elapsed/2));
        if (!distance) distance = 1ull << 32;
        ticks = std::min(ticks, 2*distance - (elapsed & 1) - 1);
    }
    ticks &= ~1ull;
    if (sp.halted && !sp.dma.remaining) {
        retired += ticks;
        if (audio) ai.phase += ticks*frequency;
        if (video) vi_phase += ticks*frequency;
        return;
    }
    const auto slot = pc;
    if (slot < 0x80000004u || slot >= 0x80000000u + ram_size ||
        slot - relocated_base < relocated.size() || slot - 4 - relocated_base < relocated.size()) return;
    for (uint64_t i = 0; i < ticks; ++i) {
        ++retired;
        pc = slot - 4 + 4*uint32_t(i & 1);
        in_slot = i & 1;
        if (audio) ai.phase += frequency;
        if (video) vi_phase += frequency;
        if (!sp.halted || sp.dma.remaining) {
            sp.phase += 2;
            if (sp.phase >= 3) {
                sp.phase -= 3;
                sp_tick();
            }
        }
        if ((status_reg & 7) == 1 && (status_reg & pending_ip())) exception(0);
    }
    pc = slot;
    in_slot = false;
}
