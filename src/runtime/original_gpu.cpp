#include "original_gpu.hpp"
#include "memory.hpp"
#include "rdp_device.hpp"
#include <cstdlib>
#include <cstring>
#include <stdexcept>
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

    explicit Impl(Memory& mem) : memory(mem) {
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
    }

    // The CPU and RSP use big-endian bytes. The shader ABI uses native
    // uint32_t words. Transfer exclusive ownership in place, excluding SP RAM.
    void swap_words() {
        auto* p = memory.ram.data();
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
        if (ssse3) { swap_ssse3(p, memory.ram_size); return; }
        // SSE2 is baseline on x64. Reverse bytes within each original word.
        static_assert(Memory::ram_size % 16 == 0);
        for (unsigned i = 0; i != memory.ram_size; i += 16) {
            auto words = _mm_loadu_si128(reinterpret_cast<const __m128i*>(p+i));
            words = _mm_or_si128(_mm_slli_epi16(words, 8), _mm_srli_epi16(words, 8));
            words = _mm_shufflelo_epi16(words, _MM_SHUFFLE(2, 3, 0, 1));
            words = _mm_shufflehi_epi16(words, _MM_SHUFFLE(2, 3, 0, 1));
            _mm_storeu_si128(reinterpret_cast<__m128i*>(p+i), words);
        }
#else
        for (unsigned i = 0; i != memory.ram_size; i += 4) {
            uint32_t word;
            std::memcpy(&word, p+i, 4);
            word = (word >> 24) | ((word >> 8) & 0xff00u) |
                   ((word << 8) & 0xff0000u) | (word << 24);
            std::memcpy(p+i, &word, 4);
        }
#endif
    }
    struct Access {
        Impl& gpu;
        explicit Access(Impl& g) : gpu(g) {
            gpu.swap_words();
            gpu.processor->end_write_rdram();
        }
        ~Access() {
            gpu.processor->idle();
            gpu.processor->begin_read_rdram();
            gpu.swap_words();
        }
    };
};

OriginalGpu::OriginalGpu(Memory& mem) : impl(std::make_unique<Impl>(mem)) {}
OriginalGpu::~OriginalGpu() = default;

void OriginalGpu::submit(std::span<const uint32_t> words) {
    Impl::Access access(*impl);
    while (!words.empty()) {
        unsigned count = command_words((words[0] >> 24) & 63);
        if (!count || count > words.size()) throw std::runtime_error("Invalid RDP command stream");
        impl->processor->enqueue_command(count, words.data());
        words = words.subspan(count);
    }
}

std::vector<uint8_t> OriginalGpu::scanout(const std::array<uint32_t, 14>& vi,
                                          unsigned& width, unsigned& height) {
    Impl::Access access(*impl);
    auto& processor = *impl->processor;
    processor.begin_frame_context();
    for (unsigned i = 0; i < vi.size(); ++i) processor.set_vi_register(RDP::VIRegister(i), vi[i]);
    std::vector<RDP::RGBA> pixels;
    processor.scanout_sync(pixels, width, height);
    static_assert(sizeof(RDP::RGBA) == 4);
    std::vector<uint8_t> data(pixels.size() * 4);
    if (!data.empty()) std::memcpy(data.data(), pixels.data(), data.size());
    return data;
}
} // namespace n64
