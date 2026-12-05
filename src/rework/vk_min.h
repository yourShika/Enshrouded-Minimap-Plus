#pragma once

// Minimal Vulkan 1.0 declarations for the Pergament renderer and its offscreen test.
// There is no Vulkan SDK on the build machine, so the few structs and entry points we
// use are declared here (same layouts as vulkan_core.h on x64). Everything lives in
// namespace MinimapVk so it never collides with the copies inside dllmain.cpp.
// Handles are plain void* (dispatchable and non-dispatchable handles are 8 bytes on x64).

#include <cstddef>
#include <cstdint>

namespace MinimapVk
{
    // ---- results ----
    constexpr std::int32_t VK_SUCCESS = 0;
    constexpr std::int32_t VK_NOT_READY = 1;
    constexpr std::int32_t VK_TIMEOUT = 2;
    constexpr std::int32_t VK_ERROR_OUT_OF_HOST_MEMORY = -1;
    constexpr std::int32_t VK_ERROR_OUT_OF_DEVICE_MEMORY = -2;
    constexpr std::int32_t VK_ERROR_INITIALIZATION_FAILED = -3;
    constexpr std::int32_t VK_ERROR_DEVICE_LOST = -4;
    constexpr std::int32_t VK_ERROR_MEMORY_MAP_FAILED = -5;

    // ---- structure types ----
    constexpr std::uint32_t VK_STRUCTURE_TYPE_APPLICATION_INFO = 0;
    constexpr std::uint32_t VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO = 1;
    constexpr std::uint32_t VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO = 2;
    constexpr std::uint32_t VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO = 3;
    constexpr std::uint32_t VK_STRUCTURE_TYPE_SUBMIT_INFO = 4;
    constexpr std::uint32_t VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO = 5;
    constexpr std::uint32_t VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE = 6;
    constexpr std::uint32_t VK_STRUCTURE_TYPE_FENCE_CREATE_INFO = 8;
    constexpr std::uint32_t VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO = 12;
    constexpr std::uint32_t VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO = 14;
    constexpr std::uint32_t VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO = 15;
    constexpr std::uint32_t VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO = 16;
    constexpr std::uint32_t VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO = 18;
    constexpr std::uint32_t VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO = 19;
    constexpr std::uint32_t VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO = 20;
    constexpr std::uint32_t VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO = 22;
    constexpr std::uint32_t VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO = 23;
    constexpr std::uint32_t VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO = 24;
    constexpr std::uint32_t VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO = 26;
    constexpr std::uint32_t VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO = 27;
    constexpr std::uint32_t VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO = 28;
    constexpr std::uint32_t VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO = 30;
    constexpr std::uint32_t VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO = 31;
    constexpr std::uint32_t VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO = 32;
    constexpr std::uint32_t VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO = 33;
    constexpr std::uint32_t VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO = 34;
    constexpr std::uint32_t VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET = 35;
    constexpr std::uint32_t VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO = 37;
    constexpr std::uint32_t VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO = 38;
    constexpr std::uint32_t VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO = 39;
    constexpr std::uint32_t VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO = 40;
    constexpr std::uint32_t VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO = 42;
    constexpr std::uint32_t VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO = 43;
    constexpr std::uint32_t VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER = 44;
    constexpr std::uint32_t VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER = 45;

    // ---- formats ----
    constexpr std::uint32_t VK_FORMAT_R8_UNORM = 9;
    constexpr std::uint32_t VK_FORMAT_R8G8_UNORM = 16;
    constexpr std::uint32_t VK_FORMAT_R8G8B8A8_UNORM = 37;
    constexpr std::uint32_t VK_FORMAT_R8G8B8A8_SRGB = 43;
    constexpr std::uint32_t VK_FORMAT_B8G8R8A8_UNORM = 44;
    constexpr std::uint32_t VK_FORMAT_B8G8R8A8_SRGB = 50;
    constexpr std::uint32_t VK_FORMAT_A8B8G8R8_UNORM_PACK32 = 51;
    constexpr std::uint32_t VK_FORMAT_A2R10G10B10_UNORM_PACK32 = 58;
    constexpr std::uint32_t VK_FORMAT_A2B10G10R10_UNORM_PACK32 = 64;
    constexpr std::uint32_t VK_FORMAT_R16_SFLOAT = 76;
    constexpr std::uint32_t VK_FORMAT_R16G16_SFLOAT = 83;
    constexpr std::uint32_t VK_FORMAT_R32_SFLOAT = 100;

    // ---- surface color spaces (VkColorSpaceKHR) ----
    constexpr std::uint32_t VK_COLOR_SPACE_SRGB_NONLINEAR_KHR = 0;
    constexpr std::uint32_t VK_COLOR_SPACE_HDR10_ST2084_EXT = 1000104008;

