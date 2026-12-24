// Implicit Vulkan layer that hands the game's device, queue, swapchain and
// present calls to minimap_mod.dll. Every other process gets a pure
// pass-through, and the game itself is untouched while the mod is absent.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace
{
    using VkResult = std::int32_t;
    using PFN_vkVoidFunction = void (*)();
    using PFN_vkGetInstanceProcAddr = PFN_vkVoidFunction (*)(void* instance, const char* name);
    using PFN_vkGetDeviceProcAddr = PFN_vkVoidFunction (*)(void* device, const char* name);
    using PFN_vkCreateInstance = VkResult (*)(const void* createInfo, const void* allocator, void** instance);
    using PFN_vkCreateDevice = VkResult (*)(void* physicalDevice, const void* createInfo, const void* allocator, void** device);
    using PFN_vkDestroyDevice = void (*)(void* device, const void* allocator);
    using PFN_vkGetDeviceQueue = void (*)(void* device, std::uint32_t family, std::uint32_t index, void** queue);
    using PFN_vkGetDeviceQueue2 = void (*)(void* device, const void* queueInfo, void** queue);
    using PFN_vkCreateSwapchainKHR = VkResult (*)(void* device, const void* createInfo, const void* allocator, void** swapchain);
    using PFN_vkDestroySwapchainKHR = void (*)(void* device, void* swapchain, const void* allocator);
    using PFN_vkGetSwapchainImagesKHR = VkResult (*)(void* device, void* swapchain, std::uint32_t* count, void* images);
    using PFN_vkQueuePresentKHR = VkResult (*)(void* queue, const void* presentInfo);
    using PFN_vkGetPhysicalDeviceMemoryProperties = void (*)(void* physicalDevice, void* properties);

    constexpr std::int32_t VK_STRUCTURE_TYPE_LOADER_INSTANCE_CREATE_INFO = 47;
    constexpr std::int32_t VK_STRUCTURE_TYPE_LOADER_DEVICE_CREATE_INFO = 48;
    constexpr std::int32_t VK_LAYER_LINK_INFO = 0;
    constexpr VkResult VK_ERROR_INITIALIZATION_FAILED = -3;

    struct VkBaseHeader
    {
        std::int32_t sType;
        const void* pNext;
    };

    struct VkLayerInstanceLink
    {
        VkLayerInstanceLink* pNext;
        PFN_vkGetInstanceProcAddr pfnNextGetInstanceProcAddr;
        void* pfnNextGetPhysicalDeviceProcAddr;
    };

    struct VkLayerInstanceCreateInfo
    {
        std::int32_t sType;
        const void* pNext;
        std::int32_t function;
        union
        {
            VkLayerInstanceLink* pLayerInfo;
            void* other[2];
        } u;
    };

    struct VkLayerDeviceLink
    {
        VkLayerDeviceLink* pNext;
        PFN_vkGetInstanceProcAddr pfnNextGetInstanceProcAddr;
        PFN_vkGetDeviceProcAddr pfnNextGetDeviceProcAddr;
    };

    struct VkLayerDeviceCreateInfo
    {
        std::int32_t sType;
        const void* pNext;
        std::int32_t function;
        union
        {
            VkLayerDeviceLink* pLayerInfo;
            void* other;
        } u;
    };

    struct VkNegotiateLayerInterface
    {
        std::int32_t sType;
        void* pNext;
        std::uint32_t loaderLayerInterfaceVersion;
        PFN_vkGetInstanceProcAddr pfnGetInstanceProcAddr;
        PFN_vkGetDeviceProcAddr pfnGetDeviceProcAddr;
        void* pfnGetPhysicalDeviceProcAddr;
    };

    struct VkDeviceQueueInfo2
    {
        std::int32_t sType;
        const void* pNext;
        std::uint32_t flags;
        std::uint32_t queueFamilyIndex;
        std::uint32_t queueIndex;
    };

    // Same layout as VkSwapchainCreateInfoKHR; only plain fields are read.
    struct SwapchainCreateInfo
    {
        std::int32_t sType;
        const void* pNext;
        std::uint32_t flags;
        void* surface;
        std::uint32_t minImageCount;
        std::uint32_t imageFormat;
        std::uint32_t imageColorSpace;
        std::uint32_t width;
        std::uint32_t height;
        std::uint32_t imageArrayLayers;
        std::uint32_t imageUsage;
        std::uint32_t imageSharingMode;
        std::uint32_t queueFamilyIndexCount;
        const std::uint32_t* pQueueFamilyIndices;
        std::uint32_t preTransform;
        std::uint32_t compositeAlpha;
        std::uint32_t presentMode;
        std::uint32_t clipped;
        void* oldSwapchain;
    };
    static_assert(offsetof(SwapchainCreateInfo, imageFormat) == 0x24 && offsetof(SwapchainCreateInfo, imageColorSpace) == 0x28 &&
        offsetof(SwapchainCreateInfo, width) == 0x2C && offsetof(SwapchainCreateInfo, oldSwapchain) == 0x60 &&
        sizeof(SwapchainCreateInfo) == 0x68, "VkSwapchainCreateInfoKHR layout (the mod reads imageColorSpace)");

    using OnPresentFn = VkResult (*)(void* queue, std::uint32_t family, void* device, const void* presentInfo, void* nextPresent);
    using OnSwapchainFn = void (*)(void* device, const void* createInfo, void* swapchain);
    using OnSwapchainImagesFn = void (*)(void* device, void* swapchain, std::uint32_t* count, void* images, VkResult result);
    using OnDeviceFn = void (*)(void* device, const void* memoryProperties, std::uint32_t size);
    using OnDeviceDestroyedFn = void (*)(void* device);

    // Same layout as VkPhysicalDeviceMemoryProperties (520 bytes).
    struct MemoryProperties
    {
        std::uint32_t memoryTypeCount;
        struct { std::uint32_t propertyFlags, heapIndex; } memoryTypes[32];
        std::uint32_t memoryHeapCount;
        struct { std::uint64_t size; std::uint32_t flags; } memoryHeaps[16];
    };
    static_assert(sizeof(MemoryProperties) == 520, "VkPhysicalDeviceMemoryProperties layout");

    struct InstanceData
    {
        void* instance = nullptr;
        PFN_vkGetInstanceProcAddr nextGetInstanceProcAddr = nullptr;
    };

    struct DeviceData
    {
        void* device = nullptr;
        PFN_vkGetDeviceProcAddr nextGetDeviceProcAddr = nullptr;
        PFN_vkDestroyDevice nextDestroyDevice = nullptr;
        PFN_vkGetDeviceQueue nextGetDeviceQueue = nullptr;
        PFN_vkGetDeviceQueue2 nextGetDeviceQueue2 = nullptr;
        PFN_vkCreateSwapchainKHR nextCreateSwapchain = nullptr;
        PFN_vkDestroySwapchainKHR nextDestroySwapchain = nullptr;
        PFN_vkGetSwapchainImagesKHR nextGetSwapchainImages = nullptr;
        PFN_vkQueuePresentKHR nextQueuePresent = nullptr;
        bool hasMemoryProperties = false;
        MemoryProperties memoryProperties{};
    };

    struct KnownSwapchain
    {
        void* device;
        void* swapchain;
        SwapchainCreateInfo info;
    };

    std::mutex g_mutex;
    std::unordered_map<void*, InstanceData> g_instances;
    std::unordered_map<void*, DeviceData> g_devices;
    std::unordered_map<void*, std::uint32_t> g_queueFamilies;
    std::vector<KnownSwapchain> g_swapchains;

    bool g_isGame = false;
    std::uint32_t g_recordVersion = 0;       // ++ when g_devices or g_swapchains change
    bool g_modResolved = false;
    bool g_modResolving = false;             // one thread is delivering the earlier records
    DWORD g_lastModLookupTick = 0;
    OnPresentFn g_onPresent = nullptr;
    OnSwapchainFn g_onSwapchain = nullptr;
    OnSwapchainImagesFn g_onSwapchainImages = nullptr;
    OnDeviceFn g_onDevice = nullptr; // optional like the next one; older mod builds do not export them
    OnDeviceDestroyedFn g_onDeviceDestroyed = nullptr;

    void* DispatchKey(void* handle)
    {
        return handle != nullptr ? *reinterpret_cast<void**>(handle) : nullptr;
    }

    DeviceData* FindDeviceLocked(void* handle)
    {
        auto found = g_devices.find(DispatchKey(handle));
        return found != g_devices.end() ? &found->second : nullptr;
    }

    // Looks the mod up lazily (it may load after the device exists), at most once a second, and gives
    // it every device and swapchain created before. Call it without g_mutex: the mod takes its own
    // locks. The callbacks become visible to the other threads only after the mod has the newest
    // records, so an old record can never overwrite a newer one. A device that goes away meanwhile
    // needs no word to the mod: without a present the mod has made nothing on it.
    void ResolveMod()
    {
        {
            std::lock_guard<std::mutex> lock(g_mutex);
            const DWORD now = GetTickCount();
            if (!g_isGame || g_modResolved || g_modResolving || (g_lastModLookupTick != 0 && now - g_lastModLookupTick < 1000))
                return;
            g_lastModLookupTick = now;
            g_modResolving = true;
        }

        const HMODULE mod = GetModuleHandleW(L"minimap_mod.dll");
        const auto find = [mod](const char* name) { return mod != nullptr ? GetProcAddress(mod, name) : nullptr; };
        const auto onPresent = reinterpret_cast<OnPresentFn>(find("EmbervaleMinimap_OnPresent"));
        const auto onSwapchain = reinterpret_cast<OnSwapchainFn>(find("EmbervaleMinimap_OnSwapchain"));
        const auto onImages = reinterpret_cast<OnSwapchainImagesFn>(find("EmbervaleMinimap_OnSwapchainImages"));
        const auto onDevice = reinterpret_cast<OnDeviceFn>(find("EmbervaleMinimap_OnDevice"));
        const auto onDeviceDestroyed = reinterpret_cast<OnDeviceDestroyedFn>(find("EmbervaleMinimap_OnDeviceDestroyed"));
        if (onPresent == nullptr || onSwapchain == nullptr || onImages == nullptr)
        {
            std::lock_guard<std::mutex> lock(g_mutex);
            g_modResolving = false;
            return;
        }

        bool delivered = false;
        std::uint32_t version = 0;
        for (;;)
        {
            std::vector<DeviceData> devices;
            std::vector<KnownSwapchain> swapchains;
            {
                std::lock_guard<std::mutex> lock(g_mutex);
                if (delivered && version == g_recordVersion)
                {
                    g_onPresent = onPresent;
                    g_onSwapchain = onSwapchain;
                    g_onSwapchainImages = onImages;
                    g_onDevice = onDevice;
                    g_onDeviceDestroyed = onDeviceDestroyed;
                    g_modResolved = true;
                    g_modResolving = false;
                    return;
                }
                version = g_recordVersion;
                for (const auto& entry : g_devices)
                    devices.push_back(entry.second);
                swapchains = g_swapchains;
            }
            for (const DeviceData& data : devices)
                if (onDevice != nullptr && data.hasMemoryProperties)
                    onDevice(data.device, &data.memoryProperties, sizeof(MemoryProperties));
            for (const KnownSwapchain& known : swapchains)
                onSwapchain(known.device, &known.info, known.swapchain);
            delivered = true;
        }
    }

    template <typename T>
    T LoadDeviceFn(PFN_vkGetDeviceProcAddr gdpa, void* device, const char* name)
    {
        return reinterpret_cast<T>(gdpa(device, name));
    }

    PFN_vkVoidFunction LayerGetInstanceProcAddr(void* instance, const char* name);
    PFN_vkVoidFunction LayerGetDeviceProcAddr(void* device, const char* name);

    VkResult LayerCreateInstance(const void* createInfo, const void* allocator, void** instance)
    {
        auto* chain = reinterpret_cast<const VkBaseHeader*>(reinterpret_cast<const VkBaseHeader*>(createInfo)->pNext);
        VkLayerInstanceCreateInfo* layerInfo = nullptr;
        while (chain != nullptr)
        {
            if (chain->sType == VK_STRUCTURE_TYPE_LOADER_INSTANCE_CREATE_INFO &&
                reinterpret_cast<const VkLayerInstanceCreateInfo*>(chain)->function == VK_LAYER_LINK_INFO)
            {
                layerInfo = const_cast<VkLayerInstanceCreateInfo*>(reinterpret_cast<const VkLayerInstanceCreateInfo*>(chain));
                break;
            }
            chain = reinterpret_cast<const VkBaseHeader*>(chain->pNext);
        }
        if (layerInfo == nullptr || layerInfo->u.pLayerInfo == nullptr)
            return VK_ERROR_INITIALIZATION_FAILED;

        PFN_vkGetInstanceProcAddr nextGipa = layerInfo->u.pLayerInfo->pfnNextGetInstanceProcAddr;
        layerInfo->u.pLayerInfo = layerInfo->u.pLayerInfo->pNext;

        auto nextCreate = reinterpret_cast<PFN_vkCreateInstance>(nextGipa(nullptr, "vkCreateInstance"));
        if (nextCreate == nullptr)
            return VK_ERROR_INITIALIZATION_FAILED;

        const VkResult result = nextCreate(createInfo, allocator, instance);
        if (result == 0 && instance != nullptr && *instance != nullptr)
        {
            std::lock_guard<std::mutex> lock(g_mutex);
            g_instances[DispatchKey(*instance)] = { *instance, nextGipa };
        }
        return result;
    }

    VkResult LayerCreateDevice(void* physicalDevice, const void* createInfo, const void* allocator, void** device)
    {
        auto* chain = reinterpret_cast<const VkBaseHeader*>(reinterpret_cast<const VkBaseHeader*>(createInfo)->pNext);
        VkLayerDeviceCreateInfo* layerInfo = nullptr;
        while (chain != nullptr)
        {
            if (chain->sType == VK_STRUCTURE_TYPE_LOADER_DEVICE_CREATE_INFO &&
                reinterpret_cast<const VkLayerDeviceCreateInfo*>(chain)->function == VK_LAYER_LINK_INFO)
            {
                layerInfo = const_cast<VkLayerDeviceCreateInfo*>(reinterpret_cast<const VkLayerDeviceCreateInfo*>(chain));
                break;
            }
            chain = reinterpret_cast<const VkBaseHeader*>(chain->pNext);
        }
        if (layerInfo == nullptr || layerInfo->u.pLayerInfo == nullptr)
            return VK_ERROR_INITIALIZATION_FAILED;

        PFN_vkGetInstanceProcAddr nextGipa = layerInfo->u.pLayerInfo->pfnNextGetInstanceProcAddr;
        PFN_vkGetDeviceProcAddr nextGdpa = layerInfo->u.pLayerInfo->pfnNextGetDeviceProcAddr;
        layerInfo->u.pLayerInfo = layerInfo->u.pLayerInfo->pNext;

        auto nextCreate = reinterpret_cast<PFN_vkCreateDevice>(nextGipa(nullptr, "vkCreateDevice"));
        if (nextCreate == nullptr)
            return VK_ERROR_INITIALIZATION_FAILED;

        const VkResult result = nextCreate(physicalDevice, createInfo, allocator, device);
        if (result != 0 || device == nullptr || *device == nullptr)
            return result;

        DeviceData data;
        data.device = *device;
        data.nextGetDeviceProcAddr = nextGdpa;
        data.nextDestroyDevice = LoadDeviceFn<PFN_vkDestroyDevice>(nextGdpa, *device, "vkDestroyDevice");
        data.nextGetDeviceQueue = LoadDeviceFn<PFN_vkGetDeviceQueue>(nextGdpa, *device, "vkGetDeviceQueue");
        data.nextGetDeviceQueue2 = LoadDeviceFn<PFN_vkGetDeviceQueue2>(nextGdpa, *device, "vkGetDeviceQueue2");
        data.nextCreateSwapchain = LoadDeviceFn<PFN_vkCreateSwapchainKHR>(nextGdpa, *device, "vkCreateSwapchainKHR");
        data.nextDestroySwapchain = LoadDeviceFn<PFN_vkDestroySwapchainKHR>(nextGdpa, *device, "vkDestroySwapchainKHR");
        data.nextGetSwapchainImages = LoadDeviceFn<PFN_vkGetSwapchainImagesKHR>(nextGdpa, *device, "vkGetSwapchainImagesKHR");
        data.nextQueuePresent = LoadDeviceFn<PFN_vkQueuePresentKHR>(nextGdpa, *device, "vkQueuePresentKHR");

        // Memory properties for the mod's renderer, queried through this layer's own instance
        // chain (a physical device shares its instance's dispatch key). The mod never sees the
        // physical device handle, which is only valid at this level of the chain.
        InstanceData instanceData{};
        if (g_isGame)
        {
            std::lock_guard<std::mutex> lock(g_mutex);
            auto found = g_instances.find(DispatchKey(physicalDevice));
            if (found != g_instances.end())
                instanceData = found->second;
            else if (g_instances.size() == 1)
                instanceData = g_instances.begin()->second;
        }
        if (instanceData.instance != nullptr && instanceData.nextGetInstanceProcAddr != nullptr)
        {
            auto getMemoryProperties = reinterpret_cast<PFN_vkGetPhysicalDeviceMemoryProperties>(
                instanceData.nextGetInstanceProcAddr(instanceData.instance, "vkGetPhysicalDeviceMemoryProperties"));
            if (getMemoryProperties != nullptr)
            {
                getMemoryProperties(physicalDevice, &data.memoryProperties);
                data.hasMemoryProperties = data.memoryProperties.memoryTypeCount != 0 && data.memoryProperties.memoryTypeCount <= 32;
            }
        }

        OnDeviceFn notify = nullptr;
        {
            std::lock_guard<std::mutex> lock(g_mutex);
            g_devices[DispatchKey(*device)] = data;
            ++g_recordVersion;
            notify = data.hasMemoryProperties ? g_onDevice : nullptr;
        }
        if (notify != nullptr)
            notify(data.device, &data.memoryProperties, sizeof(MemoryProperties));
        else
            ResolveMod();
        return result;
    }

    void LayerDestroyDevice(void* device, const void* allocator)
    {
        PFN_vkDestroyDevice next = nullptr;
        OnDeviceDestroyedFn notify = nullptr;
        {
            std::lock_guard<std::mutex> lock(g_mutex);
            DeviceData* data = FindDeviceLocked(device);
            if (data == nullptr)
                return;                          // also VK_NULL_HANDLE, which is allowed
            next = data->nextDestroyDevice;
            notify = g_onDeviceDestroyed;
            // Before the handles are free: another thread may get the same ones for new objects.
            g_devices.erase(DispatchKey(device));
            for (auto it = g_swapchains.begin(); it != g_swapchains.end();)
                it = it->device == device ? g_swapchains.erase(it) : it + 1;
            ++g_recordVersion;
        }
        if (notify != nullptr)
            notify(device);                      // the mod destroys what it made on this device
        if (next != nullptr)
            next(device, allocator);
    }

    void LayerGetDeviceQueue(void* device, std::uint32_t family, std::uint32_t index, void** queue)
    {
        PFN_vkGetDeviceQueue next = nullptr;
        {
            std::lock_guard<std::mutex> lock(g_mutex);
            if (DeviceData* data = FindDeviceLocked(device))
                next = data->nextGetDeviceQueue;
        }
        if (next == nullptr)
            return;

        next(device, family, index, queue);
        if (queue != nullptr && *queue != nullptr)
        {
            std::lock_guard<std::mutex> lock(g_mutex);
            g_queueFamilies[*queue] = family;
        }
    }

    void LayerGetDeviceQueue2(void* device, const void* queueInfo, void** queue)
    {
        PFN_vkGetDeviceQueue2 next = nullptr;
        {
            std::lock_guard<std::mutex> lock(g_mutex);
            if (DeviceData* data = FindDeviceLocked(device))
                next = data->nextGetDeviceQueue2;
        }
        if (next == nullptr)
            return;

        next(device, queueInfo, queue);
        if (queue != nullptr && *queue != nullptr && queueInfo != nullptr)
        {
            std::lock_guard<std::mutex> lock(g_mutex);
            g_queueFamilies[*queue] = reinterpret_cast<const VkDeviceQueueInfo2*>(queueInfo)->queueFamilyIndex;
        }
    }

    VkResult LayerCreateSwapchain(void* device, const void* createInfo, const void* allocator, void** swapchain)
    {
        PFN_vkCreateSwapchainKHR next = nullptr;
        {
            std::lock_guard<std::mutex> lock(g_mutex);
            if (DeviceData* data = FindDeviceLocked(device))
                next = data->nextCreateSwapchain;
        }
        if (next == nullptr)
            return VK_ERROR_INITIALIZATION_FAILED;

        const VkResult result = next(device, createInfo, allocator, swapchain);
        if (!g_isGame || result != 0 || swapchain == nullptr || *swapchain == nullptr || createInfo == nullptr)
            return result;

        KnownSwapchain known{};
        known.device = device;
        known.swapchain = *swapchain;
        std::memcpy(&known.info, createInfo, sizeof(known.info));
        known.info.pNext = nullptr;
        known.info.pQueueFamilyIndices = nullptr;

        OnSwapchainFn notify = nullptr;
        {
            std::lock_guard<std::mutex> lock(g_mutex);
            void* old = known.info.oldSwapchain;
            for (auto it = g_swapchains.begin(); it != g_swapchains.end();)
                it = (it->swapchain == old || it->swapchain == known.swapchain) ? g_swapchains.erase(it) : it + 1;
            g_swapchains.push_back(known);
            ++g_recordVersion;
            notify = g_onSwapchain;
        }
        if (notify != nullptr)
            notify(device, &known.info, known.swapchain);
        else
            ResolveMod();
        return result;
    }

    void LayerDestroySwapchain(void* device, void* swapchain, const void* allocator)
    {
        PFN_vkDestroySwapchainKHR next = nullptr;
        {
            std::lock_guard<std::mutex> lock(g_mutex);
            if (DeviceData* data = FindDeviceLocked(device))
                next = data->nextDestroySwapchain;
            for (auto it = g_swapchains.begin(); it != g_swapchains.end();)
                it = it->swapchain == swapchain ? g_swapchains.erase(it) : it + 1;
            ++g_recordVersion;
        }
        if (next != nullptr)
            next(device, swapchain, allocator);
    }

    VkResult LayerGetSwapchainImages(void* device, void* swapchain, std::uint32_t* count, void* images)
    {
        PFN_vkGetSwapchainImagesKHR next = nullptr;
        OnSwapchainImagesFn notify = nullptr;
        {
            std::lock_guard<std::mutex> lock(g_mutex);
            if (DeviceData* data = FindDeviceLocked(device))
                next = data->nextGetSwapchainImages;
            notify = g_onSwapchainImages;
        }
        if (next == nullptr)
            return VK_ERROR_INITIALIZATION_FAILED;

        const VkResult result = next(device, swapchain, count, images);
        if (g_isGame && notify != nullptr)
            notify(device, swapchain, count, images, result);
        return result;
    }

    VkResult LayerQueuePresent(void* queue, const void* presentInfo)
    {
        PFN_vkQueuePresentKHR next = nullptr;
        OnPresentFn onPresent = nullptr;
        void* device = nullptr;
        std::uint32_t family = 0;
        ResolveMod();
        {
            std::lock_guard<std::mutex> lock(g_mutex);
            if (DeviceData* data = FindDeviceLocked(queue))
            {
                next = data->nextQueuePresent;
                device = data->device;
            }
            auto found = g_queueFamilies.find(queue);
            if (found != g_queueFamilies.end())
                family = found->second;
            onPresent = g_onPresent;
        }
        if (next == nullptr)
            return VK_ERROR_INITIALIZATION_FAILED;

        if (g_isGame && onPresent != nullptr)
            return onPresent(queue, family, device, presentInfo, reinterpret_cast<void*>(next));
        return next(queue, presentInfo);
    }

    PFN_vkVoidFunction LayerGetDeviceProcAddr(void* device, const char* name)
    {
        if (std::strcmp(name, "vkGetDeviceProcAddr") == 0)
            return reinterpret_cast<PFN_vkVoidFunction>(&LayerGetDeviceProcAddr);
        if (std::strcmp(name, "vkDestroyDevice") == 0)
            return reinterpret_cast<PFN_vkVoidFunction>(&LayerDestroyDevice);
        if (std::strcmp(name, "vkGetDeviceQueue") == 0)
            return reinterpret_cast<PFN_vkVoidFunction>(&LayerGetDeviceQueue);
        if (std::strcmp(name, "vkGetDeviceQueue2") == 0)
            return reinterpret_cast<PFN_vkVoidFunction>(&LayerGetDeviceQueue2);
        if (std::strcmp(name, "vkCreateSwapchainKHR") == 0)
            return reinterpret_cast<PFN_vkVoidFunction>(&LayerCreateSwapchain);
        if (std::strcmp(name, "vkDestroySwapchainKHR") == 0)
            return reinterpret_cast<PFN_vkVoidFunction>(&LayerDestroySwapchain);
        if (std::strcmp(name, "vkGetSwapchainImagesKHR") == 0)
            return reinterpret_cast<PFN_vkVoidFunction>(&LayerGetSwapchainImages);
        if (std::strcmp(name, "vkQueuePresentKHR") == 0)
            return reinterpret_cast<PFN_vkVoidFunction>(&LayerQueuePresent);

        PFN_vkGetDeviceProcAddr next = nullptr;
        {
            std::lock_guard<std::mutex> lock(g_mutex);
            if (DeviceData* data = FindDeviceLocked(device))
                next = data->nextGetDeviceProcAddr;
        }
        return next != nullptr ? next(device, name) : nullptr;
    }

    PFN_vkVoidFunction LayerGetInstanceProcAddr(void* instance, const char* name)
    {
        if (std::strcmp(name, "vkGetInstanceProcAddr") == 0)
            return reinterpret_cast<PFN_vkVoidFunction>(&LayerGetInstanceProcAddr);
        if (std::strcmp(name, "vkCreateInstance") == 0)
            return reinterpret_cast<PFN_vkVoidFunction>(&LayerCreateInstance);
        if (std::strcmp(name, "vkCreateDevice") == 0)
            return reinterpret_cast<PFN_vkVoidFunction>(&LayerCreateDevice);
        if (std::strcmp(name, "vkGetDeviceProcAddr") == 0)
            return reinterpret_cast<PFN_vkVoidFunction>(&LayerGetDeviceProcAddr);
        if (instance == nullptr)
            return nullptr;

        PFN_vkGetInstanceProcAddr next = nullptr;
        {
            std::lock_guard<std::mutex> lock(g_mutex);
            auto found = g_instances.find(DispatchKey(instance));
            if (found != g_instances.end())
                next = found->second.nextGetInstanceProcAddr;
        }
        return next != nullptr ? next(instance, name) : nullptr;
    }
}

