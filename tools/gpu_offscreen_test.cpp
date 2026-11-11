// Offscreen Vulkan test for the Pergament renderer (docs/pergament-rework.md, section 8.8).
// Creates its own instance/device on the real GPU, renders the minimap into an offscreen
// image through exactly the call order integration uses, and writes PNGs. With --reference
// it compares against the CPU mockup (mean abs diff <= 8, >= 90 % of pixels within 16).
//
// Build (developer prompt, repo root):
//   cl /nologo /O2 /EHsc /W4 /std:c++17 /I src /I tools tools\gpu_offscreen_test.cpp src\rework\gpu_minimap.cpp
//      [src\rework\map_layers.cpp] /Fe:build\tools\gpu_offscreen_test.exe
// map_layers.cpp is picked up automatically (EMSHRD02/EMHGT001 through MinimapLayers) when
// src\rework\map_layers.h exists; otherwise the test parses those files itself.
//
// The pins and altar-zone cases (docs/pins-altars.md 2.5) go to --pins-outdir (default
// <outdir>\pins_altars); --no-extra skips them with the other extra cases.
//
// It loads the system vulkan-1.dll with LoadLibraryW (no import library). Only this process's
// Vulkan objects are touched; the game is never opened.

#include "pch.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <limits>
#include <regex>
#include <string>
#include <vector>

#include "common/png_write.h"
#include "rework/gpu_minimap.h"
#include "rework/map_coords.h"

#if __has_include("rework/map_layers.h")
#include "rework/map_layers.h"
#define GPU_TEST_HAVE_MAP_LAYERS 1
#endif

using namespace MinimapVk;

namespace
{
    // ------------------------------------------------------------------ small utilities

    int g_failures = 0;

    void TestLog(const char* message) { std::printf("  log: %s\n", message); }

    bool ReadFileBytes(const std::string& path, std::vector<std::uint8_t>& out)
    {
        std::ifstream file(path, std::ios::binary | std::ios::ate);
        if (!file)
            return false;
        const std::streamoff size = file.tellg();
        if (size < 0)
            return false;
        out.resize(static_cast<std::size_t>(size));
        file.seekg(0);
        return size == 0 || static_cast<bool>(file.read(reinterpret_cast<char*>(out.data()), size));
    }

    std::wstring Widen(const std::string& s) { return std::wstring(s.begin(), s.end()); }

    void Check(bool condition, const char* what)
    {
        std::printf("  [%s] %s\n", condition ? "ok" : "FAIL", what);
        if (!condition)
            ++g_failures;
    }

    // ------------------------------------------------------------------ input data

    struct Inputs
    {
        std::vector<std::uint8_t> map;            // 1280^2 RGBA
        std::uint32_t mapSize = 0;
        std::vector<std::uint8_t> fog;            // 1280^2
        std::vector<std::uint8_t> shroudLevel;    // 1280^2
        std::vector<std::uint8_t> shroudLevel2560;// 2560^2 (for FindDeadlyDemo; upsampled when only 1280 exists)
        std::vector<std::uint16_t> height;        // 1280^2
        std::uint16_t heightMin = 0, heightMax = 0;
        std::vector<std::vector<std::uint8_t>> iconPixels;
        std::vector<MinimapGpu::IconInput> icons;
        std::vector<std::uint8_t> arrow;          // 512^2
        std::vector<MinimapGpu::MarkerInput> markers;
    };

    bool LoadIcons(const std::string& path, Inputs& in)
    {
        std::vector<std::uint8_t> b;
        if (!ReadFileBytes(path, b) || b.size() < 12 || std::memcmp(b.data(), "EMICO001", 8) != 0)
            return false;
        std::uint32_t count = 0;
        std::memcpy(&count, b.data() + 8, 4);
        std::size_t p = 12;
        in.iconPixels.clear();
        std::vector<std::uint32_t> keys, sizes;
        for (std::uint32_t i = 0; i < count; ++i)
        {
            if (p + 12 > b.size())
                return false;
            std::uint32_t key, w, h;
            std::memcpy(&key, b.data() + p, 4);
            std::memcpy(&w, b.data() + p + 4, 4);
            std::memcpy(&h, b.data() + p + 8, 4);
            p += 12;
            const std::size_t bytes = static_cast<std::size_t>(w) * h * 4u;
            if (w == 0 || h == 0 || w > 64 || h > 64 || p + bytes > b.size())
                return false;
            in.iconPixels.emplace_back(b.begin() + p, b.begin() + p + bytes);
            keys.push_back(key);
            sizes.push_back(w | (h << 16));
            p += bytes;
        }
        in.icons.clear();
        for (std::size_t i = 0; i < in.iconPixels.size(); ++i)
        {
            MinimapGpu::IconInput icon;
            icon.key = keys[i];
            icon.width = sizes[i] & 0xFFFF;
            icon.height = sizes[i] >> 16;
            icon.rgba = in.iconPixels[i].data();
            in.icons.push_back(icon);
        }
        return p == b.size();
    }

    std::uint8_t ModeOf(const std::uint8_t* values, int count)
    {
        int hist[16] = {};
        for (int i = 0; i < count; ++i)
            ++hist[values[i] & 15];
        int best = 0;
        for (int v = 1; v < 16; ++v)
            if (hist[v] >= hist[best])                  // ties go to the higher level
                best = v;
        return static_cast<std::uint8_t>(best);
    }

    bool LoadShroud(const std::string& path, Inputs& in, std::string& error)
    {
        std::vector<std::uint8_t> b;
        if (!ReadFileBytes(path, b) || b.size() < 32)
        {
            error = "cannot read " + path;
            return false;
        }
        const std::size_t n1 = 1280, n2 = 2560;
        if (std::memcmp(b.data(), "EMSHRD01", 8) == 0)
        {
            // 20-byte header, 2560^2 bytes, level = byte >> 4
            if (b.size() != 20 + n2 * n2)
            {
                error = "EMSHRD01 size mismatch";
                return false;
            }
            in.shroudLevel2560.resize(n2 * n2);
            for (std::size_t i = 0; i < n2 * n2; ++i)
                in.shroudLevel2560[i] = b[20 + i] >> 4;
            in.shroudLevel.resize(n1 * n1);
            for (std::size_t y = 0; y < n1; ++y)
                for (std::size_t x = 0; x < n1; ++x)
                {
                    const std::uint8_t q[4] = {
                        in.shroudLevel2560[(y * 2) * n2 + x * 2], in.shroudLevel2560[(y * 2) * n2 + x * 2 + 1],
                        in.shroudLevel2560[(y * 2 + 1) * n2 + x * 2], in.shroudLevel2560[(y * 2 + 1) * n2 + x * 2 + 1] };
                    in.shroudLevel[y * n1 + x] = ModeOf(q, 4);
                }
            return true;
        }
        if (std::memcmp(b.data(), "EMSHRD02", 8) == 0)
        {
#ifdef GPU_TEST_HAVE_MAP_LAYERS
            MinimapLayers::ShroudLayer layer;
            if (!MinimapLayers::LoadShroudLayer(path, layer, error))
                return false;
            if (layer.size != n1)
            {
                error = "EMSHRD02 size is not 1280";
                return false;
            }
            in.shroudLevel = layer.level;
#else
            std::uint32_t w = 0, h = 0, planes = 0;
            std::memcpy(&w, b.data() + 8, 4);
            std::memcpy(&h, b.data() + 12, 4);
            std::memcpy(&planes, b.data() + 20, 4);
            if (w != n1 || h != n1 || planes < 1 || b.size() < 32 + n1 * n1 * planes)
            {
                error = "EMSHRD02 header mismatch";
                return false;
            }
            in.shroudLevel.assign(b.begin() + 32, b.begin() + 32 + n1 * n1);
#endif
            in.shroudLevel2560.resize(n2 * n2);
            for (std::size_t y = 0; y < n2; ++y)
                for (std::size_t x = 0; x < n2; ++x)
                    in.shroudLevel2560[y * n2 + x] = in.shroudLevel[(y / 2) * n1 + x / 2];
            return true;
        }
        error = "unknown shroud format (expected EMSHRD01 or EMSHRD02)";
        return false;
    }