    // ---- images, buffers, memory ----
    constexpr std::uint32_t VK_IMAGE_TYPE_2D = 1;
    constexpr std::uint32_t VK_IMAGE_VIEW_TYPE_2D = 1;
    constexpr std::uint32_t VK_IMAGE_TILING_OPTIMAL = 0;
    constexpr std::uint32_t VK_IMAGE_USAGE_TRANSFER_SRC_BIT = 0x1;
    constexpr std::uint32_t VK_IMAGE_USAGE_TRANSFER_DST_BIT = 0x2;
    constexpr std::uint32_t VK_IMAGE_USAGE_SAMPLED_BIT = 0x4;
    constexpr std::uint32_t VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT = 0x10;
    constexpr std::uint32_t VK_IMAGE_ASPECT_COLOR_BIT = 0x1;
    constexpr std::uint32_t VK_COMPONENT_SWIZZLE_IDENTITY = 0;
    constexpr std::uint32_t VK_SAMPLE_COUNT_1_BIT = 0x1;
    constexpr std::uint32_t VK_SHARING_MODE_EXCLUSIVE = 0;
    constexpr std::uint32_t VK_QUEUE_FAMILY_IGNORED = 0xFFFFFFFFu;
    constexpr std::uint64_t VK_WHOLE_SIZE = ~0ull;
    constexpr std::uint32_t VK_BUFFER_USAGE_TRANSFER_SRC_BIT = 0x1;
    constexpr std::uint32_t VK_BUFFER_USAGE_TRANSFER_DST_BIT = 0x2;
    constexpr std::uint32_t VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT = 0x1;
    constexpr std::uint32_t VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT = 0x2;
    constexpr std::uint32_t VK_MEMORY_PROPERTY_HOST_COHERENT_BIT = 0x4;
    constexpr std::uint32_t VK_MEMORY_PROPERTY_HOST_CACHED_BIT = 0x8;

    // ---- layouts (note: TRANSFER_SRC = 6, TRANSFER_DST = 7) ----
    constexpr std::uint32_t VK_IMAGE_LAYOUT_UNDEFINED = 0;
    constexpr std::uint32_t VK_IMAGE_LAYOUT_GENERAL = 1;
    constexpr std::uint32_t VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL = 2;
    constexpr std::uint32_t VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL = 5;
    constexpr std::uint32_t VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL = 6;
    constexpr std::uint32_t VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL = 7;
    constexpr std::uint32_t VK_IMAGE_LAYOUT_PRESENT_SRC_KHR = 1000001002;

    // ---- render pass, commands, sync ----
    constexpr std::uint32_t VK_ATTACHMENT_LOAD_OP_LOAD = 0;
    constexpr std::uint32_t VK_ATTACHMENT_LOAD_OP_DONT_CARE = 2;
    constexpr std::uint32_t VK_ATTACHMENT_STORE_OP_STORE = 0;
    constexpr std::uint32_t VK_ATTACHMENT_STORE_OP_DONT_CARE = 1;
    constexpr std::uint32_t VK_PIPELINE_BIND_POINT_GRAPHICS = 0;
    constexpr std::uint32_t VK_SUBPASS_CONTENTS_INLINE = 0;
    constexpr std::uint32_t VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT = 0x2;
    constexpr std::uint32_t VK_COMMAND_BUFFER_LEVEL_PRIMARY = 0;
    constexpr std::uint32_t VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT = 0x1;
    constexpr std::uint32_t VK_QUEUE_GRAPHICS_BIT = 0x1;
    constexpr std::uint32_t VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT = 0x1;
    constexpr std::uint32_t VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT = 0x80;
    constexpr std::uint32_t VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT = 0x400;
    constexpr std::uint32_t VK_PIPELINE_STAGE_TRANSFER_BIT = 0x1000;
    constexpr std::uint32_t VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT = 0x2000;
    constexpr std::uint32_t VK_PIPELINE_STAGE_HOST_BIT = 0x4000;
    constexpr std::uint32_t VK_ACCESS_SHADER_READ_BIT = 0x20;
    constexpr std::uint32_t VK_ACCESS_COLOR_ATTACHMENT_READ_BIT = 0x80;
    constexpr std::uint32_t VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT = 0x100;
    constexpr std::uint32_t VK_ACCESS_TRANSFER_READ_BIT = 0x800;
    constexpr std::uint32_t VK_ACCESS_TRANSFER_WRITE_BIT = 0x1000;
    constexpr std::uint32_t VK_ACCESS_HOST_READ_BIT = 0x2000;
    constexpr std::uint32_t VK_ACCESS_MEMORY_READ_BIT = 0x8000;
    constexpr std::uint32_t VK_FENCE_CREATE_SIGNALED_BIT = 0x1;

    // ---- pipeline state ----
    constexpr std::uint32_t VK_FILTER_LINEAR = 1;
    constexpr std::uint32_t VK_SAMPLER_MIPMAP_MODE_NEAREST = 0;
    constexpr std::uint32_t VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE = 2;
    constexpr std::uint32_t VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK = 0;
    constexpr std::uint32_t VK_COMPARE_OP_ALWAYS = 7;
    constexpr std::uint32_t VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER = 1;
    constexpr std::uint32_t VK_SHADER_STAGE_VERTEX_BIT = 0x1;
    constexpr std::uint32_t VK_SHADER_STAGE_FRAGMENT_BIT = 0x10;
    constexpr std::uint32_t VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST = 3;
    constexpr std::uint32_t VK_POLYGON_MODE_FILL = 0;
    constexpr std::uint32_t VK_CULL_MODE_NONE = 0;
    constexpr std::uint32_t VK_FRONT_FACE_COUNTER_CLOCKWISE = 0;
    constexpr std::uint32_t VK_DYNAMIC_STATE_VIEWPORT = 0;
    constexpr std::uint32_t VK_DYNAMIC_STATE_SCISSOR = 1;
    constexpr std::uint32_t VK_COLOR_COMPONENT_RGBA = 0xF;
    constexpr std::uint32_t VK_BLEND_FACTOR_ZERO = 0;
    constexpr std::uint32_t VK_BLEND_FACTOR_ONE = 1;
    constexpr std::uint32_t VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA = 7;
    constexpr std::uint32_t VK_BLEND_OP_ADD = 0;
    constexpr std::uint32_t VK_LOGIC_OP_COPY = 3;

