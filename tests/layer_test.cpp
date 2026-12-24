// Does the Vulkan layer hand the whole swapchain create info (with imageColorSpace) to the mod, and
// does it forget a device and a swapchain that the game destroys?
// Built twice from this file: with LAYER_TEST_MOD as a stub minimap_mod.dll next to the exe,
// and as the test, which includes the layer. LAYER_SOURCE can name an older layer version.
#ifdef LAYER_TEST_MOD
#include <windows.h>
#include <cstdint>
#include <cstring>

struct Received
{
    int calls = 0;
    void* swapchain = nullptr;
    unsigned char info[0x68] = {};
    int destroyedCalls = 0;
    void* destroyedDevice = nullptr;
};
static Received g_received;
static void (*g_onCall)() = nullptr;             // runs inside every callback
static void Called() { if (g_onCall != nullptr) g_onCall(); }

extern "C" __declspec(dllexport) Received* TestReceived() { return &g_received; }
extern "C" __declspec(dllexport) void TestOnCall(void (*hook)()) { g_onCall = hook; }
extern "C" __declspec(dllexport) void EmbervaleMinimap_OnDevice(void*, const void*, std::uint32_t) { Called(); }
extern "C" __declspec(dllexport) void EmbervaleMinimap_OnDeviceDestroyed(void* device)
{
    ++g_received.destroyedCalls;
    g_received.destroyedDevice = device;
    Called();
}
extern "C" __declspec(dllexport) std::int32_t EmbervaleMinimap_OnPresent(void*, std::uint32_t, void*, const void*, void*) { return 42; }
extern "C" __declspec(dllexport) void EmbervaleMinimap_OnSwapchain(void*, const void* createInfo, void* swapchain)
{
    ++g_received.calls;
    g_received.swapchain = swapchain;
    std::memcpy(g_received.info, createInfo, sizeof(g_received.info));
    Called();
}
extern "C" __declspec(dllexport) void EmbervaleMinimap_OnSwapchainImages(void*, void*, std::uint32_t*, void*, std::int32_t) {}
#else
#ifndef LAYER_SOURCE
#define LAYER_SOURCE "../src/vk_layer/minimap_layer.cpp"
#endif
#include LAYER_SOURCE
#include <cstdio>
#include <cstdlib>
#include <string>
#include <thread>

namespace
{
    struct Received
    {
        int calls;
        void* swapchain;
        unsigned char info[0x68];
        int destroyedCalls;
        void* destroyedDevice;
    };
    VkResult nextResult = 0;
    void* const kHandle = reinterpret_cast<void*>(0x900);

    VkResult FakeCreateSwapchain(void*, const void*, const void*, void** swapchain)
    {
        *swapchain = kHandle;
        return nextResult;
    }
    VkResult FakePresent(void*, const void*) { return 7; }

    // The end of the chain below the layer. A dispatchable handle starts with its dispatch key.
    struct FakeHandle { void* key; };
    FakeHandle instance{ &instance }, physicalDevice{ &instance }, devices[2] = { { &devices[0] }, { &devices[1] } };
    int devicesMade = 0;
    int destroyedDevices = 0, destroyedSwapchains = 0;
    const Received* modReceived = nullptr;
    int modCallsAtDestroy = 0;                   // calls the mod had when the device really went

    VkResult FakeCreateDevice(void*, const void*, const void*, void** device)
    {
        *device = &devices[devicesMade++];
        return 0;
    }
    void FakeDestroyDevice(void*, const void*)
    {
        ++destroyedDevices;
        modCallsAtDestroy = modReceived != nullptr ? modReceived->destroyedCalls : 0;
    }
    void FakeDestroySwapchain(void*, void*, const void*) { ++destroyedSwapchains; }
    void FakeMemoryProperties(void*, void* properties) { static_cast<MemoryProperties*>(properties)->memoryTypeCount = 1; }

    template <typename T>
    PFN_vkVoidFunction Fn(T* function) { return reinterpret_cast<PFN_vkVoidFunction>(function); }

    PFN_vkVoidFunction FakeInstanceProc(void*, const char* name)
    {
        const std::string wanted = name;
        return wanted == "vkCreateDevice" ? Fn(&FakeCreateDevice) :
            wanted == "vkGetPhysicalDeviceMemoryProperties" ? Fn(&FakeMemoryProperties) : nullptr;
    }
    PFN_vkVoidFunction FakeDeviceProc(void*, const char* name)
    {
        const std::string wanted = name;
        return wanted == "vkCreateSwapchainKHR" ? Fn(&FakeCreateSwapchain) : wanted == "vkQueuePresentKHR" ? Fn(&FakePresent) :
            wanted == "vkDestroyDevice" ? Fn(&FakeDestroyDevice) : wanted == "vkDestroySwapchainKHR" ? Fn(&FakeDestroySwapchain) : nullptr;
    }

    void* CreateDevice()
    {
        VkLayerDeviceLink link{ nullptr, &FakeInstanceProc, &FakeDeviceProc };
        VkLayerDeviceCreateInfo layerInfo{ VK_STRUCTURE_TYPE_LOADER_DEVICE_CREATE_INFO, nullptr, VK_LAYER_LINK_INFO, { &link } };
        const VkBaseHeader createInfo{ 3, &layerInfo };
        void* device = nullptr;
        return LayerCreateDevice(&physicalDevice, &createInfo, nullptr, &device) == 0 ? device : nullptr;
    }