    bool LoadHeight(const std::string& path, Inputs& in, std::string& error)
    {
        std::vector<std::uint8_t> b;
        if (!ReadFileBytes(path, b))
        {
            error = "cannot read " + path;
            return false;
        }
        const std::size_t n = 1280;
        if (b.size() >= 8 && std::memcmp(b.data(), "EMHGT001", 8) == 0)
        {
#ifdef GPU_TEST_HAVE_MAP_LAYERS
            MinimapLayers::HeightLayer layer;
            if (!MinimapLayers::LoadHeightLayer(path, layer, error))
                return false;
            if (layer.size != n)
            {
                error = "EMHGT001 size is not 1280";
                return false;
            }
            in.height = layer.values;
            in.heightMin = layer.minValue;
            in.heightMax = layer.maxValue;
            return true;
#else
            if (b.size() != 32 + n * n * 2)
            {
                error = "EMHGT001 size mismatch";
                return false;
            }
            in.height.resize(n * n);
            std::memcpy(in.height.data(), b.data() + 32, n * n * 2);
#endif
        }
        else if (b.size() == n * n * 2)
        {
            in.height.resize(n * n);
            std::memcpy(in.height.data(), b.data(), n * n * 2);
        }
        else
        {
            error = "height file is neither EMHGT001 nor headerless 1280^2 u16";
            return false;
        }
        in.heightMin = 0xFFFF;
        in.heightMax = 0;
        for (std::uint16_t v : in.height)
        {
            in.heightMin = (std::min)(in.heightMin, v);
            in.heightMax = (std::max)(in.heightMax, v);
        }
        return true;
    }

    bool LoadMarkers(const std::string& path, Inputs& in)
    {
        std::ifstream file(path);
        if (!file)
            return false;
        const std::regex re(R"(pos=\(\s*(-?\d+),(\d+),\s*(-?\d+),(\d+),\s*(-?\d+),(\d+)\)\s+key=0x([0-9A-F]{8})\s+vis=(\d))");
        std::string line;
        while (std::getline(file, line))
        {
            std::smatch m;
            if (!std::regex_search(line, m, re))
                continue;
            const auto number = [&](int group)
            {
                return std::stof(m[group].str() + "." + m[group + 1].str());
            };
            MinimapGpu::MarkerInput marker;
            marker.x = number(1);
            marker.z = number(5);
            marker.key = static_cast<std::uint32_t>(std::stoul(m[7].str(), nullptr, 16));
            marker.visibility = static_cast<std::uint8_t>(std::stoi(m[8].str()));
            marker.kind = line.rfind("list3BEA50", 0) == 0 ? MinimapGpu::MarkerKind::HintArea : MinimapGpu::MarkerKind::MapMarker;
            in.markers.push_back(marker);
        }
        return !in.markers.empty();
    }

    // render.cs BoxBlur (clamped sliding window) for FindDeadlyDemo.
    void BoxBlur(std::vector<float>& a, int n, int radius, int passes)
    {
        std::vector<float> b(a.size());
        const auto cl = [n](int v) { return v < 0 ? 0 : (v > n - 1 ? n - 1 : v); };
        for (int p = 0; p < passes; ++p)
        {
            for (int y = 0; y < n; ++y)
            {
                float s = 0;
                const std::size_t row = static_cast<std::size_t>(y) * n;
                for (int x = -radius; x <= radius; ++x) s += a[row + cl(x)];
                for (int x = 0; x < n; ++x) { b[row + x] = s / (2 * radius + 1); s += a[row + cl(x + radius + 1)] - a[row + cl(x - radius)]; }
            }
            for (int x = 0; x < n; ++x)
            {
                float s = 0;
                for (int y = -radius; y <= radius; ++y) s += b[static_cast<std::size_t>(cl(y)) * n + x];
                for (int y = 0; y < n; ++y) { a[static_cast<std::size_t>(y) * n + x] = s / (2 * radius + 1); s += b[static_cast<std::size_t>(cl(y + radius + 1)) * n + x] - b[static_cast<std::size_t>(cl(y - radius)) * n + x]; }
            }
        }
    }

    // Port of render.cs FindDeadlyDemo: the point nearest the player whose neighbourhood mixes
    // deadly, normal and clear ground (split lv 1..5 / 6..10).
    bool FindDeadlyDemo(const Inputs& in, float px, float pz, float& outX, float& outZ)
    {
        const int sw = 2560;
        if (in.shroudLevel2560.size() != static_cast<std::size_t>(sw) * sw)
            return false;
        std::vector<float> n(in.shroudLevel2560.size(), 0.0f), d(in.shroudLevel2560.size(), 0.0f);
        for (std::size_t i = 0; i < n.size(); ++i)
        {
            const int lv = in.shroudLevel2560[i];
            if (lv >= 1 && lv <= 5) n[i] = 1.0f;
            else if (lv >= 6 && lv <= 10) d[i] = 1.0f;
        }
        BoxBlur(n, sw, 4, 3);
        BoxBlur(d, sw, 4, 3);
        float best = 1e9f;
        bool found = false;
        for (int y = 50; y < sw - 50; y += 10)
            for (int x = 50; x < sw - 50; x += 10)
            {
                int nd = 0, nn = 0, nc = 0;
                for (int dy = -90; dy <= 90; dy += 15)
                    for (int dx = -90; dx <= 90; dx += 15)
                    {
                        const int yy = y + dy, xx = x + dx;
                        if (yy < 0 || xx < 0 || yy >= sw || xx >= sw) continue;
                        const std::size_t i = static_cast<std::size_t>(yy) * sw + xx;
                        if (d[i] > 0.5f) ++nd; else if (n[i] > 0.5f) ++nn; else ++nc;
                    }
                if (nd > 25 && nn > 25 && nc > 25)
                {
                    const float wx = x * 4.0f, wz = (sw - y) * 4.0f;
                    const float dist = std::sqrt((wx - px) * (wx - px) + (wz - pz) * (wz - pz));
                    if (dist < best) { best = dist; outX = wx; outZ = wz; found = true; }
                }
            }
        return found;
    }

    // ------------------------------------------------------------------ Vulkan harness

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