    // ---- instance / physical device (offscreen test only) ----
    constexpr std::uint32_t VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU = 2;
    constexpr std::uint32_t VK_API_VERSION_1_0 = (1u << 22);

    // ======================================================================== structs

    struct VkExtent2D { std::uint32_t width = 0, height = 0; };
    struct VkExtent3D { std::uint32_t width = 0, height = 0, depth = 1; };
    struct VkOffset2D { std::int32_t x = 0, y = 0; };
    struct VkOffset3D { std::int32_t x = 0, y = 0, z = 0; };
    struct VkRect2D { VkOffset2D offset; VkExtent2D extent; };

    struct VkComponentMapping
    {
        std::uint32_t r = VK_COMPONENT_SWIZZLE_IDENTITY, g = VK_COMPONENT_SWIZZLE_IDENTITY;
        std::uint32_t b = VK_COMPONENT_SWIZZLE_IDENTITY, a = VK_COMPONENT_SWIZZLE_IDENTITY;
    };

    struct VkImageSubresourceRange
    {
        std::uint32_t aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        std::uint32_t baseMipLevel = 0, levelCount = 1, baseArrayLayer = 0, layerCount = 1;
    };

    struct VkImageSubresourceLayers
    {
        std::uint32_t aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        std::uint32_t mipLevel = 0, baseArrayLayer = 0, layerCount = 1;
    };

    struct VkMemoryRequirements { std::uint64_t size = 0, alignment = 0; std::uint32_t memoryTypeBits = 0; };

    struct VkMemoryAllocateInfo
    {
        std::uint32_t sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        const void* pNext = nullptr;
        std::uint64_t allocationSize = 0;
        std::uint32_t memoryTypeIndex = 0;
    };

    struct VkMappedMemoryRange
    {
        std::uint32_t sType = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE;
        const void* pNext = nullptr;
        void* memory = nullptr;
        std::uint64_t offset = 0;
        std::uint64_t size = VK_WHOLE_SIZE;
    };

    struct VkMemoryType { std::uint32_t propertyFlags = 0, heapIndex = 0; };
    struct VkMemoryHeap { std::uint64_t size = 0; std::uint32_t flags = 0; };
    struct VkPhysicalDeviceMemoryProperties
    {
        std::uint32_t memoryTypeCount = 0;
        VkMemoryType memoryTypes[32];
        std::uint32_t memoryHeapCount = 0;
        VkMemoryHeap memoryHeaps[16];
    };
    static_assert(sizeof(VkPhysicalDeviceMemoryProperties) == 520, "VkPhysicalDeviceMemoryProperties layout");

    struct VkBufferCreateInfo
    {
        std::uint32_t sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        const void* pNext = nullptr;
        std::uint32_t flags = 0;
        std::uint64_t size = 0;
        std::uint32_t usage = 0;
        std::uint32_t sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        std::uint32_t queueFamilyIndexCount = 0;
        const std::uint32_t* pQueueFamilyIndices = nullptr;
    };

    struct VkImageCreateInfo
    {
        std::uint32_t sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
        const void* pNext = nullptr;
        std::uint32_t flags = 0;
        std::uint32_t imageType = VK_IMAGE_TYPE_2D;
        std::uint32_t format = VK_FORMAT_R8G8B8A8_UNORM;
        VkExtent3D extent;
        std::uint32_t mipLevels = 1;
        std::uint32_t arrayLayers = 1;
        std::uint32_t samples = VK_SAMPLE_COUNT_1_BIT;
        std::uint32_t tiling = VK_IMAGE_TILING_OPTIMAL;
        std::uint32_t usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
        std::uint32_t sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        std::uint32_t queueFamilyIndexCount = 0;
        const std::uint32_t* pQueueFamilyIndices = nullptr;
        std::uint32_t initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    };

    struct VkImageViewCreateInfo
    {
        std::uint32_t sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
        const void* pNext = nullptr;
        std::uint32_t flags = 0;
        void* image = nullptr;
        std::uint32_t viewType = VK_IMAGE_VIEW_TYPE_2D;
        std::uint32_t format = 0;
        VkComponentMapping components;
        VkImageSubresourceRange subresourceRange;
    };

    struct VkBufferImageCopy
    {
        std::uint64_t bufferOffset = 0;
        std::uint32_t bufferRowLength = 0;
        std::uint32_t bufferImageHeight = 0;
        VkImageSubresourceLayers imageSubresource;
        VkOffset3D imageOffset;
        VkExtent3D imageExtent;
    };

