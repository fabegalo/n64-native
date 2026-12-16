#include "original_gpu.hpp"
#include "memory.hpp"
#ifdef N64_CHECKPOINT
#include "rdp_journal.hpp"
#endif
#include "rdp_device.hpp"
#include <algorithm>
#include <bit>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <stdexcept>
#include <string>
#include <bitset>
#if defined(_M_X64) || defined(__x86_64__)
#include <emmintrin.h>
#endif

namespace n64 {
namespace {
void check_vk(VkResult result) {
    if (result != VK_SUCCESS)
        throw std::runtime_error("Vulkan presentation failed: " + std::to_string(int(result)));
}

struct Presentation {
    Vulkan::Context& context;
    Vulkan::Device& device;
    VulkanWindow& window;
    VkSurfaceKHR surface;
    VkSwapchainKHR chain{};
    VkExtent2D extent{};
    std::vector<VkImage> images;
    // A presented image's semaphore lives until that image is acquired again.
    std::vector<Vulkan::Semaphore> releases;

    Presentation(Vulkan::Context& ctx, Vulkan::Device& dev, VulkanWindow& win)
        : context(ctx), device(dev), window(win), surface(win.create_surface(ctx.get_instance())) {}
    ~Presentation() {
        reset();
        vkDestroySurfaceKHR(context.get_instance(), surface, nullptr);
    }
    void reset() {
        if (!chain) return;
        device.wait_idle();
        releases.clear();
        device.get_device_table().vkDestroySwapchainKHR(context.get_device(), chain, nullptr);
        chain = {};
    }
    bool create(VkExtent2D size, VkFormat source) {
        const auto gpu = context.get_gpu();
        VkSurfaceCapabilitiesKHR caps;
        check_vk(vkGetPhysicalDeviceSurfaceCapabilitiesKHR(gpu, surface, &caps));
        extent = caps.currentExtent;
        if (extent.width == UINT32_MAX) {
            extent.width = std::clamp(size.width, caps.minImageExtent.width, caps.maxImageExtent.width);
            extent.height = std::clamp(size.height, caps.minImageExtent.height, caps.maxImageExtent.height);
        }
        if (!extent.width || !extent.height) return false;
        uint32_t count = 0;
        check_vk(vkGetPhysicalDeviceSurfaceFormatsKHR(gpu, surface, &count, nullptr));
        std::vector<VkSurfaceFormatKHR> formats(count);
        check_vk(vkGetPhysicalDeviceSurfaceFormatsKHR(gpu, surface, &count, formats.data()));
        const auto supported = [&](VkFormat format, unsigned bits) {
            VkFormatProperties props;
            vkGetPhysicalDeviceFormatProperties(gpu, format, &props);
            return (props.optimalTilingFeatures & bits) == bits;
        };
        VkSwapchainCreateInfoKHR info{VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
        info.surface = surface;
        info.minImageCount = caps.minImageCount + (caps.minImageCount != caps.maxImageCount);
        for (auto f : formats)
            if (f.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR &&
                (f.format == VK_FORMAT_B8G8R8A8_UNORM || f.format == VK_FORMAT_R8G8B8A8_UNORM) &&
                supported(f.format, VK_FORMAT_FEATURE_BLIT_DST_BIT)) {
                info.imageFormat = f.format;
                break;
            }
        if (!info.imageFormat || !(caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_DST_BIT) ||
            !(caps.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR) ||
            !(caps.supportedTransforms & VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR) ||
            !supported(source, VK_FORMAT_FEATURE_BLIT_SRC_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT))
            throw std::runtime_error("Unsupported Vulkan VI surface");
        info.imageExtent = extent;
        info.imageArrayLayers = 1;
        info.imageUsage = VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        info.preTransform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
        info.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
        info.presentMode = VK_PRESENT_MODE_FIFO_KHR;
        const auto& vk = device.get_device_table();
        const auto dev = context.get_device();
        check_vk(vk.vkCreateSwapchainKHR(dev, &info, nullptr, &chain));
        check_vk(vk.vkGetSwapchainImagesKHR(dev, chain, &count, nullptr));
        images.resize(count);
        check_vk(vk.vkGetSwapchainImagesKHR(dev, chain, &count, images.data()));
        releases.clear();
        releases.resize(count);
        return true;
    }

    // Without `pending`, return once the blit has read the VI image. With it,
    // presentation waits on the blit and `pending` receives the blit's fence.
    bool present(const Vulkan::Image& source, Vulkan::Fence* pending = nullptr) {
        const auto& vk = device.get_device_table();
        for (unsigned attempt = 0; attempt < 3; ++attempt) {
            VkExtent2D size;
            window.drawable_size(size.width, size.height);
            if (!size.width || !size.height) return false;
            if (size.width != extent.width || size.height != extent.height) reset();
            if (!chain && !create(size, source.get_format())) return false;
            auto ready = device.request_legacy_semaphore();
            uint32_t index;
            auto result = vk.vkAcquireNextImageKHR(context.get_device(), chain, 1'000'000'000,
                                                   ready->get_semaphore(), VK_NULL_HANDLE, &index);
            if (result == VK_ERROR_OUT_OF_DATE_KHR) { reset(); continue; }
            if (result != VK_SUBOPTIMAL_KHR) check_vk(result);
            ready->signal_external();
            ready->set_signal_is_foreign_queue();
            device.add_wait_semaphore(Vulkan::CommandBuffer::Type::Generic, std::move(ready),
                                      VK_PIPELINE_STAGE_2_TRANSFER_BIT, true);
            auto cmd = device.request_command_buffer();
            auto cb = cmd->get_command_buffer();
            VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
            barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            barrier.image = images[index];
            barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
            auto transition = [&](VkImageLayout layout, VkAccessFlags access) {
                barrier.newLayout = layout;
                barrier.dstAccessMask = access;
                vk.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                                        0, 0, nullptr, 0, nullptr, 1, &barrier);
                barrier.oldLayout = layout;
                barrier.srcAccessMask = access;
            };
            transition(VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_ACCESS_TRANSFER_WRITE_BIT);
            const int w = int(extent.width), h = int(extent.height);
            const int x = std::max(0, (w-h*4/3)/2), y = std::max(0, (h-w*3/4)/2);
            if (x || y) {
                VkClearColorValue black{{0, 0, 0, 1}};
                vk.vkCmdClearColorImage(cb, barrier.image, barrier.oldLayout, &black, 1, &barrier.subresourceRange);
                transition(VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_ACCESS_TRANSFER_WRITE_BIT);
            }
            VkImageBlit blit{};
            blit.srcSubresource = blit.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            blit.srcOffsets[1] = {int(source.get_width()), int(source.get_height()), 1};
            blit.dstOffsets[0] = {x, y, 0};
            blit.dstOffsets[1] = {w-x, h-y, 1};
            // Public scanout returns a sampling image. VI may retain it for the next field.
            cmd->image_barrier(source, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                               VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_WRITE_BIT,
                               VK_PIPELINE_STAGE_2_BLIT_BIT, VK_ACCESS_2_TRANSFER_READ_BIT);
            vk.vkCmdBlitImage(cb, source.get_image(), VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                              barrier.image, barrier.oldLayout, 1, &blit, VK_FILTER_LINEAR);
            cmd->image_barrier(source, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                               VK_PIPELINE_STAGE_2_BLIT_BIT, 0,
                               VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
            transition(VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, 0);
            Vulkan::Fence done;
            Vulkan::Semaphore blitted;
            if (pending) device.submit(cmd, &done, 1, &blitted);
            else device.submit(cmd, &done);
            // Finish the VI read before returning imported pages to the CPU.
            if (!pending && !done->wait_timeout(UINT64_MAX)) throw std::runtime_error("Vulkan VI blit failed");
            VkPresentInfoKHR info{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
            info.swapchainCount = 1;
            info.pSwapchains = &chain;
            info.pImageIndices = &index;
            const VkSemaphore wait = pending ? blitted->get_semaphore() : VK_NULL_HANDLE;
            if (pending) {
                info.waitSemaphoreCount = 1;
                info.pWaitSemaphores = &wait;
            }
            device.external_queue_lock();
            auto status = vk.vkQueuePresentKHR(context.get_queue_info().queues[Vulkan::QUEUE_INDEX_GRAPHICS], &info);
            device.external_queue_unlock();
            if (pending) {
                // Presentation consumes the semaphore even when out of date.
                blitted->wait_external();
                releases[index] = std::move(blitted);
                *pending = std::move(done);
            }
            if (status == VK_ERROR_OUT_OF_DATE_KHR) { reset(); continue; }
            if (status != VK_SUBOPTIMAL_KHR) check_vk(status);
            if (status == VK_SUBOPTIMAL_KHR || result == VK_SUBOPTIMAL_KHR) reset();
            return true;
        }
        throw std::runtime_error("Vulkan surface remained out of date");
    }
};
}

struct OriginalGpu::Impl {
    Vulkan::Context context;
    Vulkan::Device device;
    std::unique_ptr<Presentation> presentation;
    std::unique_ptr<RDP::CommandProcessor> processor;
    RDP::VIScanoutBuffer readback;
    Memory& memory;
#ifdef N64_CHECKPOINT
    RdpJournal* journal = RdpJournal::recording;
#endif
    static constexpr unsigned page_size = 4096, page_count = Memory::ram_size/page_size;
    std::bitset<page_count> dirty;
#ifdef N64_CHECKPOINT
    std::bitset<page_count> recorded;
#endif
    std::vector<uint8_t> before;
    bool track_changes = false, coherent = false;
    using Clock = std::chrono::steady_clock;
    const bool measure = [] {
        auto* value = std::getenv("PARALLEL_RDP_MEASURE_SYNC_TIME");
        return value && std::atoi(value) > 0;
    }();
    Clock::duration idle_time{}, scan_wait{};
    uint64_t fences = 0, scans = 0;
    // A started scanout still reads RDRAM until its fence signals.
    Vulkan::Fence scan_fence;
    bool scan_open = false, scan_valid = false;