        void* instance = nullptr;
        void* physicalDevice = nullptr;
        void* device = nullptr;
        void* queue = nullptr;
        std::uint32_t queueFamily = 0;
        VkPhysicalDeviceMemoryProperties memory{};
        void* commandPool = nullptr;
        void* commandBuffer = nullptr;
        void* fence = nullptr;
        bool deviceLost = false;
    };

    bool VkOk(Vk& vk, std::int32_t result, const char* what)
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

    std::uint32_t FindMemoryType(const Vk& vk, std::uint32_t bits, std::uint32_t want)
    {
        for (std::uint32_t i = 0; i < vk.memory.memoryTypeCount; ++i)
            if ((bits & (1u << i)) != 0 && (vk.memory.memoryTypes[i].propertyFlags & want) == want)
                return i;
        return 0xFFFFFFFFu;
    }

    bool CreateVulkan(Vk& vk, const std::string& gpuFilter, bool keepLayers)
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
            if (byName == nullptr && !gpuFilter.empty() && std::strstr(head->deviceName, gpuFilter.c_str()) != nullptr)
                byName = pd;
            if (discrete == nullptr && head->deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU)
                discrete = pd;
        }
        vk.physicalDevice = byName != nullptr ? byName : (discrete != nullptr ? discrete : devices[0]);
        {
            alignas(8) std::uint8_t props[kPhysicalDevicePropertiesSize] = {};
            vk.getPhysicalDeviceProperties(vk.physicalDevice, props);
            chosenName = reinterpret_cast<const VkPhysicalDevicePropertiesHead*>(props)->deviceName;
        }
        std::printf("  using: %s%s\n", chosenName.c_str(), byName == nullptr ? " (filter did not match)" : "");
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
            DeviceFn(vk, vk.invalidateMappedMemoryRanges, "vkInvalidateMappedMemoryRanges");
        if (!ok)
            return false;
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

    void DestroyVulkan(Vk& vk)
    {
        if (vk.device != nullptr)
        {
            vk.deviceWaitIdle(vk.device);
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

    bool CreateTarget(Vk& vk, Target& t, std::uint32_t width, std::uint32_t height, std::uint32_t format = VK_FORMAT_R8G8B8A8_UNORM)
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

    void DestroyTarget(Vk& vk, Target& t)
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

    // ------------------------------------------------------------------ one rendered case

    struct Case
    {
        std::string name;                       // output file name (png)
        float radiusPx = 125.0f;
        int pad = 0;
        std::uint32_t frameWidth = 0, frameHeight = 0; // 0 = square around the disc
        float centerX = -1.0f, centerY = -1.0f;        // < 0 = image centre
        float playerX = 3746.0f, playerZ = 1429.0f, heading = -2.10f;
        int zoomStep = 0;
        int flameLevel = 5;
        float timeSeconds = 0.0f;
        std::uint32_t flags = MinimapGpu::FrameShowHintMarkers;
        bool zeroFog = false;
        bool noMarkers = false;
        bool srgbTarget = false;                // R8G8B8A8_SRGB swapchain format (43)
        std::vector<MinimapGpu::MarkerInput> extraMarkers; // appended to the dump markers
        std::vector<MinimapGpu::AltarZoneInput> zones;     // altar build areas (docs/pins-altars.md 2.2)
        std::uint32_t maxRimTicks = 3;
        std::string reference;                  // .rgba to compare with (optional)
        bool expectPass = false;                // apply the 8.8.7 thresholds
    };

    struct RenderStats
    {
        std::uint32_t width = 0, height = 0;
        float centerX = 0, centerY = 0, unitsPerPixel = 0;
        std::uint32_t sprites = 0, altars = 0;
    };

    bool RenderCase(Vk& vk, const Inputs& in, const Case& c, bool trialMemory, const std::string& outDir, std::vector<std::uint8_t>* outPixels = nullptr,
        RenderStats* stats = nullptr)
    {
        const float u = c.radiusPx / MinimapCoords::kDesignRadiusPx;
        const std::uint32_t disc = static_cast<std::uint32_t>(std::ceil(2.0f * (c.radiusPx + 16.0f * u))) + 2u * static_cast<std::uint32_t>(c.pad);
        const std::uint32_t width = c.frameWidth != 0 ? c.frameWidth : disc;
        const std::uint32_t height = c.frameHeight != 0 ? c.frameHeight : disc;
        std::printf("case %s: %ux%u R=%.0f zoom=%d flame=%d heading=%.2f%s\n", c.name.c_str(), width, height, c.radiusPx, c.zoomStep,
            c.flameLevel, c.heading, trialMemory ? " [trial memory]" : "");

        Target target;
        const std::uint32_t format = c.srgbTarget ? VK_FORMAT_R8G8B8A8_SRGB : VK_FORMAT_R8G8B8A8_UNORM;
        if (!CreateTarget(vk, target, width, height, format))
        {
            DestroyTarget(vk, target);
            return false;
        }

        MinimapGpu::DeviceApi api;
        if (!MinimapGpu::LoadDeviceApi(api, vk.device, reinterpret_cast<MinimapGpu::GetDeviceProcAddrFn>(vk.getDeviceProcAddr)))
        {
            std::printf("  LoadDeviceApi failed\n");
            DestroyTarget(vk, target);
            return false;
        }
        MinimapGpu::TargetInfo info;
        info.device = vk.device;
        info.queueFamilyIndex = vk.queueFamily;
        info.renderPass = target.renderPass;
        info.colorFormat = format;
        info.width = width;
        info.height = height;
        info.imageCount = 1;
        if (!trialMemory)
            info.memoryProperties = &vk.memory; // as in game: a copy forwarded by minimap_layer.dll
        MinimapGpu::StaticData data;
        data.mapRgba = in.map.data();
        data.mapSize = in.mapSize;
        if (!in.height.empty())
        {
            data.height = in.height.data();
            data.heightSize = 1280;
            data.heightMin = in.heightMin;
            data.heightMax = in.heightMax;
        }
        if (!in.shroudLevel.empty())
        {
            data.shroudLevel = in.shroudLevel.data();
            data.shroudSize = 1280;
        }
        data.icons = in.icons.data();
        data.iconCount = static_cast<std::uint32_t>(in.icons.size());
        data.removeIconBackplates = true;
        if (!in.arrow.empty())
        {
            data.arrowRgba = in.arrow.data();
            data.arrowSize = 512;
        }

        MinimapGpu::Renderer renderer;
        const auto t0 = std::chrono::steady_clock::now();
        const bool created = renderer.Create(api, info, data, &TestLog);
        const double createMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        if (!created)
        {
            std::printf("  Renderer::Create failed\n");
            ++g_failures;
            DestroyTarget(vk, target);
            return false;
        }
        std::printf("  create %.1f ms, atlas icons %u\n", createMs, renderer.AtlasIconCount());

        std::vector<std::uint8_t> zeros;
        const std::uint8_t* fog = in.fog.data();
        if (c.zeroFog)
        {
            zeros.assign(1280u * 1280u, 0);
            fog = zeros.data();
        }

        MinimapGpu::FrameParams frame;
        frame.radiusPx = c.radiusPx;
        frame.centerX = c.centerX >= 0.0f ? c.centerX : width * 0.5f;
        frame.centerY = c.centerY >= 0.0f ? c.centerY : height * 0.5f;
        frame.playerX = c.playerX;
        frame.playerZ = c.playerZ;
        frame.headingRad = c.heading;
        frame.unitsPerPixel = MinimapCoords::UnitsPerScreenPixel(c.radiusPx, c.zoomStep);
        frame.timeSeconds = c.timeSeconds;
        frame.flags = c.flags;
        std::vector<MinimapGpu::MarkerInput> markers;
        if (!c.noMarkers)
            markers = in.markers;
        markers.insert(markers.end(), c.extraMarkers.begin(), c.extraMarkers.end());
        frame.markers = markers.data();
        frame.markerCount = static_cast<std::uint32_t>(markers.size());
        frame.altarZones = c.zones.empty() ? nullptr : c.zones.data();
        frame.altarZoneCount = static_cast<std::uint32_t>(c.zones.size());
        frame.maxRimTicks = c.maxRimTicks;
        if (stats != nullptr)
        {
            stats->width = width;
            stats->height = height;
            stats->centerX = frame.centerX;
            stats->centerY = frame.centerY;
            stats->unitsPerPixel = frame.unitsPerPixel;
        }

        // Two frames: the first records the static uploads, the second frees their staging
        // (same image index again) and must render identically.
        bool ok = true;
        double recordMs = 0.0;
        double gpuMs[2] = {};
        for (int pass = 0; pass < 2 && ok; ++pass)
        {
            ok &= VkOk(vk, vk.resetCommandBuffer(vk.commandBuffer, 0), "vkResetCommandBuffer");
            VkCommandBufferBeginInfo begin{};
            ok = ok && VkOk(vk, vk.beginCommandBuffer(vk.commandBuffer, &begin), "vkBeginCommandBuffer");
            if (!ok)
                break;

            // mimic the game: the swapchain image holds a finished frame in PRESENT_SRC
            VkImageMemoryBarrier toClear{};
            toClear.image = target.image;
            toClear.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
            toClear.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
            toClear.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            vk.cmdPipelineBarrier(vk.commandBuffer, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &toClear);
            VkClearColorValue clear{};
            const auto toLinear = [&](float v) { return c.srgbTarget ? (v <= 0.04045f ? v / 12.92f : std::pow((v + 0.055f) / 1.055f, 2.4f)) : v; };
            clear.float32[0] = toLinear(74.0f / 255.0f); clear.float32[1] = toLinear(74.0f / 255.0f); clear.float32[2] = toLinear(76.0f / 255.0f); clear.float32[3] = 1.0f;
            VkImageSubresourceRange range{};
            vk.cmdClearColorImage(vk.commandBuffer, target.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &clear, 1, &range);
            VkImageMemoryBarrier toPresent{};
            toPresent.image = target.image;
            toPresent.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
            toPresent.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
            toPresent.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            toPresent.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
            vk.cmdPipelineBarrier(vk.commandBuffer, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, 0, 0, nullptr, 0, nullptr, 1, &toPresent);

            // integration call order (section 8.4)
            const auto r0 = std::chrono::steady_clock::now();
            renderer.SetFlameLevel(c.flameLevel);
            renderer.SetFogMask(fog, 1280, 1);
            if (!renderer.RecordUploads(vk.commandBuffer, 0))
            {
                std::printf("  RecordUploads failed\n");
                ++g_failures;
                ok = false;
            }
            VkRenderPassBeginInfo rp{};
            rp.renderPass = target.renderPass;
            rp.framebuffer = target.framebuffer;
            rp.renderArea.extent.width = width;
            rp.renderArea.extent.height = height;
            vk.cmdBeginRenderPass(vk.commandBuffer, &rp, VK_SUBPASS_CONTENTS_INLINE);
            if (ok && !renderer.RecordDraw(vk.commandBuffer, 0, frame))
            {
                std::printf("  RecordDraw failed\n");
                ++g_failures;
                ok = false;
            }
            vk.cmdEndRenderPass(vk.commandBuffer);
            recordMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - r0).count();

            VkImageMemoryBarrier toRead{};
            toRead.image = target.image;
            toRead.oldLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
            toRead.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
            toRead.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
            toRead.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
            vk.cmdPipelineBarrier(vk.commandBuffer, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &toRead);
            VkBufferImageCopy copy{};
            copy.imageExtent.width = width;
            copy.imageExtent.height = height;
            vk.cmdCopyImageToBuffer(vk.commandBuffer, target.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, target.readback, 1, &copy);
            VkBufferMemoryBarrier toHost{};
            toHost.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            toHost.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
            toHost.buffer = target.readback;
            vk.cmdPipelineBarrier(vk.commandBuffer, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 0, nullptr, 1, &toHost, 0, nullptr);

            ok = VkOk(vk, vk.endCommandBuffer(vk.commandBuffer), "vkEndCommandBuffer") && ok;
            if (!ok)
                break;
            VkSubmitInfo submit{};
            submit.commandBufferCount = 1;
            submit.pCommandBuffers = &vk.commandBuffer;
            const auto s0 = std::chrono::steady_clock::now();
            ok = VkOk(vk, vk.resetFences(vk.device, 1, &vk.fence), "vkResetFences") &&
                VkOk(vk, vk.queueSubmit(vk.queue, 1, &submit, vk.fence), "vkQueueSubmit") &&
                VkOk(vk, vk.waitForFences(vk.device, 1, &vk.fence, 1, 10ull * 1000 * 1000 * 1000), "vkWaitForFences");
            gpuMs[pass] = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - s0).count();
        }
        std::printf("  record (uploads+draw) %.2f ms, sprites %u, submit->fence %.2f ms (first frame, uploads) / %.2f ms (steady, incl. clear+readback)\n",
            recordMs, renderer.LastSpriteCount(), gpuMs[0], gpuMs[1]);
        if (!c.zones.empty())
            std::printf("  altar outlines drawn %u of %zu\n", renderer.LastAltarCount(), c.zones.size());
        if (stats != nullptr)
        {
            stats->sprites = renderer.LastSpriteCount();
            stats->altars = renderer.LastAltarCount();
        }

        std::vector<std::uint8_t> rgb;
        if (ok)
        {
            const std::uint8_t* px = static_cast<const std::uint8_t*>(target.mapped);
            rgb.resize(static_cast<std::size_t>(width) * height * 3u);
            bool opaque = true;
            for (std::size_t i = 0; i < static_cast<std::size_t>(width) * height; ++i)
            {
                rgb[i * 3] = px[i * 4];
                rgb[i * 3 + 1] = px[i * 4 + 1];
                rgb[i * 3 + 2] = px[i * 4 + 2];
                opaque &= px[i * 4 + 3] == 255;      // blend must keep the swapchain alpha
            }
            Check(opaque, "swapchain alpha preserved (all 255)");
            const std::wstring path = Widen(outDir + "\\" + c.name);
            Check(MinimapTools::WritePng(path, width, height, 3, rgb.data()), ("wrote " + c.name).c_str());
            if (outPixels != nullptr)
                *outPixels = rgb;
        }

        if (ok && !c.reference.empty())
        {
            std::vector<std::uint8_t> ref;
            if (!ReadFileBytes(c.reference, ref) || ref.size() != static_cast<std::size_t>(width) * height * 4u)
            {
                std::printf("  reference %s missing or wrong size (%zu bytes, want %u)\n", c.reference.c_str(), ref.size(), width * height * 4u);
                ++g_failures;
            }
            else
            {
                // Compare inside the disc plus rim; the reference is composited over the clear colour.
                const float cx = frame.centerX, cy = frame.centerY;
                const float limit = c.radiusPx + 3.4f * u;
                double sum[3] = {};
                std::size_t count = 0, within = 0;
                std::vector<std::uint8_t> diff(static_cast<std::size_t>(width) * height * 3u, 0);
                for (std::uint32_t y = 0; y < height; ++y)
                    for (std::uint32_t x = 0; x < width; ++x)
                    {
                        const std::size_t i = static_cast<std::size_t>(y) * width + x;
                        const float a = ref[i * 4 + 3] / 255.0f;
                        const float bg[3] = { 74.0f, 74.0f, 76.0f };
                        int maxDiff = 0;
                        for (int ch = 0; ch < 3; ++ch)
                        {
                            const float refValue = ref[i * 4 + ch] * a + bg[ch] * (1.0f - a);
                            const int dv = static_cast<int>(std::lround(std::fabs(refValue - rgb[i * 3 + ch])));
                            maxDiff = (std::max)(maxDiff, dv);
                            diff[i * 3 + ch] = static_cast<std::uint8_t>((std::min)(255, dv * 4));
                        }
                        const float dx = x + 0.5f - cx, dy = y + 0.5f - cy;
                        if (dx * dx + dy * dy > limit * limit)
                            continue;
                        for (int ch = 0; ch < 3; ++ch)
                        {
                            const float refValue = ref[i * 4 + ch] * a + bg[ch] * (1.0f - a);
                            sum[ch] += std::fabs(refValue - rgb[i * 3 + ch]);
                        }
                        ++count;
                        within += maxDiff <= 16 ? 1 : 0;
                    }
                const double mean[3] = { sum[0] / count, sum[1] / count, sum[2] / count };
                const double meanAll = (mean[0] + mean[1] + mean[2]) / 3.0;
                const double share = 100.0 * within / count;
                std::printf("  compare vs %s: mean abs diff R %.2f G %.2f B %.2f (avg %.2f), within 16: %.1f %% of %zu px\n",
                    c.reference.c_str(), mean[0], mean[1], mean[2], meanAll, share, count);
                const std::string diffName = c.name.substr(0, c.name.size() - 4) + "_diff.png";
                MinimapTools::WritePng(Widen(outDir + "\\" + diffName), width, height, 3, diff.data());
                if (c.expectPass)
                    Check(meanAll <= 8.0 && share >= 90.0, "acceptance: mean abs diff <= 8 and >= 90 % within 16");
            }
        }

        vk.deviceWaitIdle(vk.device);
        renderer.Destroy();
        DestroyTarget(vk, target);
        if (vk.deviceLost)
        {
            std::printf("  device lost\n");
            return false;
        }
        return ok;
    }

    // ------------------------------------------------------------------ fail-closed checks

    void* __fastcall NullProcAddr(void*, const char*) { return nullptr; }

    void RunNegativeChecks(Vk& vk, const Inputs& in)
    {
        std::printf("negative checks\n");
        MinimapGpu::DeviceApi api;
        Check(!MinimapGpu::LoadDeviceApi(api, vk.device, &NullProcAddr), "LoadDeviceApi fails with a resolver that returns null");
        Check(!MinimapGpu::LoadDeviceApi(api, nullptr, reinterpret_cast<MinimapGpu::GetDeviceProcAddrFn>(vk.getDeviceProcAddr)), "LoadDeviceApi fails without a device");
        Check(MinimapGpu::LoadDeviceApi(api, vk.device, reinterpret_cast<MinimapGpu::GetDeviceProcAddrFn>(vk.getDeviceProcAddr)), "LoadDeviceApi succeeds on the real device");

        Target target;
        if (!CreateTarget(vk, target, 300, 300))
        {
            DestroyTarget(vk, target);
            return;
        }
        MinimapGpu::TargetInfo info;
        info.device = vk.device;
        info.renderPass = target.renderPass;
        info.width = 300;
        info.height = 300;
        info.imageCount = 2;
        MinimapGpu::StaticData data;
        MinimapGpu::Renderer renderer;
        Check(!renderer.Create(api, info, data, &TestLog) && !renderer.Ready(), "Create fails cleanly without a map");
        data.mapRgba = in.map.data();
        data.mapSize = in.mapSize;
        MinimapGpu::TargetInfo badInfo = info;
        badInfo.renderPass = nullptr;
        Check(!renderer.Create(api, badInfo, data, &TestLog), "Create fails cleanly without a render pass");
        MinimapGpu::DeviceApi broken = api;
        broken.createGraphicsPipelines = nullptr;
        Check(!renderer.Create(broken, info, data, &TestLog), "Create fails cleanly with a missing device function");

        Check(renderer.Create(api, info, data, &TestLog), "Create succeeds without shroud, height, icons or arrow");
        std::vector<std::uint8_t> zero(1280u * 1280u, 0);
        MinimapGpu::FrameParams frame;
        frame.centerX = frame.centerY = 150.0f;
        VkCommandBufferBeginInfo begin{};
        bool ok = VkOk(vk, vk.resetCommandBuffer(vk.commandBuffer, 0), "vkResetCommandBuffer") &&
            VkOk(vk, vk.beginCommandBuffer(vk.commandBuffer, &begin), "vkBeginCommandBuffer");
        if (ok)
        {
            Check(!renderer.RecordDraw(vk.commandBuffer, 0, frame), "RecordDraw refuses before the first RecordUploads");
            Check(!renderer.RecordUploads(vk.commandBuffer, 2), "RecordUploads refuses imageIndex >= imageCount");
            renderer.SetFogMask(nullptr, 1280, 7);          // fail closed: zero mask
            Check(renderer.RecordUploads(vk.commandBuffer, 1), "RecordUploads records the static and dynamic uploads");
            MinimapGpu::FrameParams bad = frame;
            bad.radiusPx = 10.0f;
            Check(!renderer.RecordDraw(vk.commandBuffer, 1, bad), "RecordDraw refuses radius 10");
            bad = frame;
            bad.playerX = std::nanf("");
            Check(!renderer.RecordDraw(vk.commandBuffer, 1, bad), "RecordDraw refuses a NaN player position");
            bad = frame;
            bad.markerCount = 3;
            Check(!renderer.RecordDraw(vk.commandBuffer, 1, bad), "RecordDraw refuses markers == nullptr with a count");
            Check(!renderer.RecordDraw(vk.commandBuffer, 5, frame), "RecordDraw refuses imageIndex >= imageCount");
            bad = frame;
            bad.altarZoneCount = 2;
            Check(!renderer.RecordDraw(vk.commandBuffer, 1, bad), "RecordDraw refuses altarZones == nullptr with a count");
            MinimapGpu::AltarZoneInput junk[4];
            junk[0].x = std::nanf(""); junk[0].halfExtent = 60.0f;
            junk[1].x = 100.0f; junk[1].z = 100.0f; junk[1].halfExtent = 0.0f;
            junk[2].x = 100.0f; junk[2].z = 100.0f; junk[2].halfExtent = 500.0f;
            junk[3].x = 100.0f; junk[3].z = 100.0f; junk[3].halfExtent = std::numeric_limits<float>::infinity();
            bad = frame;
            bad.altarZones = junk;
            bad.altarZoneCount = 4;
            Check(renderer.RecordDraw(vk.commandBuffer, 1, bad) && renderer.LastAltarCount() == 0,
                "RecordDraw skips invalid altar zones (NaN, 0, 500, inf) without failing the frame");
            VkOk(vk, vk.endCommandBuffer(vk.commandBuffer), "vkEndCommandBuffer");   // never submitted
        }
        renderer.Destroy();
        renderer.Destroy();                                  // idempotent
        Check(!renderer.Ready(), "Destroy twice is safe");
        DestroyTarget(vk, target);
    }

    // ------------------------------------------------------------------ pins and altar zones (docs/pins-altars.md 2.5)

    const std::uint8_t* PixelAt(const std::vector<std::uint8_t>& px, const RenderStats& st, int x, int y)
    {
        if (x < 0 || y < 0 || x >= static_cast<int>(st.width) || y >= static_cast<int>(st.height))
            return nullptr;
        return &px[(static_cast<std::size_t>(y) * st.width + static_cast<std::size_t>(x)) * 3u];
    }

    void Project(const Case& c, const RenderStats& st, float x, float z, float& px, float& py)
    {
        float sx = 0.0f, sy = 0.0f;
        MinimapCoords::WorldToScreenOffset(x, z, c.playerX, c.playerZ, st.unitsPerPixel, c.heading, sx, sy);
        px = st.centerX + sx;
        py = st.centerY + sy;
    }

    MinimapGpu::MarkerInput MakeMarker(float x, float z, MinimapGpu::MarkerKind kind, std::uint8_t flags)
    {
        MinimapGpu::MarkerInput m;
        m.x = x; m.z = z; m.kind = kind; m.key = 0; m.visibility = 2; m.markerFlags = flags;
        return m;
    }

    MinimapGpu::AltarZoneInput MakeZone(float x, float z, std::uint8_t level)
    {
        static const float kEdge[6] = { 0.0f, 40.0f, 80.0f, 120.0f, 160.0f, 160.0f };
        MinimapGpu::AltarZoneInput zone;
        zone.x = x; zone.z = z; zone.level = level; zone.halfExtent = kEdge[level] * 0.5f;
        return zone;
    }

    // Altar check 1: nothing outside the disc changes when the zones are added.
    void CheckAltarClip(const std::vector<std::uint8_t>& with, const std::vector<std::uint8_t>& without, const RenderStats& st, float R)
    {
        std::size_t changed = 0, outside = 0;
        for (std::uint32_t y = 0; y < st.height; ++y)
            for (std::uint32_t x = 0; x < st.width; ++x)
            {
                const float dx = x + 0.5f - st.centerX, dy = y + 0.5f - st.centerY;
                if (dx * dx + dy * dy <= (R + 0.5f) * (R + 0.5f))
                    continue;
                ++outside;
                const std::size_t i = (static_cast<std::size_t>(y) * st.width + x) * 3u;
                changed += (with[i] != without[i] || with[i + 1] != without[i + 1] || with[i + 2] != without[i + 2]) ? 1 : 0;
            }
        std::printf("  clip: %zu of %zu pixels outside r = R + 0.5 changed\n", changed, outside);
        Check(outside > 0 && changed == 0, "altar outlines never draw outside the disc");
    }

    // Altar check 2: dash centres on the corners and a gap half a period from them, for every
    // zone fully inside the disc. Run on both move frames, this proves the dashes are anchored.
    void CheckDashAnchoring(const Case& c, const RenderStats& st, const std::vector<std::uint8_t>& with, const std::vector<std::uint8_t>& without)
    {
        const float u = c.radiusPx / MinimapCoords::kDesignRadiusPx;
        const float R = c.radiusPx;
        int zonesChecked = 0, cornerOk = 0, gapOk = 0, points = 0;
        for (const MinimapGpu::AltarZoneInput& z : c.zones)
        {
            float zx = 0.0f, zy = 0.0f;
            Project(c, st, z.x, z.z, zx, zy);
            const float hPx = z.halfExtent / st.unitsPerPixel;
            const float d = std::hypot(zx - st.centerX, zy - st.centerY);
            if (hPx < 3.0f * u || d + 1.4143f * hPx > R - 1.5f * u - 4.0f * u)
                continue;
            ++zonesChecked;
            const float period = MinimapGpu::AltarDashPeriodPx(2.0f * hPx, u);
            const float halfPeriodWorld = 0.5f * period * st.unitsPerPixel;
            const float h = z.halfExtent;
            const float corners[4][2] = { { -h, -h }, { h, -h }, { h, h }, { -h, h } };
            for (int k = 0; k < 4; ++k)
            {
                ++points;
                float px = 0.0f, py = 0.0f;
                Project(c, st, z.x + corners[k][0], z.z + corners[k][1], px, py);
                int best = -255;
                for (int oy = -1; oy <= 1; ++oy)
                    for (int ox = -1; ox <= 1; ++ox)
                        if (const std::uint8_t* p = PixelAt(with, st, static_cast<int>(std::floor(px)) + ox, static_cast<int>(std::floor(py)) + oy))
                            best = (std::max)(best, static_cast<int>(p[0]) - static_cast<int>(p[1]));
                cornerOk += best >= 40 ? 1 : 0;
                if (best < 40)
                    std::printf("  corner %d of zone (%.1f, %.1f): R-G %d\n", k, z.x, z.z, best);
                // half a period from the corner along the edge towards the next corner
                const float* next = corners[(k + 1) % 4];
                const float ex = next[0] - corners[k][0], ez = next[1] - corners[k][1];
                const float len = std::hypot(ex, ez);
                Project(c, st, z.x + corners[k][0] + ex / len * halfPeriodWorld, z.z + corners[k][1] + ez / len * halfPeriodWorld, px, py);
                const std::uint8_t* a = PixelAt(with, st, static_cast<int>(std::floor(px)), static_cast<int>(std::floor(py)));
                const std::uint8_t* b = PixelAt(without, st, static_cast<int>(std::floor(px)), static_cast<int>(std::floor(py)));
                int diff = 255;
                if (a != nullptr && b != nullptr)
                    diff = (std::max)({ std::abs(a[0] - b[0]), std::abs(a[1] - b[1]), std::abs(a[2] - b[2]) });
                gapOk += diff <= 6 ? 1 : 0;
                if (diff > 6)
                    std::printf("  gap after corner %d of zone (%.1f, %.1f): diff %d\n", k, z.x, z.z, diff);
            }
        }
        std::printf("  dashes: %d zones inside, corners on a dash %d/%d, gaps half a period on %d/%d\n", zonesChecked, cornerOk, points, gapOk, points);
        Check(zonesChecked >= 2 && cornerOk == points && gapOk == points, ("dashes anchored to the corners in " + c.name).c_str());
    }

    // Pin check 3: the gold diamond sits at R - 10u in the waypoint's direction.
    void CheckRimClamp(const Case& c, const RenderStats& st, const std::vector<std::uint8_t>& with, const std::vector<std::uint8_t>& without,
        float waypointX, float waypointZ, float extraInset = 0.0f)
    {
        const float u = c.radiusPx / MinimapCoords::kDesignRadiusPx;
        const float R = c.radiusPx;
        double sx = 0.0, sy = 0.0;
        std::size_t n = 0;
        for (std::uint32_t y = 0; y < st.height; ++y)
            for (std::uint32_t x = 0; x < st.width; ++x)
            {
                const float dx = x + 0.5f - st.centerX, dy = y + 0.5f - st.centerY;
                const float r = std::sqrt(dx * dx + dy * dy);
                if (r < 0.5f * R || r > R - 6.0f * u)          // inside the rim band, without the chevron
                    continue;
                const std::size_t i = (static_cast<std::size_t>(y) * st.width + x) * 3u;
                const bool gold = std::abs(with[i] - 226) <= 30 && std::abs(with[i + 1] - 182) <= 30 && std::abs(with[i + 2] - 82) <= 30;
                const bool changed = std::abs(with[i] - without[i]) > 24 || std::abs(with[i + 1] - without[i + 1]) > 24 || std::abs(with[i + 2] - without[i + 2]) > 24;
                if (gold && changed)
                {
                    sx += dx;
                    sy += dy;
                    ++n;
                }
            }
        float ex = 0.0f, ey = 0.0f;
        Project(c, st, waypointX, waypointZ, ex, ey);
        const float expectAngle = std::atan2(ey - st.centerY, ex - st.centerX);
        const float mx = n ? static_cast<float>(sx / n) : 0.0f, my = n ? static_cast<float>(sy / n) : 0.0f;
        const float dist = std::hypot(mx, my);
        float dAngle = std::fabs(std::atan2(my, mx) - expectAngle);
        if (dAngle > 3.14159265f)
            dAngle = 6.28318531f - dAngle;
        const float rimR = R - (MinimapGpu::kPinRimInset + extraInset) * u;
        std::printf("  rim clamp: %zu gold px, centroid at r %.1f (want %.1f +- %.1f), angle off by %.2f deg\n", n, dist, rimR, 2.0f * u,
            dAngle * 57.2958f);
        Check(n > 20 && std::fabs(dist - rimR) <= 2.0f * u && dAngle * 57.2958f <= 3.0f, ("waypoint pinned to the rim in " + c.name).c_str());
    }

    void RunPinsAltars(Vk& vk, const Inputs& in, bool trialMemory, const std::string& dir)
    {
        std::printf("pins and altar zones -> %s\n", dir.c_str());
        CreateDirectoryA(dir.c_str(), nullptr);
        using MinimapGpu::MarkerKind;
        const std::uint8_t pinFlags = MinimapGpu::MarkerRimClamp | MinimapGpu::MarkerNoCap;
        const std::uint8_t waypointFlags = MinimapGpu::MarkerPulse | MinimapGpu::MarkerRimClamp;

        // pure helpers
        Check(std::fabs(MinimapGpu::PinBreath(0.0f)) < 1e-6f && std::fabs(MinimapGpu::PinBreath(0.9f) - 1.0f) < 1e-5f &&
            std::fabs(MinimapGpu::PinBreath(1.8f)) < 1e-5f && std::fabs(MinimapGpu::PinBreath(3600.0f * 1.8f + 0.45f) - 0.5f) < 1e-3f,
            "PinBreath: 0 at the wrap, 1 at half period, periodic over an hour");
        Check(std::fabs(MinimapGpu::AltarDashPeriodPx(36.92f, 1.0f) - 36.92f / 5.0f) < 1e-4f && std::fabs(MinimapGpu::AltarDashPeriodPx(10.0f, 1.0f) - 5.0f) < 1e-5f &&
            std::fabs(MinimapGpu::AltarDashPeriodPx(221.5f, 3.0f) - 221.5f / 9.0f) < 1e-4f,
            "AltarDashPeriodPx: whole number (>= 2) of periods per edge near 8u");

        // ---- pulse ----
        const float times[4] = { 0.0f, 0.45f, 0.9f, 1.35f };
        const char* timeNames[4] = { "t000", "t045", "t090", "t135" };
        for (int i = 0; i < 4; ++i)
        {
            Case c;
            c.name = std::string("pin_pulse_") + timeNames[i] + "_3x.png";
            c.radiusPx = 375.0f; c.pad = 40; c.timeSeconds = times[i];
            c.extraMarkers.push_back(MakeMarker(c.playerX + 60.0f, c.playerZ + 40.0f, MarkerKind::Waypoint, waypointFlags));
            Check(RenderCase(vk, in, c, trialMemory, dir), ("rendered " + c.name).c_str());
        }

        // ---- rim clamp, ticks and merge ----
        // The waypoint sits 21 degrees east of north, clear of the N badge (the spec's (0, 900) lies
        // exactly under the badge at every heading; pin_rim_north_badge_3x covers that case).
        const float wpX = 350.0f, wpZ = 900.0f;
        const auto rimCase = [&](const char* name, float heading, float radius, bool pulse, bool withWaypoint, bool withPins)
        {
            Case c;
            c.name = name; c.radiusPx = radius; c.pad = radius > 200.0f ? 40 : 0; c.heading = heading; c.timeSeconds = 0.9f;
            if (withWaypoint)
                c.extraMarkers.push_back(MakeMarker(c.playerX + wpX, c.playerZ + wpZ, MarkerKind::Waypoint,
                    pulse ? waypointFlags : static_cast<std::uint8_t>(MinimapGpu::MarkerRimClamp)));
            if (withPins)
            {
                const float offsets[5][2] = { { 900.0f, 0.0f }, { 905.0f, 40.0f }, { -700.0f, -700.0f }, { -1200.0f, 300.0f }, { 0.0f, -2000.0f } };
                for (const auto& o : offsets)
                    c.extraMarkers.push_back(MakeMarker(c.playerX + o[0], c.playerZ + o[1], MarkerKind::CustomPin, pinFlags));
            }
            return c;
        };
        const float headings[4] = { 0.0f, 0.6f, -2.1f, 3.1f };
        const char* headingNames[4] = { "pin_rim_h000_3x.png", "pin_rim_h060_3x.png", "pin_rim_hm210_3x.png", "pin_rim_h310_3x.png" };
        for (int i = 0; i < 4; ++i)
        {
            const Case c = rimCase(headingNames[i], headings[i], 375.0f, true, true, true);
            std::vector<std::uint8_t> with, without;
            RenderStats st, stBase;
            bool ok = RenderCase(vk, in, c, trialMemory, dir, &with, &st);
            Case twin = rimCase((std::string("ref_nowaypoint_") + headingNames[i]).c_str(), headings[i], 375.0f, true, false, true);
            ok = RenderCase(vk, in, twin, trialMemory, dir, &without, nullptr) && ok;
            Check(ok, ("rendered " + c.name).c_str());
            if (ok)
                CheckRimClamp(c, st, with, without, c.playerX + wpX, c.playerZ + wpZ);
            if (ok && i == 0)
            {
                Case bare = rimCase("ref_nopins_pin_rim_h000_3x.png", headings[i], 375.0f, true, false, false);
                ok = RenderCase(vk, in, bare, trialMemory, dir, nullptr, &stBase);
                // waypoint at the rim with Pulse at t 0.9: halo, glow, shadow, diamond, chevron (5);
                // pins: 3 candidates after the cap, (900,0) and (905,40) merge -> 2 ticks of diamond + chevron
                const std::uint32_t expected = stBase.sprites + 5u + 2u * 2u;
                std::printf("  sprites %u, without waypoint and pins %u, expected %u\n", st.sprites, stBase.sprites, expected);
                Check(ok && st.sprites == expected, "rim tick cap (3) and merge: 2 ticks plus the 5 waypoint layers");
            }
        }
        {
            const Case c = rimCase("pin_static_1x.png", 0.0f, 125.0f, false, true, true);
            Check(RenderCase(vk, in, c, trialMemory, dir), ("rendered " + c.name).c_str());
        }
        {
            // due north: the pin slides 6.5u further in under the N badge and its chevron fades out
            Case c = rimCase("pin_rim_north_badge_3x.png", 0.6f, 375.0f, true, false, false);
            c.extraMarkers.push_back(MakeMarker(c.playerX, c.playerZ + 900.0f, MarkerKind::Waypoint, waypointFlags));
            Case twin = rimCase("ref_nowaypoint_pin_rim_north_badge_3x.png", 0.6f, 375.0f, true, false, false);
            std::vector<std::uint8_t> with, without;
            RenderStats st;
            bool ok = RenderCase(vk, in, c, trialMemory, dir, &with, &st);
            ok = RenderCase(vk, in, twin, trialMemory, dir, &without) && ok;
            Check(ok, ("rendered " + c.name).c_str());
            if (ok)
                CheckRimClamp(c, st, with, without, c.playerX, c.playerZ + 900.0f, 6.5f);
        }

        // ---- altar zones ----
        const auto altarCase = [&](const std::string& name, float radius, int zoom, float heading, bool zones)
        {
            Case c;
            c.name = name; c.radiusPx = radius; c.pad = radius > 200.0f ? 40 : 0; c.zoomStep = zoom; c.heading = heading;
            if (zones)
            {
                c.zones.push_back(MakeZone(3746.25f, 1429.25f, 3));
                c.zones.push_back(MakeZone(3309.75f, 2430.75f, 3));
                c.zones.push_back(MakeZone(3746.0f - 150.0f, 1429.0f + 60.0f, 1));
                c.zones.push_back(MakeZone(3746.0f + 130.0f, 1429.0f - 90.0f, 2));
                c.zones.push_back(MakeZone(3746.0f + 330.0f, 1429.0f + 200.0f, 4));
            }
            return c;
        };
        {
            std::vector<std::uint8_t> with, without;
            RenderStats st;
            bool ok = RenderCase(vk, in, altarCase("altars_3x.png", 375.0f, 0, -2.10f, true), trialMemory, dir, &with, &st);
            ok = RenderCase(vk, in, altarCase("ref_nozones_altars_3x.png", 375.0f, 0, -2.10f, false), trialMemory, dir, &without) && ok;
            Check(ok, "rendered altars_3x.png");
            if (ok)
                CheckAltarClip(with, without, st, 375.0f);
        }
        {
            RenderStats st;
            Check(RenderCase(vk, in, altarCase("altars_h000_1x.png", 125.0f, 0, 0.0f, true), trialMemory, dir, nullptr, &st) && st.altars == 4,
                "altars_h000_1x: 4 outlines (the far L3 is outside the disc)");
            Check(RenderCase(vk, in, altarCase("altars_zoom_in3_1x.png", 125.0f, 3, -2.10f, true), trialMemory, dir, nullptr, &st),
                "rendered altars_zoom_in3_1x.png");
            Check(RenderCase(vk, in, altarCase("altars_zoom_out3_1x.png", 125.0f, -3, -2.10f, true), trialMemory, dir, nullptr, &st) && st.altars == 3,
                "altars_zoom_out3_1x: 3 outlines (L1 below 3u is skipped)");
        }
        {
            float dx = 0.0f, dz = 0.0f;
            if (FindDeadlyDemo(in, 3746.0f, 1429.0f, dx, dz))
            {
                Case c;
                c.name = "altars_shroud_3x.png"; c.radiusPx = 375.0f; c.pad = 40;
                c.playerX = dx; c.playerZ = dz;
                c.flags |= MinimapGpu::FrameIgnoreFogForShroud;
                c.zones.push_back(MakeZone(dx, dz, 3));
                c.zones.push_back(MakeZone(dx + 150.0f, dz - 110.0f, 2));
                float px = 0.0f, pz = 0.0f;                     // over the purple shroud below the player
                MinimapCoords::ScreenOffsetToWorld(70.0f, 260.0f, dx, dz, MinimapCoords::UnitsPerScreenPixel(375.0f, 0), c.heading, px, pz);
                c.zones.push_back(MakeZone(px, pz, 2));
                Check(RenderCase(vk, in, c, trialMemory, dir), ("rendered " + c.name).c_str());
            }
        }
        {
            Case a = altarCase("altars_move_a_3x.png", 375.0f, 0, -2.10f, true);
            Case b = altarCase("altars_move_b_3x.png", 375.0f, 0, -2.10f + 0.35f, true);
            b.playerX += 3.7f; b.playerZ -= 2.9f;
            for (Case* c : { &a, &b })
            {
                Case bare = *c;
                bare.zones.clear();
                bare.name = "ref_nozones_" + c->name;
                std::vector<std::uint8_t> with, without;
                RenderStats st;
                bool ok = RenderCase(vk, in, *c, trialMemory, dir, &with, &st);
                ok = RenderCase(vk, in, bare, trialMemory, dir, &without) && ok;
                Check(ok, ("rendered " + c->name).c_str());
                if (ok)
                    CheckDashAnchoring(*c, st, with, without);
            }
        }

        // ---- everything together at the in-game size, with the dump markers (visual review) ----
        for (int scale = 1; scale <= 3; scale += 2)
        {
            Case c = altarCase(scale == 1 ? "combined_1x.png" : "combined_3x.png", 125.0f * scale, 0, -2.10f, true);
            c.timeSeconds = 0.6f;
            c.extraMarkers.push_back(MakeMarker(c.playerX + 90.0f, c.playerZ - 140.0f, MarkerKind::Waypoint, waypointFlags));
            c.extraMarkers.push_back(MakeMarker(c.playerX - 60.0f, c.playerZ - 120.0f, MarkerKind::CustomPin, pinFlags));
            c.extraMarkers.push_back(MakeMarker(c.playerX + 900.0f, c.playerZ, MarkerKind::CustomPin, pinFlags));
            c.extraMarkers.push_back(MakeMarker(c.playerX - 700.0f, c.playerZ - 700.0f, MarkerKind::CustomPin, pinFlags));
            Check(RenderCase(vk, in, c, trialMemory, dir), ("rendered " + c.name).c_str());
            Case farCase = c;
            farCase.name = scale == 1 ? "combined_far_waypoint_1x.png" : "combined_far_waypoint_3x.png";
            farCase.extraMarkers[farCase.extraMarkers.size() - 4] = MakeMarker(c.playerX - 1500.0f, c.playerZ + 2200.0f, MarkerKind::Waypoint, waypointFlags);
            Check(RenderCase(vk, in, farCase, trialMemory, dir), ("rendered " + farCase.name).c_str());
        }
    }

    std::string ArgValue(int argc, char** argv, const char* name, const std::string& fallback)
    {
        for (int i = 1; i + 1 < argc; ++i)
            if (std::strcmp(argv[i], name) == 0)
                return argv[i + 1];
        return fallback;
    }

    bool HasFlag(int argc, char** argv, const char* name)
    {
        for (int i = 1; i < argc; ++i)
            if (std::strcmp(argv[i], name) == 0)
                return true;
        return false;
    }
}

