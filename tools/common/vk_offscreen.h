#pragma once

// Vulkan setup for the offscreen GPU tests (gpu_offscreen_test, present_gpu_test): a device on
// the GPU the caller names, an offscreen "swapchain image", and the output modes with their own
// decoder. The colour math here is a second, independent implementation (double, unclamped), so
// the tests do not compare the product code with itself.
//
// It loads the system vulkan-1.dll with LoadLibraryW (no import library). present_gpu_test
// includes this file before src/dllmain.cpp, which has Vulkan types of its own.

#include "pch.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "rework/vk_min.h"

namespace GpuTest
{
    using namespace MinimapVk;

    inline int g_failures = 0;

    inline void Check(bool condition, const char* what)
    {
        std::printf("  [%s] %s\n", condition ? "ok" : "FAIL", what);
        if (!condition)
            ++g_failures;
    }

    // ------------------------------------------------------------------ Vulkan (what vk_min.h does not need)

    constexpr std::size_t kLimitTimestampPeriodOffset = kLimitsOffset + 424;
    constexpr std::uint32_t kFormatFeatureColorAttachmentBlend = 0x100;
    struct VkFormatProperties { std::uint32_t linearTilingFeatures = 0, optimalTilingFeatures = 0, bufferFeatures = 0; };
    struct VkQueryPoolCreateInfo
    {
        std::uint32_t sType = 11;
        const void* pNext = nullptr;
        std::uint32_t flags = 0, queryType = 2, queryCount = 2, pipelineStatistics = 0;   // VK_QUERY_TYPE_TIMESTAMP
    };
    using PFN_GetPhysicalDeviceFormatProperties = void(__fastcall*)(void* physicalDevice, std::uint32_t format, VkFormatProperties* properties);
    using PFN_CreateQueryPool = std::int32_t(__fastcall*)(void* device, const VkQueryPoolCreateInfo* info, const void* allocator, void** pool);
    using PFN_DestroyQueryPool = void(__fastcall*)(void* device, void* pool, const void* allocator);
    using PFN_CmdResetQueryPool = void(__fastcall*)(void* commandBuffer, void* pool, std::uint32_t first, std::uint32_t count);
    using PFN_CmdWriteTimestamp = void(__fastcall*)(void* commandBuffer, std::uint32_t stage, void* pool, std::uint32_t query);
    using PFN_GetQueryPoolResults = std::int32_t(__fastcall*)(void* device, void* pool, std::uint32_t first, std::uint32_t count,
        std::size_t size, void* data, std::uint64_t stride, std::uint32_t flags);

    struct Vk
    {
        HMODULE module = nullptr;
        PFN_GetInstanceProcAddr getInstanceProcAddr = nullptr;
        PFN_GetDeviceProcAddr getDeviceProcAddr = nullptr;
        PFN_CreateInstance createInstance = nullptr;
        PFN_DestroyInstance destroyInstance = nullptr;
        PFN_EnumeratePhysicalDevices enumeratePhysicalDevices = nullptr;
        PFN_GetPhysicalDeviceProperties getPhysicalDeviceProperties = nullptr;
        PFN_GetPhysicalDeviceMemoryProperties getPhysicalDeviceMemoryProperties = nullptr;
        PFN_GetPhysicalDeviceQueueFamilyProperties getQueueFamilyProperties = nullptr;
        PFN_CreateDevice createDevice = nullptr;
        PFN_DestroyDevice destroyDevice = nullptr;
        PFN_GetDeviceQueue getDeviceQueue = nullptr;
        PFN_DeviceWaitIdle deviceWaitIdle = nullptr;
        PFN_CreateRenderPass createRenderPass = nullptr;
        PFN_DestroyRenderPass destroyRenderPass = nullptr;
        PFN_CreateFramebuffer createFramebuffer = nullptr;
        PFN_DestroyFramebuffer destroyFramebuffer = nullptr;
        PFN_CreateCommandPool createCommandPool = nullptr;
        PFN_DestroyCommandPool destroyCommandPool = nullptr;
        PFN_AllocateCommandBuffers allocateCommandBuffers = nullptr;
        PFN_BeginCommandBuffer beginCommandBuffer = nullptr;
        PFN_EndCommandBuffer endCommandBuffer = nullptr;
        PFN_ResetCommandBuffer resetCommandBuffer = nullptr;
        PFN_CmdBeginRenderPass cmdBeginRenderPass = nullptr;
        PFN_CmdEndRenderPass cmdEndRenderPass = nullptr;
        PFN_CmdClearColorImage cmdClearColorImage = nullptr;
        PFN_CmdCopyImageToBuffer cmdCopyImageToBuffer = nullptr;
        PFN_CmdPipelineBarrier cmdPipelineBarrier = nullptr;
        PFN_CreateFence createFence = nullptr;
        PFN_DestroyFence destroyFence = nullptr;
        PFN_ResetFences resetFences = nullptr;
        PFN_WaitForFences waitForFences = nullptr;
        PFN_QueueSubmit queueSubmit = nullptr;
        PFN_CreateImage createImage = nullptr;
        PFN_DestroyImage destroyImage = nullptr;
        PFN_CreateImageView createImageView = nullptr;
        PFN_DestroyImageView destroyImageView = nullptr;
        PFN_GetImageMemoryRequirements getImageMemoryRequirements = nullptr;
        PFN_CreateBuffer createBuffer = nullptr;
        PFN_DestroyBuffer destroyBuffer = nullptr;
        PFN_GetBufferMemoryRequirements getBufferMemoryRequirements = nullptr;
        PFN_AllocateMemory allocateMemory = nullptr;
        PFN_FreeMemory freeMemory = nullptr;
        PFN_BindImageMemory bindImageMemory = nullptr;
        PFN_BindBufferMemory bindBufferMemory = nullptr;
        PFN_MapMemory mapMemory = nullptr;
        PFN_InvalidateMappedMemoryRanges invalidateMappedMemoryRanges = nullptr;
        PFN_GetPhysicalDeviceFormatProperties getFormatProperties = nullptr;
        PFN_CreateQueryPool createQueryPool = nullptr;
        PFN_DestroyQueryPool destroyQueryPool = nullptr;
        PFN_CmdResetQueryPool cmdResetQueryPool = nullptr;
        PFN_CmdWriteTimestamp cmdWriteTimestamp = nullptr;
        PFN_GetQueryPoolResults getQueryPoolResults = nullptr;