    // As the game does it: through the function the layer gives out for the device.
    void DestroyDevice(void* device)
    {
        reinterpret_cast<void (*)(void*, const void*)>(LayerGetDeviceProcAddr(device, "vkDestroyDevice"))(device, nullptr);
    }
    void DestroySwapchain(void* device, void* swapchain)
    {
        reinterpret_cast<void (*)(void*, void*, const void*)>(LayerGetDeviceProcAddr(device, "vkDestroySwapchainKHR"))(device, swapchain, nullptr);
    }

    int hookCalls = 0;
    int hookBlocked = 0;

    // Inside a callback of the mod: can another thread of the game still use the layer?
    void OtherThreadUsesTheLayer()
    {
        ++hookCalls;
        std::thread([] {
            if (g_mutex.try_lock())
                g_mutex.unlock();
            else
                ++hookBlocked;
        }).join();
    }

    void Check(bool ok, const char* text)
    {
        std::printf("%s: %s\n", ok ? "PASS" : "FAIL", text);
        if (!ok)
            std::exit(1);
    }

    void Fill(unsigned char (&info)[0x68], std::uint32_t format, std::uint32_t colorSpace)
    {
        for (int i = 0; i < 0x68; ++i)
            info[i] = static_cast<unsigned char>(i + 1);
        std::memcpy(info + 0x24, &format, 4);
        std::memcpy(info + 0x28, &colorSpace, 4);
        std::memset(info + 0x60, 0, 8);          // oldSwapchain
    }

    // Everything as the game passed it, only the two pointers the layer must not keep are cleared.
    bool Matches(const Received& received, unsigned char (&sent)[0x68])
    {
        unsigned char expected[0x68];
        std::memcpy(expected, sent, sizeof(expected));
        std::memset(expected + 0x08, 0, 8);      // pNext
        std::memset(expected + 0x48, 0, 8);      // pQueueFamilyIndices
        return received.swapchain == kHandle && std::memcmp(received.info, expected, sizeof(expected)) == 0;
    }
}

int main()
{
    g_isGame = true;                             // the exe has another name than the game
    g_instances[DispatchKey(&instance)] = { &instance, &FakeInstanceProc };

    unsigned char first[0x68], second[0x68];
    Fill(first, 64, 1000104008);
    Fill(second, 64, 0);
    void* swapchain = nullptr;
    void* old = CreateDevice();
    Check(old == &devices[0] && LayerCreateSwapchain(old, second, nullptr, &swapchain) == 0, "a first device and its swapchain");
    DestroySwapchain(old, swapchain);
    Check(destroyedSwapchains == 1 && g_swapchains.empty(), "a destroyed swapchain is passed on and forgotten");
    Check(LayerCreateSwapchain(old, second, nullptr, &swapchain) == 0, "another swapchain on the first device");
    DestroyDevice(old);
    Check(destroyedDevices == 1 && g_devices.empty() && g_swapchains.empty(), "a destroyed device is passed on and forgotten with its swapchains");

    void* device = CreateDevice();
    Check(LayerCreateSwapchain(device, first, nullptr, &swapchain) == 0 && swapchain == kHandle && LayerQueuePresent(device, nullptr) == 7,
        "without the mod, the layer only passes everything on");

    HMODULE mod = LoadLibraryW(L"minimap_mod.dll");
    auto* getReceived = mod != nullptr ? reinterpret_cast<Received* (*)()>(GetProcAddress(mod, "TestReceived")) : nullptr;
    Check(getReceived != nullptr, "the stub mod is next to the test (never the real mod)");
    const Received& received = *getReceived();
    modReceived = &received;
    reinterpret_cast<void (*)(void (*)())>(GetProcAddress(mod, "TestOnCall"))(&OtherThreadUsesTheLayer);
    g_lastModLookupTick = 0;
    Check(LayerQueuePresent(device, nullptr) == 42 && received.calls == 1 && Matches(received, first),
        "a mod that loads later gets the whole earlier create info (format 64, HDR10)");
    Check(hookCalls == 2 && hookBlocked == 0, "the earlier device and swapchain are handed over without the lock of the layer");
    Check(LayerCreateSwapchain(device, second, nullptr, &swapchain) == 0 && received.calls == 2 && Matches(received, second),
        "a new creation on the same handle is passed on at once (format 64, sRGB)");
    nextResult = -1;
    Check(LayerCreateSwapchain(device, first, nullptr, &swapchain) == -1 && received.calls == 2 && Matches(received, second),
        "a failed creation is not passed on");

    hookCalls = 0;
    DestroyDevice(nullptr);
    Check(received.destroyedCalls == 0 && destroyedDevices == 1, "destroying no device does nothing");
    DestroyDevice(device);
    Check(received.destroyedCalls == 1 && received.destroyedDevice == device && modCallsAtDestroy == 1 && destroyedDevices == 2 &&
        hookCalls == 1 && hookBlocked == 0, "the mod hears of the end of its device before the device goes, without the lock of the layer");
    return 0;
}
#endif
