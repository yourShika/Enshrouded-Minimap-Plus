#include "pch.h"

#include "gpu_minimap.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <new>

#include "map_coords.h"
#include "minimap_shaders_spv.h"

namespace MinimapGpu
{
    using namespace MinimapVk;

    namespace
    {
        struct MapPush                     // mirrors shaders/pergament_map.hlsl
        {
            float disc[4];
            float target[4];
            float view[4];
            float heightInfo[4];
            float options[4];
        };
        static_assert(sizeof(MapPush) == 80, "MapPush layout");

        struct SpritePush                  // mirrors shaders/pergament_sprite.hlsl
        {
            float rect[4];
            float uv[4];
            float color[4];
            float color2[4];
            float misc[4];
            float misc2[4];
        };
        static_assert(sizeof(SpritePush) == 96, "SpritePush layout");

        struct CavePush                    // mirrors shaders/pergament_cave.hlsl; disc/target/view as MapPush
        {
            float disc[4];
            float target[4];
            float view[4];
            float cave[4];
            float tail[4];
            float options[4];
        };
        static_assert(sizeof(CavePush) == 96, "CavePush layout");

        int s_caveFailForTest = 0;         // gpu_offscreen_test --cave-fail* (Renderer::CaveFailStage)

        enum SpriteMode : int { ModeIcon = 0, ModeShadow = 1, ModeBadge = 2, ModeDiamond = 3, ModeDot = 4, ModeAltar = 5, ModeRing = 6, ModeChevron = 7 };

        constexpr std::uint32_t kPushStages = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
        constexpr std::uint32_t kMaxSwapchainImages = 16;
        constexpr std::uint32_t kMaxTextureSide = 4096;

        float Clamp01(float v) { return v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v); }

        float SmoothStep(float a, float b, float x)
        {
            const float t = Clamp01((x - a) / (b - a));
            return t * t * (3.0f - 2.0f * t);
        }

        bool Finite(float v) { return std::isfinite(v); }

        // Pulse phase in [0, 1); double keeps it smooth for long sessions.
        float PinPhase(float timeSeconds)
        {
            if (!std::isfinite(timeSeconds))
                return 0.0f;
            double phase = std::fmod(static_cast<double>(timeSeconds) / static_cast<double>(kPinPulsePeriodS), 1.0);
            if (phase < 0.0)
                phase += 1.0;
            return static_cast<float>(phase);
        }

        // Smallest absolute difference of two angles (radians).
        float AngleDistance(float a, float b)
        {
            const float d = std::fmod(std::fabs(a - b), 6.28318531f);
            return d > 3.14159265f ? 6.28318531f - d : d;
        }

        std::uint8_t ToByte(float v)
        {
            const float r = v * 255.0f + 0.5f;
            return static_cast<std::uint8_t>(r < 0.0f ? 0.0f : (r > 255.0f ? 255.0f : r));
        }

        template <typename Fn>
        bool ResolveDeviceFn(Fn& out, void* device, GetDeviceProcAddrFn getDeviceProcAddr, const char* name)
        {
            out = reinterpret_cast<Fn>(getDeviceProcAddr(device, name));
            return out != nullptr;
        }

        // Sliding box blur with clamped edges, separable, identical to render.cs BoxBlur.
        void BoxBlurClamped(std::vector<float>& a, std::uint32_t n, int radius, int passes)
        {
            std::vector<float> b(a.size());
            std::vector<float> sums(n);
            std::vector<float> padded(static_cast<std::size_t>(n) + 2u * static_cast<std::size_t>(radius) + 2u);
            const int N = static_cast<int>(n);
            const float inv = 1.0f / static_cast<float>(2 * radius + 1);
            auto clampI = [N](int v) { return v < 0 ? 0 : (v > N - 1 ? N - 1 : v); };
            for (int p = 0; p < passes; ++p)
            {
                for (int y = 0; y < N; ++y)
                {
                    // edge-extended copy of the row, so the sliding window needs no clamping
                    const float* src = a.data() + static_cast<std::size_t>(y) * n;
                    for (int x = 0; x < N + 2 * radius + 2; ++x)
                        padded[x] = src[clampI(x - radius - 1)];
                    float* dst = b.data() + static_cast<std::size_t>(y) * n;
                    float s = 0.0f;
                    for (int x = 1; x <= 2 * radius + 1; ++x)
                        s += padded[x];
                    for (int x = 0; x < N; ++x)
                    {
                        dst[x] = s * inv;
                        s += padded[x + 2 * radius + 2] - padded[x + 1];
                    }
                }
                // vertical pass row by row with one running sum per column: cache friendly, same
                // per-column arithmetic order as render.cs (this runs on the present thread when
                // the flame level changes)
                std::fill(sums.begin(), sums.end(), 0.0f);
                for (int y = -radius; y <= radius; ++y)
                {
                    const float* row = b.data() + static_cast<std::size_t>(clampI(y)) * n;
                    for (int x = 0; x < N; ++x)
                        sums[x] += row[x];
                }
                for (int y = 0; y < N; ++y)
                {
                    float* out = a.data() + static_cast<std::size_t>(y) * n;
                    const float* add = b.data() + static_cast<std::size_t>(clampI(y + radius + 1)) * n;
                    const float* sub = b.data() + static_cast<std::size_t>(clampI(y - radius)) * n;
                    for (int x = 0; x < N; ++x)
                    {
                        out[x] = sums[x] * inv;
                        sums[x] += add[x] - sub[x];
                    }
                }
            }
        }

        // Box blur that divides by the in-range tap count (render.cs MakeShadow).
        void BoxBlurNormalized(std::vector<float>& a, int w, int h, int radius, int passes)
        {
            std::vector<float> b(a.size());
            for (int p = 0; p < passes; ++p)
            {
                for (int y = 0; y < h; ++y)
                    for (int x = 0; x < w; ++x)
                    {
                        float s = 0.0f;
                        int count = 0;
                        for (int k = -radius; k <= radius; ++k)
                        {
                            const int xx = x + k;
                            if (xx < 0 || xx >= w)
                                continue;
                            s += a[static_cast<std::size_t>(y) * w + xx];
                            ++count;
                        }
                        b[static_cast<std::size_t>(y) * w + x] = s / static_cast<float>(count);
                    }
                for (int y = 0; y < h; ++y)
                    for (int x = 0; x < w; ++x)
                    {
                        float s = 0.0f;
                        int count = 0;
                        for (int k = -radius; k <= radius; ++k)
                        {
                            const int yy = y + k;
                            if (yy < 0 || yy >= h)
                                continue;
                            s += b[static_cast<std::size_t>(yy) * w + x];
                            ++count;
                        }
                        a[static_cast<std::size_t>(y) * w + x] = s / static_cast<float>(count);
                    }
            }
        }

        // Area (box) resample of interleaved float channels; exact fractional coverage.
        std::vector<float> AreaResample(const std::vector<float>& src, int sw, int sh, int channels, int dw, int dh)
        {
            std::vector<float> tmp(static_cast<std::size_t>(dw) * sh * channels, 0.0f);
            const double sx = static_cast<double>(sw) / dw;
            for (int y = 0; y < sh; ++y)
                for (int x = 0; x < dw; ++x)
                {
                    const double x0 = x * sx, x1 = (x + 1) * sx;
                    for (int i = static_cast<int>(std::floor(x0)); i < static_cast<int>(std::ceil(x1)) && i < sw; ++i)
                    {
                        const double wgt = ((std::min)(x1, i + 1.0) - (std::max)(x0, static_cast<double>(i))) / sx;
                        for (int c = 0; c < channels; ++c)
                            tmp[(static_cast<std::size_t>(y) * dw + x) * channels + c] += static_cast<float>(wgt * src[(static_cast<std::size_t>(y) * sw + i) * channels + c]);
                    }
                }
            std::vector<float> out(static_cast<std::size_t>(dw) * dh * channels, 0.0f);
            const double sy = static_cast<double>(sh) / dh;
            for (int y = 0; y < dh; ++y)
            {
                const double y0 = y * sy, y1 = (y + 1) * sy;
                for (int j = static_cast<int>(std::floor(y0)); j < static_cast<int>(std::ceil(y1)) && j < sh; ++j)
                {
                    const double wgt = ((std::min)(y1, j + 1.0) - (std::max)(y0, static_cast<double>(j))) / sy;
                    for (int x = 0; x < dw; ++x)
                        for (int c = 0; c < channels; ++c)
                            out[(static_cast<std::size_t>(y) * dw + x) * channels + c] += static_cast<float>(wgt * tmp[(static_cast<std::size_t>(j) * dw + x) * channels + c]);
                }
            }
            return out;
        }

