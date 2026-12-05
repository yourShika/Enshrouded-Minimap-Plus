#include "pch.h"

#include "gpu_menu.h"

#include <cmath>
#include <cstring>
#include <new>

#include "minimap_shaders_spv.h"

namespace MinimapGpu
{
    using namespace MinimapVk;

    namespace
    {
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

        constexpr std::uint32_t kPushStages = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
        constexpr std::uint32_t kMaxSwapchainImages = 16;
        constexpr std::uint64_t kStagingBytes = static_cast<std::uint64_t>(MenuLabels::kAtlasWidth) * MenuLabels::kAtlasHeight * 4u;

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

        bool FiniteSprite(const LootMenu::MenuSprite& s)
        {
            const float* groups[4] = { s.rect, s.uv, s.color, s.color2 };
            for (const float* g : groups)
                for (int i = 0; i < 4; ++i)
                    if (!std::isfinite(g[i]))
                        return false;
            return std::isfinite(s.rotation) && std::isfinite(s.misc2x) && std::isfinite(s.misc2z) && std::isfinite(s.misc2w) &&
                s.rect[2] >= 0.0f && s.rect[3] >= 0.0f && s.rect[2] < 16384.0f && s.rect[3] < 16384.0f;
        }
    }

    void MenuRenderer::Fail(const std::string& reason)
    {
        if (m_log == nullptr)
            return;
        try { m_log(("[Minimap] loot menu renderer: " + reason).c_str()); }
        catch (...) {}
    }