    explicit Impl(Memory& mem, VulkanWindow* window) : memory(mem), before(mem.ram_size) {
        if (std::getenv("PARALLEL_RDP_DUMP_PATH"))
            throw std::runtime_error("Disable RDP dumping for cartridge diagnostics");
        if (!Vulkan::Context::init_loader(nullptr)) throw std::runtime_error("Cannot load Vulkan");
        uint32_t count = 0;
        auto names = window ? window->extensions(count) : nullptr;
        if (!context.init_instance(names, count)) throw std::runtime_error("Cannot initialize Vulkan instance");
        if (window) presentation = std::make_unique<Presentation>(context, device, *window);
        const char* swapchain = VK_KHR_SWAPCHAIN_EXTENSION_NAME;
        if (!context.init_device(nullptr, window ? presentation->surface : VK_NULL_HANDLE,
                                 window ? &swapchain : nullptr, window ? 1 : 0))
            throw std::runtime_error("Cannot initialize Vulkan device");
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
        if (measure)
            std::fprintf(stderr, "RDP idle %llu calls %.3f ms, VI readback %llu waits %.3f ms\n",
                static_cast<unsigned long long>(fences), std::chrono::duration<double, std::milli>(idle_time).count(),
                static_cast<unsigned long long>(scans), std::chrono::duration<double, std::milli>(scan_wait).count());
    }

