// Does the Vulkan layer hand the whole swapchain create info (with imageColorSpace) to the mod?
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
};
static Received g_received;
static void (*g_onCall)() = nullptr;             // runs inside every callback
static void Called() { if (g_onCall != nullptr) g_onCall(); }

extern "C" __declspec(dllexport) Received* TestReceived() { return &g_received; }
extern "C" __declspec(dllexport) void TestOnCall(void (*hook)()) { g_onCall = hook; }
extern "C" __declspec(dllexport) void EmbervaleMinimap_OnDevice(void*, const void*, std::uint32_t) { Called(); }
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
#include <thread>

namespace
{
    struct Received
    {
        int calls;
        void* swapchain;
        unsigned char info[0x68];
    };
    VkResult nextResult = 0;
    void* const kHandle = reinterpret_cast<void*>(0x900);

    VkResult FakeCreateSwapchain(void*, const void*, const void*, void** swapchain)
    {
        *swapchain = kHandle;
        return nextResult;
    }
    VkResult FakePresent(void*, const void*) { return 7; }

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
    void* key = &key;
    void* device = &key;                         // a dispatchable handle starts with its dispatch key
    DeviceData data;
    data.device = device;
    data.nextCreateSwapchain = &FakeCreateSwapchain;
    data.nextQueuePresent = &FakePresent;
    data.hasMemoryProperties = true;
    g_devices[DispatchKey(device)] = data;

    unsigned char first[0x68], second[0x68];
    Fill(first, 64, 1000104008);
    Fill(second, 64, 0);
    void* swapchain = nullptr;
    Check(LayerCreateSwapchain(device, first, nullptr, &swapchain) == 0 && swapchain == kHandle && LayerQueuePresent(device, nullptr) == 7,
        "without the mod, the layer only passes everything on");

    HMODULE mod = LoadLibraryW(L"minimap_mod.dll");
    auto* getReceived = mod != nullptr ? reinterpret_cast<Received* (*)()>(GetProcAddress(mod, "TestReceived")) : nullptr;
    Check(getReceived != nullptr, "the stub mod is next to the test (never the real mod)");
    const Received& received = *getReceived();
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
    return 0;
}
#endif
