#include "original_gpu.hpp"
#include "memory.hpp"
#include "rdp_device.hpp"
#include <cstdlib>
#include <cstring>
#include <stdexcept>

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
        for (unsigned i = 0; i != memory.ram_size; i += 4) {
            std::swap(p[i], p[i + 3]);
            std::swap(p[i + 1], p[i + 2]);
        }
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
