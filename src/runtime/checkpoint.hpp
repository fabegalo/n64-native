#pragma once

#include "machine.hpp"
#include "rdp_journal.hpp"
#include <fstream>
#include <type_traits>

namespace n64::offline {
// Same ABI and process-local inputs only. The preparation driver owns the
// temporary file and verifies its digest before starting the second process.
// Device pointers, allocation metadata and native dispatch tables never travel.
inline void transfer(Machine& m, uint32_t& next, RdpJournal& journal, const char* path, bool read) {
    if (!read) {
        m.sync_rsp();
        m.settle();
        m.flush_dp();
    }
    if (m.host || m.f_odd || journal.incomplete)
        throw std::runtime_error("Invalid checkpoint boundary");
    auto& shadow = journal.previous;
    std::fstream file;
    file.exceptions(std::ios::badbit | std::ios::failbit);
    file.open(path, std::ios::binary | (read ? std::ios::in : std::ios::out));
    auto data = [&](void* p, size_t size) {
        if (!size)
            return;
        if (read)
            file.read(static_cast<char*>(p), size);
        else
            file.write(static_cast<const char*>(p), size);
    };
    auto field = [&](auto& x) {
        static_assert(std::is_trivially_copyable_v<std::remove_reference_t<decltype(x)>>);
        data(&x, sizeof(x));
    };
    auto array = [&](auto& x) {
        uint32_t n = uint32_t(x.size());
        field(n);
        if (n > 16 * 1024 * 1024 / sizeof(x[0]))
            throw std::runtime_error("bad array");
        if (read)
            x.resize(n);
        data(x.data(), n * sizeof(x[0]));
    };
    auto digest = [&](auto& x) {
        auto expected = RdpJournal::hash(x), actual = expected;
        data(actual.data(), actual.size());
        if (actual != expected)
            throw std::runtime_error("invalid checkpoint identity");
    };
    digest(m.cartridge);
    digest(m.relocated);
    bool has_gpu = bool(m.gpu);
    field(has_gpu);
    if (!read) journal.pack();
    uint32_t n = uint32_t(journal.chunks.size());
    field(n);
    if (n > 1024 || (!has_gpu && n)) throw std::runtime_error("Invalid journal count");
    for (uint32_t i = 0; i < n; ++i) {
        uint32_t size = read ? 0 : uint32_t(journal.chunks[i].size());
        field(size);
        if (read) {
            journal.reserve_chunk(size);
            journal.chunks.emplace_back(size);
        }
        data(journal.chunks[i].data(), size);
    }
    data(shadow.data(), shadow.size());
    if (read && has_gpu) {
        if (m.gpu || RdpJournal::recording)
            throw std::runtime_error("Expected a fresh renderer");
        m.gpu = std::make_unique<OriginalGpu>(m);
        const auto batches = journal.replay(m, *m.gpu);
        std::cerr << "Replayed " << n << " RDP/VI chunks in " << batches << " command batches"
                  << std::endl;
    }
    data(m.ram.data(), m.ram.size());
    if (read) {
        std::fill(m.spans.begin(), m.spans.end(), Machine::VerifiedSpan{});
        std::fill(m.fetch_lines.begin(), m.fetch_lines.end(), Machine::FetchLine{});
        m.quiet_until = 0;
        m.rsp_ahead = 0;
    }
    array(m.flags);
    array(m.sram);
    array(m.scan);
    field(next);
    field(m.dp_queue.texture);
    field(m.dp_queue.width);
    field(m.dp_queue.size);
    field(m.dp_queue.color);
    field(m.dp_queue.depth);
    field(m.dp_queue.stride);
    field(m.dp_queue.bytes);
    field(m.dp_queue.height);
    field(m.dp_queue.depth_bound);
    if (m.flags.size() != m.memory_size)
        throw std::runtime_error("Incorrect flag extent");
    auto& cpu = static_cast<recomp_context&>(m);
    static_assert(std::is_standard_layout_v<recomp_context>);
    data(&cpu, offsetof(recomp_context, f_odd));
    field(cpu.status_reg);
    field(cpu.mips3_float_mode);
    auto scalar = [&](auto&... args) { (field(args), ...); };
    scalar(m.boot_steps, m.boot, m.pi, m.ai, m.mi_mask, m.si, m.dp_interrupt, m.ai_interrupt,
           m.pif_terminated, m.pif_gprs, m.pending_pif, m.store_pif, m.dp_clock_start, m.dp_tmem_busy,
           m.dp_start, m.dp_end, m.dp_current, m.dp_start_valid, m.dp_xbus, m.dp_commands, m.dp_syncs,
           m.dp_changes, m.scans, m.scan_width, m.scan_height, m.app_entry, m.app_size, m.app_started,
           m.module_start, m.modules_checked, m.dma_sources, m.pi_page_sources, m.source_count, m.vi, m.vi_fields,
           m.count_epoch, m.vi_phase, m.vi_interrupt, m.vi_mask, m.pc, m.known, m.pending, m.retired,
           m.resume_pc, m.stores, m.zero_words, m.first_zero, m.zero_end, m.started, m.store_known,
           m.partial, m.pending_bytes, m.unknown_stores, m.tlb_writes, m.tlb, m.latch, m.unknown_asid,
           m.index_register, m.count_write, m.compare, m.software_interrupts, m.fcsr, m.epc,
           m.vector_base, m.vector_source, m.bad_vaddr, m.cause, m.fp_faults, m.interrupts_taken, m.returns, m.in_slot, m.fp_known,
           m.absent_reads, m.absent_writes, m.opaque_loads, m.discarded_words, m.cache_ops, m.hi_known,
           m.lo_known, m.timer_pending, m.ri, m.rdram, m.sp, m.tag_lo, m.tag_hi, m.mi_repeat_length,
           m.dram_delay, m.dram_id, m.dram_refresh_row, m.mapped_start, m.mapped_size, m.mapped_physical,
           m.fetch_size, m.relocated_base);
    if (read) m.settled = m.retired;
    m.running_variant = nullptr;
    m.running_slot = 0;
    for (auto* bank : {&m.modules, &m.variants}) {
        uint32_t count = uint32_t(bank->size());
        // Transient bindings are derived from live memory on the next call.
        while (count && (*bank)[count-1].hash.empty()) --count;
        field(count);
        if (count > bank->size())
            throw std::runtime_error("missing modules");
        for (uint32_t i = 0; i < count; ++i) {
            auto& mod = (*bank)[i];
            std::string hash(mod.hash);
            auto base = mod.base;
            field(base);
            array(hash);
            auto it = std::find_if(bank->begin(), bank->end(),
                                   [&](auto& v) { return v.base == base && v.hash == hash; });
            if (it == bank->end())
                throw std::runtime_error("different modules");
            field(it->identity_valid);
            field(it->retained);
            array(it->code);
            if (!it->code.empty() && RdpJournal::hash(it->code) != it->hash)
                throw std::runtime_error("changed text");
        }
    }
    if (read && file.peek() != EOF)
        throw std::runtime_error("unexpected trailing data");
    file.close();
}
} // namespace n64::offline