    struct VkImageMemoryBarrier
    {
        std::uint32_t sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        const void* pNext = nullptr;
        std::uint32_t srcAccessMask = 0;
        std::uint32_t dstAccessMask = 0;
        std::uint32_t oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        std::uint32_t newLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        std::uint32_t srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        std::uint32_t dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        void* image = nullptr;
        VkImageSubresourceRange subresourceRange;
    };
    static_assert(sizeof(VkImageMemoryBarrier) == 72, "VkImageMemoryBarrier layout");

    struct VkBufferMemoryBarrier
    {
        std::uint32_t sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
        const void* pNext = nullptr;
        std::uint32_t srcAccessMask = 0;
        std::uint32_t dstAccessMask = 0;
        std::uint32_t srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        std::uint32_t dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        void* buffer = nullptr;
        std::uint64_t offset = 0;
        std::uint64_t size = VK_WHOLE_SIZE;
    };

    struct VkSamplerCreateInfo
    {
        std::uint32_t sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
        const void* pNext = nullptr;
        std::uint32_t flags = 0;
        std::uint32_t magFilter = VK_FILTER_LINEAR;
        std::uint32_t minFilter = VK_FILTER_LINEAR;
        std::uint32_t mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
        std::uint32_t addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        std::uint32_t addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        std::uint32_t addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        float mipLodBias = 0.0f;
        std::uint32_t anisotropyEnable = 0;
        float maxAnisotropy = 1.0f;
        std::uint32_t compareEnable = 0;
        std::uint32_t compareOp = VK_COMPARE_OP_ALWAYS;
        float minLod = 0.0f;
        float maxLod = 0.0f;
        std::uint32_t borderColor = VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK;
        std::uint32_t unnormalizedCoordinates = 0;
    };

    struct VkShaderModuleCreateInfo
    {
        std::uint32_t sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
        const void* pNext = nullptr;
        std::uint32_t flags = 0;
        std::size_t codeSize = 0;
        const std::uint32_t* pCode = nullptr;
    };

    struct VkDescriptorSetLayoutBinding
    {
        std::uint32_t binding = 0;
        std::uint32_t descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        std::uint32_t descriptorCount = 1;
        std::uint32_t stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
        const void* pImmutableSamplers = nullptr;
    };

    struct VkDescriptorSetLayoutCreateInfo
    {
        std::uint32_t sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
        const void* pNext = nullptr;
        std::uint32_t flags = 0;
        std::uint32_t bindingCount = 0;
        const VkDescriptorSetLayoutBinding* pBindings = nullptr;
    };

    struct VkDescriptorPoolSize { std::uint32_t type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER; std::uint32_t descriptorCount = 1; };

    struct VkDescriptorPoolCreateInfo
    {
        std::uint32_t sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
        const void* pNext = nullptr;
        std::uint32_t flags = 0;
        std::uint32_t maxSets = 1;
        std::uint32_t poolSizeCount = 0;
        const VkDescriptorPoolSize* pPoolSizes = nullptr;
    };

    struct VkDescriptorSetAllocateInfo
    {
        std::uint32_t sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
        const void* pNext = nullptr;
        void* descriptorPool = nullptr;
        std::uint32_t descriptorSetCount = 0;
        void* const* pSetLayouts = nullptr;
    };

    struct VkDescriptorImageInfo
    {
        void* sampler = nullptr;
        void* imageView = nullptr;
        std::uint32_t imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    };

    struct VkWriteDescriptorSet
    {
        std::uint32_t sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        const void* pNext = nullptr;
        void* dstSet = nullptr;
        std::uint32_t dstBinding = 0;
        std::uint32_t dstArrayElement = 0;
        std::uint32_t descriptorCount = 0;
        std::uint32_t descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        const VkDescriptorImageInfo* pImageInfo = nullptr;
        const void* pBufferInfo = nullptr;
        const void* pTexelBufferView = nullptr;
    };

    struct VkPushConstantRange { std::uint32_t stageFlags = 0, offset = 0, size = 0; };

    struct VkPipelineLayoutCreateInfo
    {
        std::uint32_t sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
        const void* pNext = nullptr;
        std::uint32_t flags = 0;
        std::uint32_t setLayoutCount = 0;
        void* const* pSetLayouts = nullptr;
        std::uint32_t pushConstantRangeCount = 0;
        const VkPushConstantRange* pPushConstantRanges = nullptr;
    };

    struct VkPipelineShaderStageCreateInfo
    {
        std::uint32_t sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        const void* pNext = nullptr;
        std::uint32_t flags = 0;
        std::uint32_t stage = 0;
        void* module = nullptr;
        const char* pName = "main";
        const void* pSpecializationInfo = nullptr;
    };

    struct VkPipelineVertexInputStateCreateInfo
    {
        std::uint32_t sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
        const void* pNext = nullptr;
        std::uint32_t flags = 0;
        std::uint32_t vertexBindingDescriptionCount = 0;
        const void* pVertexBindingDescriptions = nullptr;
        std::uint32_t vertexAttributeDescriptionCount = 0;
        const void* pVertexAttributeDescriptions = nullptr;
    };

    struct VkPipelineInputAssemblyStateCreateInfo
    {
        std::uint32_t sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
        const void* pNext = nullptr;
        std::uint32_t flags = 0;
        std::uint32_t topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        std::uint32_t primitiveRestartEnable = 0;
    };