extern "C" __declspec(dllexport) VkResult vkNegotiateLoaderLayerInterfaceVersion(VkNegotiateLayerInterface* negotiate)
{
    if (negotiate == nullptr || negotiate->loaderLayerInterfaceVersion < 2)
        return VK_ERROR_INITIALIZATION_FAILED;

    negotiate->loaderLayerInterfaceVersion = 2;
    negotiate->pfnGetInstanceProcAddr = &LayerGetInstanceProcAddr;
    negotiate->pfnGetDeviceProcAddr = &LayerGetDeviceProcAddr;
    negotiate->pfnGetPhysicalDeviceProcAddr = nullptr;
    return 0;
}

extern "C" __declspec(dllexport) PFN_vkVoidFunction vkGetInstanceProcAddr(void* instance, const char* name)
{
    return LayerGetInstanceProcAddr(instance, name);
}

extern "C" __declspec(dllexport) PFN_vkVoidFunction vkGetDeviceProcAddr(void* device, const char* name)
{
    return LayerGetDeviceProcAddr(device, name);
}

BOOL APIENTRY DllMain(HMODULE, DWORD reason, LPVOID)
{
    if (reason == DLL_PROCESS_ATTACH)
    {
        wchar_t path[MAX_PATH] = {};
        GetModuleFileNameW(nullptr, path, MAX_PATH);
        const wchar_t* name = wcsrchr(path, L'\\');
        g_isGame = _wcsicmp(name != nullptr ? name + 1 : path, L"enshrouded.exe") == 0;
    }
    return TRUE;
}
