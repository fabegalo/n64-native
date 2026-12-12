#include "memory.hpp"
#include <vulkan/vulkan.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
void check(VkResult result) {
    if (result != VK_SUCCESS) throw std::runtime_error("Vulkan result " + std::to_string(result));
}

struct Test {
    n64::Memory machine;
    VkInstance instance{};
    VkDevice device{};
    VkCommandPool pool{};
    VkBuffer buffer{};
    VkDeviceMemory memory{};

    ~Test() {
        if (pool) vkDestroyCommandPool(device, pool, nullptr);
        if (buffer) vkDestroyBuffer(device, buffer, nullptr);
        if (memory) vkFreeMemory(device, memory, nullptr);
        if (device) vkDestroyDevice(device, nullptr);
        if (instance) vkDestroyInstance(instance, nullptr);
    }

    void run() {
        VkApplicationInfo app{};
        app.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
        app.apiVersion = VK_API_VERSION_1_1;
        VkInstanceCreateInfo create{};
        create.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
        create.pApplicationInfo = &app;
        check(vkCreateInstance(&create, nullptr, &instance));
        uint32_t count = 0;
        check(vkEnumeratePhysicalDevices(instance, &count, nullptr));
        std::vector<VkPhysicalDevice> devices(count);
        check(vkEnumeratePhysicalDevices(instance, &count, devices.data()));
        const char* extension = VK_EXT_EXTERNAL_MEMORY_HOST_EXTENSION_NAME;
        for (auto gpu : devices) {
            check(vkEnumerateDeviceExtensionProperties(gpu, nullptr, &count, nullptr));
            std::vector<VkExtensionProperties> extensions(count);
            check(vkEnumerateDeviceExtensionProperties(gpu, nullptr, &count, extensions.data()));
            if (std::none_of(extensions.begin(), extensions.end(), [&](auto& e) {
                return std::strcmp(e.extensionName, extension) == 0;
            })) continue;
            vkGetPhysicalDeviceQueueFamilyProperties(gpu, &count, nullptr);
            std::vector<VkQueueFamilyProperties> families(count);
            vkGetPhysicalDeviceQueueFamilyProperties(gpu, &count, families.data());
            for (uint32_t i = 0; i < count; ++i) {
                if (families[i].queueFlags & VK_QUEUE_COMPUTE_BIT) {
                    import_and_copy(gpu, i, extension);
                    return;
                }
            }
        }
        throw std::runtime_error("No compute queue with host memory import");
    }