        void* instance = nullptr;
        void* physicalDevice = nullptr;
        void* device = nullptr;
        void* queue = nullptr;
        std::uint32_t queueFamily = 0;
        VkPhysicalDeviceMemoryProperties memory{};
        void* commandPool = nullptr;
        void* commandBuffer = nullptr;
        void* fence = nullptr;
        void* timestamps = nullptr;             // 2 queries; null when the queue has no timestamps
        double timestampNs = 0.0;               // per tick
        bool deviceLost = false;
    };

    inline bool VkOk(Vk& vk, std::int32_t result, const char* what)
    {
        if (result == VK_SUCCESS)
            return true;
        std::printf("  Vulkan error %d in %s%s\n", result, what, result == VK_ERROR_DEVICE_LOST ? " (DEVICE LOST)" : "");
        if (result == VK_ERROR_DEVICE_LOST)
            vk.deviceLost = true;
        ++g_failures;
        return false;
    }

    template <typename Fn>
    bool InstanceFn(Vk& vk, Fn& out, const char* name)
    {
        out = reinterpret_cast<Fn>(vk.getInstanceProcAddr(vk.instance, name));
        if (out == nullptr)
            std::printf("  missing instance function %s\n", name);
        return out != nullptr;
    }

    template <typename Fn>
    bool DeviceFn(Vk& vk, Fn& out, const char* name)
    {
        out = reinterpret_cast<Fn>(vk.getDeviceProcAddr(vk.device, name));
        if (out == nullptr)
            std::printf("  missing device function %s\n", name);
        return out != nullptr;
    }

    inline std::uint32_t FindMemoryType(const Vk& vk, std::uint32_t bits, std::uint32_t want)
    {
        for (std::uint32_t i = 0; i < vk.memory.memoryTypeCount; ++i)
            if ((bits & (1u << i)) != 0 && (vk.memory.memoryTypes[i].propertyFlags & want) == want)
                return i;
        return 0xFFFFFFFFu;
    }

