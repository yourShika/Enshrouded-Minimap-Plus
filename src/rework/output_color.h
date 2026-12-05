#pragma once

// What the overlay has to write into a swapchain, and the HDR10 colour math for the CPU (the
// same as shaders/hdr10_output.hlsl). docs/minimap-build-27054636.md section 8.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include "vk_min.h"

namespace MinimapColor
{
    enum class Output : std::uint8_t
    {
        Off,                              // unknown or unsupported: draw nothing
        Sdr,                              // sRGB values as they are
        SdrLinear,                        // linear values; the _SRGB format encodes them
        Hdr10,                            // BT.2020 primaries, ST 2084 (PQ)
    };

    constexpr bool IsHdr10Format(std::uint32_t format)
    {
        return format == MinimapVk::VK_FORMAT_A2B10G10R10_UNORM_PACK32 || format == MinimapVk::VK_FORMAT_A2R10G10B10_UNORM_PACK32;
    }

    // From vkCreateSwapchainKHR's create info. A format alone never means HDR: surfaces offer
    // the 10-bit formats with the sRGB color space too. sRGB values shown as PQ would be up to
    // 10,000 nits, so there is no guess.
    constexpr Output Classify(bool createInfoKnown, std::uint32_t format, std::uint32_t colorSpace)
    {
        if (!createInfoKnown)
            return Output::Off;
        if (colorSpace == MinimapVk::VK_COLOR_SPACE_HDR10_ST2084_EXT)
            return IsHdr10Format(format) ? Output::Hdr10 : Output::Off;
        if (colorSpace != MinimapVk::VK_COLOR_SPACE_SRGB_NONLINEAR_KHR)
            return Output::Off;
        switch (format)
        {
        case MinimapVk::VK_FORMAT_R8G8B8A8_UNORM:
        case MinimapVk::VK_FORMAT_B8G8R8A8_UNORM:
        case MinimapVk::VK_FORMAT_A8B8G8R8_UNORM_PACK32:
        case MinimapVk::VK_FORMAT_A2R10G10B10_UNORM_PACK32:
        case MinimapVk::VK_FORMAT_A2B10G10R10_UNORM_PACK32:
            return Output::Sdr;
        case MinimapVk::VK_FORMAT_R8G8B8A8_SRGB:
        case MinimapVk::VK_FORMAT_B8G8R8A8_SRGB:
            return Output::SdrLinear;
        default:
            return Output::Off;
        }
    }

    inline const char* OutputName(Output output)
    {
        switch (output)
        {
        case Output::Sdr: return "sdr";
        case Output::SdrLinear: return "sdr-linear";
        case Output::Hdr10: return "hdr10-pq";
        default: return "off";
        }
    }

    // Nits of sRGB white on HDR10. The game composites its own UI with 250 nits.
    constexpr int kHdrWhiteMin = 80, kHdrWhiteDefault = 250, kHdrWhiteMax = 400;

    inline float ClampHdrWhite(float nits)
    {
        return nits >= static_cast<float>(kHdrWhiteMin) ? (std::min)(nits, static_cast<float>(kHdrWhiteMax)) :
            nits < static_cast<float>(kHdrWhiteMin) ? static_cast<float>(kHdrWhiteMin) : static_cast<float>(kHdrWhiteDefault);   // NaN
    }

    inline float Clamp01(float v) { return (std::min)((std::max)(0.0f, v), 1.0f); }   // NaN gives 0

    inline float PqEncode(float y)        // y = nits / 10000
    {
        const float p = std::pow(Clamp01(y), 0.1593017578125f);
        return std::pow((0.8359375f + 18.8515625f * p) / (1.0f + 18.6875f * p), 78.84375f);
    }

    // sRGB (gamma space, 0..1) to BT.2020 PQ. Linear first, then the primaries.
    inline void EncodeHdr10(const float srgb[3], float white, float out[3])
    {
        float l[3];
        for (int i = 0; i < 3; ++i)
        {
            const float c = Clamp01(srgb[i]);
            l[i] = (c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f)) * (white / 10000.0f);
        }
        out[0] = PqEncode(0.627403896f * l[0] + 0.329283038f * l[1] + 0.043313066f * l[2]);
        out[1] = PqEncode(0.069097289f * l[0] + 0.919540395f * l[1] + 0.011362316f * l[2]);
        out[2] = PqEncode(0.016391439f * l[0] + 0.088013308f * l[1] + 0.895595253f * l[2]);
    }

    // The classic widget clears thousands of rectangles per frame in a few hundred colours.
    class Hdr10ColorCache
    {
    public:
        const float* Get(float r, float g, float b, float white)
        {
            const auto mix = [](float v) { return static_cast<std::uint32_t>(Clamp01(v) * 4095.0f); };
            Entry& entry = m_entries[(mix(r) * 73856093u ^ mix(g) * 19349663u ^ mix(b) * 83492791u) % kEntries];
            if (entry.white != white || entry.srgb[0] != r || entry.srgb[1] != g || entry.srgb[2] != b)
            {
                entry.srgb[0] = r; entry.srgb[1] = g; entry.srgb[2] = b;
                entry.white = white;
                EncodeHdr10(entry.srgb, white, entry.pq);
            }
            return entry.pq;
        }

    private:
        static constexpr std::uint32_t kEntries = 1021;
        struct Entry { float srgb[3] = {}, white = 0.0f, pq[3] = {}; };    // white 0: empty
        Entry m_entries[kEntries];
    };
}
