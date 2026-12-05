#pragma once

// Loot menu renderer (docs/loot-menu.md 4.4). Separate from the Pergament renderer and
// independent of map_style: it reuses the sprite SPIR-V (modes 1, 7, 8, 9) and the sprite
// pipeline layout shape, with its own pipeline, descriptor set and one RGBA8 label atlas
// (2048 x 1024, coverage in alpha). Same rules as MinimapGpu::Renderer: the host passes
// every Vulkan object, calls run under the host's renderer mutex, and a failure returns
// false without recording partial commands. While the menu is closed the host calls
// nothing here, so nothing is recorded or uploaded.

#include <cstdint>
#include <memory>
#include <string>

#include "gpu_minimap.h"
#include "loot_menu.h"
#include "menu_labels.h"

namespace MinimapGpu
{
    class MenuRenderer
    {
    public:
        MenuRenderer() = default;
        ~MenuRenderer() = default;                         // Destroy() must be called explicitly (needs the device)
        MenuRenderer(const MenuRenderer&) = delete;
        MenuRenderer& operator=(const MenuRenderer&) = delete;

        bool Create(const DeviceApi& api, const TargetInfo& target, MinimapImage::LogSink log);
        void Destroy();                                    // caller guarantees the device is idle
        bool Ready() const { return m_ready; }

        // Outside a render pass. Uploads the newest published label set when it changed and the
        // staging buffer is free (the slot of the previous upload came round again).
        bool RecordUploads(void* commandBuffer, std::uint32_t imageIndex);
        // Inside the render pass. Text sprites are drawn only if frame.labelVersion is the
        // uploaded version (pass UploadedLabels() as MenuViewport::labels when building it).
        bool RecordDraw(void* commandBuffer, std::uint32_t imageIndex, const LootMenu::MenuFrame& frame);
        void SetHdrWhite(float nits) { m_hdrWhite = MinimapColor::ClampHdrWhite(nits); }   // as in Renderer

        const MenuLabels::LabelSet* UploadedLabels() const { return m_uploaded.get(); }
        std::uint32_t LastSpriteCount() const { return m_lastSpriteCount; }

    private:
        void Fail(const std::string& reason);
        bool AllocateMemory(const MinimapVk::VkMemoryRequirements& requirements, bool hostVisible, void** memory, void** mapped);

        DeviceApi m_api;
        TargetInfo m_target;
        MinimapImage::LogSink m_log = nullptr;
        bool m_ready = false;
        bool m_srgbTarget = false;
        float m_hdrWhite = static_cast<float>(MinimapColor::kHdrWhiteDefault);
        MinimapVk::VkPhysicalDeviceMemoryProperties m_memoryProperties{};
        bool m_haveMemoryProperties = false;

        void* m_sampler = nullptr;
        void* m_atlasImage = nullptr;
        void* m_atlasMemory = nullptr;
        void* m_atlasView = nullptr;
        bool m_atlasInitialized = false;                   // layout SHADER_READ_ONLY after the first copy
        void* m_stagingBuffer = nullptr;
        void* m_stagingMemory = nullptr;
        void* m_stagingMapped = nullptr;
        std::int32_t m_stagingBusyImage = -1;              // image index of the copy still in flight
        void* m_setLayout = nullptr;
        void* m_pipelineLayout = nullptr;
        void* m_descriptorPool = nullptr;
        void* m_set = nullptr;
        void* m_shaderModules[2] = {};
        void* m_pipeline = nullptr;

        std::shared_ptr<const MenuLabels::LabelSet> m_uploaded;
        std::uint32_t m_uploadedVersion = 0;
        std::uint32_t m_lastSpriteCount = 0;
        bool m_drawFailureLogged = false;
    };
}