    struct VkViewport { float x = 0, y = 0, width = 0, height = 0, minDepth = 0, maxDepth = 1; };

    struct VkPipelineViewportStateCreateInfo
    {
        std::uint32_t sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
        const void* pNext = nullptr;
        std::uint32_t flags = 0;
        std::uint32_t viewportCount = 0;
        const VkViewport* pViewports = nullptr;
        std::uint32_t scissorCount = 0;
        const VkRect2D* pScissors = nullptr;
    };

    struct VkPipelineRasterizationStateCreateInfo
    {
        std::uint32_t sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
        const void* pNext = nullptr;
        std::uint32_t flags = 0;
        std::uint32_t depthClampEnable = 0;
        std::uint32_t rasterizerDiscardEnable = 0;
        std::uint32_t polygonMode = VK_POLYGON_MODE_FILL;
        std::uint32_t cullMode = VK_CULL_MODE_NONE;
        std::uint32_t frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
        std::uint32_t depthBiasEnable = 0;
        float depthBiasConstantFactor = 0.0f;
        float depthBiasClamp = 0.0f;
        float depthBiasSlopeFactor = 0.0f;
        float lineWidth = 1.0f;
    };

    struct VkPipelineMultisampleStateCreateInfo
    {
        std::uint32_t sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
        const void* pNext = nullptr;
        std::uint32_t flags = 0;
        std::uint32_t rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
        std::uint32_t sampleShadingEnable = 0;
        float minSampleShading = 0.0f;
        const void* pSampleMask = nullptr;
        std::uint32_t alphaToCoverageEnable = 0;
        std::uint32_t alphaToOneEnable = 0;
    };

    struct VkPipelineColorBlendAttachmentState
    {
        std::uint32_t blendEnable = 0;
        std::uint32_t srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
        std::uint32_t dstColorBlendFactor = VK_BLEND_FACTOR_ZERO;
        std::uint32_t colorBlendOp = VK_BLEND_OP_ADD;
        std::uint32_t srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
        std::uint32_t dstAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
        std::uint32_t alphaBlendOp = VK_BLEND_OP_ADD;
        std::uint32_t colorWriteMask = VK_COLOR_COMPONENT_RGBA;
    };

    struct VkPipelineColorBlendStateCreateInfo
    {
        std::uint32_t sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
        const void* pNext = nullptr;
        std::uint32_t flags = 0;
        std::uint32_t logicOpEnable = 0;
        std::uint32_t logicOp = VK_LOGIC_OP_COPY;
        std::uint32_t attachmentCount = 0;
        const VkPipelineColorBlendAttachmentState* pAttachments = nullptr;
        float blendConstants[4] = {};
    };

    struct VkPipelineDynamicStateCreateInfo
    {
        std::uint32_t sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
        const void* pNext = nullptr;
        std::uint32_t flags = 0;
        std::uint32_t dynamicStateCount = 0;
        const std::uint32_t* pDynamicStates = nullptr;
    };

    struct VkGraphicsPipelineCreateInfo
    {
        std::uint32_t sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
        const void* pNext = nullptr;
        std::uint32_t flags = 0;
        std::uint32_t stageCount = 0;
        const VkPipelineShaderStageCreateInfo* pStages = nullptr;
        const VkPipelineVertexInputStateCreateInfo* pVertexInputState = nullptr;
        const VkPipelineInputAssemblyStateCreateInfo* pInputAssemblyState = nullptr;
        const void* pTessellationState = nullptr;
        const VkPipelineViewportStateCreateInfo* pViewportState = nullptr;
        const VkPipelineRasterizationStateCreateInfo* pRasterizationState = nullptr;
        const VkPipelineMultisampleStateCreateInfo* pMultisampleState = nullptr;
        const void* pDepthStencilState = nullptr;
        const VkPipelineColorBlendStateCreateInfo* pColorBlendState = nullptr;
        const VkPipelineDynamicStateCreateInfo* pDynamicState = nullptr;
        void* layout = nullptr;
        void* renderPass = nullptr;
        std::uint32_t subpass = 0;
        void* basePipelineHandle = nullptr;
        std::int32_t basePipelineIndex = -1;
    };

    // ---- render pass / framebuffer / commands (offscreen test and integration-equivalent setup) ----
    struct VkAttachmentDescription
    {
        std::uint32_t flags = 0;
        std::uint32_t format = 0;
        std::uint32_t samples = VK_SAMPLE_COUNT_1_BIT;
        std::uint32_t loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
        std::uint32_t storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        std::uint32_t stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        std::uint32_t stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        std::uint32_t initialLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
        std::uint32_t finalLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
    };

    struct VkAttachmentReference { std::uint32_t attachment = 0; std::uint32_t layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL; };

    struct VkSubpassDescription
    {
        std::uint32_t flags = 0;
        std::uint32_t pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
        std::uint32_t inputAttachmentCount = 0;
        const void* pInputAttachments = nullptr;
        std::uint32_t colorAttachmentCount = 0;
        const VkAttachmentReference* pColorAttachments = nullptr;
        const void* pResolveAttachments = nullptr;
        const void* pDepthStencilAttachment = nullptr;
        std::uint32_t preserveAttachmentCount = 0;
        const std::uint32_t* pPreserveAttachments = nullptr;
    };

