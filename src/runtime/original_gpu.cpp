#include "original_gpu.hpp"
#include "memory.hpp"
#ifdef N64_CHECKPOINT
#include "rdp_journal.hpp"
#endif
#include "rdp_device.hpp"
#include <bit>
#include <cstdlib>
#include <cstring>
#include <stdexcept>
#include <bitset>
#if defined(_M_X64) || defined(__x86_64__)
#include <tmmintrin.h>
#if defined(_MSC_VER)
#include <intrin.h>
#endif

#if defined(__GNUC__)
__attribute__((target("ssse3")))
#endif
static void swap_ssse3(uint8_t* data, unsigned size) {
    const auto reverse = _mm_set_epi8(12, 13, 14, 15, 8, 9, 10, 11, 4, 5, 6, 7, 0, 1, 2, 3);
    for (unsigned i = 0; i < size; i += 16) {
        auto words = _mm_loadu_si128(reinterpret_cast<const __m128i*>(data+i));
        _mm_storeu_si128(reinterpret_cast<__m128i*>(data+i), _mm_shuffle_epi8(words, reverse));
    }
}
#endif

namespace n64 {
struct OriginalGpu::Impl {
    Vulkan::Context context;
    Vulkan::Device device;
    std::unique_ptr<RDP::CommandProcessor> processor;
    Memory& memory;
#ifdef N64_CHECKPOINT
    RdpJournal* journal = RdpJournal::recording;
#endif
    static constexpr unsigned page_size = 4096, page_count = Memory::ram_size/page_size;
    std::bitset<page_count> converted, dirty;
    std::vector<uint8_t> before;
    bool track_changes = false, coherent = false;

    explicit Impl(Memory& mem) : memory(mem), before(mem.ram_size) {
        if (std::getenv("PARALLEL_RDP_DUMP_PATH"))
            throw std::runtime_error("Disable RDP dumping for cartridge diagnostics");
        if (!Vulkan::Context::init_loader(nullptr) ||
            !context.init_instance_and_device(nullptr, 0, nullptr, 0))
            throw std::runtime_error("Cannot initialize Vulkan");
        device.set_context(context);
        device.init_frame_contexts(2);
        auto& features = device.get_device_features();
        if (!features.supports_external_memory_host)
            throw std::runtime_error("Vulkan host import unavailable");
        auto alignment = features.host_memory_properties.minImportedHostPointerAlignment;
        if (!alignment || uintptr_t(mem.ram.data()) % alignment || mem.ram_size % alignment)
            throw std::runtime_error("Invalid Vulkan memory alignment");
        processor = std::make_unique<RDP::CommandProcessor>(
            device, mem.ram.data(), 0, mem.ram_size, mem.ram_size / 2, 0);
        if (!processor->device_is_supported() || processor->begin_read_rdram() != mem.ram.data())
            throw std::runtime_error("Original GPU requires direct RDRAM import");
        processor->end_write_rdram();
        coherent = processor->has_coherent_host_rdram();
        processor->set_rdram_access_callback([](void* opaque, uint32_t address, uint32_t count, bool write) {
            static_cast<Impl*>(opaque)->access_range(address, count, write);
        }, this);
    }
    ~Impl() {
        processor->idle();
        processor->set_rdram_access_callback(nullptr, nullptr);
    }