int main(int argc, char** argv)
{
    const std::string assets = ArgValue(argc, argv, "--assets", "assets");
    const std::string fogPath = ArgValue(argc, argv, "--fog", "");
    const std::string shroudPath = ArgValue(argc, argv, "--shroud", assets + "\\embervale_shroud_1280.bin");
    const std::string heightPath = ArgValue(argc, argv, "--height", assets + "\\embervale_height_1280.u16");
    const std::string markersPath = ArgValue(argc, argv, "--markers", "");
    const std::string outDir = ArgValue(argc, argv, "--outdir", "build\\gpu_offscreen");
    const std::string reference3x = ArgValue(argc, argv, "--reference", "");
    const std::string reference1x = ArgValue(argc, argv, "--reference-1x", "");
    const std::string referenceDeadly = ArgValue(argc, argv, "--reference-deadly", "");
    const std::string gpu = ArgValue(argc, argv, "--gpu", "");
    const bool trialMemory = HasFlag(argc, argv, "--trial-memory");
    const bool keepLayers = HasFlag(argc, argv, "--keep-implicit-layers");
    const bool extra = !HasFlag(argc, argv, "--no-extra");
    const std::string pinsDir = ArgValue(argc, argv, "--pins-outdir", outDir + "\\pins_altars");
    CreateDirectoryA(outDir.c_str(), nullptr);

    std::printf("gpu_offscreen_test%s\n", trialMemory ? " (by-trial memory, as with an older layer)" : " (memory properties, as in game)");
    Inputs in;
    {
        if (!ReadFileBytes(assets + "\\embervale_realmap_1280.rgba", in.map) || in.map.size() != 1280u * 1280u * 4u)
        {
            std::printf("missing %s\\embervale_realmap_1280.rgba\n", assets.c_str());
            return 2;
        }
        in.mapSize = 1280;
        if (fogPath.empty() || !ReadFileBytes(fogPath, in.fog) || in.fog.size() != 1280u * 1280u)
        {
            std::printf("--fog <raw 1280^2> missing or wrong size\n");
            return 2;
        }
        std::string error;
        if (!LoadShroud(shroudPath, in, error))
            std::printf("shroud unavailable (%s): rendering without shroud\n", error.c_str());
        if (!LoadHeight(heightPath, in, error))
            std::printf("height unavailable (%s): rendering without contours\n", error.c_str());
        if (!LoadIcons(assets + "\\embervale_minimap_icons.bin", in))
            std::printf("icons unavailable: diamonds only\n");
        if (!ReadFileBytes(assets + "\\embervale_player_arrow.rgba", in.arrow) || in.arrow.size() != 512u * 512u * 4u)
        {
            in.arrow.clear();
            std::printf("arrow unavailable\n");
        }
        if (!markersPath.empty() && !LoadMarkers(markersPath, in))
            std::printf("markers unavailable\n");
        std::printf("inputs: shroud=%s height=%s (%u..%u) icons=%zu arrow=%s markers=%zu\n", in.shroudLevel.empty() ? "no" : "yes",
            in.height.empty() ? "no" : "yes", in.heightMin, in.heightMax, in.icons.size(), in.arrow.empty() ? "no" : "yes", in.markers.size());
    }

    if (!in.shroudLevel.empty())
    {
        std::vector<std::uint8_t> rg;
        const auto b0 = std::chrono::steady_clock::now();
        MinimapGpu::BuildShroudDensityRG8(in.shroudLevel.data(), 1280, 5, rg);
        std::printf("BuildShroudDensityRG8 (flame change, present thread): %.1f ms\n",
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - b0).count());
    }

    Vk vk;
    if (!CreateVulkan(vk, gpu, keepLayers))
    {
        DestroyVulkan(vk);
        std::printf("Vulkan setup failed\n");
        return 3;
    }

    std::vector<Case> cases;
    {
        Case c;
        c.name = "pergament_gpu_detail_3x.png";
        c.radiusPx = 375.0f;
        c.pad = 40;
        c.reference = reference3x;
        c.expectPass = true;
        cases.push_back(c);
    }
    {
        Case c;
        c.name = "pergament_gpu_1x.png";
        c.reference = reference1x;
        cases.push_back(c);
    }
    {
        float dx = 0.0f, dz = 0.0f;
        if (FindDeadlyDemo(in, 3746.0f, 1429.0f, dx, dz))
        {
            std::printf("deadly demo at %.0f;%.0f\n", dx, dz);
            Case c;
            c.name = "pergament_gpu_deadly_3x.png";
            c.radiusPx = 375.0f;
            c.pad = 40;
            c.playerX = dx;
            c.playerZ = dz;
            c.flags |= MinimapGpu::FrameIgnoreFogForShroud;
            c.reference = referenceDeadly;
            cases.push_back(c);
        }
    }
    if (extra)
    {
        Case c;
        c.name = "case_heading_0p60_1x.png"; c.heading = 0.60f; cases.push_back(c);
        c = Case{}; c.name = "case_heading_0p60_3x.png"; c.heading = 0.60f; c.radiusPx = 375.0f; c.pad = 40; cases.push_back(c);
        c = Case{}; c.name = "case_zoom_in2_1x.png"; c.zoomStep = 2; cases.push_back(c);
        c = Case{}; c.name = "case_zoom_out2_1x.png"; c.zoomStep = -2; cases.push_back(c);
        c = Case{}; c.name = "case_flame0_all_blue_3x.png"; c.flameLevel = 0; c.radiusPx = 375.0f; c.pad = 40; cases.push_back(c);
        c = Case{}; c.name = "case_flame1_purple_3x.png"; c.flameLevel = 1; c.radiusPx = 375.0f; c.pad = 40; cases.push_back(c);
        c = Case{}; c.name = "case_fog_zero_1x.png"; c.zeroFog = true; c.noMarkers = true; cases.push_back(c);
        c = Case{}; c.name = "case_fog_zero_markers_3x.png"; c.zeroFog = true; c.radiusPx = 375.0f; c.pad = 40; cases.push_back(c);
        c = Case{}; c.name = "case_reveal_all_1x.png"; c.flags |= MinimapGpu::FrameRevealAll; cases.push_back(c);
        c = Case{}; c.name = "case_animated_t40_1x.png"; c.flags |= MinimapGpu::FrameAnimate; c.timeSeconds = 40.0f; cases.push_back(c);
        c = Case{}; c.name = "case_r240_1x.png"; c.radiusPx = 240.0f; cases.push_back(c);
        c = Case{}; c.name = "case_srgb_target_1x.png"; c.srgbTarget = true; cases.push_back(c);
        {
            // every sprite kind near the player, heading 0 (north up): remote player facing east
            // (arrow must point right), ping, waypoint, death and custom pin without atlas icons
            c = Case{}; c.name = "case_sprite_kinds_3x.png"; c.radiusPx = 375.0f; c.pad = 40; c.heading = 0.0f; c.noMarkers = true;
            const auto add = [&](float dx, float dz, MinimapGpu::MarkerKind kind, float heading)
            {
                MinimapGpu::MarkerInput m;
                m.x = c.playerX + dx; m.z = c.playerZ + dz; m.kind = kind; m.heading = heading; m.key = 0;
                c.extraMarkers.push_back(m);
            };
            add(120.0f, 0.0f, MinimapGpu::MarkerKind::RemotePlayer, 1.5708f);
            add(0.0f, 150.0f, MinimapGpu::MarkerKind::Ping, 0.0f);
            add(-150.0f, 0.0f, MinimapGpu::MarkerKind::Waypoint, 0.0f);
            add(0.0f, -150.0f, MinimapGpu::MarkerKind::Death, 0.0f);
            add(110.0f, -110.0f, MinimapGpu::MarkerKind::CustomPin, 0.0f);
            add(-110.0f, 110.0f, MinimapGpu::MarkerKind::MapMarker, 0.0f);
            cases.push_back(c);
        }
        // full 1080p frame, disc where the game puts it (top right): checks NDC and dynamic viewport
        c = Case{}; c.name = "case_frame_1920x1080.png"; c.frameWidth = 1920; c.frameHeight = 1080;
        c.centerX = 1920.0f - 58.0f - 12.0f - 125.0f; c.centerY = 70.0f + 12.0f + 125.0f; cases.push_back(c);
    }

    std::vector<std::uint8_t> unorm1x;
    for (const Case& c : cases)
    {
        std::vector<std::uint8_t> pixels;
        const bool ok = RenderCase(vk, in, c, trialMemory, outDir, &pixels);
        Check(ok, ("rendered " + c.name).c_str());
        if (!ok && vk.deviceLost)
            break;
        if (ok && c.name == "pergament_gpu_1x.png")
            unorm1x = pixels;
        if (ok && c.srgbTarget && unorm1x.size() == pixels.size())
        {
            // The sRGB path linearises in the shader and the hardware re-encodes: opaque pixels match
            // within rounding. Semi-transparent ones (drop shadow, AA edges) blend in linear space on
            // an sRGB attachment, so they legitimately differ (mostly the drop-shadow ring); judge
            // inside the opaque disc by mean and share within 8.
            int maxDiff = 0;
            double sum = 0.0;
            std::size_t within = 0, count = 0;
            for (std::size_t i = 0; i < pixels.size(); ++i)
            {
                const std::size_t p = i / 3;
                const float dx = static_cast<float>(p % 282) + 0.5f - 141.0f, dy = static_cast<float>(p / 282) + 0.5f - 141.0f;
                if (dx * dx + dy * dy > 123.0f * 123.0f)
                    continue;
                const int d = std::abs(static_cast<int>(pixels[i]) - static_cast<int>(unorm1x[i]));
                maxDiff = (std::max)(maxDiff, d);
                sum += d;
                within += d <= 8 ? 1 : 0;
                ++count;
            }
            const double share = 100.0 * within / count;
            std::printf("  srgb vs unorm (disc): mean %.3f, max %d, within 8: %.2f %%\n", sum / count, maxDiff, share);
            Check(sum / count < 1.0 && share >= 97.0, "sRGB target reproduces the UNORM output inside the disc");
        }
        if (ok && c.zeroFog && c.noMarkers)
        {
            // Inside the disc (excluding the arrow, cone and badge area) everything must be smoke: dark and unsaturated.
            const float cx = pixels.empty() ? 0.0f : 141.0f;
            std::size_t bright = 0, total = 0;
            for (int y = 0; y < 282; ++y)
                for (int x = 0; x < 282; ++x)
                {
                    const float dx = x + 0.5f - cx, dy = y + 0.5f - cx;
                    const float r = std::sqrt(dx * dx + dy * dy);
                    if (r > 118.0f || r < 30.0f)
                        continue;
                    const std::uint8_t* p = &pixels[(static_cast<std::size_t>(y) * 282 + x) * 3];
                    ++total;
                    bright += (p[0] > 100 || p[1] > 100 || p[2] > 100) ? 1 : 0;
                }
            std::printf("  fog zero: %zu of %zu disc pixels brighter than 100\n", bright, total);
            Check(total > 0 && bright * 1000 < total, "fog all zero renders only smoke (no parchment)");
        }
    }
    if (extra && !vk.deviceLost)
        RunPinsAltars(vk, in, trialMemory, pinsDir);
    if (!vk.deviceLost)
        RunNegativeChecks(vk, in);

    DestroyVulkan(vk);
    std::printf("%s (%d failure%s)\n", g_failures == 0 ? "PASS" : "FAIL", g_failures, g_failures == 1 ? "" : "s");
    return g_failures == 0 ? 0 : 1;
}