    struct VkRenderPassCreateInfo
    {
        std::uint32_t sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
        const void* pNext = nullptr;
        std::uint32_t flags = 0;
        std::uint32_t attachmentCount = 0;
        const VkAttachmentDescription* pAttachments = nullptr;
        std::uint32_t subpassCount = 0;
        const VkSubpassDescription* pSubpasses = nullptr;
        std::uint32_t dependencyCount = 0;
        const void* pDependencies = nullptr;
    };

    struct VkFramebufferCreateInfo
    {
        std::uint32_t sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
        const void* pNext = nullptr;
        std::uint32_t flags = 0;
        void* renderPass = nullptr;
        std::uint32_t attachmentCount = 0;
        void* const* pAttachments = nullptr;
        std::uint32_t width = 0, height = 0, layers = 1;
    };

    struct VkCommandPoolCreateInfo
    {
        std::uint32_t sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
        const void* pNext = nullptr;
        std::uint32_t flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
        std::uint32_t queueFamilyIndex = 0;
    };

    struct VkCommandBufferAllocateInfo
    {
        std::uint32_t sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
        const void* pNext = nullptr;
        void* commandPool = nullptr;
        std::uint32_t level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        std::uint32_t commandBufferCount = 0;
    };

    struct VkCommandBufferBeginInfo
    {
        std::uint32_t sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
        const void* pNext = nullptr;
        std::uint32_t flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        const void* pInheritanceInfo = nullptr;
    };

    union VkClearColorValue { float float32[4]; std::int32_t int32[4]; std::uint32_t uint32[4]; };
    union VkClearValue { VkClearColorValue color; struct { float depth; std::uint32_t stencil; } depthStencil; };

    struct VkRenderPassBeginInfo
    {
        std::uint32_t sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
        const void* pNext = nullptr;
        void* renderPass = nullptr;
        void* framebuffer = nullptr;
        VkRect2D renderArea;
        std::uint32_t clearValueCount = 0;
        const VkClearValue* pClearValues = nullptr;
    };

    struct VkFenceCreateInfo
    {
        std::uint32_t sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
        const void* pNext = nullptr;
        std::uint32_t flags = 0;
    };

    struct VkSubmitInfo
    {
        std::uint32_t sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
        const void* pNext = nullptr;
        std::uint32_t waitSemaphoreCount = 0;
        const void* const* pWaitSemaphores = nullptr;
        const std::uint32_t* pWaitDstStageMask = nullptr;
        std::uint32_t commandBufferCount = 0;
        void* const* pCommandBuffers = nullptr;
        std::uint32_t signalSemaphoreCount = 0;
        const void* const* pSignalSemaphores = nullptr;
    };

    struct VkApplicationInfo
    {
        std::uint32_t sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
        const void* pNext = nullptr;
        const char* pApplicationName = nullptr;
        std::uint32_t applicationVersion = 0;
        const char* pEngineName = nullptr;
        std::uint32_t engineVersion = 0;
        std::uint32_t apiVersion = VK_API_VERSION_1_0;
    };

    struct VkInstanceCreateInfo
    {
        std::uint32_t sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
        const void* pNext = nullptr;
        std::uint32_t flags = 0;
        const VkApplicationInfo* pApplicationInfo = nullptr;
        std::uint32_t enabledLayerCount = 0;
        const char* const* ppEnabledLayerNames = nullptr;
        std::uint32_t enabledExtensionCount = 0;
        const char* const* ppEnabledExtensionNames = nullptr;
    };

    struct VkDeviceQueueCreateInfo
    {
        std::uint32_t sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
        const void* pNext = nullptr;
        std::uint32_t flags = 0;
        std::uint32_t queueFamilyIndex = 0;
        std::uint32_t queueCount = 1;
        const float* pQueuePriorities = nullptr;
    };

    struct VkDeviceCreateInfo
    {
        std::uint32_t sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
        const void* pNext = nullptr;
        std::uint32_t flags = 0;
        std::uint32_t queueCreateInfoCount = 0;
        const VkDeviceQueueCreateInfo* pQueueCreateInfos = nullptr;
        std::uint32_t enabledLayerCount = 0;
        const char* const* ppEnabledLayerNames = nullptr;
        std::uint32_t enabledExtensionCount = 0;
        const char* const* ppEnabledExtensionNames = nullptr;
        const void* pEnabledFeatures = nullptr;
    };

    struct VkQueueFamilyProperties { std::uint32_t queueFlags = 0, queueCount = 0, timestampValidBits = 0; VkExtent3D minImageTransferGranularity; };

    // VkPhysicalDeviceProperties is 824 bytes; only the head is read by name.
    struct VkPhysicalDevicePropertiesHead
    {
        std::uint32_t apiVersion, driverVersion, vendorID, deviceID, deviceType;
        char deviceName[256];
        std::uint8_t pipelineCacheUUID[16];
    };
    constexpr std::size_t kPhysicalDevicePropertiesSize = 824;
    constexpr std::size_t kLimitsOffset = 296;                    // VkPhysicalDeviceLimits inside the properties
    constexpr std::size_t kLimitMaxPushConstantsSizeOffset = kLimitsOffset + 32;
    constexpr std::size_t kLimitMaxImageDimension2DOffset = kLimitsOffset + 4;