    inline bool CreateVulkan(Vk& vk, const std::string& gpuFilter, bool keepLayers)
    {
        if (!keepLayers)
            SetEnvironmentVariableW(L"VK_LOADER_LAYERS_DISABLE", L"~implicit~"); // overlays (Steam, OBS, ...) stay out
        vk.module = LoadLibraryW(L"vulkan-1.dll");
        if (vk.module == nullptr)
        {
            std::printf("  vulkan-1.dll not found\n");
            return false;
        }
        vk.getInstanceProcAddr = reinterpret_cast<PFN_GetInstanceProcAddr>(GetProcAddress(vk.module, "vkGetInstanceProcAddr"));
        if (vk.getInstanceProcAddr == nullptr)
            return false;
        if (!InstanceFn(vk, vk.createInstance, "vkCreateInstance"))
            return false;

        VkApplicationInfo app{};
        app.pApplicationName = "gpu_offscreen_test";
        app.pEngineName = "embervale_minimap";
        VkInstanceCreateInfo instanceInfo{};
        instanceInfo.pApplicationInfo = &app;
        if (!VkOk(vk, vk.createInstance(&instanceInfo, nullptr, &vk.instance), "vkCreateInstance"))
            return false;

        bool ok = InstanceFn(vk, vk.destroyInstance, "vkDestroyInstance") &&
            InstanceFn(vk, vk.enumeratePhysicalDevices, "vkEnumeratePhysicalDevices") &&
            InstanceFn(vk, vk.getPhysicalDeviceProperties, "vkGetPhysicalDeviceProperties") &&
            InstanceFn(vk, vk.getPhysicalDeviceMemoryProperties, "vkGetPhysicalDeviceMemoryProperties") &&
            InstanceFn(vk, vk.getQueueFamilyProperties, "vkGetPhysicalDeviceQueueFamilyProperties") &&
            InstanceFn(vk, vk.getFormatProperties, "vkGetPhysicalDeviceFormatProperties") &&
            InstanceFn(vk, vk.createDevice, "vkCreateDevice") &&
            InstanceFn(vk, vk.getDeviceProcAddr, "vkGetDeviceProcAddr");
        if (!ok)
            return false;

        std::uint32_t count = 0;
        if (!VkOk(vk, vk.enumeratePhysicalDevices(vk.instance, &count, nullptr), "vkEnumeratePhysicalDevices") || count == 0)
            return false;
        std::vector<void*> devices(count);
        if (!VkOk(vk, vk.enumeratePhysicalDevices(vk.instance, &count, devices.data()), "vkEnumeratePhysicalDevices"))
            return false;
        void* byName = nullptr;
        void* discrete = nullptr;
        std::string chosenName;
        for (void* pd : devices)
        {
            alignas(8) std::uint8_t props[kPhysicalDevicePropertiesSize] = {};
            vk.getPhysicalDeviceProperties(pd, props);
            const auto* head = reinterpret_cast<const VkPhysicalDevicePropertiesHead*>(props);
            std::uint32_t maxPush = 0;
            std::memcpy(&maxPush, props + kLimitMaxPushConstantsSizeOffset, 4);
            std::printf("  gpu: %s (type %u, api %u.%u.%u, maxPushConstants %u)\n", head->deviceName, head->deviceType,
                head->apiVersion >> 22, (head->apiVersion >> 12) & 0x3FF, head->apiVersion & 0xFFF, maxPush);
            if (discrete == nullptr && head->deviceType == 2)   // VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU
                discrete = pd;
            if (byName == nullptr && !gpuFilter.empty() && std::strstr(head->deviceName, gpuFilter.c_str()) != nullptr)
                byName = pd;
        }
        // Without --gpu: the first discrete GPU, else the first GPU. With --gpu, never another GPU
        // than the one asked for (on a machine with two GPUs the game may be running on the other).
        if (gpuFilter.empty())
            byName = discrete != nullptr ? discrete : devices[0];
        if (byName == nullptr)
        {
            std::printf("  no GPU matches \"%s\"\n", gpuFilter.c_str());
            return false;
        }
        vk.physicalDevice = byName;
        {
            alignas(8) std::uint8_t props[kPhysicalDevicePropertiesSize] = {};
            vk.getPhysicalDeviceProperties(vk.physicalDevice, props);
            chosenName = reinterpret_cast<const VkPhysicalDevicePropertiesHead*>(props)->deviceName;
            float period = 0.0f;
            std::memcpy(&period, props + kLimitTimestampPeriodOffset, 4);
            vk.timestampNs = period;
        }
        std::printf("  using: %s\n", chosenName.c_str());
        vk.getPhysicalDeviceMemoryProperties(vk.physicalDevice, &vk.memory);

        std::uint32_t familyCount = 0;
        vk.getQueueFamilyProperties(vk.physicalDevice, &familyCount, nullptr);
        std::vector<VkQueueFamilyProperties> families(familyCount);
        vk.getQueueFamilyProperties(vk.physicalDevice, &familyCount, families.data());
        bool haveFamily = false;
        for (std::uint32_t i = 0; i < familyCount; ++i)
            if ((families[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) != 0 && families[i].queueCount > 0)
            {
                vk.queueFamily = i;
                haveFamily = true;
                break;
            }
        if (!haveFamily)
        {
            std::printf("  no graphics queue family\n");
            return false;
        }

        const float priority = 1.0f;
        VkDeviceQueueCreateInfo queueInfo{};
        queueInfo.queueFamilyIndex = vk.queueFamily;
        queueInfo.pQueuePriorities = &priority;
        VkDeviceCreateInfo deviceInfo{};
        deviceInfo.queueCreateInfoCount = 1;
        deviceInfo.pQueueCreateInfos = &queueInfo;
        if (!VkOk(vk, vk.createDevice(vk.physicalDevice, &deviceInfo, nullptr, &vk.device), "vkCreateDevice"))
            return false;

        ok = DeviceFn(vk, vk.destroyDevice, "vkDestroyDevice") && DeviceFn(vk, vk.getDeviceQueue, "vkGetDeviceQueue") &&
            DeviceFn(vk, vk.deviceWaitIdle, "vkDeviceWaitIdle") && DeviceFn(vk, vk.createRenderPass, "vkCreateRenderPass") &&
            DeviceFn(vk, vk.destroyRenderPass, "vkDestroyRenderPass") && DeviceFn(vk, vk.createFramebuffer, "vkCreateFramebuffer") &&
            DeviceFn(vk, vk.destroyFramebuffer, "vkDestroyFramebuffer") && DeviceFn(vk, vk.createCommandPool, "vkCreateCommandPool") &&
            DeviceFn(vk, vk.destroyCommandPool, "vkDestroyCommandPool") && DeviceFn(vk, vk.allocateCommandBuffers, "vkAllocateCommandBuffers") &&
            DeviceFn(vk, vk.beginCommandBuffer, "vkBeginCommandBuffer") && DeviceFn(vk, vk.endCommandBuffer, "vkEndCommandBuffer") &&
            DeviceFn(vk, vk.resetCommandBuffer, "vkResetCommandBuffer") && DeviceFn(vk, vk.cmdBeginRenderPass, "vkCmdBeginRenderPass") &&
            DeviceFn(vk, vk.cmdEndRenderPass, "vkCmdEndRenderPass") && DeviceFn(vk, vk.cmdClearColorImage, "vkCmdClearColorImage") &&
            DeviceFn(vk, vk.cmdCopyImageToBuffer, "vkCmdCopyImageToBuffer") && DeviceFn(vk, vk.cmdPipelineBarrier, "vkCmdPipelineBarrier") &&
            DeviceFn(vk, vk.createFence, "vkCreateFence") && DeviceFn(vk, vk.destroyFence, "vkDestroyFence") &&
            DeviceFn(vk, vk.resetFences, "vkResetFences") && DeviceFn(vk, vk.waitForFences, "vkWaitForFences") &&
            DeviceFn(vk, vk.queueSubmit, "vkQueueSubmit") && DeviceFn(vk, vk.createImage, "vkCreateImage") &&
            DeviceFn(vk, vk.destroyImage, "vkDestroyImage") && DeviceFn(vk, vk.createImageView, "vkCreateImageView") &&
            DeviceFn(vk, vk.destroyImageView, "vkDestroyImageView") && DeviceFn(vk, vk.getImageMemoryRequirements, "vkGetImageMemoryRequirements") &&
            DeviceFn(vk, vk.createBuffer, "vkCreateBuffer") && DeviceFn(vk, vk.destroyBuffer, "vkDestroyBuffer") &&
            DeviceFn(vk, vk.getBufferMemoryRequirements, "vkGetBufferMemoryRequirements") && DeviceFn(vk, vk.allocateMemory, "vkAllocateMemory") &&
            DeviceFn(vk, vk.freeMemory, "vkFreeMemory") && DeviceFn(vk, vk.bindImageMemory, "vkBindImageMemory") &&
            DeviceFn(vk, vk.bindBufferMemory, "vkBindBufferMemory") && DeviceFn(vk, vk.mapMemory, "vkMapMemory") &&
            DeviceFn(vk, vk.invalidateMappedMemoryRanges, "vkInvalidateMappedMemoryRanges") &&
            DeviceFn(vk, vk.createQueryPool, "vkCreateQueryPool") && DeviceFn(vk, vk.destroyQueryPool, "vkDestroyQueryPool") &&
            DeviceFn(vk, vk.cmdResetQueryPool, "vkCmdResetQueryPool") && DeviceFn(vk, vk.cmdWriteTimestamp, "vkCmdWriteTimestamp") &&
            DeviceFn(vk, vk.getQueryPoolResults, "vkGetQueryPoolResults");
        if (!ok)
            return false;
        if (families[vk.queueFamily].timestampValidBits >= 32 && vk.timestampNs > 0.0)
        {
            VkQueryPoolCreateInfo queryInfo{};
            if (!VkOk(vk, vk.createQueryPool(vk.device, &queryInfo, nullptr, &vk.timestamps), "vkCreateQueryPool"))
                return false;
        }
        vk.getDeviceQueue(vk.device, vk.queueFamily, 0, &vk.queue);

        VkCommandPoolCreateInfo poolInfo{};
        poolInfo.queueFamilyIndex = vk.queueFamily;
        if (!VkOk(vk, vk.createCommandPool(vk.device, &poolInfo, nullptr, &vk.commandPool), "vkCreateCommandPool"))
            return false;
        VkCommandBufferAllocateInfo cbInfo{};
        cbInfo.commandPool = vk.commandPool;
        cbInfo.commandBufferCount = 1;
        if (!VkOk(vk, vk.allocateCommandBuffers(vk.device, &cbInfo, &vk.commandBuffer), "vkAllocateCommandBuffers"))
            return false;
        VkFenceCreateInfo fenceInfo{};
        return VkOk(vk, vk.createFence(vk.device, &fenceInfo, nullptr, &vk.fence), "vkCreateFence");
    }

    inline void DestroyVulkan(Vk& vk)
    {
        if (vk.device != nullptr)
        {
            vk.deviceWaitIdle(vk.device);
            if (vk.timestamps != nullptr) vk.destroyQueryPool(vk.device, vk.timestamps, nullptr);
            if (vk.fence != nullptr) vk.destroyFence(vk.device, vk.fence, nullptr);
            if (vk.commandPool != nullptr) vk.destroyCommandPool(vk.device, vk.commandPool, nullptr);
            vk.destroyDevice(vk.device, nullptr);
        }
        if (vk.instance != nullptr && vk.destroyInstance != nullptr)
            vk.destroyInstance(vk.instance, nullptr);
        if (vk.module != nullptr)
            FreeLibrary(vk.module);
        vk = Vk{};
    }

    // Offscreen "swapchain image" plus the integration-equivalent render pass and framebuffer.
    struct Target
    {
        std::uint32_t width = 0, height = 0;
        void* image = nullptr;
        void* imageMemory = nullptr;
        void* view = nullptr;
        void* renderPass = nullptr;
        void* framebuffer = nullptr;
        void* readback = nullptr;
        void* readbackMemory = nullptr;
        void* mapped = nullptr;
    };

    inline bool CreateTarget(Vk& vk, Target& t, std::uint32_t width, std::uint32_t height, std::uint32_t format = VK_FORMAT_R8G8B8A8_UNORM)
    {
        t = Target{};
        t.width = width;
        t.height = height;
        VkImageCreateInfo imageInfo{};
        imageInfo.format = format;
        imageInfo.extent.width = width;
        imageInfo.extent.height = height;
        imageInfo.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        if (!VkOk(vk, vk.createImage(vk.device, &imageInfo, nullptr, &t.image), "vkCreateImage(target)"))
            return false;
        VkMemoryRequirements req{};
        vk.getImageMemoryRequirements(vk.device, t.image, &req);
        VkMemoryAllocateInfo alloc{};
        alloc.allocationSize = req.size;
        alloc.memoryTypeIndex = FindMemoryType(vk, req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        if (alloc.memoryTypeIndex == 0xFFFFFFFFu)
            alloc.memoryTypeIndex = FindMemoryType(vk, req.memoryTypeBits, 0);
        if (!VkOk(vk, vk.allocateMemory(vk.device, &alloc, nullptr, &t.imageMemory), "vkAllocateMemory(target)") ||
            !VkOk(vk, vk.bindImageMemory(vk.device, t.image, t.imageMemory, 0), "vkBindImageMemory(target)"))
            return false;
        VkImageViewCreateInfo viewInfo{};
        viewInfo.image = t.image;
        viewInfo.format = format;
        if (!VkOk(vk, vk.createImageView(vk.device, &viewInfo, nullptr, &t.view), "vkCreateImageView(target)"))
            return false;

        // exactly like integration: 1 colour attachment, LOAD/STORE, PRESENT_SRC in and out, no dependencies
        VkAttachmentDescription attachment{};
        attachment.format = format;
        VkAttachmentReference reference{};
        VkSubpassDescription subpass{};
        subpass.colorAttachmentCount = 1;
        subpass.pColorAttachments = &reference;
        VkRenderPassCreateInfo passInfo{};
        passInfo.attachmentCount = 1;
        passInfo.pAttachments = &attachment;
        passInfo.subpassCount = 1;
        passInfo.pSubpasses = &subpass;
        if (!VkOk(vk, vk.createRenderPass(vk.device, &passInfo, nullptr, &t.renderPass), "vkCreateRenderPass"))
            return false;
        VkFramebufferCreateInfo fbInfo{};
        fbInfo.renderPass = t.renderPass;
        fbInfo.attachmentCount = 1;
        fbInfo.pAttachments = &t.view;
        fbInfo.width = width;
        fbInfo.height = height;
        if (!VkOk(vk, vk.createFramebuffer(vk.device, &fbInfo, nullptr, &t.framebuffer), "vkCreateFramebuffer"))
            return false;

        VkBufferCreateInfo bufferInfo{};
        bufferInfo.size = static_cast<std::uint64_t>(width) * height * 4u;
        bufferInfo.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        if (!VkOk(vk, vk.createBuffer(vk.device, &bufferInfo, nullptr, &t.readback), "vkCreateBuffer(readback)"))
            return false;
        vk.getBufferMemoryRequirements(vk.device, t.readback, &req);
        alloc.allocationSize = req.size;
        alloc.memoryTypeIndex = FindMemoryType(vk, req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        if (alloc.memoryTypeIndex == 0xFFFFFFFFu)
        {
            std::printf("  no host-visible coherent memory for readback\n");
            return false;
        }
        return VkOk(vk, vk.allocateMemory(vk.device, &alloc, nullptr, &t.readbackMemory), "vkAllocateMemory(readback)") &&
            VkOk(vk, vk.bindBufferMemory(vk.device, t.readback, t.readbackMemory, 0), "vkBindBufferMemory(readback)") &&
            VkOk(vk, vk.mapMemory(vk.device, t.readbackMemory, 0, req.size, 0, &t.mapped), "vkMapMemory(readback)");
    }

    inline void DestroyTarget(Vk& vk, Target& t)
    {
        if (vk.device == nullptr)
            return;
        vk.deviceWaitIdle(vk.device);
        if (t.framebuffer) vk.destroyFramebuffer(vk.device, t.framebuffer, nullptr);
        if (t.renderPass) vk.destroyRenderPass(vk.device, t.renderPass, nullptr);
        if (t.view) vk.destroyImageView(vk.device, t.view, nullptr);
        if (t.image) vk.destroyImage(vk.device, t.image, nullptr);
        if (t.imageMemory) vk.freeMemory(vk.device, t.imageMemory, nullptr);
        if (t.readback) vk.destroyBuffer(vk.device, t.readback, nullptr);
        if (t.readbackMemory) vk.freeMemory(vk.device, t.readbackMemory, nullptr);
        t = Target{};
    }

    // Mimics the game: the swapchain image holds a finished frame in PRESENT_SRC.
    inline void RecordClear(Vk& vk, const Target& t, const VkClearColorValue& clear)
    {
        VkImageMemoryBarrier toClear{};
        toClear.image = t.image;
        toClear.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        toClear.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        toClear.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        vk.cmdPipelineBarrier(vk.commandBuffer, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &toClear);
        VkImageSubresourceRange range{};
        vk.cmdClearColorImage(vk.commandBuffer, t.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &clear, 1, &range);
        VkImageMemoryBarrier toPresent{};
        toPresent.image = t.image;
        toPresent.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        toPresent.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
        toPresent.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        toPresent.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
        vk.cmdPipelineBarrier(vk.commandBuffer, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, 0, 0, nullptr, 0, nullptr, 1, &toPresent);
    }

    // PRESENT_SRC image to t.mapped.
    inline void RecordReadback(Vk& vk, const Target& t)
    {
        VkImageMemoryBarrier toRead{};
        toRead.image = t.image;
        toRead.oldLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
        toRead.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        toRead.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
        toRead.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
        vk.cmdPipelineBarrier(vk.commandBuffer, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &toRead);
        VkBufferImageCopy copy{};
        copy.imageExtent.width = t.width;
        copy.imageExtent.height = t.height;
        vk.cmdCopyImageToBuffer(vk.commandBuffer, t.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, t.readback, 1, &copy);
        VkBufferMemoryBarrier toHost{};
        toHost.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        toHost.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
        toHost.buffer = t.readback;
        vk.cmdPipelineBarrier(vk.commandBuffer, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 0, nullptr, 1, &toHost, 0, nullptr);
    }

    inline bool BeginCommands(Vk& vk)
    {
        VkCommandBufferBeginInfo begin{};
        return VkOk(vk, vk.resetCommandBuffer(vk.commandBuffer, 0), "vkResetCommandBuffer") &&
            VkOk(vk, vk.beginCommandBuffer(vk.commandBuffer, &begin), "vkBeginCommandBuffer");
    }

    inline bool SubmitAndWait(Vk& vk, const void* waitSemaphore = nullptr)
    {
        const std::uint32_t waitStage = VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        VkSubmitInfo submit{};
        submit.commandBufferCount = 1;
        submit.pCommandBuffers = &vk.commandBuffer;
        if (waitSemaphore != nullptr)
        {
            submit.waitSemaphoreCount = 1;
            submit.pWaitSemaphores = const_cast<void* const*>(&waitSemaphore);
            submit.pWaitDstStageMask = &waitStage;
        }
        return VkOk(vk, vk.resetFences(vk.device, 1, &vk.fence), "vkResetFences") &&
            VkOk(vk, vk.queueSubmit(vk.queue, 1, &submit, vk.fence), "vkQueueSubmit") &&
            VkOk(vk, vk.waitForFences(vk.device, 1, &vk.fence, 1, 10ull * 1000 * 1000 * 1000), "vkWaitForFences");
    }

    // Around the render pass: WriteTimestamp(0) before, (1) after; milliseconds once the fence has signaled.
    inline void WriteTimestamp(Vk& vk, std::uint32_t query)
    {
        if (vk.timestamps == nullptr)
            return;
        if (query == 0)
            vk.cmdResetQueryPool(vk.commandBuffer, vk.timestamps, 0, 2);
        vk.cmdWriteTimestamp(vk.commandBuffer, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, vk.timestamps, query);
    }

    inline double TimestampMs(Vk& vk)
    {
        std::uint64_t ticks[2] = {};
        if (vk.timestamps == nullptr ||
            vk.getQueryPoolResults(vk.device, vk.timestamps, 0, 2, sizeof(ticks), ticks, 8, 1) != VK_SUCCESS)   // 64 bit
            return -1.0;
        return static_cast<double>((ticks[1] - ticks[0]) & 0xFFFFFFFFull) * vk.timestampNs / 1e6;
    }

    // ------------------------------------------------------------------ output modes

    struct OutputMode
    {
        const char* name;
        std::uint32_t format;
        bool hdr10;                             // else the sRGB color space
    };

    constexpr OutputMode kOutputModes[] = {
        { "rgba8", VK_FORMAT_R8G8B8A8_UNORM, false },
        { "bgra8", VK_FORMAT_B8G8R8A8_UNORM, false },
        { "rgba8-srgb", VK_FORMAT_R8G8B8A8_SRGB, false },
        { "bgra8-srgb", VK_FORMAT_B8G8R8A8_SRGB, false },
        { "a2b10", VK_FORMAT_A2B10G10R10_UNORM_PACK32, false },
        { "a2r10", VK_FORMAT_A2R10G10B10_UNORM_PACK32, false },
        { "a2b10-hdr", VK_FORMAT_A2B10G10R10_UNORM_PACK32, true },
        { "a2r10-hdr", VK_FORMAT_A2R10G10B10_UNORM_PACK32, true },
    };

    inline bool IsSrgbFormat(std::uint32_t format) { return format == VK_FORMAT_R8G8B8A8_SRGB || format == VK_FORMAT_B8G8R8A8_SRGB; }

    inline bool FormatUsable(Vk& vk, std::uint32_t format)
    {
        VkFormatProperties properties;
        vk.getFormatProperties(vk.physicalDevice, format, &properties);
        return (properties.optimalTilingFeatures & kFormatFeatureColorAttachmentBlend) != 0;
    }

    inline double SrgbEotf(double c) { return c <= 0.04045 ? c / 12.92 : std::pow((c + 0.055) / 1.055, 2.4); }
    inline double SrgbOetf(double l) { return l <= 0.0031308 ? 12.92 * l : 1.055 * std::pow(l, 1.0 / 2.4) - 0.055; }
    constexpr double kPqM1 = 2610.0 / 16384.0, kPqM2 = 2523.0 / 4096.0 * 128.0;
    constexpr double kPqC1 = 3424.0 / 4096.0, kPqC2 = 2413.0 / 4096.0 * 32.0, kPqC3 = 2392.0 / 4096.0 * 32.0;
    inline double PqFromNits(double nits)
    {
        const double p = std::pow((std::max)(nits, 0.0) / 10000.0, kPqM1);
        return std::pow((kPqC1 + kPqC2 * p) / (1.0 + kPqC3 * p), kPqM2);
    }
    inline double NitsFromPq(double code)
    {
        const double p = std::pow(code, 1.0 / kPqM2);
        return 10000.0 * std::pow((std::max)(p - kPqC1, 0.0) / (kPqC2 - kPqC3 * p), 1.0 / kPqM1);
    }
    // ITU-R BT.2087: BT.709 to BT.2020, and its inverse.
    constexpr double kTo2020[3][3] = { { 0.6274039, 0.3292830, 0.0433131 }, { 0.0690973, 0.9195404, 0.0113623 }, { 0.0163914, 0.0880133, 0.8955953 } };
    constexpr double kFrom2020[3][3] = { { 1.6604910, -0.5876411, -0.0728499 }, { -0.1245505, 1.1328999, -0.0083494 }, { -0.0181508, -0.1005789, 1.1187297 } };

    // What the game leaves in the swapchain for this sRGB colour (above 1: brighter than white, HDR10 only).
    inline VkClearColorValue ClearValue(const OutputMode& mode, const float srgb[3], double white)
    {
        VkClearColorValue clear{};
        clear.float32[3] = 1.0f;
        for (int i = 0; i < 3; ++i)
        {
            if (mode.hdr10)
                clear.float32[i] = static_cast<float>(PqFromNits(white * (kTo2020[i][0] * SrgbEotf(srgb[0]) +
                    kTo2020[i][1] * SrgbEotf(srgb[1]) + kTo2020[i][2] * SrgbEotf(srgb[2]))));
            else
                clear.float32[i] = !IsSrgbFormat(mode.format) ? srgb[i] :
                    srgb[i] <= 0.04045f ? srgb[i] / 12.92f : std::pow((srgb[i] + 0.055f) / 1.055f, 2.4f);
        }
        return clear;
    }

    struct DecodedImage
    {
        std::vector<float> rgb;                 // 3 per pixel: sRGB 0..255, for HDR10 relative to white and unclamped
        std::vector<std::uint8_t> rgb8;         // rounded and clamped (for HDR10 this is the tone-mapped preview)
        bool opaque = true;                     // every alpha is the cleared 1.0
        double maxNits = 0.0;                   // HDR10 only: the highest BT.2020 channel
        std::uint64_t hash = 14695981039346656037ull;   // FNV-1a of the raw pixels
    };

    inline DecodedImage Decode(const OutputMode& mode, const void* data, std::size_t pixels, double white)
    {
        DecodedImage out;
        out.rgb.resize(pixels * 3);
        out.rgb8.resize(pixels * 3);
        double nits[1024] = {};
        if (mode.hdr10)
            for (int i = 0; i < 1024; ++i)
                nits[i] = NitsFromPq(i / 1023.0);
        const bool tenBit = mode.format == VK_FORMAT_A2B10G10R10_UNORM_PACK32 || mode.format == VK_FORMAT_A2R10G10B10_UNORM_PACK32;
        const bool swapRb = mode.format == VK_FORMAT_A2R10G10B10_UNORM_PACK32 || mode.format == VK_FORMAT_B8G8R8A8_UNORM ||
            mode.format == VK_FORMAT_B8G8R8A8_SRGB;
        const std::uint32_t* source = static_cast<const std::uint32_t*>(data);
        for (std::size_t i = 0; i < pixels; ++i)
        {
            const std::uint32_t p = source[i];
            out.hash = (out.hash ^ p) * 1099511628211ull;
            std::uint32_t c[3];
            for (int k = 0; k < 3; ++k)
                c[k] = tenBit ? (p >> (10 * k)) & 1023u : (p >> (8 * k)) & 255u;
            if (swapRb)
                std::swap(c[0], c[2]);
            out.opaque &= tenBit ? (p >> 30) == 3u : (p >> 24) == 255u;
            double v[3];
            if (mode.hdr10)
            {
                for (int k = 0; k < 3; ++k)
                {
                    out.maxNits = (std::max)(out.maxNits, nits[c[k]]);
                    v[k] = 255.0 * SrgbOetf((kFrom2020[k][0] * nits[c[0]] + kFrom2020[k][1] * nits[c[1]] + kFrom2020[k][2] * nits[c[2]]) / white);
                }
            }
            else
                for (int k = 0; k < 3; ++k)
                    v[k] = tenBit ? c[k] * 255.0 / 1023.0 : c[k];
            for (int k = 0; k < 3; ++k)
            {
                out.rgb[i * 3 + k] = static_cast<float>(v[k]);
                out.rgb8[i * 3 + k] = static_cast<std::uint8_t>(std::lround((std::min)((std::max)(v[k], 0.0), 255.0)));
            }
        }
        return out;
    }

    // Largest channel difference per pixel, in sRGB8 steps, over the pixels the overlay changed.
    struct ImageError
    {
        std::size_t pixels = 0;
        double mean = 0.0, p99 = 0.0, worst = 0.0, over8 = 0.0, over24 = 0.0;    // shares in percent
    };

    inline ImageError CompareImages(const std::vector<float>& expected, const std::vector<float>& actual, const std::vector<std::uint8_t>& drawn)
    {
        std::vector<float> errors;
        for (std::size_t i = 0; i < drawn.size(); ++i)
            if (drawn[i] != 0)
                errors.push_back((std::max)({ std::fabs(expected[i * 3] - actual[i * 3]), std::fabs(expected[i * 3 + 1] - actual[i * 3 + 1]),
                    std::fabs(expected[i * 3 + 2] - actual[i * 3 + 2]) }));
        ImageError e;
        e.pixels = errors.size();
        if (errors.empty())
            return e;
        std::sort(errors.begin(), errors.end());
        for (float v : errors)
        {
            e.mean += v;
            e.over8 += v > 8.0f ? 1 : 0;
            e.over24 += v > 24.0f ? 1 : 0;
        }
        const double n = static_cast<double>(errors.size());
        e.mean /= n;
        e.over8 *= 100.0 / n;
        e.over24 *= 100.0 / n;
        e.p99 = errors[static_cast<std::size_t>(0.99 * (n - 1))];
        e.worst = errors.back();
        return e;
    }

    inline void PrintError(const char* label, const ImageError& e)
    {
        std::printf("  %s: mean %.2f, p99 %.1f, worst %.1f, over 8: %.2f %%, over 24: %.3f %% of %zu px\n",
            label, e.mean, e.p99, e.worst, e.over8, e.over24, e.pixels);
    }
}