    bool MenuRenderer::AllocateMemory(const VkMemoryRequirements& requirements, bool hostVisible, void** memory, void** mapped)
    {
        // Same policy as Renderer::AllocateMemory: preferred types first with properties,
        // by trial (as in game without the layer's properties) otherwise.
        *memory = nullptr;
        if (mapped != nullptr)
            *mapped = nullptr;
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

    bool MenuRenderer::Create(const DeviceApi& api, const TargetInfo& target, MinimapImage::LogSink log)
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
        m_api = api;
        m_target = target;
        m_srgbTarget = target.colorFormat == VK_FORMAT_R8G8B8A8_SRGB || target.colorFormat == VK_FORMAT_B8G8R8A8_SRGB;
        if (target.memoryProperties != nullptr)
            m_memoryProperties = *target.memoryProperties;
        else if (target.physicalDevice != nullptr && target.getPhysicalDeviceMemoryProperties != nullptr)
            target.getPhysicalDeviceMemoryProperties(target.physicalDevice, &m_memoryProperties);
        m_haveMemoryProperties = ValidMemoryProperties(m_memoryProperties);
        void* device = target.device;

        // ---- label atlas texture ----
        VkImageCreateInfo imageInfo{};
        imageInfo.format = VK_FORMAT_R8G8B8A8_UNORM;
        imageInfo.extent.width = MenuLabels::kAtlasWidth;
        imageInfo.extent.height = MenuLabels::kAtlasHeight;
        imageInfo.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
        if (m_api.createImage(device, &imageInfo, nullptr, &m_atlasImage) != VK_SUCCESS || m_atlasImage == nullptr)
        {
            m_atlasImage = nullptr;
            Fail("vkCreateImage failed (label atlas)");
            Destroy();
            return false;
        }
        VkMemoryRequirements requirements{};
        m_api.getImageMemoryRequirements(device, m_atlasImage, &requirements);
        if (!AllocateMemory(requirements, false, &m_atlasMemory, nullptr) ||
            m_api.bindImageMemory(device, m_atlasImage, m_atlasMemory, 0) != VK_SUCCESS)
        {
            Fail("no memory for the label atlas");
            Destroy();
            return false;
        }
        VkImageViewCreateInfo viewInfo{};
        viewInfo.image = m_atlasImage;
        viewInfo.format = VK_FORMAT_R8G8B8A8_UNORM;
        if (m_api.createImageView(device, &viewInfo, nullptr, &m_atlasView) != VK_SUCCESS || m_atlasView == nullptr)
        {
            m_atlasView = nullptr;
            Fail("vkCreateImageView failed (label atlas)");
            Destroy();
            return false;
        }

        // ---- staging (one buffer: label uploads are rare) ----
        VkBufferCreateInfo bufferInfo{};
        bufferInfo.size = kStagingBytes;
        bufferInfo.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
        if (m_api.createBuffer(device, &bufferInfo, nullptr, &m_stagingBuffer) != VK_SUCCESS || m_stagingBuffer == nullptr)
        {
            m_stagingBuffer = nullptr;
            Fail("vkCreateBuffer failed (label staging)");
            Destroy();
            return false;
        }
        m_api.getBufferMemoryRequirements(device, m_stagingBuffer, &requirements);
        if (!AllocateMemory(requirements, true, &m_stagingMemory, &m_stagingMapped) ||
            m_api.bindBufferMemory(device, m_stagingBuffer, m_stagingMemory, 0) != VK_SUCCESS)
        {
            Fail("no mappable memory for the label staging buffer");
            Destroy();
            return false;
        }

        // ---- descriptors ----
        VkSamplerCreateInfo samplerInfo{};               // linear, clamp to edge
        if (m_api.createSampler(device, &samplerInfo, nullptr, &m_sampler) != VK_SUCCESS || m_sampler == nullptr)
        {
            m_sampler = nullptr;
            Fail("vkCreateSampler failed");
            Destroy();
            return false;
        }
        VkDescriptorSetLayoutBinding binding{};
        VkDescriptorSetLayoutCreateInfo layoutInfo{};
        layoutInfo.bindingCount = 1;
        layoutInfo.pBindings = &binding;
        if (m_api.createDescriptorSetLayout(device, &layoutInfo, nullptr, &m_setLayout) != VK_SUCCESS || m_setLayout == nullptr)
        {
            m_setLayout = nullptr;
            Fail("vkCreateDescriptorSetLayout failed");
            Destroy();
            return false;
        }
        VkDescriptorPoolSize poolSize{};
        poolSize.descriptorCount = 1;
        VkDescriptorPoolCreateInfo poolInfo{};
        poolInfo.maxSets = 1;
        poolInfo.poolSizeCount = 1;
        poolInfo.pPoolSizes = &poolSize;
        if (m_api.createDescriptorPool(device, &poolInfo, nullptr, &m_descriptorPool) != VK_SUCCESS || m_descriptorPool == nullptr)
        {
            m_descriptorPool = nullptr;
            Fail("vkCreateDescriptorPool failed");
            Destroy();
            return false;
        }
        VkDescriptorSetAllocateInfo allocInfo{};
        allocInfo.descriptorPool = m_descriptorPool;
        allocInfo.descriptorSetCount = 1;
        allocInfo.pSetLayouts = &m_setLayout;
        if (m_api.allocateDescriptorSets(device, &allocInfo, &m_set) != VK_SUCCESS || m_set == nullptr)
        {
            m_set = nullptr;
            Fail("vkAllocateDescriptorSets failed");
            Destroy();
            return false;
        }
        VkDescriptorImageInfo image{};
        image.sampler = m_sampler;
        image.imageView = m_atlasView;
        VkWriteDescriptorSet write{};
        write.dstSet = m_set;
        write.dstBinding = 0;
        write.descriptorCount = 1;
        write.pImageInfo = &image;
        m_api.updateDescriptorSets(device, 1, &write, 0, nullptr);

        // ---- pipeline (same state as the Pergament sprite pipeline) ----
        const std::uint32_t* code[2] = { kPergamentSpriteVertSpv, target.hdr10 ? kPergamentSpriteHdrFragSpv : kPergamentSpriteFragSpv };
        const std::size_t sizes[2] = { kPergamentSpriteVertSpvSize, target.hdr10 ? kPergamentSpriteHdrFragSpvSize : kPergamentSpriteFragSpvSize };
        for (int i = 0; i < 2; ++i)
        {
            if (sizes[i] < 20 || code[i][0] != 0x07230203u)
            {
                Fail("embedded SPIR-V is invalid");
                Destroy();
                return false;
            }
            VkShaderModuleCreateInfo info{};
            info.codeSize = sizes[i];
            info.pCode = code[i];
            if (m_api.createShaderModule(device, &info, nullptr, &m_shaderModules[i]) != VK_SUCCESS || m_shaderModules[i] == nullptr)
            {
                m_shaderModules[i] = nullptr;
                Fail("vkCreateShaderModule failed");
                Destroy();
                return false;
            }
        }
        VkPushConstantRange range{ kPushStages, 0, static_cast<std::uint32_t>(sizeof(SpritePush)) };
        VkPipelineLayoutCreateInfo pipelineLayoutInfo{};
        pipelineLayoutInfo.setLayoutCount = 1;
        pipelineLayoutInfo.pSetLayouts = &m_setLayout;
        pipelineLayoutInfo.pushConstantRangeCount = 1;
        pipelineLayoutInfo.pPushConstantRanges = &range;
        if (m_api.createPipelineLayout(device, &pipelineLayoutInfo, nullptr, &m_pipelineLayout) != VK_SUCCESS || m_pipelineLayout == nullptr)
        {
            m_pipelineLayout = nullptr;
            Fail("vkCreatePipelineLayout failed");
            Destroy();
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
        VkPipelineShaderStageCreateInfo stages[2];
        stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
        stages[0].module = m_shaderModules[0];
        stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
        stages[1].module = m_shaderModules[1];
        VkGraphicsPipelineCreateInfo pipelineInfo{};
        pipelineInfo.stageCount = 2;
        pipelineInfo.pStages = stages;
        pipelineInfo.pVertexInputState = &vertexInput;
        pipelineInfo.pInputAssemblyState = &inputAssembly;
        pipelineInfo.pViewportState = &viewportState;
        pipelineInfo.pRasterizationState = &raster;
        pipelineInfo.pMultisampleState = &multisample;
        pipelineInfo.pColorBlendState = &blendState;
        pipelineInfo.pDynamicState = &dynamicState;
        pipelineInfo.layout = m_pipelineLayout;
        pipelineInfo.renderPass = target.renderPass;
        pipelineInfo.subpass = 0;
        const std::int32_t result = m_api.createGraphicsPipelines(device, nullptr, 1, &pipelineInfo, nullptr, &m_pipeline);
        if (result != VK_SUCCESS || m_pipeline == nullptr)
        {
            m_pipeline = nullptr;
            Fail("vkCreateGraphicsPipelines failed (" + std::to_string(result) + ")");
            Destroy();
            return false;
        }
        m_ready = true;
        return true;
    }

    void MenuRenderer::Destroy()
    {
        if (m_target.device != nullptr && m_api.Ready())
        {
            void* device = m_target.device;
            if (m_pipeline != nullptr) m_api.destroyPipeline(device, m_pipeline, nullptr);
            for (void* module : m_shaderModules)
                if (module != nullptr) m_api.destroyShaderModule(device, module, nullptr);
            if (m_pipelineLayout != nullptr) m_api.destroyPipelineLayout(device, m_pipelineLayout, nullptr);
            if (m_descriptorPool != nullptr) m_api.destroyDescriptorPool(device, m_descriptorPool, nullptr); // frees the set
            if (m_setLayout != nullptr) m_api.destroyDescriptorSetLayout(device, m_setLayout, nullptr);
            if (m_sampler != nullptr) m_api.destroySampler(device, m_sampler, nullptr);
            if (m_atlasView != nullptr) m_api.destroyImageView(device, m_atlasView, nullptr);
            if (m_atlasImage != nullptr) m_api.destroyImage(device, m_atlasImage, nullptr);
            if (m_atlasMemory != nullptr) m_api.freeMemory(device, m_atlasMemory, nullptr);
            if (m_stagingMemory != nullptr && m_stagingMapped != nullptr) m_api.unmapMemory(device, m_stagingMemory);
            if (m_stagingBuffer != nullptr) m_api.destroyBuffer(device, m_stagingBuffer, nullptr);
            if (m_stagingMemory != nullptr) m_api.freeMemory(device, m_stagingMemory, nullptr);
        }
        m_pipeline = m_pipelineLayout = m_descriptorPool = m_set = m_setLayout = m_sampler = nullptr;
        m_shaderModules[0] = m_shaderModules[1] = nullptr;
        m_atlasView = m_atlasImage = m_atlasMemory = nullptr;
        m_stagingBuffer = m_stagingMemory = m_stagingMapped = nullptr;
        m_atlasInitialized = false;
        m_stagingBusyImage = -1;
        m_uploaded.reset();
        m_uploadedVersion = 0;
        m_lastSpriteCount = 0;
        m_drawFailureLogged = false;
        m_ready = false;
        m_haveMemoryProperties = false;
        m_api = DeviceApi{};
        m_target = TargetInfo{};
    }

    bool MenuRenderer::RecordUploads(void* commandBuffer, std::uint32_t imageIndex)
    {
        if (!m_ready || commandBuffer == nullptr || imageIndex >= m_target.imageCount)
            return false;
        // imageIndex is the frame slot. Its fence has signalled before its command buffer is reused:
        // a copy recorded for it has completed and the staging memory is free.
        if (m_stagingBusyImage >= 0 && static_cast<std::uint32_t>(m_stagingBusyImage) == imageIndex)
            m_stagingBusyImage = -1;

        const std::uint32_t version = MenuLabels::CurrentVersion();
        const bool wantLabels = version != 0 && version != m_uploadedVersion;
        if (m_atlasInitialized && !wantLabels)
            return true;
        if (m_stagingBusyImage >= 0)
            return true;                                 // previous upload still in flight: next frame

        std::shared_ptr<const MenuLabels::LabelSet> labels;
        std::uint32_t rows = 0;
        if (wantLabels)
        {
            labels = MenuLabels::Current();
            if (labels != nullptr && labels->atlasWidth == MenuLabels::kAtlasWidth && labels->atlasHeight == MenuLabels::kAtlasHeight &&
                labels->usedHeight > 0 && labels->usedHeight <= MenuLabels::kAtlasHeight &&
                labels->alpha.size() >= static_cast<std::size_t>(labels->atlasWidth) * labels->usedHeight)
                rows = labels->usedHeight;
            else
                labels.reset();
        }
        // Coverage to premultiplied white RGBA (mode 1 reads alpha only). Rows beyond the new set
        // keep stale texels, which no label rectangle refers to.
        const std::uint32_t copyRows = rows > 0 ? rows : 1;
        std::uint8_t* staging = static_cast<std::uint8_t*>(m_stagingMapped);
        const std::size_t texels = static_cast<std::size_t>(MenuLabels::kAtlasWidth) * copyRows;
        if (labels != nullptr)
        {
            const std::uint8_t* alpha = labels->alpha.data();
            for (std::size_t i = 0; i < texels; ++i)
            {
                const std::uint8_t a = alpha[i];
                std::uint8_t* px = staging + i * 4u;
                px[0] = px[1] = px[2] = px[3] = a;
            }
        }
        else
            std::memset(staging, 0, texels * 4u);
        VkMappedMemoryRange flush{};
        flush.memory = m_stagingMemory;
        flush.size = VK_WHOLE_SIZE;
        if (m_api.flushMappedMemoryRanges(m_target.device, 1, &flush) != VK_SUCCESS)
        {
            Fail("vkFlushMappedMemoryRanges failed (labels)");
            return false;
        }

        VkImageMemoryBarrier toTransfer{};
        toTransfer.image = m_atlasImage;
        toTransfer.oldLayout = m_atlasInitialized ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_UNDEFINED;
        toTransfer.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        toTransfer.srcAccessMask = m_atlasInitialized ? VK_ACCESS_SHADER_READ_BIT : 0;
        toTransfer.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        m_api.cmdPipelineBarrier(commandBuffer, m_atlasInitialized ? VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT : VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
            VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &toTransfer);
        VkBufferImageCopy region{};
        region.imageExtent.width = MenuLabels::kAtlasWidth;
        region.imageExtent.height = copyRows;
        m_api.cmdCopyBufferToImage(commandBuffer, m_stagingBuffer, m_atlasImage, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
        VkImageMemoryBarrier toShader{};
        toShader.image = m_atlasImage;
        toShader.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        toShader.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        toShader.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        toShader.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        m_api.cmdPipelineBarrier(commandBuffer, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, nullptr, 0, nullptr, 1, &toShader);

        m_atlasInitialized = true;
        m_stagingBusyImage = static_cast<std::int32_t>(imageIndex);
        if (wantLabels)
        {
            // An unusable set is not retried: its version counts as handled (no text drawn).
            m_uploaded = labels;
            m_uploadedVersion = version;
        }
        return true;
    }

    bool MenuRenderer::RecordDraw(void* commandBuffer, std::uint32_t imageIndex, const LootMenu::MenuFrame& frame)
    {
        if (!m_ready || commandBuffer == nullptr || imageIndex >= m_target.imageCount || frame.count > LootMenu::kMaxMenuSprites)
        {
            if (m_ready && !m_drawFailureLogged)
            {
                m_drawFailureLogged = true;
                Fail("draw skipped: invalid frame");
            }
            return false;
        }
        const bool textReady = m_atlasInitialized && m_uploaded != nullptr && frame.labelVersion != 0 && frame.labelVersion == m_uploadedVersion;
        const float w2 = 2.0f / static_cast<float>(m_target.width), h2 = 2.0f / static_cast<float>(m_target.height);
        const float output = m_target.hdr10 ? m_hdrWhite : m_srgbTarget ? 1.0f : 0.0f;

        VkViewport viewport{};
        viewport.width = static_cast<float>(m_target.width);
        viewport.height = static_cast<float>(m_target.height);
        VkRect2D scissor{};
        scissor.extent.width = m_target.width;
        scissor.extent.height = m_target.height;
        m_api.cmdSetViewport(commandBuffer, 0, 1, &viewport);
        m_api.cmdSetScissor(commandBuffer, 0, 1, &scissor);
        m_api.cmdBindPipeline(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, m_pipeline);
        m_api.cmdBindDescriptorSets(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, m_pipelineLayout, 0, 1, &m_set, 0, nullptr);

        std::uint32_t drawn = 0;
        for (std::uint32_t i = 0; i < frame.count; ++i)
        {
            const LootMenu::MenuSprite& s = frame.sprites[i];
            if ((s.text || s.mode == 0 || s.mode == 1) && !textReady)
                continue;                                // nothing sampled before the atlas holds these labels
            if (!FiniteSprite(s))
                continue;
            SpritePush push{};
            for (int k = 0; k < 4; ++k)
            {
                push.rect[k] = s.rect[k];
                push.uv[k] = s.uv[k];
                push.color[k] = s.color[k];
                push.color2[k] = s.color2[k];
            }
            push.misc[0] = static_cast<float>(s.mode);
            push.misc[1] = s.rotation;
            push.misc[2] = w2;
            push.misc[3] = h2;
            push.misc2[0] = s.misc2x;
            push.misc2[1] = output;
            push.misc2[2] = s.misc2z;
            push.misc2[3] = s.misc2w;
            m_api.cmdPushConstants(commandBuffer, m_pipelineLayout, kPushStages, 0, sizeof(SpritePush), &push);
            m_api.cmdDraw(commandBuffer, 6, 1, 0, 0);
            ++drawn;
        }
        m_lastSpriteCount = drawn;
        return true;
    }
}