    // The renderer and host share native words. Snapshot only potential
    // outputs, once per submission, before the renderer can modify them.
    void access_page(unsigned page, bool write) {
        const auto at = page*page_size;
        auto* data = memory.ram.data()+at;
#ifdef N64_CHECKPOINT
        if (journal) {
            journal->access(page, data, write, !recorded[page]);
            recorded.set(page);
        }
#endif
        if (write && !dirty[page]) {
            if (track_changes) std::memcpy(before.data()+at, data, page_size);
            dirty.set(page);
        }
    }
    void access_range(uint32_t address, uint32_t count, bool write) {
        if (!count) return;
#ifdef N64_CHECKPOINT
        if (!write && !journal) return;
#else
        if (!write) return;
#endif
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
        bool completed = false;
        explicit Access(Impl& g, bool changes = false, unsigned offset = 0, unsigned length = 0) : gpu(g) {
#ifdef N64_CHECKPOINT
            gpu.recorded.reset();
#endif
            gpu.dirty.reset();
            gpu.track_changes = changes;
#ifdef N64_CHECKPOINT
            if (gpu.journal) gpu.access_range(offset, length, false);
#else
            (void)offset;
            (void)length;
#endif
            gpu.processor->end_write_rdram();
        }
        ~Access() {
            if (!completed) {
                const auto start = gpu.measure ? Clock::now() : Clock::time_point{};
                gpu.processor->idle();
                if (gpu.measure) {
                    gpu.idle_time += Clock::now() - start;
                    ++gpu.fences;
                }
            }
            gpu.processor->begin_read_rdram();
#ifdef N64_CHECKPOINT
            if (gpu.journal)
                for (unsigned page = 0; page < page_count; ++page)
                    if (gpu.dirty[page]) gpu.journal->written(page, gpu.memory.ram.data()+page*page_size);
#endif
        }
    };
};

OriginalGpu::OriginalGpu(Memory& mem, VulkanWindow* window) : impl(std::make_unique<Impl>(mem, window)) {}
OriginalGpu::~OriginalGpu() = default;

void OriginalGpu::submit(std::span<const uint32_t> words, ChangeCallback changed, void* opaque) {
#ifdef N64_CHECKPOINT
    if (impl->journal && !words.empty()) impl->journal->submit(words);
#endif
    // The renderer's FIFO copies command words. Register setters have no
    // RDRAM footprint, so they can remain queued across DP END writes.
    // Load/Pipe/Tile syncs also stay ordered in the FIFO. FullSync still fences.
    // VI drains this same FIFO in begin_frame_context before scanout.
    while (!words.empty()) {
        const unsigned op = (words.front() >> 24) & 63;
        if (!(op == 0 || (op >= 0x26 && op <= 0x28) || (op >= 0x2a && op <= 0x2f) ||
              op == 0x32 || op == 0x35 || op >= 0x37))
            break;
        if (words.size() < 2) throw std::runtime_error("Invalid RDP command stream");
        impl->processor->enqueue_command(2, words.data());
        words = words.subspan(2);
    }
    if (words.empty()) return;
    {
        Impl::Access access(*impl, changed != nullptr);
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
            // Most of the bound target is untouched by a small primitive.
            if (!std::memcmp(impl->memory.ram.data()+at, impl->before.data()+at, Impl::page_size)) continue;
#if defined(_M_X64) || defined(__x86_64__)
            static_assert(Impl::page_size % 16 == 0);
            for (unsigned i = at; i < at+Impl::page_size; i += 16) {
                const auto old = _mm_loadu_si128(reinterpret_cast<const __m128i*>(impl->before.data()+i));
                const auto now = _mm_loadu_si128(reinterpret_cast<const __m128i*>(impl->memory.ram.data()+i));
                unsigned mask = 0xffffu ^ _mm_movemask_epi8(_mm_cmpeq_epi8(old, now));
                // Report changed bytes in ascending bus order.
                if constexpr (Memory::lane == 3) {
                    mask = ((mask & 0x5555u) << 1) | ((mask & 0xaaaau) >> 1);
                    mask = ((mask & 0x3333u) << 2) | ((mask & 0xccccu) >> 2);
                }
                while (mask) {
                    changed(opaque, i+std::countr_zero(mask));
                    mask &= mask-1;
                }
            }
#else
            for (unsigned i = at; i < at+Impl::page_size; ++i)
                if (impl->memory.guest_byte(i) != impl->before[i ^ Memory::lane]) changed(opaque, i);
#endif
        }
}

std::vector<uint8_t> OriginalGpu::scanout(const std::array<uint32_t, 14>& vi,
                                          unsigned& width, unsigned& height) {
#ifdef N64_CHECKPOINT
    if (impl->journal) impl->journal->scan(vi);
#endif
    auto& processor = *impl->processor;
    processor.begin_frame_context();
    // Use the renderer's own footprint calculation, including AA and divot borders.
    RDP::VideoInterface range{};
    for (unsigned i = 0; i < vi.size(); ++i) {
        processor.set_vi_register(RDP::VIRegister(i), vi[i]);
        range.set_vi_register(RDP::VIRegister(i), vi[i]);
    }
    unsigned offset, length;
    range.scanout_memory_range(offset, length);
    Impl::Access access(*impl, false, offset, length);
    if (impl->presentation) {
        auto image = processor.scanout();
        width = image ? image->get_width() : 0;
        height = image ? image->get_height() : 0;
        if (image && impl->presentation->present(*image)) access.completed = impl->coherent;
        return {};
    }
    auto& buffer = impl->readback;
    processor.scanout_async_buffer(buffer);
    width = buffer.width;
    height = buffer.height;
    std::vector<uint8_t> data(size_t(width) * height * 4);
    if (!data.empty()) {
        const auto start = impl->measure ? Impl::Clock::now() : Impl::Clock::time_point{};
        if (!buffer.fence->wait_timeout(UINT64_MAX)) throw std::runtime_error("Vulkan VI copy failed");
        if (impl->measure) {
            impl->scan_wait += Impl::Clock::now() - start;
            ++impl->scans;
        }
        // The image copy depends on VI reads. No draw is outstanding on entry.
        // Incoherent imports still need the renderer's host timeline.
        access.completed = impl->coherent;
        auto* pixels = impl->device.map_host_buffer(*buffer.buffer, Vulkan::MEMORY_ACCESS_READ_BIT);
        std::memcpy(data.data(), pixels, data.size());
        impl->device.unmap_host_buffer(*buffer.buffer, Vulkan::MEMORY_ACCESS_READ_BIT);
    }
#ifdef N64_CHECKPOINT
    if (impl->journal) impl->journal->records.back().digest = RdpJournal::hash(data);
#endif
    return data;
}

bool OriginalGpu::defers_scanout() const {
#ifdef N64_CHECKPOINT
    if (impl->journal) return false;
#endif
    return impl->coherent;
}

void OriginalGpu::scan_range(const std::array<uint32_t, 14>& vi, uint32_t& offset, uint32_t& length) {
    RDP::VideoInterface range{};
    for (unsigned i = 0; i < vi.size(); ++i) range.set_vi_register(RDP::VIRegister(i), vi[i]);
    unsigned first, count;
    range.scanout_memory_range(first, count);
    offset = first;
    length = count;
}

void OriginalGpu::start_scanout(const std::array<uint32_t, 14>& vi, unsigned& width, unsigned& height,
                                uint32_t& offset, uint32_t& length) {
    if (!defers_scanout()) throw std::runtime_error("Deferred VI requires coherent RDRAM");
    auto& gpu = *impl;
    // One readback buffer and one blit fence: the previous field ends first.
    finish_scanout();
    auto& processor = *gpu.processor;
    processor.begin_frame_context();
    for (unsigned i = 0; i < vi.size(); ++i) processor.set_vi_register(RDP::VIRegister(i), vi[i]);
    scan_range(vi, offset, length);
    gpu.dirty.reset();
    gpu.track_changes = false;
    processor.end_write_rdram();
    gpu.scan_valid = false;
    if (gpu.presentation) {
        auto image = processor.scanout();
        width = image ? image->get_width() : 0;
        height = image ? image->get_height() : 0;
        if (image && gpu.presentation->present(*image, &gpu.scan_fence)) gpu.scan_open = true;
    } else {
        processor.scanout_async_buffer(gpu.readback);
        width = gpu.readback.width;
        height = gpu.readback.height;
        if (gpu.readback.fence) {
            gpu.scan_fence = gpu.readback.fence;
            gpu.scan_open = true;
            gpu.scan_valid = width && height;
        }
    }
    if (!gpu.scan_open) {
        // Nothing signals the end of this field's VI reads: retire them now.
        processor.idle();
        processor.begin_read_rdram();
    }
}

void OriginalGpu::finish_scanout() {
    auto& gpu = *impl;
    if (!gpu.scan_open) return;
    gpu.scan_open = false;
    const auto start = gpu.measure ? Impl::Clock::now() : Impl::Clock::time_point{};
    if (!gpu.scan_fence->wait_timeout(UINT64_MAX)) throw std::runtime_error("Vulkan VI copy failed");
    gpu.scan_fence.reset();
    if (gpu.measure) {
        gpu.scan_wait += Impl::Clock::now() - start;
        ++gpu.scans;
    }
    gpu.processor->begin_read_rdram();
}

void OriginalGpu::scanout_pixels(std::vector<uint8_t>& pixels) {
    finish_scanout();
    auto& gpu = *impl;
    if (!gpu.scan_valid) {
        pixels.clear();
        return;
    }
    auto& buffer = gpu.readback;
    pixels.resize(size_t(buffer.width) * buffer.height * 4);
    auto* data = gpu.device.map_host_buffer(*buffer.buffer, Vulkan::MEMORY_ACCESS_READ_BIT);
    std::memcpy(pixels.data(), data, pixels.size());
    gpu.device.unmap_host_buffer(*buffer.buffer, Vulkan::MEMORY_ACCESS_READ_BIT);
}
} // namespace n64