    void import_and_copy(VkPhysicalDevice gpu, uint32_t family, const char* extension) {
        VkPhysicalDeviceExternalMemoryHostPropertiesEXT limits{};
        limits.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_MEMORY_HOST_PROPERTIES_EXT;
        VkPhysicalDeviceProperties2 properties{};
        properties.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
        properties.pNext = &limits;
        vkGetPhysicalDeviceProperties2(gpu, &properties);
        const auto alignment = limits.minImportedHostPointerAlignment;
        const auto size = machine.ram_size;
        auto* host = machine.ram.data();
        if (!alignment || uintptr_t(host) % alignment || size % alignment)
            throw std::runtime_error("Unaligned RDRAM");
        const float priority = 1;
        VkDeviceQueueCreateInfo queue_info{};
        queue_info.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
        queue_info.queueFamilyIndex = family;
        queue_info.queueCount = 1;
        queue_info.pQueuePriorities = &priority;
        VkDeviceCreateInfo create{};
        create.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
        create.queueCreateInfoCount = create.enabledExtensionCount = 1;
        create.pQueueCreateInfos = &queue_info;
        create.ppEnabledExtensionNames = &extension;
        check(vkCreateDevice(gpu, &create, nullptr, &device));
        constexpr auto type = VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT;
        VkExternalMemoryBufferCreateInfo external{};
        external.sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO;
        external.handleTypes = type;
        VkBufferCreateInfo info{};
        info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        info.pNext = &external;
        info.size = size;
        info.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT |
                     VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        check(vkCreateBuffer(device, &info, nullptr, &buffer));
        VkMemoryRequirements req{};
        vkGetBufferMemoryRequirements(device, buffer, &req);
        if (req.size > size) throw std::runtime_error("Import would extend into SP memory");
        auto query = reinterpret_cast<PFN_vkGetMemoryHostPointerPropertiesEXT>(
            vkGetDeviceProcAddr(device, "vkGetMemoryHostPointerPropertiesEXT"));
        if (!query) throw std::runtime_error("Missing host pointer query");
        VkMemoryHostPointerPropertiesEXT available{};
        available.sType = VK_STRUCTURE_TYPE_MEMORY_HOST_POINTER_PROPERTIES_EXT;
        check(query(device, type, host, &available));
        VkPhysicalDeviceMemoryProperties types{};
        vkGetPhysicalDeviceMemoryProperties(gpu, &types);
        constexpr auto coherent = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
        uint32_t index = 0;
        for (; index < types.memoryTypeCount; ++index)
            if ((available.memoryTypeBits & req.memoryTypeBits & (1u << index)) &&
                (types.memoryTypes[index].propertyFlags & coherent) == coherent) break;
        if (index == types.memoryTypeCount) throw std::runtime_error("No coherent import type");
        VkImportMemoryHostPointerInfoEXT link{};
        link.sType = VK_STRUCTURE_TYPE_IMPORT_MEMORY_HOST_POINTER_INFO_EXT;
        link.handleType = type;
        link.pHostPointer = host;
        VkMemoryAllocateInfo allocation{};
        allocation.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        allocation.pNext = &link;
        allocation.allocationSize = size;
        allocation.memoryTypeIndex = index;
        check(vkAllocateMemory(device, &allocation, nullptr, &memory));
        check(vkBindBufferMemory(device, buffer, memory, 0));

        VkCommandPoolCreateInfo pool_info{};
        pool_info.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
        pool_info.queueFamilyIndex = family;
        check(vkCreateCommandPool(device, &pool_info, nullptr, &pool));
        VkCommandBufferAllocateInfo command{};
        command.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
        command.commandPool = pool;
        command.commandBufferCount = 1;
        VkCommandBuffer cmd{};
        check(vkAllocateCommandBuffers(device, &command, &cmd));
        VkCommandBufferBeginInfo begin{};
        begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
        check(vkBeginCommandBuffer(cmd, &begin));
        const std::array<uint8_t, 8> pattern{0x80, 0x37, 0x12, 0x40, 0x17, 0x5a, 0xcd, 0xef};
        std::copy(pattern.begin(), pattern.end(), host);
        host[size] = 0xab;
        VkBufferCopy copy{0, size - pattern.size(), pattern.size()};
        vkCmdCopyBuffer(cmd, buffer, buffer, 1, &copy);
        VkMemoryBarrier barrier{};
        barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
        barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        barrier.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT,
                             0, 1, &barrier, 0, nullptr, 0, nullptr);
        check(vkEndCommandBuffer(cmd));
        VkQueue queue{};
        vkGetDeviceQueue(device, family, 0, &queue);
        VkSubmitInfo submit{};
        submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
        submit.commandBufferCount = 1;
        submit.pCommandBuffers = &cmd;
        check(vkQueueSubmit(queue, 1, &submit, VK_NULL_HANDLE));
        check(vkQueueWaitIdle(queue));
        if (!std::equal(pattern.begin(), pattern.end(), host + copy.dstOffset) || host[size] != 0xab)
            throw std::runtime_error("RDRAM round trip or SP boundary failed");
        std::cout << properties.properties.deviceName << " verified " << size
                  << " bytes of imported RDRAM, alignment " << alignment << ", 8-byte copy passed\n";
    }
};
}

int main() {
    try { Test{}.run(); }
    catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
}