        // Shadow alpha like render.cs MakeShadow: pad by 2*blur, normalized box blur, 2 passes, x1.6.
        std::vector<float> MakeShadowAlpha(const std::vector<float>& alpha, int w, int h, int pad, int blur)
        {
            const int sw = w + pad * 2, sh = h + pad * 2;
            std::vector<float> a(static_cast<std::size_t>(sw) * sh, 0.0f);
            for (int y = 0; y < h; ++y)
                for (int x = 0; x < w; ++x)
                    a[static_cast<std::size_t>(y + pad) * sw + x + pad] = alpha[static_cast<std::size_t>(y) * w + x];
            BoxBlurNormalized(a, sw, sh, blur, 2);
            for (float& v : a)
                v = (std::min)(1.0f, v * 1.6f);
            return a;
        }
    }

    // ------------------------------------------------------------------ API loading

    bool DeviceApi::Ready() const
    {
        const void* const fns[] = {
            createBuffer, destroyBuffer, createImage, destroyImage, createImageView, destroyImageView,
            createSampler, destroySampler, createShaderModule, destroyShaderModule, createDescriptorSetLayout,
            destroyDescriptorSetLayout, createDescriptorPool, destroyDescriptorPool, createPipelineLayout,
            destroyPipelineLayout, createGraphicsPipelines, destroyPipeline, getBufferMemoryRequirements,
            getImageMemoryRequirements, allocateMemory, freeMemory, bindBufferMemory, bindImageMemory, mapMemory,
            unmapMemory, flushMappedMemoryRanges, allocateDescriptorSets, updateDescriptorSets, cmdPipelineBarrier,
            cmdCopyBufferToImage, cmdBindPipeline, cmdBindDescriptorSets, cmdPushConstants, cmdDraw, cmdSetViewport,
            cmdSetScissor };
        for (const void* fn : fns)
            if (fn == nullptr)
                return false;
        return true;
    }

    bool LoadDeviceApi(DeviceApi& api, void* device, GetDeviceProcAddrFn getDeviceProcAddr)
    {
        api = DeviceApi{};
        if (device == nullptr || getDeviceProcAddr == nullptr)
            return false;

        bool ok = true;
        ok &= ResolveDeviceFn(api.createBuffer, device, getDeviceProcAddr, "vkCreateBuffer");
        ok &= ResolveDeviceFn(api.destroyBuffer, device, getDeviceProcAddr, "vkDestroyBuffer");
        ok &= ResolveDeviceFn(api.createImage, device, getDeviceProcAddr, "vkCreateImage");
        ok &= ResolveDeviceFn(api.destroyImage, device, getDeviceProcAddr, "vkDestroyImage");
        ok &= ResolveDeviceFn(api.createImageView, device, getDeviceProcAddr, "vkCreateImageView");
        ok &= ResolveDeviceFn(api.destroyImageView, device, getDeviceProcAddr, "vkDestroyImageView");
        ok &= ResolveDeviceFn(api.createSampler, device, getDeviceProcAddr, "vkCreateSampler");
        ok &= ResolveDeviceFn(api.destroySampler, device, getDeviceProcAddr, "vkDestroySampler");
        ok &= ResolveDeviceFn(api.createShaderModule, device, getDeviceProcAddr, "vkCreateShaderModule");
        ok &= ResolveDeviceFn(api.destroyShaderModule, device, getDeviceProcAddr, "vkDestroyShaderModule");
        ok &= ResolveDeviceFn(api.createDescriptorSetLayout, device, getDeviceProcAddr, "vkCreateDescriptorSetLayout");
        ok &= ResolveDeviceFn(api.destroyDescriptorSetLayout, device, getDeviceProcAddr, "vkDestroyDescriptorSetLayout");
        ok &= ResolveDeviceFn(api.createDescriptorPool, device, getDeviceProcAddr, "vkCreateDescriptorPool");
        ok &= ResolveDeviceFn(api.destroyDescriptorPool, device, getDeviceProcAddr, "vkDestroyDescriptorPool");
        ok &= ResolveDeviceFn(api.createPipelineLayout, device, getDeviceProcAddr, "vkCreatePipelineLayout");
        ok &= ResolveDeviceFn(api.destroyPipelineLayout, device, getDeviceProcAddr, "vkDestroyPipelineLayout");
        ok &= ResolveDeviceFn(api.createGraphicsPipelines, device, getDeviceProcAddr, "vkCreateGraphicsPipelines");
        ok &= ResolveDeviceFn(api.destroyPipeline, device, getDeviceProcAddr, "vkDestroyPipeline");
        ok &= ResolveDeviceFn(api.getBufferMemoryRequirements, device, getDeviceProcAddr, "vkGetBufferMemoryRequirements");
        ok &= ResolveDeviceFn(api.getImageMemoryRequirements, device, getDeviceProcAddr, "vkGetImageMemoryRequirements");
        ok &= ResolveDeviceFn(api.allocateMemory, device, getDeviceProcAddr, "vkAllocateMemory");
        ok &= ResolveDeviceFn(api.freeMemory, device, getDeviceProcAddr, "vkFreeMemory");
        ok &= ResolveDeviceFn(api.bindBufferMemory, device, getDeviceProcAddr, "vkBindBufferMemory");
        ok &= ResolveDeviceFn(api.bindImageMemory, device, getDeviceProcAddr, "vkBindImageMemory");
        ok &= ResolveDeviceFn(api.mapMemory, device, getDeviceProcAddr, "vkMapMemory");
        ok &= ResolveDeviceFn(api.unmapMemory, device, getDeviceProcAddr, "vkUnmapMemory");
        ok &= ResolveDeviceFn(api.flushMappedMemoryRanges, device, getDeviceProcAddr, "vkFlushMappedMemoryRanges");
        ok &= ResolveDeviceFn(api.allocateDescriptorSets, device, getDeviceProcAddr, "vkAllocateDescriptorSets");
        ok &= ResolveDeviceFn(api.updateDescriptorSets, device, getDeviceProcAddr, "vkUpdateDescriptorSets");
        ok &= ResolveDeviceFn(api.cmdPipelineBarrier, device, getDeviceProcAddr, "vkCmdPipelineBarrier");
        ok &= ResolveDeviceFn(api.cmdCopyBufferToImage, device, getDeviceProcAddr, "vkCmdCopyBufferToImage");
        ok &= ResolveDeviceFn(api.cmdBindPipeline, device, getDeviceProcAddr, "vkCmdBindPipeline");
        ok &= ResolveDeviceFn(api.cmdBindDescriptorSets, device, getDeviceProcAddr, "vkCmdBindDescriptorSets");
        ok &= ResolveDeviceFn(api.cmdPushConstants, device, getDeviceProcAddr, "vkCmdPushConstants");
        ok &= ResolveDeviceFn(api.cmdDraw, device, getDeviceProcAddr, "vkCmdDraw");
        ok &= ResolveDeviceFn(api.cmdSetViewport, device, getDeviceProcAddr, "vkCmdSetViewport");
        ok &= ResolveDeviceFn(api.cmdSetScissor, device, getDeviceProcAddr, "vkCmdSetScissor");
        return ok && api.Ready();
    }

    // ------------------------------------------------------------------ CPU helpers

    void RemoveDarkIconBackplate(std::uint8_t* rgba, std::uint32_t width, std::uint32_t height)
    {
        // The atlas bakes an opaque near-black plate behind every glyph. Flood-fill from the
        // icon border through transparent or dark pixels and drop the dark ones; dark details
        // enclosed by the coloured glyph are kept. Running it twice changes nothing.
        if (rgba == nullptr || width == 0 || height == 0)
            return;
        const int w = static_cast<int>(width), h = static_cast<int>(height);
        const auto isDark = [&](int i)
        {
            const std::uint8_t* p = rgba + static_cast<std::size_t>(i) * 4u;
            return (std::max)((std::max)(p[0], p[1]), p[2]) < 60;
        };
        const auto passable = [&](int i) { return rgba[static_cast<std::size_t>(i) * 4u + 3u] <= 24 || isDark(i); };

        std::vector<std::uint8_t> visited(static_cast<std::size_t>(w) * h, 0);
        std::vector<int> stack;
        for (int x = 0; x < w; ++x) { stack.push_back(x); stack.push_back((h - 1) * w + x); }
        for (int y = 0; y < h; ++y) { stack.push_back(y * w); stack.push_back(y * w + w - 1); }
        while (!stack.empty())
        {
            const int i = stack.back();
            stack.pop_back();
            if (visited[static_cast<std::size_t>(i)] || !passable(i))
                continue;
            visited[static_cast<std::size_t>(i)] = 1;
            if (isDark(i))
                rgba[static_cast<std::size_t>(i) * 4u + 3u] = 0;
            const int x = i % w, y = i / w;
            if (x > 0) stack.push_back(i - 1);
            if (x + 1 < w) stack.push_back(i + 1);
            if (y > 0) stack.push_back(i - w);
            if (y + 1 < h) stack.push_back(i + w);
        }
    }

    void BuildShroudDensityRG8(const std::uint8_t* level, std::uint32_t size, int flameLevel, std::vector<std::uint8_t>& outRG)
    {
        outRG.clear();
        if (level == nullptr || size == 0 || size > kMaxTextureSide)
            return;
        const std::size_t count = static_cast<std::size_t>(size) * size;
        std::vector<float> normal(count, 0.0f), deadly(count, 0.0f);
        for (std::size_t i = 0; i < count; ++i)
        {
            const int lv = level[i];
            if (lv < 1 || lv > 10)                         // 0 = no shroud, 15 = outside the world
                continue;
            if (flameLevel <= 0 || lv <= flameLevel)
                normal[i] = 1.0f;
            else
                deadly[i] = 1.0f;
        }
        BoxBlurClamped(normal, size, 2, 3);
        BoxBlurClamped(deadly, size, 2, 3);
        outRG.resize(count * 2);
        for (std::size_t i = 0; i < count; ++i)
        {
            outRG[i * 2] = ToByte(normal[i]);
            outRG[i * 2 + 1] = ToByte(deadly[i]);
        }
    }

    std::uint16_t FloatToHalf(float value)
    {
        std::uint32_t bits = 0;
        std::memcpy(&bits, &value, sizeof(bits));
        const std::uint32_t sign = (bits >> 16) & 0x8000u;
        const std::int32_t exponent = static_cast<std::int32_t>((bits >> 23) & 0xFF) - 127 + 15;
        std::uint32_t mantissa = bits & 0x7FFFFFu;
        if (((bits >> 23) & 0xFF) == 0xFF)
            return static_cast<std::uint16_t>(sign | 0x7C00u | (mantissa ? 0x200u : 0u));
        if (exponent >= 31)
            return static_cast<std::uint16_t>(sign | 0x7C00u);
        if (exponent <= 0)
        {
            if (exponent < -10)
                return static_cast<std::uint16_t>(sign);
            mantissa |= 0x800000u;
            const std::uint32_t shift = static_cast<std::uint32_t>(14 - exponent);
            std::uint32_t half = mantissa >> shift;
            const std::uint32_t rest = mantissa & ((1u << shift) - 1u);
            const std::uint32_t halfway = 1u << (shift - 1u);
            if (rest > halfway || (rest == halfway && (half & 1u)))
                ++half;
            return static_cast<std::uint16_t>(sign | half);
        }
        std::uint32_t half = (static_cast<std::uint32_t>(exponent) << 10) | (mantissa >> 13);
        const std::uint32_t rest = mantissa & 0x1FFFu;
        if (rest > 0x1000u || (rest == 0x1000u && (half & 1u)))
            ++half;                                        // carries into the exponent correctly
        return static_cast<std::uint16_t>(sign | half);
    }

    float PinBreath(float timeSeconds)
    {
        return 0.5f - 0.5f * std::cos(6.28318531f * PinPhase(timeSeconds));
    }

    float AltarDashPeriodPx(float edgePx, float uiScale)
    {
        const float target = kAltarDashTargetPx * (Finite(uiScale) && uiScale > 0.0f ? uiScale : 1.0f);
        if (!Finite(edgePx) || edgePx <= 0.0f)
            return target;
        const float n = (std::max)(2.0f, std::round(edgePx / target));
        return edgePx / n;
    }

    // ------------------------------------------------------------------ Renderer: resources

    namespace
    {
        // Host-supplied memory properties are only used when they are self-consistent.
        bool ValidMemoryProperties(const VkPhysicalDeviceMemoryProperties& properties)
        {
            if (properties.memoryTypeCount == 0 || properties.memoryTypeCount > 32 ||
                properties.memoryHeapCount == 0 || properties.memoryHeapCount > 16)
                return false;
            for (std::uint32_t i = 0; i < properties.memoryTypeCount; ++i)
                if (properties.memoryTypes[i].heapIndex >= properties.memoryHeapCount)
                    return false;
            return true;
        }
    }

    void Renderer::Fail(const std::string& reason)
    {
        // Also called from catch blocks; a second allocation failure only loses the line.
        if (m_failDetail != nullptr)
        {
            try
            {
                if (m_failDetail->empty())
                    *m_failDetail = reason;
            }
            catch (...) {}
            return;
        }
        if (m_log == nullptr)
            return;
        try { m_log(("[Minimap] Pergament renderer: " + reason).c_str()); }
        catch (...) {}
    }

    bool Renderer::AllocateMemory(const VkMemoryRequirements& requirements, bool hostVisible, void** memory, void** mapped)
    {
        *memory = nullptr;
        if (mapped != nullptr)
            *mapped = nullptr;

        // By trial like the classic renderer (the game gives us no memory properties). With
        // properties (offscreen test) the preferred types go first and host-visible requests
        // never try a type that cannot be mapped.
        std::uint32_t order[32];
        std::uint32_t orderCount = 0;
        if (m_haveMemoryProperties)
        {
            const std::uint32_t want = hostVisible ? (VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) : VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
            for (int pass = 0; pass < 2; ++pass)
                for (std::uint32_t i = 0; i < m_memoryProperties.memoryTypeCount && i < 32; ++i)
                {
                    const std::uint32_t flags = m_memoryProperties.memoryTypes[i].propertyFlags;
                    const bool preferred = (flags & want) == want;
                    if ((pass == 0) != preferred)
                        continue;
                    if (hostVisible && (flags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) == 0)
                        continue;
                    order[orderCount++] = i;
                }
        }
        else
        {
            for (std::uint32_t i = 0; i < 32; ++i)
                order[orderCount++] = i;
        }

        for (std::uint32_t k = 0; k < orderCount; ++k)
        {
            const std::uint32_t index = order[k];
            if ((requirements.memoryTypeBits & (1u << index)) == 0)
                continue;
            VkMemoryAllocateInfo alloc{};
            alloc.allocationSize = requirements.size;
            alloc.memoryTypeIndex = index;
            void* candidate = nullptr;
            if (m_api.allocateMemory(m_target.device, &alloc, nullptr, &candidate) != VK_SUCCESS || candidate == nullptr)
                continue;
            if (hostVisible)
            {
                void* pointer = nullptr;
                if (m_api.mapMemory(m_target.device, candidate, 0, requirements.size, 0, &pointer) != VK_SUCCESS || pointer == nullptr)
                {
                    m_api.freeMemory(m_target.device, candidate, nullptr);
                    continue;
                }
                if (mapped != nullptr)
                    *mapped = pointer;
            }
            *memory = candidate;
            return true;
        }
        return false;
    }

    bool Renderer::CreateTexture(Texture& texture, std::uint32_t width, std::uint32_t height, std::uint32_t format, std::uint32_t texelBytes, const char* label)
    {
        texture = Texture{};
        texture.width = width;
        texture.height = height;
        texture.format = format;
        texture.texelBytes = texelBytes;

        VkImageCreateInfo info{};
        info.format = format;
        info.extent.width = width;
        info.extent.height = height;
        info.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
        std::int32_t result = m_api.createImage(m_target.device, &info, nullptr, &texture.image);
        if (result != VK_SUCCESS || texture.image == nullptr)
        {
            texture.image = nullptr;
            Fail(std::string("vkCreateImage failed for ") + label + " (" + std::to_string(result) + ")");
            return false;
        }

        VkMemoryRequirements requirements{};
        m_api.getImageMemoryRequirements(m_target.device, texture.image, &requirements);
        if (!AllocateMemory(requirements, false, &texture.memory, nullptr))
        {
            Fail(std::string("no memory type accepted the ") + label + " texture");
            return false;
        }
        result = m_api.bindImageMemory(m_target.device, texture.image, texture.memory, 0);
        if (result != VK_SUCCESS)
        {
            Fail(std::string("vkBindImageMemory failed for ") + label + " (" + std::to_string(result) + ")");
            return false;
        }

        VkImageViewCreateInfo view{};
        view.image = texture.image;
        view.format = format;
        result = m_api.createImageView(m_target.device, &view, nullptr, &texture.view);
        if (result != VK_SUCCESS || texture.view == nullptr)
        {
            texture.view = nullptr;
            Fail(std::string("vkCreateImageView failed for ") + label + " (" + std::to_string(result) + ")");
            return false;
        }
        return true;
    }

    void Renderer::DestroyTexture(Texture& texture)
    {
        if (m_target.device != nullptr && m_api.Ready())
        {
            if (texture.view != nullptr)
                m_api.destroyImageView(m_target.device, texture.view, nullptr);
            if (texture.image != nullptr)
                m_api.destroyImage(m_target.device, texture.image, nullptr);
            if (texture.memory != nullptr)
                m_api.freeMemory(m_target.device, texture.memory, nullptr);
        }
        texture = Texture{};
    }

    bool Renderer::CreateHostBuffer(HostBuffer& buffer, std::uint64_t size, const char* label)
    {
        buffer = HostBuffer{};
        VkBufferCreateInfo info{};
        info.size = size;
        info.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
        std::int32_t result = m_api.createBuffer(m_target.device, &info, nullptr, &buffer.buffer);
        if (result != VK_SUCCESS || buffer.buffer == nullptr)
        {
            buffer.buffer = nullptr;
            Fail(std::string("vkCreateBuffer failed for ") + label + " (" + std::to_string(result) + ")");
            return false;
        }
        VkMemoryRequirements requirements{};
        m_api.getBufferMemoryRequirements(m_target.device, buffer.buffer, &requirements);
        if (!AllocateMemory(requirements, true, &buffer.memory, &buffer.mapped))
        {
            Fail(std::string("no mappable memory type for ") + label);
            return false;
        }
        result = m_api.bindBufferMemory(m_target.device, buffer.buffer, buffer.memory, 0);
        if (result != VK_SUCCESS)
        {
            Fail(std::string("vkBindBufferMemory failed for ") + label + " (" + std::to_string(result) + ")");
            return false;
        }
        buffer.size = size;
        return true;
    }

    void Renderer::DestroyHostBuffer(HostBuffer& buffer)
    {
        if (m_target.device != nullptr && m_api.Ready())
        {
            if (buffer.memory != nullptr && buffer.mapped != nullptr)
                m_api.unmapMemory(m_target.device, buffer.memory);
            if (buffer.buffer != nullptr)
                m_api.destroyBuffer(m_target.device, buffer.buffer, nullptr);
            if (buffer.memory != nullptr)
                m_api.freeMemory(m_target.device, buffer.memory, nullptr);
        }
        buffer = HostBuffer{};
    }

    bool Renderer::FlushHostBuffer(const HostBuffer& buffer)
    {
        VkMappedMemoryRange range{};
        range.memory = buffer.memory;
        range.offset = 0;
        range.size = VK_WHOLE_SIZE;
        return m_api.flushMappedMemoryRanges(m_target.device, 1, &range) == VK_SUCCESS;
    }

    bool Renderer::CreateDescriptors()
    {
        VkSamplerCreateInfo samplerInfo{};
        std::int32_t result = m_api.createSampler(m_target.device, &samplerInfo, nullptr, &m_sampler);
        if (result != VK_SUCCESS || m_sampler == nullptr)
        {
            m_sampler = nullptr;
            Fail("vkCreateSampler failed (" + std::to_string(result) + ")");
            return false;
        }

        VkDescriptorSetLayoutBinding mapBindings[4];
        for (std::uint32_t i = 0; i < 4; ++i)
            mapBindings[i].binding = i;
        VkDescriptorSetLayoutCreateInfo mapLayoutInfo{};
        mapLayoutInfo.bindingCount = 4;
        mapLayoutInfo.pBindings = mapBindings;
        VkDescriptorSetLayoutBinding spriteBinding{};
        VkDescriptorSetLayoutCreateInfo spriteLayoutInfo{};
        spriteLayoutInfo.bindingCount = 1;
        spriteLayoutInfo.pBindings = &spriteBinding;
        if (m_api.createDescriptorSetLayout(m_target.device, &mapLayoutInfo, nullptr, &m_mapSetLayout) != VK_SUCCESS || m_mapSetLayout == nullptr ||
            m_api.createDescriptorSetLayout(m_target.device, &spriteLayoutInfo, nullptr, &m_spriteSetLayout) != VK_SUCCESS || m_spriteSetLayout == nullptr)
        {
            Fail("vkCreateDescriptorSetLayout failed");
            return false;
        }

        VkDescriptorPoolSize poolSize{};
        poolSize.descriptorCount = 5;
        VkDescriptorPoolCreateInfo poolInfo{};
        poolInfo.maxSets = 2;
        poolInfo.poolSizeCount = 1;
        poolInfo.pPoolSizes = &poolSize;
        if (m_api.createDescriptorPool(m_target.device, &poolInfo, nullptr, &m_descriptorPool) != VK_SUCCESS || m_descriptorPool == nullptr)
        {
            m_descriptorPool = nullptr;
            Fail("vkCreateDescriptorPool failed");
            return false;
        }

        void* layouts[2] = { m_mapSetLayout, m_spriteSetLayout };
        void* sets[2] = {};
        VkDescriptorSetAllocateInfo allocInfo{};
        allocInfo.descriptorPool = m_descriptorPool;
        allocInfo.descriptorSetCount = 2;
        allocInfo.pSetLayouts = layouts;
        if (m_api.allocateDescriptorSets(m_target.device, &allocInfo, sets) != VK_SUCCESS || sets[0] == nullptr || sets[1] == nullptr)
        {
            Fail("vkAllocateDescriptorSets failed");
            return false;
        }
        m_mapSet = sets[0];
        m_spriteSet = sets[1];

        const Texture* mapTextures[4] = { &m_map, &m_fog, &m_shroud, &m_height };
        VkDescriptorImageInfo images[5];
        VkWriteDescriptorSet writes[5];
        for (std::uint32_t i = 0; i < 5; ++i)
        {
            images[i].sampler = m_sampler;
            images[i].imageView = i < 4 ? mapTextures[i]->view : m_atlas.view;
            writes[i].dstSet = i < 4 ? m_mapSet : m_spriteSet;
            writes[i].dstBinding = i < 4 ? i : 0;
            writes[i].descriptorCount = 1;
            writes[i].pImageInfo = &images[i];
        }
        m_api.updateDescriptorSets(m_target.device, 5, writes, 0, nullptr);
        return true;
    }

    bool Renderer::CreatePipelines()
    {
        const bool hdr = m_target.hdr10;
        const std::uint32_t* code[4] = { kPergamentMapVertSpv, hdr ? kPergamentMapHdrFragSpv : kPergamentMapFragSpv,
            kPergamentSpriteVertSpv, hdr ? kPergamentSpriteHdrFragSpv : kPergamentSpriteFragSpv };
        const std::size_t sizes[4] = { kPergamentMapVertSpvSize, hdr ? kPergamentMapHdrFragSpvSize : kPergamentMapFragSpvSize,
            kPergamentSpriteVertSpvSize, hdr ? kPergamentSpriteHdrFragSpvSize : kPergamentSpriteFragSpvSize };
        for (int i = 0; i < 4; ++i)
        {
            if (sizes[i] < 20 || code[i][0] != 0x07230203u)
            {
                Fail("embedded SPIR-V is invalid");
                return false;
            }
            VkShaderModuleCreateInfo info{};
            info.codeSize = sizes[i];
            info.pCode = code[i];
            if (m_api.createShaderModule(m_target.device, &info, nullptr, &m_shaderModules[i]) != VK_SUCCESS || m_shaderModules[i] == nullptr)
            {
                m_shaderModules[i] = nullptr;
                Fail("vkCreateShaderModule failed (shader " + std::to_string(i) + ")");
                return false;
            }
        }

        VkPushConstantRange mapRange{ kPushStages, 0, static_cast<std::uint32_t>(sizeof(MapPush)) };
        VkPushConstantRange spriteRange{ kPushStages, 0, static_cast<std::uint32_t>(sizeof(SpritePush)) };
        VkPipelineLayoutCreateInfo mapLayoutInfo{};
        mapLayoutInfo.setLayoutCount = 1;
        mapLayoutInfo.pSetLayouts = &m_mapSetLayout;
        mapLayoutInfo.pushConstantRangeCount = 1;
        mapLayoutInfo.pPushConstantRanges = &mapRange;
        VkPipelineLayoutCreateInfo spriteLayoutInfo = mapLayoutInfo;
        spriteLayoutInfo.pSetLayouts = &m_spriteSetLayout;
        spriteLayoutInfo.pPushConstantRanges = &spriteRange;
        if (m_api.createPipelineLayout(m_target.device, &mapLayoutInfo, nullptr, &m_mapPipelineLayout) != VK_SUCCESS || m_mapPipelineLayout == nullptr ||
            m_api.createPipelineLayout(m_target.device, &spriteLayoutInfo, nullptr, &m_spritePipelineLayout) != VK_SUCCESS || m_spritePipelineLayout == nullptr)
        {
            Fail("vkCreatePipelineLayout failed");
            return false;
        }

        VkPipelineVertexInputStateCreateInfo vertexInput{};
        VkPipelineInputAssemblyStateCreateInfo inputAssembly{};
        VkPipelineViewportStateCreateInfo viewportState{};
        viewportState.viewportCount = 1;
        viewportState.scissorCount = 1;
        VkPipelineRasterizationStateCreateInfo raster{};
        VkPipelineMultisampleStateCreateInfo multisample{};
        VkPipelineColorBlendAttachmentState blend{};
        blend.blendEnable = 1;                             // premultiplied colour, keep the swapchain alpha
        blend.srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
        blend.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        blend.colorBlendOp = VK_BLEND_OP_ADD;
        blend.srcAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
        blend.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
        blend.alphaBlendOp = VK_BLEND_OP_ADD;
        blend.colorWriteMask = VK_COLOR_COMPONENT_RGBA;
        VkPipelineColorBlendStateCreateInfo blendState{};
        blendState.attachmentCount = 1;
        blendState.pAttachments = &blend;
        const std::uint32_t dynamicStates[2] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR };
        VkPipelineDynamicStateCreateInfo dynamicState{};
        dynamicState.dynamicStateCount = 2;
        dynamicState.pDynamicStates = dynamicStates;

        for (int p = 0; p < 2; ++p)
        {
            VkPipelineShaderStageCreateInfo stages[2];
            stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
            stages[0].module = m_shaderModules[p * 2];
            stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
            stages[1].module = m_shaderModules[p * 2 + 1];

            VkGraphicsPipelineCreateInfo info{};
            info.stageCount = 2;
            info.pStages = stages;
            info.pVertexInputState = &vertexInput;
            info.pInputAssemblyState = &inputAssembly;
            info.pViewportState = &viewportState;
            info.pRasterizationState = &raster;
            info.pMultisampleState = &multisample;
            info.pColorBlendState = &blendState;
            info.pDynamicState = &dynamicState;
            info.layout = p == 0 ? m_mapPipelineLayout : m_spritePipelineLayout;
            info.renderPass = m_target.renderPass;
            info.subpass = 0;
            void** out = p == 0 ? &m_mapPipeline : &m_spritePipeline;
            const std::int32_t result = m_api.createGraphicsPipelines(m_target.device, nullptr, 1, &info, nullptr, out);
            if (result != VK_SUCCESS || *out == nullptr)
            {
                *out = nullptr;
                Fail(std::string("vkCreateGraphicsPipelines failed for the ") + (p == 0 ? "map" : "sprite") + " pipeline (" + std::to_string(result) + ")");
                return false;
            }
        }
        return true;
    }

    bool Renderer::BuildAtlas(const StaticData& data, std::vector<std::uint8_t>& atlasRgba, std::uint32_t& atlasHeight)
    {
        struct Pending { std::uint32_t key, width, height; std::vector<std::uint8_t> rgba; };
        std::vector<Pending> icons;
        std::uint32_t rejected = 0;
        for (std::uint32_t i = 0; data.icons != nullptr && i < data.iconCount && i < 1024; ++i)
        {
            const IconInput& in = data.icons[i];
            if (in.rgba == nullptr || in.key == 0 || in.width == 0 || in.height == 0 || in.width > kMaxIconSide || in.height > kMaxIconSide)
            {
                ++rejected;
                continue;
            }
            bool duplicate = false;
            for (const Pending& p : icons)
                duplicate |= p.key == in.key;
            if (duplicate)
                continue;
            Pending p{ in.key, in.width, in.height, std::vector<std::uint8_t>(in.rgba, in.rgba + static_cast<std::size_t>(in.width) * in.height * 4u) };
            if (data.removeIconBackplates)
                RemoveDarkIconBackplate(p.rgba.data(), p.width, p.height);
            icons.push_back(std::move(p));
        }
        if (rejected > 0 && m_log != nullptr)
            m_log(("[Minimap] Pergament atlas skipped " + std::to_string(rejected) + " icon(s) (missing, key 0 or larger than 56 px)").c_str());

        const std::uint32_t cells = static_cast<std::uint32_t>(icons.size()) * 2u + 2u;
        const std::uint32_t rows = (cells + kAtlasColumns - 1) / kAtlasColumns;
        const std::uint32_t atlasWidth = kAtlasColumns * kAtlasCell;
        atlasHeight = rows * kAtlasCell;
        if (atlasHeight > kMaxTextureSide)
            return false;
        atlasRgba.assign(static_cast<std::size_t>(atlasWidth) * atlasHeight * 4u, 0);

        // Places straight or alpha-only float pixels, premultiplied, centred in cell `index`.
        const auto place = [&](std::uint32_t index, const float* rgbaPremul, std::uint32_t w, std::uint32_t h, AtlasCell& cell)
        {
            const std::uint32_t cx = (index % kAtlasColumns) * kAtlasCell + (kAtlasCell - w) / 2;
            const std::uint32_t cy = (index / kAtlasColumns) * kAtlasCell + (kAtlasCell - h) / 2;
            for (std::uint32_t y = 0; y < h; ++y)
                for (std::uint32_t x = 0; x < w; ++x)
                {
                    const float* src = rgbaPremul + (static_cast<std::size_t>(y) * w + x) * 4u;
                    std::uint8_t* dst = atlasRgba.data() + ((static_cast<std::size_t>(cy) + y) * atlasWidth + cx + x) * 4u;
                    for (int c = 0; c < 4; ++c)
                        dst[c] = ToByte(src[c]);
                }
            cell.u0 = static_cast<float>(cx) / atlasWidth;
            cell.v0 = static_cast<float>(cy) / atlasHeight;
            cell.u1 = static_cast<float>(cx + w) / atlasWidth;
            cell.v1 = static_cast<float>(cy + h) / atlasHeight;
            cell.width = w;
            cell.height = h;
        };
        const auto shadowPixels = [](const std::vector<float>& alpha)
        {
            std::vector<float> px(alpha.size() * 4u, 0.0f);
            for (std::size_t i = 0; i < alpha.size(); ++i)
                px[i * 4 + 3] = alpha[i];                  // rgb 0: colour comes from push constants
            return px;
        };

        m_cells.clear();
        for (std::size_t i = 0; i < icons.size(); ++i)
        {
            const Pending& icon = icons[i];
            const std::size_t count = static_cast<std::size_t>(icon.width) * icon.height;
            std::vector<float> premul(count * 4u), alpha(count);
            for (std::size_t p = 0; p < count; ++p)
            {
                const float a = icon.rgba[p * 4 + 3] / 255.0f;
                for (int c = 0; c < 3; ++c)
                    premul[p * 4 + c] = icon.rgba[p * 4 + c] / 255.0f * a;
                premul[p * 4 + 3] = a;
                alpha[p] = a;
            }
            IconCells iconCells{};
            place(static_cast<std::uint32_t>(i * 2), premul.data(), icon.width, icon.height, iconCells.icon);
            const std::vector<float> shadow = MakeShadowAlpha(alpha, static_cast<int>(icon.width), static_cast<int>(icon.height), 4, 2);
            const std::vector<float> shadowPx = shadowPixels(shadow);
            place(static_cast<std::uint32_t>(i * 2 + 1), shadowPx.data(), icon.width + 8, icon.height + 8, iconCells.shadow);
            m_cells[icon.key] = iconCells;
        }

        m_hasArrow = false;
        if (data.arrowRgba != nullptr && data.arrowSize >= kArrowCellSize && data.arrowSize <= kMaxTextureSide)
        {
            const int n = static_cast<int>(data.arrowSize);
            std::vector<float> premul(static_cast<std::size_t>(n) * n * 4u), alpha(static_cast<std::size_t>(n) * n);
            for (std::size_t p = 0; p < alpha.size(); ++p)
            {
                const float a = data.arrowRgba[p * 4 + 3] / 255.0f;
                for (int c = 0; c < 3; ++c)
                    premul[p * 4 + c] = data.arrowRgba[p * 4 + c] / 255.0f * a;
                premul[p * 4 + 3] = a;
                alpha[p] = a;
            }
            const std::uint32_t arrowIndex = static_cast<std::uint32_t>(icons.size() * 2);
            const std::vector<float> arrow = AreaResample(premul, n, n, 4, kArrowCellSize, kArrowCellSize);
            place(arrowIndex, arrow.data(), kArrowCellSize, kArrowCellSize, m_arrowCell);

            constexpr int kShadowInner = 37;
            const std::vector<float> small = AreaResample(alpha, n, n, 1, kShadowInner, kShadowInner);
            const int pad = (static_cast<int>(kArrowShadowCellSize) - kShadowInner) / 2;
            std::vector<float> shadow(static_cast<std::size_t>(kArrowShadowCellSize) * kArrowShadowCellSize, 0.0f);
            for (int y = 0; y < kShadowInner; ++y)
                for (int x = 0; x < kShadowInner; ++x)
                    shadow[static_cast<std::size_t>(y + pad) * kArrowShadowCellSize + x + pad] = small[static_cast<std::size_t>(y) * kShadowInner + x];
            BoxBlurNormalized(shadow, kArrowShadowCellSize, kArrowShadowCellSize, 3, 2);
            for (float& v : shadow)
                v = (std::min)(1.0f, v * 1.6f);
            const std::vector<float> shadowPx = shadowPixels(shadow);
            place(arrowIndex + 1, shadowPx.data(), kArrowShadowCellSize, kArrowShadowCellSize, m_arrowShadowCell);
            m_hasArrow = true;
        }
        return true;
    }

    // ------------------------------------------------------------------ Renderer: lifecycle

    bool Renderer::Create(const DeviceApi& api, const TargetInfo& target, const StaticData& data, MinimapImage::LogSink log)
    {
        // Runs on the game's present thread: an allocation failure (tens of MB of CPU-side
        // data) must not unwind into the Vulkan loader, and nothing created so far may stay.
        try { return CreateUnguarded(api, target, data, log); }
        catch (const std::bad_alloc&) { Fail("out of memory during create"); }
        catch (...) { Fail("exception during create"); }
        Destroy();
        return false;
    }

    bool Renderer::CreateUnguarded(const DeviceApi& api, const TargetInfo& target, const StaticData& data, MinimapImage::LogSink log)
    {
        Destroy();
        m_log = log;

        if (!api.Ready())
        {
            Fail("device functions missing");
            return false;
        }
        if (target.device == nullptr || target.renderPass == nullptr || target.width == 0 || target.height == 0 ||
            target.width > 16384 || target.height > 16384 || target.imageCount == 0 || target.imageCount > kMaxSwapchainImages)
        {
            Fail("invalid target (device, render pass, extent or image count)");
            return false;
        }
        if (target.hdr10 && !MinimapColor::IsHdr10Format(target.colorFormat))
        {
            Fail("HDR10 needs a 10-bit format");
            return false;
        }
        if (data.mapRgba == nullptr || data.mapSize < 64 || data.mapSize > kMaxTextureSide)
        {
            Fail("map texture missing");
            return false;
        }
        m_api = api;
        m_target = target;
        m_srgbTarget = target.colorFormat == VK_FORMAT_R8G8B8A8_SRGB || target.colorFormat == VK_FORMAT_B8G8R8A8_SRGB;
        if (target.memoryProperties != nullptr)
            m_memoryProperties = *target.memoryProperties;
        else if (target.physicalDevice != nullptr && target.getPhysicalDeviceMemoryProperties != nullptr)
            target.getPhysicalDeviceMemoryProperties(target.physicalDevice, &m_memoryProperties);
        m_haveMemoryProperties = ValidMemoryProperties(m_memoryProperties);

        // ---- CPU-side data first (no Vulkan objects yet) ----
        std::vector<std::uint8_t> atlasRgba;
        std::uint32_t atlasHeight = 0;
        if (!BuildAtlas(data, atlasRgba, atlasHeight))
        {
            Fail("sprite atlas too large");
            Destroy();
            return false;
        }

        m_hasShroud = data.shroudLevel != nullptr && data.shroudSize == kFogSize;
        if (data.shroudLevel != nullptr && !m_hasShroud && m_log != nullptr)
            m_log(("[Minimap] Pergament renderer: shroud layer size " + std::to_string(data.shroudSize) + " unsupported (needs 1280); no shroud").c_str());
        if (m_hasShroud)
        {
            m_shroudLevel.assign(data.shroudLevel, data.shroudLevel + static_cast<std::size_t>(kFogSize) * kFogSize);
            BuildShroudDensityRG8(m_shroudLevel.data(), kFogSize, m_flameLevel, m_shroudRg);
            m_shroudDynamic = true;
            m_shroudPending = true;
        }

        const std::uint32_t heightSize = data.height != nullptr && data.heightSize >= 64 && data.heightSize <= kMaxTextureSide && data.heightMax > data.heightMin ? data.heightSize : 0;
        m_hasHeight = heightSize != 0;
        m_heightMin = static_cast<float>(data.heightMin);
        m_heightRange = m_hasHeight ? static_cast<float>(data.heightMax - data.heightMin) : 1.0f;

        m_fogData.assign(static_cast<std::size_t>(kFogSize) * kFogSize, 0);  // unexplored until the first mask
        m_fogFirstRow = 0;                                // the first copy fills the whole texture
        m_fogEndRow = kFogSize;
        m_fogVersionSet = false;

        // ---- textures ----
        const std::uint32_t atlasWidth = kAtlasColumns * kAtlasCell;
        if (!CreateTexture(m_map, data.mapSize, data.mapSize, VK_FORMAT_R8G8B8A8_UNORM, 4, "map") ||
            !CreateTexture(m_fog, kFogSize, kFogSize, VK_FORMAT_R8_UNORM, 1, "fog") ||
            !CreateTexture(m_shroud, m_hasShroud ? kFogSize : 1, m_hasShroud ? kFogSize : 1, VK_FORMAT_R8G8_UNORM, 2, "shroud") ||
            !CreateTexture(m_height, m_hasHeight ? heightSize : 1, m_hasHeight ? heightSize : 1, VK_FORMAT_R32_SFLOAT, 4, "height") ||
            !CreateTexture(m_atlas, atlasWidth, atlasHeight, VK_FORMAT_R8G8B8A8_UNORM, 4, "atlas"))
        {
            Destroy();
            return false;
        }

        // ---- static staging: map, height, atlas (+ 1x1 shroud placeholder) ----
        const auto align = [](std::uint64_t v) { return (v + 15ull) & ~15ull; };
        const std::uint64_t mapBytes = static_cast<std::uint64_t>(data.mapSize) * data.mapSize * 4u;
        const std::uint64_t heightBytes = static_cast<std::uint64_t>(m_height.width) * m_height.height * 4u;
        const std::uint64_t atlasBytes = atlasRgba.size();
        const std::uint64_t shroudBytes = m_hasShroud ? 0 : 2;
        const std::uint64_t mapOffset = 0;
        const std::uint64_t heightOffset = align(mapOffset + mapBytes);
        const std::uint64_t atlasOffset = align(heightOffset + heightBytes);
        const std::uint64_t shroudOffset = align(atlasOffset + atlasBytes);
        const std::uint64_t staticBytes = align(shroudOffset + shroudBytes);
        if (!CreateHostBuffer(m_staticStaging, staticBytes, "static upload"))
        {
            Destroy();
            return false;
        }
        std::uint8_t* staging = static_cast<std::uint8_t*>(m_staticStaging.mapped);
        std::memset(staging, 0, static_cast<std::size_t>(staticBytes));
        std::memcpy(staging + mapOffset, data.mapRgba, static_cast<std::size_t>(mapBytes));
        if (m_hasHeight)
        {
            // R32_SFLOAT, interpolated in the shader from 4 texel loads (fp32 bilinear like
            // render.cs BilF). Half floats, or hardware filtering of them, quantise the height to
            // 4..15 raw units, which breaks contour lines into speckles on flat ground.
            float* heights = reinterpret_cast<float*>(staging + heightOffset);
            const float invRange = 1.0f / m_heightRange;
            const std::size_t count = static_cast<std::size_t>(heightSize) * heightSize;
            for (std::size_t i = 0; i < count; ++i)
                heights[i] = Clamp01((static_cast<float>(data.height[i]) - m_heightMin) * invRange);
        }
        std::memcpy(staging + atlasOffset, atlasRgba.data(), atlasRgba.size());
        if (!FlushHostBuffer(m_staticStaging))
        {
            Fail("vkFlushMappedMemoryRanges failed (static upload)");
            Destroy();
            return false;
        }
        m_staticCopies.clear();
        m_staticCopies.push_back({ &m_map, mapOffset });
        m_staticCopies.push_back({ &m_height, heightOffset });
        m_staticCopies.push_back({ &m_atlas, atlasOffset });
        if (!m_hasShroud)
            m_staticCopies.push_back({ &m_shroud, shroudOffset });

        // ---- dynamic staging, one slot per swapchain image (fog + shroud) ----
        const std::uint64_t dynamicBytes = static_cast<std::uint64_t>(kFogSize) * kFogSize * (m_hasShroud ? 3u : 1u);
        m_dynamicStaging.resize(target.imageCount);
        for (std::uint32_t i = 0; i < target.imageCount; ++i)
        {
            if (!CreateHostBuffer(m_dynamicStaging[i], dynamicBytes, "dynamic upload"))
            {
                Destroy();
                return false;
            }
        }

        if (!CreateDescriptors() || !CreatePipelines())
        {
            Destroy();
            return false;
        }

        // Cave view (docs/cave-map.md 3.3): optional, its failure never fails the renderer.
        std::string caveReason;
        bool caveCreated = false;
        try { caveCreated = CreateCaveResources(caveReason); }
        catch (const std::bad_alloc&) { caveReason = "out of memory"; }
        catch (...) { caveReason = "exception"; }
        if (!caveCreated)
            CaveUnavailable(caveReason);
        else
        {
            bool levelsCreated = false;
            try { levelsCreated = CreateCaveLevels(caveReason); }
            catch (...) { caveReason = "exception"; }
            if (!levelsCreated)
            {
                DestroyCaveLevels();
                char line[256];
                std::snprintf(line, sizeof(line), "[Minimap] Pergament cave levels unavailable | reason=%s | showing the current level only",
                    caveReason.c_str());
                if (m_log != nullptr)
                    m_log(line);
            }
        }

        m_ready = true;
        if (m_log != nullptr)
        {
            char line[320];
            std::snprintf(line, sizeof(line),
                "[Minimap] Pergament renderer ready | map=%u | shroud=%s | contours=%s | icons=%u | arrow=%s | frame_slots=%u | format=%u%s | memory=%s",
                data.mapSize, m_hasShroud ? "yes" : "no", m_hasHeight ? "yes" : "no", static_cast<unsigned>(m_cells.size()),
                m_hasArrow ? "yes" : "no", target.imageCount, target.colorFormat, m_target.hdr10 ? " (hdr10)" : m_srgbTarget ? " (srgb)" : "",
                m_haveMemoryProperties ? "properties" : "trial");
            m_log(line);
            if (m_hasCave)
            {
                std::snprintf(line, sizeof(line), "[Minimap] Pergament cave view ready | raster=%u | slots=%u | levels=%s", kCaveRasterSize,
                    static_cast<unsigned>(m_caveStaging.size()), HasCaveLevels() ? "all" : "current");
                m_log(line);
            }
        }
        return true;
    }

    void Renderer::SetCaveFailForTest(int stage)
    {
        s_caveFailForTest = stage;
    }

    void Renderer::CaveUnavailable(const std::string& reason)
    {
        DestroyCaveResources();
        if (m_log == nullptr)
            return;
        try { m_log(("[Minimap] Pergament cave view unavailable | reason=" + reason).c_str()); }
        catch (...) {}
    }

    bool Renderer::CreateCaveResources(std::string& reason)
    {
        DestroyCaveResources();
        if (s_caveFailForTest == kCaveFailEarly)
        {
            reason = "test (cave fail)";
            return false;
        }
        // The texture and buffer helpers report through Fail: here their detail goes into the one
        // "cave view unavailable" line instead of a "Pergament renderer:" line (the renderer runs on).
        std::string detail;
        struct Capture
        {
            Renderer& r;
            ~Capture() { r.m_failDetail = nullptr; }
        } capture{ *this };
        m_failDetail = &detail;
        const auto withDetail = [&detail](const char* what) { return detail.empty() ? std::string(what) : std::string(what) + " (" + detail + ")"; };
        const bool hdr = m_target.hdr10;
        const std::uint32_t* fragCode = hdr ? kPergamentCaveHdrFragSpv : kPergamentCaveFragSpv;
        const std::size_t fragSize = hdr ? kPergamentCaveHdrFragSpvSize : kPergamentCaveFragSpvSize;
        if (fragSize < 20 || fragCode[0] != 0x07230203u || kPergamentMapVertSpvSize < 20 || kPergamentMapVertSpv[0] != 0x07230203u)
        {
            reason = "embedded SPIR-V is invalid";
            return false;
        }

        // CPU copy first: zeros, uploaded by the first RecordUploads (an empty dark disc until a raster arrives).
        const std::size_t bytes = static_cast<std::size_t>(kCaveRasterSize) * kCaveRasterSize * 4u;
        m_caveData.assign(bytes, 0);
        if (!CreateTexture(m_cave, kCaveRasterSize, kCaveRasterSize, VK_FORMAT_R8G8B8A8_UNORM, 4, "cave"))
        {
            reason = withDetail("texture");
            return false;
        }
        m_caveStaging.resize(m_target.imageCount);
        for (HostBuffer& buffer : m_caveStaging)
        {
            if (s_caveFailForTest == kCaveFailHelper)
                Fail("test (helper detail for cave upload)");
            if (s_caveFailForTest == kCaveFailHelper || !CreateHostBuffer(buffer, 2 * bytes, "cave upload"))   // room for all levels
            {
                reason = withDetail("staging buffer");
                return false;
            }
        }

        VkDescriptorSetLayoutBinding binding{};
        VkDescriptorSetLayoutCreateInfo layoutInfo{};
        layoutInfo.bindingCount = 1;
        layoutInfo.pBindings = &binding;
        if (m_api.createDescriptorSetLayout(m_target.device, &layoutInfo, nullptr, &m_caveSetLayout) != VK_SUCCESS || m_caveSetLayout == nullptr)
        {
            m_caveSetLayout = nullptr;
            reason = "vkCreateDescriptorSetLayout failed";
            return false;
        }
        VkDescriptorPoolSize poolSize{};
        poolSize.descriptorCount = 1;
        VkDescriptorPoolCreateInfo poolInfo{};
        poolInfo.maxSets = 1;
        poolInfo.poolSizeCount = 1;
        poolInfo.pPoolSizes = &poolSize;
        if (m_api.createDescriptorPool(m_target.device, &poolInfo, nullptr, &m_cavePool) != VK_SUCCESS || m_cavePool == nullptr)
        {
            m_cavePool = nullptr;
            reason = "vkCreateDescriptorPool failed";
            return false;
        }
        VkDescriptorSetAllocateInfo allocInfo{};
        allocInfo.descriptorPool = m_cavePool;
        allocInfo.descriptorSetCount = 1;
        allocInfo.pSetLayouts = &m_caveSetLayout;
        if (m_api.allocateDescriptorSets(m_target.device, &allocInfo, &m_caveSet) != VK_SUCCESS || m_caveSet == nullptr)
        {
            m_caveSet = nullptr;
            reason = "vkAllocateDescriptorSets failed";
            return false;
        }
        VkDescriptorImageInfo image{};
        image.sampler = m_sampler;
        image.imageView = m_cave.view;
        VkWriteDescriptorSet write{};
        write.dstSet = m_caveSet;
        write.dstBinding = 0;
        write.descriptorCount = 1;
        write.pImageInfo = &image;
        m_api.updateDescriptorSets(m_target.device, 1, &write, 0, nullptr);

        const std::uint32_t* code[2] = { kPergamentMapVertSpv, fragCode };
        const std::size_t sizes[2] = { kPergamentMapVertSpvSize, fragSize };
        for (int i = 0; i < 2; ++i)
        {
            VkShaderModuleCreateInfo info{};
            info.codeSize = sizes[i];
            info.pCode = code[i];
            if (m_api.createShaderModule(m_target.device, &info, nullptr, &m_caveModules[i]) != VK_SUCCESS || m_caveModules[i] == nullptr)
            {
                m_caveModules[i] = nullptr;
                reason = "vkCreateShaderModule failed";
                return false;
            }
        }

        VkPushConstantRange range{ kPushStages, 0, static_cast<std::uint32_t>(sizeof(CavePush)) };
        VkPipelineLayoutCreateInfo pipelineLayoutInfo{};
        pipelineLayoutInfo.setLayoutCount = 1;
        pipelineLayoutInfo.pSetLayouts = &m_caveSetLayout;
        pipelineLayoutInfo.pushConstantRangeCount = 1;
        pipelineLayoutInfo.pPushConstantRanges = &range;
        if (m_api.createPipelineLayout(m_target.device, &pipelineLayoutInfo, nullptr, &m_cavePipelineLayout) != VK_SUCCESS || m_cavePipelineLayout == nullptr)
        {
            m_cavePipelineLayout = nullptr;
            reason = "vkCreatePipelineLayout failed";
            return false;
        }

        if (s_caveFailForTest == kCaveFailLate)
        {
            reason = "test (late cave fail)";
            return false;
        }
        const std::int32_t result = CreateCavePipeline(m_caveModules[1], &m_cavePipeline);
        if (result != VK_SUCCESS)
        {
            reason = "vkCreateGraphicsPipelines failed (" + std::to_string(result) + ")";
            return false;
        }

        m_caveVersion = 0;
        m_caveVersionSet = false;
        m_cavePending = true;
        m_hasCave = true;
        return true;
    }

    std::int32_t Renderer::CreateCavePipeline(void* fragment, void** pipeline)
    {
        // The same fixed-function state as CreatePipelines (premultiplied blend).
        VkPipelineVertexInputStateCreateInfo vertexInput{};
        VkPipelineInputAssemblyStateCreateInfo inputAssembly{};
        VkPipelineViewportStateCreateInfo viewportState{};
        viewportState.viewportCount = 1;
        viewportState.scissorCount = 1;
        VkPipelineRasterizationStateCreateInfo raster{};
        VkPipelineMultisampleStateCreateInfo multisample{};
        VkPipelineColorBlendAttachmentState blend{};
        blend.blendEnable = 1;
        blend.srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
        blend.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        blend.colorBlendOp = VK_BLEND_OP_ADD;
        blend.srcAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
        blend.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
        blend.alphaBlendOp = VK_BLEND_OP_ADD;
        blend.colorWriteMask = VK_COLOR_COMPONENT_RGBA;
        VkPipelineColorBlendStateCreateInfo blendState{};
        blendState.attachmentCount = 1;
        blendState.pAttachments = &blend;
        const std::uint32_t dynamicStates[2] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR };
        VkPipelineDynamicStateCreateInfo dynamicState{};
        dynamicState.dynamicStateCount = 2;
        dynamicState.pDynamicStates = dynamicStates;
        VkPipelineShaderStageCreateInfo stages[2];
        stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
        stages[0].module = m_caveModules[0];
        stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
        stages[1].module = fragment;
        VkGraphicsPipelineCreateInfo info{};
        info.stageCount = 2;
        info.pStages = stages;
        info.pVertexInputState = &vertexInput;
        info.pInputAssemblyState = &inputAssembly;
        info.pViewportState = &viewportState;
        info.pRasterizationState = &raster;
        info.pMultisampleState = &multisample;
        info.pColorBlendState = &blendState;
        info.pDynamicState = &dynamicState;
        info.layout = m_cavePipelineLayout;
        info.renderPass = m_target.renderPass;
        info.subpass = 0;
        const std::int32_t result = m_api.createGraphicsPipelines(m_target.device, nullptr, 1, &info, nullptr, pipeline);
        if (result != VK_SUCCESS)
            *pipeline = nullptr;
        return result == VK_SUCCESS && *pipeline == nullptr ? -1 : result;
    }

    bool Renderer::CreateCaveLevels(std::string& reason)
    {
        std::string detail;
        struct Capture
        {
            Renderer& r;
            ~Capture() { r.m_failDetail = nullptr; }
        } capture{ *this };
        m_failDetail = &detail;
        const bool hdr = m_target.hdr10;
        VkShaderModuleCreateInfo module{};
        module.codeSize = hdr ? kPergamentCaveLevelsHdrFragSpvSize : kPergamentCaveLevelsFragSpvSize;
        module.pCode = hdr ? kPergamentCaveLevelsHdrFragSpv : kPergamentCaveLevelsFragSpv;
        if (!CreateTexture(m_caveLevels, kCaveRasterSize, 2 * kCaveRasterSize, VK_FORMAT_R8G8B8A8_UNORM, 4, "cave levels"))
        {
            reason = detail.empty() ? "texture" : "texture (" + detail + ")";
            return false;
        }
        VkDescriptorPoolSize poolSize{};
        poolSize.descriptorCount = 1;
        VkDescriptorPoolCreateInfo poolInfo{};
        poolInfo.maxSets = 1;
        poolInfo.poolSizeCount = 1;
        poolInfo.pPoolSizes = &poolSize;
        if (m_api.createDescriptorPool(m_target.device, &poolInfo, nullptr, &m_caveLevelsPool) != VK_SUCCESS || m_caveLevelsPool == nullptr)
        {
            m_caveLevelsPool = nullptr;
            reason = "vkCreateDescriptorPool failed";
            return false;
        }
        VkDescriptorSetAllocateInfo allocInfo{};
        allocInfo.descriptorPool = m_caveLevelsPool;
        allocInfo.descriptorSetCount = 1;
        allocInfo.pSetLayouts = &m_caveSetLayout;
        if (m_api.allocateDescriptorSets(m_target.device, &allocInfo, &m_caveLevelsSet) != VK_SUCCESS || m_caveLevelsSet == nullptr)
        {
            reason = "vkAllocateDescriptorSets failed";
            return false;
        }
        VkDescriptorImageInfo image{};
        image.sampler = m_sampler;
        image.imageView = m_caveLevels.view;
        VkWriteDescriptorSet write{};
        write.dstSet = m_caveLevelsSet;
        write.dstBinding = 0;
        write.descriptorCount = 1;
        write.pImageInfo = &image;
        m_api.updateDescriptorSets(m_target.device, 1, &write, 0, nullptr);
        if (m_api.createShaderModule(m_target.device, &module, nullptr, &m_caveLevelsModule) != VK_SUCCESS || m_caveLevelsModule == nullptr)
        {
            m_caveLevelsModule = nullptr;
            reason = "vkCreateShaderModule failed";
            return false;
        }
        const std::int32_t result = s_caveFailForTest == kCaveFailLevels ? -1 : CreateCavePipeline(m_caveLevelsModule, &m_caveLevelsPipeline);
        if (result != VK_SUCCESS)
            reason = s_caveFailForTest == kCaveFailLevels ? "test (levels fail)" : "vkCreateGraphicsPipelines failed (" + std::to_string(result) + ")";
        return result == VK_SUCCESS;
    }

    void Renderer::DestroyCaveLevels()
    {
        if (m_target.device != nullptr && m_api.Ready())
        {
            if (m_caveLevelsPipeline != nullptr) m_api.destroyPipeline(m_target.device, m_caveLevelsPipeline, nullptr);
            if (m_caveLevelsModule != nullptr) m_api.destroyShaderModule(m_target.device, m_caveLevelsModule, nullptr);
            if (m_caveLevelsPool != nullptr) m_api.destroyDescriptorPool(m_target.device, m_caveLevelsPool, nullptr);   // frees the set
        }
        DestroyTexture(m_caveLevels);
        m_caveLevelsPipeline = m_caveLevelsModule = m_caveLevelsPool = m_caveLevelsSet = nullptr;
    }

    void Renderer::DestroyCaveResources()
    {
        DestroyCaveLevels();
        if (m_target.device != nullptr && m_api.Ready())
        {
            void* device = m_target.device;
            if (m_cavePipeline != nullptr) m_api.destroyPipeline(device, m_cavePipeline, nullptr);
            for (void* module : m_caveModules)
                if (module != nullptr) m_api.destroyShaderModule(device, module, nullptr);
            if (m_cavePipelineLayout != nullptr) m_api.destroyPipelineLayout(device, m_cavePipelineLayout, nullptr);
            if (m_cavePool != nullptr) m_api.destroyDescriptorPool(device, m_cavePool, nullptr);   // frees the set
            if (m_caveSetLayout != nullptr) m_api.destroyDescriptorSetLayout(device, m_caveSetLayout, nullptr);
        }
        DestroyTexture(m_cave);
        for (HostBuffer& buffer : m_caveStaging)
            DestroyHostBuffer(buffer);
        m_caveStaging.clear();
        m_cavePipeline = nullptr;
        m_caveModules[0] = m_caveModules[1] = nullptr;
        m_cavePipelineLayout = nullptr;
        m_cavePool = m_caveSet = nullptr;
        m_caveSetLayout = nullptr;
        m_caveData.clear();
        m_caveDataLevels = false;
        m_caveVersion = 0;
        m_caveVersionSet = false;
        m_cavePending = false;
        m_hasCave = false;
        m_lastCaveDrawn = false;
    }

    void Renderer::SetCaveRaster(const std::uint8_t* rgba, std::uint32_t size, bool levels, std::uint64_t version)
    {
        if (!m_ready || !m_hasCave || rgba == nullptr || size != kCaveRasterSize || (m_caveVersionSet && version == m_caveVersion) ||
            (levels && !HasCaveLevels()))
            return;
        m_caveData.assign(rgba, rgba + static_cast<std::size_t>(size) * size * 4u * (levels ? 2u : 1u));   // allocates once per kind
        m_caveDataLevels = levels;
        m_caveVersion = version;
        m_caveVersionSet = true;
        m_cavePending = true;
    }

    void Renderer::Destroy()
    {
        DestroyCaveResources();
        const bool canDestroy = m_target.device != nullptr && m_api.Ready();
        if (canDestroy)
        {
            void* device = m_target.device;
            if (m_mapPipeline != nullptr) m_api.destroyPipeline(device, m_mapPipeline, nullptr);
            if (m_spritePipeline != nullptr) m_api.destroyPipeline(device, m_spritePipeline, nullptr);
            for (void*& module : m_shaderModules)
                if (module != nullptr) m_api.destroyShaderModule(device, module, nullptr);
            if (m_mapPipelineLayout != nullptr) m_api.destroyPipelineLayout(device, m_mapPipelineLayout, nullptr);
            if (m_spritePipelineLayout != nullptr) m_api.destroyPipelineLayout(device, m_spritePipelineLayout, nullptr);
            if (m_descriptorPool != nullptr) m_api.destroyDescriptorPool(device, m_descriptorPool, nullptr); // frees the sets
            if (m_mapSetLayout != nullptr) m_api.destroyDescriptorSetLayout(device, m_mapSetLayout, nullptr);
            if (m_spriteSetLayout != nullptr) m_api.destroyDescriptorSetLayout(device, m_spriteSetLayout, nullptr);
            if (m_sampler != nullptr) m_api.destroySampler(device, m_sampler, nullptr);
        }
        DestroyTexture(m_map);
        DestroyTexture(m_fog);
        DestroyTexture(m_shroud);
        DestroyTexture(m_height);
        DestroyTexture(m_atlas);
        DestroyHostBuffer(m_staticStaging);
        for (HostBuffer& buffer : m_dynamicStaging)
            DestroyHostBuffer(buffer);

        m_dynamicStaging.clear();
        m_staticCopies.clear();
        m_mapPipeline = m_spritePipeline = nullptr;
        for (void*& module : m_shaderModules)
            module = nullptr;
        m_mapPipelineLayout = m_spritePipelineLayout = nullptr;
        m_descriptorPool = m_mapSet = m_spriteSet = nullptr;
        m_mapSetLayout = m_spriteSetLayout = nullptr;
        m_sampler = nullptr;
        m_ready = false;
        m_staticRecorded = false;
        m_staticImageIndex = 0;
        m_fogData.clear();
        m_fogVersion = 0;
        m_fogVersionSet = false;
        m_fogFirstRow = m_fogEndRow = 0;
        m_hasShroud = m_shroudDynamic = m_shroudPending = false;
        m_shroudLevel.clear();
        m_shroudRg.clear();
        m_hasHeight = false;
        m_cells.clear();
        m_hasArrow = false;
        m_haveMemoryProperties = false;
        m_lastSpriteCount = 0;
        m_drawFailureLogged = false;
        m_api = DeviceApi{};
        m_target = TargetInfo{};
    }

    bool Renderer::Ready() const
    {
        return m_ready;
    }

    void Renderer::SetFogMask(const std::uint8_t* mask, std::uint32_t size, std::uint64_t version,
        std::uint32_t firstRow, std::uint32_t endRow)
    {
        if (!m_ready || (m_fogVersionSet && version == m_fogVersion))
            return;
        const bool valid = mask != nullptr && size == kFogSize;
        if (!valid || !m_fogVersionSet || firstRow >= endRow || endRow > kFogSize)
        {
            firstRow = 0;
            endRow = kFogSize;
        }
        const std::size_t offset = static_cast<std::size_t>(firstRow) * kFogSize;
        const std::size_t bytes = static_cast<std::size_t>(endRow - firstRow) * kFogSize;
        if (valid)
            std::memcpy(m_fogData.data() + offset, mask + offset, bytes);
        else
            std::memset(m_fogData.data(), 0, m_fogData.size()); // fail closed: all smoke
        // The texture keeps its other rows, so rows that were not uploaded yet stay in the range.
        const bool pending = m_fogFirstRow < m_fogEndRow;
        m_fogFirstRow = pending && m_fogFirstRow < firstRow ? m_fogFirstRow : firstRow;
        m_fogEndRow = pending && m_fogEndRow > endRow ? m_fogEndRow : endRow;
        m_fogVersion = version;
        m_fogVersionSet = true;
    }

    void Renderer::SetFlameLevel(int flameLevel)
    {
        flameLevel = flameLevel < 0 ? 0 : (flameLevel > 10 ? 10 : flameLevel);
        if (flameLevel == m_flameLevel)
            return;
        m_flameLevel = flameLevel;
        if (!m_ready || !m_hasShroud)
            return;
        // About 16 MB of temporaries on the present thread. On failure the previous clouds
        // stay; m_flameLevel already holds the new value, so it is not retried every frame.
        std::vector<std::uint8_t> rebuilt;
        try { BuildShroudDensityRG8(m_shroudLevel.data(), kFogSize, m_flameLevel, rebuilt); }
        catch (...)
        {
            Fail("shroud rebuild for flame_level " + std::to_string(flameLevel) + " failed (out of memory); keeping the previous clouds");
            return;
        }
        if (rebuilt.size() != static_cast<std::size_t>(kFogSize) * kFogSize * 2u)
            return;
        m_shroudRg.swap(rebuilt);
        m_shroudPending = true;
    }

    // ------------------------------------------------------------------ Renderer: recording

    void Renderer::RecordTextureCopies(void* commandBuffer, const HostBuffer& source, const StaticCopy* copies, std::uint32_t count)
    {
        VkImageMemoryBarrier toTransfer[8];
        VkImageMemoryBarrier toShader[8];
        std::uint32_t srcStages = 0;
        for (std::uint32_t i = 0; i < count; ++i)
        {
            Texture& t = *copies[i].texture;
            toTransfer[i].image = t.image;
            toTransfer[i].oldLayout = t.initialized ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_UNDEFINED;
            toTransfer[i].newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
            toTransfer[i].srcAccessMask = t.initialized ? VK_ACCESS_SHADER_READ_BIT : 0;
            toTransfer[i].dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            srcStages |= t.initialized ? VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT : VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT;

            toShader[i].image = t.image;
            toShader[i].oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
            toShader[i].newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            toShader[i].srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            toShader[i].dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        }
        m_api.cmdPipelineBarrier(commandBuffer, srcStages, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, count, toTransfer);
        for (std::uint32_t i = 0; i < count; ++i)
        {
            Texture& t = *copies[i].texture;
            VkBufferImageCopy region{};
            region.bufferOffset = copies[i].offset;
            region.imageOffset.y = static_cast<std::int32_t>(copies[i].firstRow);
            region.imageExtent.width = t.width;
            region.imageExtent.height = copies[i].rows != 0 ? copies[i].rows : t.height;
            m_api.cmdCopyBufferToImage(commandBuffer, source.buffer, t.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
        }
        m_api.cmdPipelineBarrier(commandBuffer, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, nullptr, 0, nullptr, count, toShader);
        for (std::uint32_t i = 0; i < count; ++i)
            copies[i].texture->initialized = true;
    }

    bool Renderer::RecordUploads(void* commandBuffer, std::uint32_t imageIndex)
    {
        if (!m_ready || commandBuffer == nullptr || imageIndex >= m_dynamicStaging.size())
            return false;

        // The static upload's frame slot came round again: the host waited on its fence,
        // so the copy has completed and the staging memory can go.
        if (m_staticRecorded && m_staticStaging.buffer != nullptr && imageIndex == m_staticImageIndex)
            DestroyHostBuffer(m_staticStaging);

        // CPU work first: nothing is recorded unless every staging write succeeded.
        HostBuffer& slot = m_dynamicStaging[imageIndex];
        StaticCopy dynamicCopies[2];
        std::uint32_t dynamicCount = 0;
        const std::uint64_t fogBytes = static_cast<std::uint64_t>(kFogSize) * kFogSize;
        if (m_fogFirstRow < m_fogEndRow)
        {
            const std::uint32_t rows = m_fogEndRow - m_fogFirstRow;
            std::memcpy(slot.mapped, m_fogData.data() + static_cast<std::size_t>(m_fogFirstRow) * kFogSize,
                static_cast<std::size_t>(rows) * kFogSize);
            dynamicCopies[dynamicCount++] = { &m_fog, 0, m_fogFirstRow, rows };
        }
        if (m_shroudDynamic && m_shroudPending)
        {
            std::memcpy(static_cast<std::uint8_t*>(slot.mapped) + fogBytes, m_shroudRg.data(), m_shroudRg.size());
            dynamicCopies[dynamicCount++] = { &m_shroud, fogBytes, 0, 0 };
        }
        if (dynamicCount > 0 && !FlushHostBuffer(slot))
        {
            Fail("vkFlushMappedMemoryRanges failed (dynamic upload)");
            return false;
        }

        if (!m_staticRecorded)
        {
            RecordTextureCopies(commandBuffer, m_staticStaging, m_staticCopies.data(), static_cast<std::uint32_t>(m_staticCopies.size()));
            m_staticRecorded = true;
            m_staticImageIndex = imageIndex;
        }
        if (dynamicCount > 0)
            RecordTextureCopies(commandBuffer, slot, dynamicCopies, dynamicCount);
        m_fogFirstRow = m_fogEndRow = 0;
        if (m_shroudDynamic)
            m_shroudPending = false;

        // Cave raster (docs/cave-map.md 3.3): its own staging slot and copy. A failure turns only
        // the cave view off; the surface upload above already succeeded.
        if (m_hasCave && m_cavePending && imageIndex < m_caveStaging.size() && m_caveStaging[imageIndex].mapped != nullptr)
        {
            HostBuffer& caveSlot = m_caveStaging[imageIndex];
            std::memcpy(caveSlot.mapped, m_caveData.data(), m_caveData.size());
            if (FlushHostBuffer(caveSlot))
            {
                const StaticCopy caveCopy{ m_caveDataLevels ? &m_caveLevels : &m_cave, 0, 0, 0 };
                RecordTextureCopies(commandBuffer, caveSlot, &caveCopy, 1);
                m_cavePending = false;
            }
            else
            {
                m_hasCave = false;
                if (m_log != nullptr)
                    m_log("[Minimap] Pergament cave view unavailable | reason=vkFlushMappedMemoryRanges failed (cave upload)");
            }
        }
        return true;
    }

    bool Renderer::RecordDraw(void* commandBuffer, std::uint32_t imageIndex, const FrameParams& frame)
    {
        const bool texturesReady = m_staticRecorded && m_fog.initialized && (!m_shroudDynamic || m_shroud.initialized);
        const bool paramsValid =
            Finite(frame.centerX) && Finite(frame.centerY) && Finite(frame.radiusPx) && frame.radiusPx >= 32.0f && frame.radiusPx <= 1024.0f &&
            Finite(frame.playerX) && Finite(frame.playerZ) && Finite(frame.headingRad) && std::fabs(frame.headingRad) < 1000.0f &&
            Finite(frame.unitsPerPixel) && frame.unitsPerPixel > 0.001f && frame.unitsPerPixel < 1000.0f &&
            Finite(frame.timeSeconds) && (frame.markerCount == 0 || frame.markers != nullptr) &&
            (frame.altarZoneCount == 0 || frame.altarZones != nullptr);
        m_lastCaveDrawn = false;
        if (!m_ready || commandBuffer == nullptr || imageIndex >= m_target.imageCount || !texturesReady || !paramsValid)
        {
            if (m_ready && !m_drawFailureLogged)
            {
                m_drawFailureLogged = true;
                Fail(!texturesReady ? "draw skipped: textures not uploaded yet" : "draw skipped: invalid frame parameters");
            }
            return false;
        }

        const float u = frame.radiusPx / MinimapCoords::kDesignRadiusPx;
        const float R = frame.radiusPx;
        const float cx = frame.centerX, cy = frame.centerY;
        const float w2 = 2.0f / static_cast<float>(m_target.width), h2 = 2.0f / static_cast<float>(m_target.height);
        const float output = m_target.hdr10 ? m_hdrWhite : m_srgbTarget ? 1.0f : 0.0f;   // what the fragment shader expects

        // Cave view (docs/cave-map.md 3.3): otherwise everything below runs exactly as before.
        const CaveFrame* caveFrame = frame.cave;
        const bool caveLevels = caveFrame != nullptr && caveFrame->levels;
        const bool cave = caveFrame != nullptr && m_hasCave &&
            (caveLevels ? HasCaveLevels() && m_caveLevels.initialized && Finite(caveFrame->height) : m_cave.initialized && m_cavePipeline != nullptr) &&
            caveFrame->size == kCaveRasterSize && Finite(caveFrame->westX) && Finite(caveFrame->northZ) &&
            Finite(caveFrame->texelMetres) && caveFrame->texelMetres > 0.0f &&
            (!caveFrame->tail || (Finite(caveFrame->tailX) && Finite(caveFrame->tailZ))) &&
            (caveFrame->spriteCount == 0 || caveFrame->sprites != nullptr);
        const std::uint32_t caveSprites = cave ? (std::min)(caveFrame->spriteCount, kMaxCaveSprites) : 0u;

        // ---- sprites, built before anything is recorded ----
        std::vector<SpritePush> sprites;
        sprites.reserve(static_cast<std::size_t>((std::min)(frame.markerCount, 512u)) * 2u + 8u + 3u * caveSprites);
        const auto push = [&](int mode, float px, float py, float hw, float hh, float rotation, const float uv[4],
            float r, float g, float b, float a, const float* outline = nullptr)
        {
            SpritePush s{};
            s.rect[0] = px; s.rect[1] = py; s.rect[2] = hw; s.rect[3] = hh;
            for (int i = 0; i < 4; ++i)
                s.uv[i] = uv != nullptr ? uv[i] : 0.0f;
            s.color[0] = r; s.color[1] = g; s.color[2] = b; s.color[3] = a;
            if (outline != nullptr)
                for (int i = 0; i < 4; ++i)
                    s.color2[i] = outline[i];
            s.misc[0] = static_cast<float>(mode); s.misc[1] = rotation; s.misc[2] = w2; s.misc[3] = h2;
            s.misc2[0] = u; s.misc2[1] = output;
            sprites.push_back(s);
        };
        const auto cellUv = [](const AtlasCell& c, float out[4]) { out[0] = c.u0; out[1] = c.v0; out[2] = c.u1; out[3] = c.v1; };
        const auto diamond = [&](float px, float py, float rr, float fr, float fg, float fb, float fillA,
            float orr, float org, float orb, float outlineA)
        {
            const float params[4] = { rr, 0.9f * u, 0.0f, 0.0f };
            const float outline[4] = { orr / 255.0f, org / 255.0f, orb / 255.0f, outlineA };
            const float ext = rr + 0.9f * u + 1.5f;
            push(ModeDiamond, px, py, ext, ext, 0.0f, params, fr / 255.0f, fg / 255.0f, fb / 255.0f, fillA, outline);
        };

        const float c = std::cos(frame.headingRad), s = std::sin(frame.headingRad);
        const auto toScreen = [&](float x, float z, float& sx, float& sy)
        {
            const float nx = (x - frame.playerX) / frame.unitsPerPixel;
            const float ny = -(z - frame.playerZ) / frame.unitsPerPixel;
            sx = c * nx + s * ny;
            sy = -s * nx + c * ny;
        };

        // ---- altar build areas: first, so every marker draws above them ----
        std::size_t altarSprites = 0;
        {
            struct Zone { float sx, sy, hPx, half; };
            Zone zones[kMaxAltarZones];
            std::uint32_t zoneCount = 0;
            const std::uint32_t considered = (std::min)(frame.altarZoneCount, kMaxAltarZones);
            for (std::uint32_t i = 0; i < considered; ++i)
            {
                const AltarZoneInput& z = frame.altarZones[i];
                if (!Finite(z.x) || !Finite(z.z) || !Finite(z.halfExtent) || z.halfExtent <= 0.0f || z.halfExtent > kMaxAltarHalfExtent)
                    continue;
                float sx = 0.0f, sy = 0.0f;
                toScreen(z.x, z.z, sx, sy);
                const float hPx = z.halfExtent / frame.unitsPerPixel;
                const float d = std::sqrt(sx * sx + sy * sy);
                if (!Finite(d) || !Finite(hPx) || hPx < 3.0f * u || d - 1.4143f * hPx > R)
                    continue;                                       // unreadably small, or wholly outside the disc
                zones[zoneCount++] = { sx, sy, hPx, z.halfExtent };
            }
            std::stable_sort(zones, zones + zoneCount, [](const Zone& a, const Zone& b) { return a.half > b.half; }); // small ones on top
            const float lw = (std::max)(1.1f, 1.3f * u);
            const float clip[4] = { cx, cy, R - 1.5f * u, 0.06f };  // disc centre, clip radius, fill alpha
            for (std::uint32_t i = 0; i < zoneCount; ++i)
            {
                const Zone& z = zones[i];
                const float period = AltarDashPeriodPx(2.0f * z.hPx, u);
                const float params[4] = { z.hPx, lw, period, 0.62f * period };
                const float ext = z.hPx + lw + 2.0f * u + 2.0f;
                // rotation -heading: the local frame is north-up world px, so the square follows the map exactly
                push(ModeAltar, cx + z.sx, cy + z.sy, ext, ext, -frame.headingRad, params,
                    224.0f / 255.0f, 124.0f / 255.0f, 54.0f / 255.0f, 0.92f, clip);
                sprites.back().misc2[2] = 0.40f;                    // dark underlay alpha
            }
            altarSprites = sprites.size();
            m_lastAltarCount = zoneCount;
        }

        // ---- cave view: stair chevrons and exits, above the altar outlines and below the markers ----
        for (std::uint32_t i = 0; i < caveSprites; ++i)
        {
            const CaveSprite& cs = caveFrame->sprites[i];
            if (!Finite(cs.x) || !Finite(cs.z) || cs.kind > 3 || !(cs.alpha > 0.0f && cs.alpha <= 1.0f))
                continue;
            float sx = 0.0f, sy = 0.0f;
            toScreen(cs.x, cs.z, sx, sy);
            const float d = std::sqrt(sx * sx + sy * sy);
            if (!Finite(d) || d > R - 3.0f * u)
                continue;
            const float px = cx + sx, py = cy + sy;
            if (cs.kind <= 1)
            {
                // screen-fixed: up = "goes up from this floor", down = "goes down"
                const float arm = 3.2f * u, stroke = 1.4f * u, underlayExtra = 1.2f * u;
                const float params[4] = { arm, stroke, underlayExtra, 0.0f };
                const float underlay[4] = { 36.0f / 255.0f, 27.0f / 255.0f, 18.0f / 255.0f, 0.85f * cs.alpha };
                const float ext = 1.2f * arm + stroke + underlayExtra + 1.5f;
                push(ModeChevron, px, py, ext, ext, cs.kind == 0 ? -1.57079633f : 1.57079633f, params,
                    226.0f / 255.0f, 182.0f / 255.0f, 82.0f / 255.0f, cs.alpha, underlay);
            }
            else
            {
                // exit: light ring with a dark centre; a Hollow Hall portal with the gold light ring
                const bool portal = cs.kind == 3;
                const float radii[3] = { 4.4f * u, 3.2f * u, 1.4f * u };
                for (int k = 0; k < 3; ++k)
                {
                    const float dot[4] = { radii[k], 0.0f, 0.0f, 0.0f };
                    const bool light = k == 1;
                    const float r = light ? 226.0f : 36.0f;
                    const float g = light ? (portal ? 182.0f : 210.0f) : 27.0f;
                    const float b = light ? (portal ? 82.0f : 172.0f) : 18.0f;
                    push(ModeDot, px, py, radii[k] + 1.5f, radii[k] + 1.5f, 0.0f, dot, r / 255.0f, g / 255.0f, b / 255.0f, cs.alpha);
                }
            }
        }

        // ---- markers ----
        const float rimR = R - kPinRimInset * u;
        // The N badge sits on the rim (radius 7.4u at R + 1.7u). Rim pins near its direction slide
        // a little further in, smoothly, so they never hide under it; their chevrons fade out there.
        float northX = 0.0f, northY = 0.0f;
        MinimapCoords::NorthDirectionOnScreen(frame.headingRad, northX, northY);
        const float northAngle = std::atan2(northY, northX);
        // A forced view (the cave view key) adds a smaller badge opposite the N badge: rim pins
        // keep clear of it the same way. In Auto the lambda is exactly the N badge's.
        const bool forcedBadge = frame.forcedView == 1 || frame.forcedView == 2;
        const float southAngle = std::atan2(-northY, -northX);
        const auto badgeClear = [&](float angle)
        {
            const float clear = SmoothStep(9.0f * u, 16.0f * u, AngleDistance(angle, northAngle) * R);
            return forcedBadge ? (std::min)(clear, SmoothStep(7.0f * u, 13.0f * u, AngleDistance(angle, southAngle) * R)) : clear;
        };
        const float badgeInset = 6.5f * u;
        const float breath = PinBreath(frame.timeSeconds);
        const float phase = PinPhase(frame.timeSeconds);
        struct Visible { std::uint32_t index; float sx, sy, d; };
        std::vector<Visible> markers;
        std::vector<Visible> others;
        std::vector<Visible> rimCandidates;
        for (std::uint32_t i = 0; i < frame.markerCount; ++i)
        {
            const MarkerInput& m = frame.markers[i];
            if (!Finite(m.x) || !Finite(m.z))
                continue;
            const bool poi = m.kind == MarkerKind::MapMarker || m.kind == MarkerKind::CustomPin || m.kind == MarkerKind::Death || m.kind == MarkerKind::BigDungeon;
            if (poi && (m.visibility == 0 || m.visibility > 3 || (m.visibility == 1 && (frame.flags & FrameShowHintMarkers) == 0)))
                continue;
            float sx = 0.0f, sy = 0.0f;
            toScreen(m.x, m.z, sx, sy);
            const float d = std::sqrt(sx * sx + sy * sy);
            if (!Finite(d))
                continue;
            const bool rimClamp = (m.markerFlags & MarkerRimClamp) != 0;
            if (rimClamp && m.kind == MarkerKind::Waypoint)
            {
                others.push_back({ i, sx, sy, d });                 // always drawn: inside, or pinned to the rim
                continue;
            }
            if (rimClamp && m.kind == MarkerKind::CustomPin && d > rimR)
            {
                rimCandidates.push_back({ i, sx, sy, d });
                continue;
            }
            if (d > R - 6.0f * u)
                continue;
            if (poi)
            {
                if (d >= 7.0f * u)
                    markers.push_back({ i, sx, sy, d });
            }
            else
            {
                others.push_back({ i, sx, sy, d });
            }
        }
        // NoCap markers (custom pins) survive the nearest-maxMarkers cut; the others keep today's rule.
        const auto capEnd = std::stable_partition(markers.begin(), markers.end(),
            [&](const Visible& v) { return (frame.markers[v.index].markerFlags & MarkerNoCap) == 0; });
        const std::size_t capped = static_cast<std::size_t>(capEnd - markers.begin());
        const std::size_t keep = (std::min)(capped, static_cast<std::size_t>(frame.maxMarkers));
        if (keep < capped)
        {
            std::nth_element(markers.begin(), markers.begin() + keep, capEnd, [](const Visible& a, const Visible& b) { return a.d < b.d; });
            markers.erase(markers.begin() + keep, capEnd);
        }
        std::sort(markers.begin(), markers.end(), [](const Visible& a, const Visible& b) { return a.d > b.d; }); // farthest first

        const auto chevron = [&](float px, float py, float rotation, float arm, float stroke, float underlayExtra,
            float r, float g, float b, float a, float ur, float ug, float ub, float ua)
        {
            const float params[4] = { arm, stroke, underlayExtra, 0.0f };
            const float underlay[4] = { ur / 255.0f, ug / 255.0f, ub / 255.0f, ua };
            const float ext = 1.2f * arm + stroke + underlayExtra + 1.5f;
            push(ModeChevron, px, py, ext, ext, rotation, params, r / 255.0f, g / 255.0f, b / 255.0f, a, underlay);
        };

        for (const Visible& v : markers)
        {
            const MarkerInput& m = frame.markers[v.index];
            const bool rimPin = m.kind == MarkerKind::CustomPin && (m.markerFlags & MarkerRimClamp) != 0; // no edge fade: ticks take over
            const float fade = (rimPin ? 1.0f : 1.0f - SmoothStep(R - 16.0f * u, R - 6.0f * u, v.d)) * (m.visibility == 1 ? 0.55f : 1.0f);
            const float px = cx + v.sx, py = cy + v.sy;
            const auto found = m.key != 0 ? m_cells.find(m.key) : m_cells.end();
            if (found != m_cells.end())
            {
                const IconCells& cell = found->second;
                const float scale = 22.0f * u / static_cast<float>((std::max)(cell.icon.width, cell.icon.height));
                float uv[4];
                cellUv(cell.shadow, uv);
                push(ModeShadow, px, py + 0.8f * u, cell.shadow.width * scale * 0.5f, cell.shadow.height * scale * 0.5f, 0.0f, uv,
                    18.0f / 255.0f, 14.0f / 255.0f, 8.0f / 255.0f, 0.85f * fade);
                cellUv(cell.icon, uv);
                push(ModeIcon, px, py, cell.icon.width * scale * 0.5f, cell.icon.height * scale * 0.5f, 0.0f, uv, 1.0f, 1.0f, 1.0f, fade);
            }
            else
            {
                const float rr = 2.9f * u;
                const float dot[4] = { 1.25f * rr, 0.0f, 0.0f, 0.0f };
                push(ModeDot, px, py + 0.6f * u, 1.25f * rr + 1.5f, 1.25f * rr + 1.5f, 0.0f, dot, 10.0f / 255.0f, 8.0f / 255.0f, 5.0f / 255.0f, 70.0f / 255.0f * fade);
                float fr = 62.0f, fg = 50.0f, fb = 36.0f;
                if (m.kind == MarkerKind::Death) { fr = 150.0f; fg = 40.0f; fb = 40.0f; }
                else if (m.kind == MarkerKind::CustomPin) { fr = 90.0f; fg = 130.0f; fb = 170.0f; }
                diamond(px, py, rr, fr, fg, fb, fade, 226.0f, 210.0f, 172.0f, 235.0f / 255.0f * fade);
            }
        }

        // ---- rim-clamped waypoint directions (they win against custom-pin ticks) ----
        float waypointAngles[8];
        std::uint32_t waypointAngleCount = 0;
        for (const Visible& v : others)
        {
            const MarkerInput& m = frame.markers[v.index];
            if (m.kind == MarkerKind::Waypoint && (m.markerFlags & MarkerRimClamp) != 0 && v.d > rimR - 4.0f * u && waypointAngleCount < 8)
                waypointAngles[waypointAngleCount++] = std::atan2(v.sy, v.sx);
        }

        // ---- custom-pin rim ticks: nearest first, capped, then merged when closer than 8u along the rim ----
        if (!rimCandidates.empty() && frame.maxRimTicks > 0)
        {
            std::stable_sort(rimCandidates.begin(), rimCandidates.end(), [](const Visible& a, const Visible& b) { return a.d < b.d; });
            if (rimCandidates.size() > frame.maxRimTicks)
                rimCandidates.resize(frame.maxRimTicks);
            const float minSeparation = 8.0f * u / rimR;
            float placed[16];
            std::uint32_t placedCount = 0;
            const float tickA = 0.65f + 0.20f * breath;             // half-amplitude breathing, no halo
            for (const Visible& v : rimCandidates)
            {
                const float angle = std::atan2(v.sy, v.sx);
                bool merged = false;
                for (std::uint32_t k = 0; k < waypointAngleCount && !merged; ++k)
                    merged = AngleDistance(angle, waypointAngles[k]) < minSeparation;
                for (std::uint32_t k = 0; k < placedCount && !merged; ++k)
                    merged = AngleDistance(angle, placed[k]) < minSeparation;
                if (merged || placedCount >= 16)
                    continue;
                placed[placedCount++] = angle;
                const float dx = v.sx / v.d, dy = v.sy / v.d;
                const float clear = badgeClear(angle);
                const float tickR = rimR - badgeInset * (1.0f - clear);
                diamond(cx + dx * tickR, cy + dy * tickR, 2.4f * u, 90.0f, 130.0f, 170.0f, tickA, 226.0f, 210.0f, 172.0f, tickA);
                if (clear > 0.0f)
                    chevron(cx + dx * (R - 5.0f * u), cy + dy * (R - 5.0f * u), angle, 2.0f * u, 1.2f * u, 0.8f * u,
                        226.0f, 210.0f, 172.0f, 0.8f * clear, 36.0f, 27.0f, 18.0f, 0.4f * clear);
            }
        }

        // remote players, then pings, then waypoints (each group in input order)
        for (int pass = 0; pass < 3; ++pass)
        {
            const MarkerKind kind = pass == 0 ? MarkerKind::RemotePlayer : (pass == 1 ? MarkerKind::Ping : MarkerKind::Waypoint);
            for (const Visible& v : others)
            {
                const MarkerInput& m = frame.markers[v.index];
                if (m.kind != kind)
                    continue;
                const float px = cx + v.sx, py = cy + v.sy;
                if (kind == MarkerKind::RemotePlayer && !(m_hasArrow && Finite(m.heading)))
                    diamond(px, py, 3.6f * u, 120.0f, 160.0f, 200.0f, 1.0f, 236.0f, 218.0f, 176.0f, 1.0f);
                else if (kind == MarkerKind::RemotePlayer)
                {
                    const float rotation = m.heading - frame.headingRad;
                    const float size = 16.0f * u;
                    float uv[4];
                    cellUv(m_arrowShadowCell, uv);
                    const float shadowHalf = size * static_cast<float>(kArrowShadowCellSize) / kArrowCellSize * 0.5f;
                    push(ModeShadow, px, py + 0.7f * u, shadowHalf, shadowHalf, rotation, uv, 18.0f / 255.0f, 14.0f / 255.0f, 8.0f / 255.0f, 0.6f);
                    cellUv(m_arrowCell, uv);
                    push(ModeIcon, px, py, size * 0.5f, size * 0.5f, rotation, uv, 0.75f, 0.88f, 1.0f, 0.95f);
                }
                else if (kind == MarkerKind::Ping)
                    diamond(px, py, 3.6f * u, 196.0f, 72.0f, 48.0f, 1.0f, 236.0f, 218.0f, 176.0f, 1.0f);
                else if (m.markerFlags == 0)
                    diamond(px, py, 3.6f * u, 226.0f, 182.0f, 82.0f, 1.0f, 36.0f, 27.0f, 18.0f, 1.0f);
                else
                {
                    // marked point: gentle breathing, pinned to the rim when far
                    const bool pulse = (m.markerFlags & MarkerPulse) != 0;
                    const bool clamp = (m.markerFlags & MarkerRimClamp) != 0;
                    if (!clamp && v.d > R - 6.0f * u)
                        continue;                                   // today's rule without the rim clamp
                    const float dx = v.d > 1e-3f ? v.sx / v.d : 0.0f, dy = v.d > 1e-3f ? v.sy / v.d : -1.0f;
                    const float clear = clamp ? badgeClear(std::atan2(dy, dx)) : 1.0f;
                    const float limit = rimR - badgeInset * (1.0f - clear);
                    const float pd = clamp ? (std::min)(v.d, limit) : v.d;
                    const float wx = cx + dx * pd, wy = cy + dy * pd;
                    const float rb = clamp ? SmoothStep(limit - 4.0f * u, limit, v.d) : 0.0f;
                    const float k = 1.0f - 0.15f * rb;
                    if (pulse)
                    {
                        const float ringR = (5.2f + 4.0f * phase) * u * k, ringW = 1.1f * u;
                        const float ringA = 0.42f * breath;          // = 0.42 * sin^2(pi * phase): zero at the wrap
                        if (ringA > 1.0f / 512.0f)
                        {
                            const float ring[4] = { ringR, ringW, 0.0f, 0.0f };
                            push(ModeRing, wx, wy, ringR + 2.0f * ringW + 2.0f, ringR + 2.0f * ringW + 2.0f, 0.0f, ring,
                                236.0f / 255.0f, 200.0f / 255.0f, 120.0f / 255.0f, ringA);
                        }
                        const float glowW = 9.0f * u * k;               // soft gaussian light, gone by ~8u
                        const float glow[4] = { 0.0f, glowW, 0.0f, 0.0f };
                        push(ModeRing, wx, wy, glowW + 2.0f, glowW + 2.0f, 0.0f, glow,
                            255.0f / 255.0f, 214.0f / 255.0f, 140.0f / 255.0f, 0.10f + 0.12f * breath);
                    }
                    const float rr = 3.6f * u * k * (pulse ? 1.0f + 0.06f * breath : 1.0f);
                    const float alpha = pulse ? 0.85f + 0.15f * breath : 1.0f;
                    // soft drop shadow (a hard dot reads as a dark disc behind the diamond)
                    const float shadowW = 1.3f * rr;
                    const float shadow[4] = { 0.0f, shadowW, 0.0f, 0.0f };
                    push(ModeRing, wx, wy + 0.8f * u, shadowW + 2.0f, shadowW + 2.0f, 0.0f, shadow,
                        10.0f / 255.0f, 8.0f / 255.0f, 5.0f / 255.0f, 0.42f * alpha);
                    diamond(wx, wy, rr, 226.0f, 182.0f, 82.0f, alpha, 36.0f, 27.0f, 18.0f, alpha);
                    if (rb * clear > 0.0f)
                    {
                        const float ca = rb * clear * (pulse ? 0.75f + 0.25f * breath : 1.0f);
                        chevron(cx + dx * (R - 4.0f * u), cy + dy * (R - 4.0f * u), std::atan2(dy, dx), 2.6f * u, 1.3f * u, 0.9f * u,
                            226.0f, 182.0f, 82.0f, ca, 36.0f, 27.0f, 18.0f, 0.55f * ca);
                    }
                }
            }
        }

        // player arrow (the map rotates, the arrow does not)
        if (m_hasArrow)
        {
            float uv[4];
            cellUv(m_arrowShadowCell, uv);
            const float shadowHalf = 23.0f * u * static_cast<float>(kArrowShadowCellSize) / kArrowCellSize * 0.5f;
            push(ModeShadow, cx, cy + 1.0f * u, shadowHalf, shadowHalf, 0.0f, uv, 18.0f / 255.0f, 14.0f / 255.0f, 8.0f / 255.0f, 0.75f);
            cellUv(m_arrowCell, uv);
            push(ModeIcon, cx, cy, 23.0f * 0.5f * u, 23.0f * 0.5f * u, 0.0f, uv, 1.0f, 1.0f, 1.0f, 1.0f);
        }
        else
        {
            diamond(cx, cy, 5.0f * u, 226.0f, 182.0f, 82.0f, 1.0f, 36.0f, 27.0f, 18.0f, 1.0f);
        }

        // N badge on the rim, upright
        {
            float ndx = 0.0f, ndy = 0.0f;
            MinimapCoords::NorthDirectionOnScreen(frame.headingRad, ndx, ndy);
            const float distance = R + 1.7f * u;
            const float ext = (7.4f + 2.5f) * u;
            push(ModeBadge, cx + ndx * distance, cy + ndy * distance, ext, ext, 0.0f, nullptr, 1.0f, 1.0f, 1.0f, 1.0f);
        }

        // Forced view badge (docs/cave-map.md 1.1), opposite the N badge, upright: a gold-rimmed
        // disc with a chevron. Cave: dark body, light chevron pointing down; Surface: parchment
        // body, dark chevron pointing up. Built from the dot and chevron modes (no shader change).
        if (forcedBadge)
        {
            const bool caveForced = frame.forcedView == 2;
            const float distance = R + 1.5f * u;
            const float bx = cx - northX * distance, by = cy - northY * distance;
            const float br = 6.2f * u;
            const float shadowR = br + 0.8f * u, rimR2 = br, bodyR = br - 1.1f * u;
            const float shadow[4] = { shadowR, 0.0f, 0.0f, 0.0f };
            push(ModeDot, bx, by + 0.8f * u, shadowR + 1.5f, shadowR + 1.5f, 0.0f, shadow, 0.0f, 0.0f, 0.0f, 80.0f / 255.0f);
            const float rim[4] = { rimR2, 0.0f, 0.0f, 0.0f };
            push(ModeDot, bx, by, rimR2 + 1.5f, rimR2 + 1.5f, 0.0f, rim, 178.0f / 255.0f, 140.0f / 255.0f, 88.0f / 255.0f, 1.0f);
            const float body[4] = { bodyR, 0.0f, 0.0f, 0.0f };
            if (caveForced)
                push(ModeDot, bx, by, bodyR + 1.5f, bodyR + 1.5f, 0.0f, body, 36.0f / 255.0f, 27.0f / 255.0f, 18.0f / 255.0f, 1.0f);
            else
                push(ModeDot, bx, by, bodyR + 1.5f, bodyR + 1.5f, 0.0f, body, 226.0f / 255.0f, 210.0f / 255.0f, 172.0f / 255.0f, 1.0f);
            const float arm = 2.7f * u, stroke = 1.5f * u;
            const float params[4] = { arm, stroke, 0.0f, 0.0f };
            const float none[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
            const float ext = 1.2f * arm + stroke + 1.5f;
            if (caveForced)
                push(ModeChevron, bx, by + 0.25f * u, ext, ext, 1.57079633f, params, 236.0f / 255.0f, 218.0f / 255.0f, 176.0f / 255.0f, 1.0f, none);
            else
                push(ModeChevron, bx, by - 0.25f * u, ext, ext, -1.57079633f, params, 46.0f / 255.0f, 26.0f / 255.0f, 12.0f / 255.0f, 1.0f, none);
        }

        // ---- map push constants ----
        MapPush map{};
        std::uint32_t flags = frame.flags;
        map.disc[0] = cx; map.disc[1] = cy; map.disc[2] = R; map.disc[3] = u;
        map.target[0] = w2; map.target[1] = h2; map.target[2] = frame.timeSeconds;
        std::memcpy(&map.target[3], &flags, sizeof(flags));
        map.view[0] = frame.playerX; map.view[1] = frame.playerZ; map.view[2] = frame.unitsPerPixel; map.view[3] = frame.headingRad;
        map.heightInfo[0] = m_heightMin; map.heightInfo[1] = m_heightRange; map.heightInfo[2] = kContourStep; map.heightInfo[3] = m_hasHeight ? 1.0f : 0.0f;
        map.options[0] = m_hasShroud ? 1.0f : 0.0f; map.options[1] = output; map.options[2] = static_cast<float>(m_flameLevel);

        // ---- record ----
        VkViewport viewport{};
        viewport.width = static_cast<float>(m_target.width);
        viewport.height = static_cast<float>(m_target.height);
        VkRect2D scissor{};
        scissor.extent.width = m_target.width;
        scissor.extent.height = m_target.height;
        m_api.cmdSetViewport(commandBuffer, 0, 1, &viewport);
        m_api.cmdSetScissor(commandBuffer, 0, 1, &scissor);

        if (cave)
        {
            // the cave quad instead of the map quad (same disc, rim, shadow, vignette and view cone)
            CavePush cp{};
            std::memcpy(cp.disc, map.disc, sizeof(cp.disc));
            std::memcpy(cp.target, map.target, sizeof(cp.target));
            std::memcpy(cp.view, map.view, sizeof(cp.view));
            cp.cave[0] = caveFrame->westX; cp.cave[1] = caveFrame->northZ;
            cp.cave[2] = 1.0f / (static_cast<float>(caveFrame->size) * caveFrame->texelMetres); cp.cave[3] = caveFrame->texelMetres;
            cp.tail[0] = caveFrame->tailX; cp.tail[1] = caveFrame->tailZ; cp.tail[2] = caveFrame->tail ? 1.0f : 0.0f; cp.tail[3] = 1.5f;
            cp.options[0] = output; cp.options[1] = caveFrame->underlay ? 1.0f : 0.0f; cp.options[2] = caveFrame->height;
            m_api.cmdBindPipeline(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, caveLevels ? m_caveLevelsPipeline : m_cavePipeline);
            m_api.cmdBindDescriptorSets(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, m_cavePipelineLayout, 0, 1, caveLevels ? &m_caveLevelsSet : &m_caveSet, 0, nullptr);
            m_api.cmdPushConstants(commandBuffer, m_cavePipelineLayout, kPushStages, 0, sizeof(CavePush), &cp);
            m_api.cmdDraw(commandBuffer, 6, 1, 0, 0);
        }
        else
        {
            m_api.cmdBindPipeline(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, m_mapPipeline);
            m_api.cmdBindDescriptorSets(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, m_mapPipelineLayout, 0, 1, &m_mapSet, 0, nullptr);
            m_api.cmdPushConstants(commandBuffer, m_mapPipelineLayout, kPushStages, 0, sizeof(MapPush), &map);
            m_api.cmdDraw(commandBuffer, 6, 1, 0, 0);
        }

        m_api.cmdBindPipeline(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, m_spritePipeline);
        m_api.cmdBindDescriptorSets(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, m_spritePipelineLayout, 0, 1, &m_spriteSet, 0, nullptr);
        // Altar outlines can be far larger than the disc (zoomed in): scissor them to the disc's
        // bounding box so their fragment cost stays bounded; the shader clips to the circle.
        bool altarScissor = false;
        if (altarSprites > 0)
        {
            const float x0 = (std::max)(0.0f, std::floor(cx - R - 2.0f)), y0 = (std::max)(0.0f, std::floor(cy - R - 2.0f));
            const float x1 = (std::min)(static_cast<float>(m_target.width), std::ceil(cx + R + 2.0f));
            const float y1 = (std::min)(static_cast<float>(m_target.height), std::ceil(cy + R + 2.0f));
            if (x1 > x0 && y1 > y0)
            {
                VkRect2D disc{};
                disc.offset.x = static_cast<std::int32_t>(x0);
                disc.offset.y = static_cast<std::int32_t>(y0);
                disc.extent.width = static_cast<std::uint32_t>(x1 - x0);
                disc.extent.height = static_cast<std::uint32_t>(y1 - y0);
                m_api.cmdSetScissor(commandBuffer, 0, 1, &disc);
                altarScissor = true;
            }
        }
        for (std::size_t i = 0; i < sprites.size(); ++i)
        {
            if (i < altarSprites && !altarScissor)
                continue;                                           // disc off target: no outline is visible
            if (i == altarSprites && altarScissor)
                m_api.cmdSetScissor(commandBuffer, 0, 1, &scissor);
            m_api.cmdPushConstants(commandBuffer, m_spritePipelineLayout, kPushStages, 0, sizeof(SpritePush), &sprites[i]);
            m_api.cmdDraw(commandBuffer, 6, 1, 0, 0);
        }
        m_lastSpriteCount = static_cast<std::uint32_t>(sprites.size());
        m_lastCaveDrawn = cave;
        return true;
    }
}