    // The CPU and RSP use big-endian bytes. The shader ABI uses native
    // uint32_t words. Transfer exclusive ownership in place, excluding SP RAM.
    static void swap_words(uint8_t* p, unsigned size) {
#if defined(_M_X64) || defined(__x86_64__)
        static const bool ssse3 = [] {
#if defined(_MSC_VER)
            int cpu[4];
            __cpuid(cpu, 1);
            return (cpu[2] & (1 << 9)) != 0;
#else
            return bool(__builtin_cpu_supports("ssse3"));
#endif
        }();
        if (ssse3) { swap_ssse3(p, size); return; }
        // SSE2 is baseline on x64. Reverse bytes within each original word.
        static_assert(Memory::ram_size % 16 == 0);
        for (unsigned i = 0; i != size; i += 16) {
            auto words = _mm_loadu_si128(reinterpret_cast<const __m128i*>(p+i));
            words = _mm_or_si128(_mm_slli_epi16(words, 8), _mm_srli_epi16(words, 8));
            words = _mm_shufflelo_epi16(words, _MM_SHUFFLE(2, 3, 0, 1));
            words = _mm_shufflehi_epi16(words, _MM_SHUFFLE(2, 3, 0, 1));
            _mm_storeu_si128(reinterpret_cast<__m128i*>(p+i), words);
        }
#else
        for (unsigned i = 0; i != size; i += 4) {
            uint32_t word;
            std::memcpy(&word, p+i, 4);
            word = (word >> 24) | ((word >> 8) & 0xff00u) |
                   ((word << 8) & 0xff0000u) | (word << 24);
            std::memcpy(p+i, &word, 4);
        }
#endif
    }
    void access_page(unsigned page, bool write) {
        const auto at = page*page_size;
        auto* data = memory.ram.data()+at;
#ifdef N64_CHECKPOINT
        if (journal) journal->access(page, data, write, !converted[page]);
#endif
        if (write && !dirty[page]) {
            if (track_changes) {
                std::memcpy(before.data()+at, data, page_size);
                if (converted[page]) swap_words(before.data()+at, page_size);
            }
            dirty.set(page);
        }
        if (!converted[page]) {
            swap_words(data, page_size);
            converted.set(page);
        }
    }
    void access_range(uint32_t address, uint32_t count, bool write) {
        if (!count) return;
        // Include neighbouring words and wrap exactly within imported RDRAM.
        if (count >= Memory::ram_size-128) {
            for (unsigned page = 0; page < page_count; ++page) access_page(page, write);
            return;
        }
        const auto first = address & (Memory::ram_size-1);
        const uint64_t end = uint64_t(first)+count+64;
        const auto begin = first > 64 ? first-64 : 0;
        for (unsigned page = begin/page_size; page < std::min<uint64_t>(page_count, (end+page_size-1)/page_size); ++page)
            access_page(page, write);
        if (end > Memory::ram_size)
            for (unsigned page = 0; page < (end-Memory::ram_size+page_size-1)/page_size; ++page)
                access_page(page, write);
    }
    struct Access {
        Impl& gpu;
        explicit Access(Impl& g, bool full, bool changes = false) : gpu(g) {
            gpu.converted.reset();
            gpu.dirty.reset();
            gpu.track_changes = changes;
            if (full || !gpu.coherent) gpu.access_range(0, Memory::ram_size, false);
            gpu.processor->end_write_rdram();
        }
        ~Access() {
            gpu.processor->idle();
            gpu.processor->begin_read_rdram();
            for (unsigned page = 0; page < page_count; ++page)
                if (gpu.converted[page]) swap_words(gpu.memory.ram.data()+page*page_size, page_size);
#ifdef N64_CHECKPOINT
            if (gpu.journal)
                for (unsigned page = 0; page < page_count; ++page)
                    if (gpu.dirty[page]) gpu.journal->written(page, gpu.memory.ram.data()+page*page_size);
#endif
            gpu.converted.reset();
        }
    };
};

OriginalGpu::OriginalGpu(Memory& mem) : impl(std::make_unique<Impl>(mem)) {}
OriginalGpu::~OriginalGpu() = default;

void OriginalGpu::submit(std::span<const uint32_t> words, ChangeCallback changed, void* opaque) {
#ifdef N64_CHECKPOINT
    if (impl->journal && !words.empty()) impl->journal->submit(words);
#endif
    // The renderer's FIFO copies command words. Register setters have no
    // RDRAM footprint, so they can remain queued across DP END writes.
    // Draws, texture loads and syncs always use the ownership fence below.
    // VI drains this same FIFO in begin_frame_context before scanout.
    while (!words.empty()) {
        const unsigned op = (words.front() >> 24) & 63;
        if (!(op == 0 || (op >= 0x2a && op <= 0x2f) || op == 0x32 || op == 0x35 || op >= 0x37))
            break;
        if (words.size() < 2) throw std::runtime_error("Invalid RDP command stream");
        impl->processor->enqueue_command(2, words.data());
        words = words.subspan(2);
    }
    if (words.empty()) return;
    {
        Impl::Access access(*impl, false, changed != nullptr);
        while (!words.empty()) {
            unsigned count = command_words((words[0] >> 24) & 63);
            if (!count || count > words.size()) throw std::runtime_error("Invalid RDP command stream");
            impl->processor->enqueue_command(count, words.data());
            words = words.subspan(count);
        }
    }
    if (changed)
        for (unsigned page = 0; page < Impl::page_count; ++page) {
            const auto at = page*Impl::page_size;
            if (!impl->dirty[page]) continue;
#if defined(_M_X64) || defined(__x86_64__)
            static_assert(Impl::page_size % 16 == 0);
            for (unsigned i = at; i < at+Impl::page_size; i += 16) {
                const auto old = _mm_loadu_si128(reinterpret_cast<const __m128i*>(impl->before.data()+i));
                const auto now = _mm_loadu_si128(reinterpret_cast<const __m128i*>(impl->memory.ram.data()+i));
                unsigned mask = 0xffffu ^ _mm_movemask_epi8(_mm_cmpeq_epi8(old, now));
                while (mask) {
                    changed(opaque, i+std::countr_zero(mask));
                    mask &= mask-1;
                }
            }
#else
            if (!std::memcmp(impl->memory.ram.data()+at, impl->before.data()+at, Impl::page_size)) continue;
            for (unsigned i = at; i < at+Impl::page_size; ++i)
                if (impl->memory.ram[i] != impl->before[i]) changed(opaque, i);
#endif
        }
}

std::vector<uint8_t> OriginalGpu::scanout(const std::array<uint32_t, 14>& vi,
                                          unsigned& width, unsigned& height) {
#ifdef N64_CHECKPOINT
    if (impl->journal) impl->journal->scan(vi);
#endif
    Impl::Access access(*impl, true);
    auto& processor = *impl->processor;
    processor.begin_frame_context();
    for (unsigned i = 0; i < vi.size(); ++i) processor.set_vi_register(RDP::VIRegister(i), vi[i]);
    std::vector<RDP::RGBA> pixels;
    processor.scanout_sync(pixels, width, height);
    static_assert(sizeof(RDP::RGBA) == 4);
    std::vector<uint8_t> data(pixels.size() * 4);
    if (!data.empty()) std::memcpy(data.data(), pixels.data(), data.size());
#ifdef N64_CHECKPOINT
    if (impl->journal) impl->journal->records.back().digest = RdpJournal::hash(data);
#endif
    return data;
}
} // namespace n64