    // ======================================================================== entry points

    using PFN_GetDeviceProcAddr = void* (__fastcall*)(void* device, const char* name);
    using PFN_GetInstanceProcAddr = void* (__fastcall*)(void* instance, const char* name);

    // device-level, used by the renderer
    using PFN_CreateBuffer = std::int32_t(__fastcall*)(void* device, const VkBufferCreateInfo* info, const void* allocator, void** buffer);
    using PFN_DestroyBuffer = void(__fastcall*)(void* device, void* buffer, const void* allocator);
    using PFN_CreateImage = std::int32_t(__fastcall*)(void* device, const VkImageCreateInfo* info, const void* allocator, void** image);
    using PFN_DestroyImage = void(__fastcall*)(void* device, void* image, const void* allocator);
    using PFN_CreateImageView = std::int32_t(__fastcall*)(void* device, const VkImageViewCreateInfo* info, const void* allocator, void** view);
    using PFN_DestroyImageView = void(__fastcall*)(void* device, void* view, const void* allocator);
    using PFN_CreateSampler = std::int32_t(__fastcall*)(void* device, const VkSamplerCreateInfo* info, const void* allocator, void** sampler);
    using PFN_DestroySampler = void(__fastcall*)(void* device, void* sampler, const void* allocator);
    using PFN_CreateShaderModule = std::int32_t(__fastcall*)(void* device, const VkShaderModuleCreateInfo* info, const void* allocator, void** module);
    using PFN_DestroyShaderModule = void(__fastcall*)(void* device, void* module, const void* allocator);
    using PFN_CreateDescriptorSetLayout = std::int32_t(__fastcall*)(void* device, const VkDescriptorSetLayoutCreateInfo* info, const void* allocator, void** layout);
    using PFN_DestroyDescriptorSetLayout = void(__fastcall*)(void* device, void* layout, const void* allocator);
    using PFN_CreateDescriptorPool = std::int32_t(__fastcall*)(void* device, const VkDescriptorPoolCreateInfo* info, const void* allocator, void** pool);
    using PFN_DestroyDescriptorPool = void(__fastcall*)(void* device, void* pool, const void* allocator);
    using PFN_CreatePipelineLayout = std::int32_t(__fastcall*)(void* device, const VkPipelineLayoutCreateInfo* info, const void* allocator, void** layout);
    using PFN_DestroyPipelineLayout = void(__fastcall*)(void* device, void* layout, const void* allocator);
    using PFN_CreateGraphicsPipelines = std::int32_t(__fastcall*)(void* device, void* cache, std::uint32_t count, const VkGraphicsPipelineCreateInfo* infos, const void* allocator, void** pipelines);
    using PFN_DestroyPipeline = void(__fastcall*)(void* device, void* pipeline, const void* allocator);
    using PFN_GetBufferMemoryRequirements = void(__fastcall*)(void* device, void* buffer, VkMemoryRequirements* requirements);
    using PFN_GetImageMemoryRequirements = void(__fastcall*)(void* device, void* image, VkMemoryRequirements* requirements);
    using PFN_AllocateMemory = std::int32_t(__fastcall*)(void* device, const VkMemoryAllocateInfo* info, const void* allocator, void** memory);
    using PFN_FreeMemory = void(__fastcall*)(void* device, void* memory, const void* allocator);
    using PFN_BindBufferMemory = std::int32_t(__fastcall*)(void* device, void* buffer, void* memory, std::uint64_t offset);
    using PFN_BindImageMemory = std::int32_t(__fastcall*)(void* device, void* image, void* memory, std::uint64_t offset);
    using PFN_MapMemory = std::int32_t(__fastcall*)(void* device, void* memory, std::uint64_t offset, std::uint64_t size, std::uint32_t flags, void** data);
    using PFN_UnmapMemory = void(__fastcall*)(void* device, void* memory);
    using PFN_FlushMappedMemoryRanges = std::int32_t(__fastcall*)(void* device, std::uint32_t count, const VkMappedMemoryRange* ranges);
    using PFN_InvalidateMappedMemoryRanges = std::int32_t(__fastcall*)(void* device, std::uint32_t count, const VkMappedMemoryRange* ranges);
    using PFN_AllocateDescriptorSets = std::int32_t(__fastcall*)(void* device, const VkDescriptorSetAllocateInfo* info, void** sets);
    using PFN_UpdateDescriptorSets = void(__fastcall*)(void* device, std::uint32_t writeCount, const VkWriteDescriptorSet* writes, std::uint32_t copyCount, const void* copies);
    using PFN_CmdPipelineBarrier = void(__fastcall*)(void* cmd, std::uint32_t srcStage, std::uint32_t dstStage, std::uint32_t dependencyFlags,
        std::uint32_t memoryBarrierCount, const void* memoryBarriers, std::uint32_t bufferBarrierCount, const VkBufferMemoryBarrier* bufferBarriers,
        std::uint32_t imageBarrierCount, const VkImageMemoryBarrier* imageBarriers);
    using PFN_CmdCopyBufferToImage = void(__fastcall*)(void* cmd, void* buffer, void* image, std::uint32_t layout, std::uint32_t regionCount, const VkBufferImageCopy* regions);
    using PFN_CmdBindPipeline = void(__fastcall*)(void* cmd, std::uint32_t bindPoint, void* pipeline);
    using PFN_CmdBindDescriptorSets = void(__fastcall*)(void* cmd, std::uint32_t bindPoint, void* layout, std::uint32_t firstSet, std::uint32_t setCount,
        void* const* sets, std::uint32_t dynamicOffsetCount, const std::uint32_t* dynamicOffsets);
    using PFN_CmdPushConstants = void(__fastcall*)(void* cmd, void* layout, std::uint32_t stageFlags, std::uint32_t offset, std::uint32_t size, const void* values);
    using PFN_CmdDraw = void(__fastcall*)(void* cmd, std::uint32_t vertexCount, std::uint32_t instanceCount, std::uint32_t firstVertex, std::uint32_t firstInstance);
    using PFN_CmdSetViewport = void(__fastcall*)(void* cmd, std::uint32_t first, std::uint32_t count, const VkViewport* viewports);
    using PFN_CmdSetScissor = void(__fastcall*)(void* cmd, std::uint32_t first, std::uint32_t count, const VkRect2D* scissors);

    // instance / device / queue level, offscreen test only
    using PFN_CreateInstance = std::int32_t(__fastcall*)(const VkInstanceCreateInfo* info, const void* allocator, void** instance);
    using PFN_DestroyInstance = void(__fastcall*)(void* instance, const void* allocator);
    using PFN_EnumeratePhysicalDevices = std::int32_t(__fastcall*)(void* instance, std::uint32_t* count, void** devices);
    using PFN_GetPhysicalDeviceProperties = void(__fastcall*)(void* physicalDevice, void* properties);
    using PFN_GetPhysicalDeviceMemoryProperties = void(__fastcall*)(void* physicalDevice, void* properties);
    using PFN_GetPhysicalDeviceQueueFamilyProperties = void(__fastcall*)(void* physicalDevice, std::uint32_t* count, VkQueueFamilyProperties* properties);
    using PFN_CreateDevice = std::int32_t(__fastcall*)(void* physicalDevice, const VkDeviceCreateInfo* info, const void* allocator, void** device);
    using PFN_DestroyDevice = void(__fastcall*)(void* device, const void* allocator);
    using PFN_GetDeviceQueue = void(__fastcall*)(void* device, std::uint32_t family, std::uint32_t index, void** queue);
    using PFN_DeviceWaitIdle = std::int32_t(__fastcall*)(void* device);
    using PFN_CreateRenderPass = std::int32_t(__fastcall*)(void* device, const VkRenderPassCreateInfo* info, const void* allocator, void** renderPass);
    using PFN_DestroyRenderPass = void(__fastcall*)(void* device, void* renderPass, const void* allocator);
    using PFN_CreateFramebuffer = std::int32_t(__fastcall*)(void* device, const VkFramebufferCreateInfo* info, const void* allocator, void** framebuffer);
    using PFN_DestroyFramebuffer = void(__fastcall*)(void* device, void* framebuffer, const void* allocator);
    using PFN_CreateCommandPool = std::int32_t(__fastcall*)(void* device, const VkCommandPoolCreateInfo* info, const void* allocator, void** pool);
    using PFN_DestroyCommandPool = void(__fastcall*)(void* device, void* pool, const void* allocator);
    using PFN_AllocateCommandBuffers = std::int32_t(__fastcall*)(void* device, const VkCommandBufferAllocateInfo* info, void** buffers);
    using PFN_BeginCommandBuffer = std::int32_t(__fastcall*)(void* cmd, const VkCommandBufferBeginInfo* info);
    using PFN_EndCommandBuffer = std::int32_t(__fastcall*)(void* cmd);
    using PFN_ResetCommandBuffer = std::int32_t(__fastcall*)(void* cmd, std::uint32_t flags);
    using PFN_CmdBeginRenderPass = void(__fastcall*)(void* cmd, const VkRenderPassBeginInfo* info, std::uint32_t contents);
    using PFN_CmdEndRenderPass = void(__fastcall*)(void* cmd);
    using PFN_CmdClearColorImage = void(__fastcall*)(void* cmd, void* image, std::uint32_t layout, const VkClearColorValue* color, std::uint32_t rangeCount, const VkImageSubresourceRange* ranges);
    using PFN_CmdCopyImageToBuffer = void(__fastcall*)(void* cmd, void* image, std::uint32_t layout, void* buffer, std::uint32_t regionCount, const VkBufferImageCopy* regions);
    using PFN_CreateFence = std::int32_t(__fastcall*)(void* device, const VkFenceCreateInfo* info, const void* allocator, void** fence);
    using PFN_DestroyFence = void(__fastcall*)(void* device, void* fence, const void* allocator);
    using PFN_ResetFences = std::int32_t(__fastcall*)(void* device, std::uint32_t count, void* const* fences);
    using PFN_WaitForFences = std::int32_t(__fastcall*)(void* device, std::uint32_t count, void* const* fences, std::uint32_t waitAll, std::uint64_t timeout);
    using PFN_QueueSubmit = std::int32_t(__fastcall*)(void* queue, std::uint32_t count, const VkSubmitInfo* submits, void* fence);
}
