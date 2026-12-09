#include "pch.h"
#include "live_markers.h"
#include "rework/exe_image.h"
#include "rework/map_coords.h"
#include "rework/live_fog.h"
#include "rework/live_map_markers.h"
#include "rework/live_waypoint.h"
#include "rework/live_altars.h"
#include "rework/map_layers.h"
#include "rework/cave_detect.h"
#include "rework/cave_map.h"
#include "rework/cave_layout.h"
#include "rework/gpu_minimap.h"
#include "rework/gpu_menu.h"
#include "rework/minimap_shaders_spv.h"
#include "rework/output_color.h"
#include "rework/loot_menu.h"
#include "rework/camera_iterators.h"
#include "rework/local_player_layout.h"

#include <shroudtopia.h>
#include <memory_utils.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <cwchar>
#include <fstream>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace
{
    constexpr std::size_t LOCAL_PLAYER_UI_RENDER_SETUP_STOLEN_SIZE = 13;
    constexpr std::size_t KNOWLEDGE_QUERY_MAPMARKER_VISIBILITY_STOLEN_SIZE = 11;
    constexpr std::size_t KNOWLEDGE_QUERY_MAPMARKER_VISIBILITY_LOOP_STOLEN_SIZE = 5;
    constexpr std::size_t UI_RENDER_SETUP_SOURCE_OFFSET = 0x10;
    constexpr std::size_t UI_RENDER_SETUP_STATE_OFFSET = 0x20;
    constexpr std::size_t WAYPOINT_STATE_PTR_OFFSET = 0x10;
    constexpr std::size_t WAYPOINT_ARRAY_OFFSET = 0x2FD390;
    constexpr std::size_t WAYPOINT_COUNT_OFFSET = 0x2FD398;
    constexpr std::size_t WAYPOINT_ENTRY_STRIDE = 0xF0;
    constexpr std::size_t WAYPOINT_ENTRY_POSITION_OFFSET = 0x30;
    constexpr std::size_t WAYPOINT_ENTRY_ACTIVE_OFFSET = 0x48;
    constexpr std::size_t NEARBY_MARKER_ARRAY_OFFSET = 0x3698;
    constexpr std::size_t NEARBY_MARKER_COUNT_OFFSET = 0x36A0;
    constexpr std::size_t INPUT_MARKER_ARRAY_OFFSET = 0x18;
    constexpr std::size_t INPUT_MARKER_COUNT_OFFSET = 0x28;
    constexpr std::size_t NEARBY_MARKER_ENTRY_STRIDE = 0x28;
    constexpr std::size_t DYNAMIC_MARKER_SCAN_BYTES = 0x90;
    constexpr std::size_t WAYPOINT_MAX_ENTRIES = 1024;
    constexpr std::size_t NEARBY_MARKER_MAX_ENTRIES = 2048;
    constexpr std::size_t VISIBLE_MAP_MARKER_MAX_ENTRIES = 2048;
    constexpr DWORD VISIBLE_MAP_MARKER_STALE_MS = 180000;
    constexpr DWORD VISIBLE_MAP_MARKER_PRUNE_MS = 2000;
    constexpr std::size_t VULKAN_TABLE_QUEUE_SUBMIT_OFFSET = 0xB8;
    constexpr std::size_t VULKAN_TABLE_GET_DEVICE_PROC_ADDR_OFFSET = 0x78;
    constexpr std::size_t VULKAN_TABLE_CREATE_SWAPCHAIN_OFFSET = 0x570;
    constexpr std::size_t VULKAN_TABLE_GET_SWAPCHAIN_IMAGES_OFFSET = 0x580;
    constexpr std::size_t VULKAN_TABLE_ACQUIRE_NEXT_IMAGE_OFFSET = 0x588;
    constexpr std::size_t VULKAN_TABLE_QUEUE_PRESENT_OFFSET = 0x590;
    constexpr std::size_t VULKAN_DEVICE_TABLE_SCAN_LIMIT = 0x900;
    constexpr DWORD WORLD_DATA_STALE_MS = 15000;
    constexpr DWORD SESSION_LOG_POLL_MS = 1000;
    constexpr DWORD SESSION_LOG_TAIL_BYTES = 128 * 1024;
    constexpr DWORD MINIMAP_CONFIG_POLL_MS = 1000;
    constexpr DWORD PLAYER_CAMERA_SCAN_INTERVAL_MS = 350;
    constexpr DWORD RENDER_CAMERA_SCAN_INTERVAL_MS = 1000;
    constexpr std::size_t CLIENT_CAMERA_SIZE = 0x40;
    constexpr std::size_t PLAYER_CAMERA_ROOT_SCAN_BYTES = 0x2600;
    constexpr std::size_t PLAYER_CAMERA_CHILD_SCAN_BYTES = 0x1200;
    constexpr std::size_t PLAYER_CAMERA_POINTER_SCAN_BYTES = 0x180;
    constexpr std::size_t RENDER_CAMERA_ROOT_SCAN_BYTES = 0x1800;
    constexpr std::size_t RENDER_CAMERA_CHILD_SCAN_BYTES = 0x800;
    constexpr std::size_t RENDER_CAMERA_POINTER_SCAN_BYTES = 0x100;
    constexpr int REAL_MAP_MIN_TEXTURE_SIZE = 512;
    constexpr int REAL_MAP_MAX_TEXTURE_SIZE = 2048;
    constexpr float REAL_MAP_WORLD_SIZE = 10240.0f;
    constexpr std::size_t STATIC_POI_ENTRY_SIZE = 16;
    constexpr std::size_t STATIC_POI_MAX_ENTRIES = 4096;
    constexpr std::size_t STATIC_POI_MAX_DRAWN = 96;
    constexpr float MINIMAP_BASE_UNITS_PER_PIXEL = 3.25f;
    constexpr float STATIC_POI_DRAW_RADIUS_FACTOR = 0.78f;
    constexpr int MINIMAP_ICON_MIN_SIZE = 8;
    constexpr int MINIMAP_ICON_MAX_SIZE = 64;
    constexpr std::size_t MINIMAP_ICON_MAX_ENTRIES = 256;
    constexpr int MINIMAP_FRAME_MIN_SIZE = 128;
    constexpr int MINIMAP_FRAME_MAX_SIZE = 1024;
    constexpr std::uint32_t MAP_MARKER_QUEST_IMPORTANT_KIND = 0xA7CADC08u;
    constexpr std::uint32_t MAP_MARKER_QUEST_KIND = 0xC52E92E5u;
    constexpr int MINIMAP_DEFAULT_MAP_SAMPLE_STEP = 2;
    constexpr int MINIMAP_DEFAULT_MAX_DRAWN_POINTS = 64;
    constexpr int MINIMAP_MIN_ZOOM = -3;
    constexpr int MINIMAP_MAX_ZOOM = 7;
    constexpr std::uint32_t WORLD_MAP_FLAME_ALTAR = 0xA447CBA3;
    static_assert(MinimapAltars::kFlameAltarKey == WORLD_MAP_FLAME_ALTAR, "altar zones join the flame-altar markers");
    // The Awakening Chamber flame: the registry gives it the flame altar's icon
    // (docs/minimap-build-27054636.md, section 5). Older versions took it for a ping.
    constexpr std::uint32_t WORLD_MAP_START_FLAME = 0x813080BC;

    constexpr double FIXED_32_32_TO_WORLD = 1.0 / 4294967296.0;

    constexpr std::int32_t VK_SUCCESS = 0;
    constexpr std::int32_t VK_NOT_READY = 1;
    constexpr std::uint32_t VK_STRUCTURE_TYPE_SUBMIT_INFO = 4;
    constexpr std::uint32_t VK_STRUCTURE_TYPE_FENCE_CREATE_INFO = 8;
    constexpr std::uint32_t VK_FENCE_CREATE_SIGNALED_BIT = 0x1;
    constexpr std::uint32_t VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO = 9;
    constexpr std::uint32_t VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO = 15;
    constexpr std::uint32_t VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO = 37;
    constexpr std::uint32_t VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO = 38;
    constexpr std::uint32_t VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO = 39;
    constexpr std::uint32_t VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO = 40;
    constexpr std::uint32_t VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO = 42;
    constexpr std::uint32_t VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO = 43;
    constexpr std::uint32_t VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER = 45;
    constexpr std::uint32_t VK_IMAGE_VIEW_TYPE_2D = 1;
    constexpr std::uint32_t VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO = 5;
    constexpr std::uint32_t VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO = 12;
    constexpr std::uint32_t VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO = 14;
    constexpr std::uint32_t VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO = 16;
    constexpr std::uint32_t VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO = 18;
    constexpr std::uint32_t VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO = 19;
    constexpr std::uint32_t VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO = 20;
    constexpr std::uint32_t VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO = 22;
    constexpr std::uint32_t VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO = 23;
    constexpr std::uint32_t VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO = 24;
    constexpr std::uint32_t VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO = 26;
    constexpr std::uint32_t VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO = 28;
    constexpr std::uint32_t VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO = 30;
    constexpr std::uint32_t VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO = 31;
    constexpr std::uint32_t VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO = 32;
    constexpr std::uint32_t VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO = 33;
    constexpr std::uint32_t VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO = 34;
    constexpr std::uint32_t VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET = 35;
    constexpr std::uint32_t VK_COMPONENT_SWIZZLE_IDENTITY = 0;
    constexpr std::uint32_t VK_FORMAT_R8G8B8A8_UNORM = 37;
    constexpr std::uint32_t VK_IMAGE_ASPECT_COLOR_BIT = 0x1;
    constexpr std::uint32_t VK_IMAGE_TYPE_2D = 1;
    constexpr std::uint32_t VK_IMAGE_TILING_OPTIMAL = 0;
    constexpr std::uint32_t VK_IMAGE_USAGE_TRANSFER_DST_BIT = 0x2;
    constexpr std::uint32_t VK_IMAGE_USAGE_SAMPLED_BIT = 0x4;
    constexpr std::uint32_t VK_BUFFER_USAGE_TRANSFER_SRC_BIT = 0x1;
    constexpr std::uint32_t VK_SAMPLE_COUNT_1_BIT = 0x1;
    constexpr std::uint32_t VK_ATTACHMENT_LOAD_OP_LOAD = 0;
    constexpr std::uint32_t VK_ATTACHMENT_STORE_OP_STORE = 0;
    constexpr std::uint32_t VK_ATTACHMENT_LOAD_OP_DONT_CARE = 2;
    constexpr std::uint32_t VK_ATTACHMENT_STORE_OP_DONT_CARE = 1;
    constexpr std::uint32_t VK_IMAGE_LAYOUT_UNDEFINED = 0;
    constexpr std::uint32_t VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL = 2;
    constexpr std::uint32_t VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL = 5;
    constexpr std::uint32_t VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL = 7;
    constexpr std::uint32_t VK_IMAGE_LAYOUT_PRESENT_SRC_KHR = 1000001002;
    constexpr std::uint32_t VK_PIPELINE_BIND_POINT_GRAPHICS = 0;
    constexpr std::uint32_t VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT = 0x2;
    constexpr std::uint32_t VK_COMMAND_BUFFER_LEVEL_PRIMARY = 0;
    constexpr std::uint32_t VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT = 0x1;
    constexpr std::uint32_t VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT = 0x1;
    constexpr std::uint32_t VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT = 0x80;
    constexpr std::uint32_t VK_PIPELINE_STAGE_TRANSFER_BIT = 0x1000;
    constexpr std::uint32_t VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT = 0x400;
    constexpr std::uint32_t VK_ACCESS_TRANSFER_WRITE_BIT = 0x1000;
    constexpr std::uint32_t VK_ACCESS_SHADER_READ_BIT = 0x20;
    constexpr std::uint32_t VK_SHARING_MODE_EXCLUSIVE = 0;
    constexpr std::uint32_t VK_FILTER_LINEAR = 1;
    constexpr std::uint32_t VK_SAMPLER_MIPMAP_MODE_LINEAR = 1;
    constexpr std::uint32_t VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE = 2;
    constexpr std::uint32_t VK_BORDER_COLOR_INT_OPAQUE_BLACK = 0;
    constexpr std::uint32_t VK_COMPARE_OP_ALWAYS = 7;
    constexpr std::uint32_t VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER = 1;
    constexpr std::uint32_t VK_SHADER_STAGE_VERTEX_BIT = 0x1;
    constexpr std::uint32_t VK_SHADER_STAGE_FRAGMENT_BIT = 0x10;
    constexpr std::uint32_t VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST = 3;
    constexpr std::uint32_t VK_POLYGON_MODE_FILL = 0;
    constexpr std::uint32_t VK_CULL_MODE_NONE = 0;
    constexpr std::uint32_t VK_FRONT_FACE_COUNTER_CLOCKWISE = 0;
    constexpr std::uint32_t VK_COLOR_COMPONENT_R_BIT = 0x1;
    constexpr std::uint32_t VK_COLOR_COMPONENT_G_BIT = 0x2;
    constexpr std::uint32_t VK_COLOR_COMPONENT_B_BIT = 0x4;
    constexpr std::uint32_t VK_COLOR_COMPONENT_A_BIT = 0x8;
    constexpr std::uint32_t VK_BLEND_FACTOR_ZERO = 0;
    constexpr std::uint32_t VK_BLEND_FACTOR_ONE = 1;
    constexpr std::uint32_t VK_BLEND_FACTOR_SRC_ALPHA = 6;
    constexpr std::uint32_t VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA = 7;
    constexpr std::uint32_t VK_BLEND_OP_ADD = 0;
    constexpr std::uint32_t VK_LOGIC_OP_COPY = 3;

    using IterInitFn = void(__fastcall*)(void* ctx, void* buffer, std::uint32_t size);
    using IterNextFn = bool(__fastcall*)(void* ctx, void* buffer, std::uint32_t size);

    struct UiRenderSetupIterationRecord
    {
        void* unknown0 = nullptr;
        void* local30 = nullptr;
        std::uint8_t* source = nullptr;
        void* entity = nullptr;
        std::uint8_t* state = nullptr;
    };
    static_assert(sizeof(UiRenderSetupIterationRecord) == 0x28, "Unexpected local_player_ui_render_setup iteration record size");
    static_assert(offsetof(UiRenderSetupIterationRecord, source) == UI_RENDER_SETUP_SOURCE_OFFSET, "Unexpected UI render source offset");
    static_assert(offsetof(UiRenderSetupIterationRecord, state) == UI_RENDER_SETUP_STATE_OFFSET, "Unexpected UI render state offset");

    struct WaypointsUiIterationRecord
    {
        void* unknown0 = nullptr;
        void* unknown8 = nullptr;
        std::uint8_t* state = nullptr;
        void* lookupContext = nullptr;
        void* pingEvents = nullptr;
        void* pingInputEvents = nullptr;
    };
    static_assert(sizeof(WaypointsUiIterationRecord) == 0x30, "Unexpected player_waypoints_ui iteration record size");
    static_assert(offsetof(WaypointsUiIterationRecord, state) == WAYPOINT_STATE_PTR_OFFSET, "Unexpected state offset");

    struct MapMarkerVisibilityIterationRecord
    {
        void* unknown0 = nullptr;
        std::uint8_t* marker = nullptr;
        std::uint8_t* visibilityState = nullptr;
        void* refCounter = nullptr;
        void* knowledge = nullptr;
        void* entity = nullptr;
    };
    static_assert(sizeof(MapMarkerVisibilityIterationRecord) == 0x30, "Unexpected map marker visibility iteration record size");

    struct CapturedWaypoint
    {
        std::uint64_t raw[8] = {};
        std::uint32_t id = 0;
        std::int64_t x = 0;
        std::int64_t y = 0;
        std::int64_t z = 0;
    };

    struct CapturedWorldMapMarker
    {
        std::int64_t x = 0, y = 0, z = 0;
        std::uint32_t key = 0;
        bool custom = false;
    };

    struct CapturedNearbyMarker
    {
        std::uint64_t raw[5] = {};
        std::int64_t x = 0;
        std::int64_t y = 0;
        std::int64_t z = 0;
        std::uint32_t kind = 0;
        bool hasWorldPosition = false;
    };

    struct CapturedMapMarkerVisibility
    {
        std::uint64_t raw[5] = {};
        uintptr_t markerAddress = 0;
        uintptr_t stateAddress = 0;
        uintptr_t entityAddress = 0;
        std::int64_t x = 0;
        std::int64_t y = 0;
        std::int64_t z = 0;
        std::uint32_t markerId = 0;
        std::uint32_t markerType = 0;
        std::uint32_t kind = 0;
        std::uint8_t visibility = 0;
        DWORD lastUpdateTick = 0;
        bool hasWorldPosition = false;
    };

    struct CapturedPlayerPosition
    {
        std::int64_t x = 0;
        std::int64_t y = 0;
        std::int64_t z = 0;
        uintptr_t source = 0;
        std::uint32_t offset = 0;
        std::uint32_t channel = 0;
        std::uint32_t playerId = 0;   // entity id, only when the record matched LocalPlayerData (never a guess)
        float headingRadians = 0.0f;
        DWORD lastUpdateTick = 0;
        bool hasHeading = false;
        bool valid = false;
    };

    struct VkExtent2D
    {
        std::uint32_t width = 0;
        std::uint32_t height = 0;
    };

    struct VkExtent3D
    {
        std::uint32_t width = 0;
        std::uint32_t height = 0;
        std::uint32_t depth = 1;
    };

    struct VkOffset2D
    {
        std::int32_t x = 0;
        std::int32_t y = 0;
    };

    struct VkOffset3D
    {
        std::int32_t x = 0;
        std::int32_t y = 0;
        std::int32_t z = 0;
    };

    struct VkRect2D
    {
        VkOffset2D offset;
        VkExtent2D extent;
    };

    struct VkSwapchainCreateInfoKHR
    {
        std::uint32_t sType;
        const void* pNext;
        std::uint32_t flags;
        void* surface;
        std::uint32_t minImageCount;
        std::uint32_t imageFormat;
        std::uint32_t imageColorSpace;
        VkExtent2D imageExtent;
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
    static_assert(offsetof(VkSwapchainCreateInfoKHR, imageFormat) == 0x24 && offsetof(VkSwapchainCreateInfoKHR, imageColorSpace) == 0x28 &&
        offsetof(VkSwapchainCreateInfoKHR, imageExtent) == 0x2C && offsetof(VkSwapchainCreateInfoKHR, oldSwapchain) == 0x60 &&
        sizeof(VkSwapchainCreateInfoKHR) == 0x68, "VkSwapchainCreateInfoKHR layout");

    struct VkPresentInfoKHR
    {
        std::uint32_t sType;
        const void* pNext;
        std::uint32_t waitSemaphoreCount;
        const void* const* pWaitSemaphores;
        std::uint32_t swapchainCount;
        const void* const* pSwapchains;
        const std::uint32_t* pImageIndices;
        std::int32_t* pResults;
    };
    static_assert(offsetof(VkPresentInfoKHR, pSwapchains) == 0x28, "Unexpected VkPresentInfoKHR pSwapchains offset");
    static_assert(offsetof(VkPresentInfoKHR, pImageIndices) == 0x30, "Unexpected VkPresentInfoKHR pImageIndices offset");

    struct VkComponentMapping
    {
        std::uint32_t r = VK_COMPONENT_SWIZZLE_IDENTITY;
        std::uint32_t g = VK_COMPONENT_SWIZZLE_IDENTITY;
        std::uint32_t b = VK_COMPONENT_SWIZZLE_IDENTITY;
        std::uint32_t a = VK_COMPONENT_SWIZZLE_IDENTITY;
    };

    struct VkImageSubresourceRange
    {
        std::uint32_t aspectMask = 0;
        std::uint32_t baseMipLevel = 0;
        std::uint32_t levelCount = 0;
        std::uint32_t baseArrayLayer = 0;
        std::uint32_t layerCount = 0;
    };

    struct VkImageSubresourceLayers
    {
        std::uint32_t aspectMask = 0;
        std::uint32_t mipLevel = 0;
        std::uint32_t baseArrayLayer = 0;
        std::uint32_t layerCount = 1;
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

    struct VkAttachmentReference
    {
        std::uint32_t attachment = 0;
        std::uint32_t layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    };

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
        std::uint32_t width = 0;
        std::uint32_t height = 0;
        std::uint32_t layers = 1;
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

    union VkClearColorValue
    {
        float float32[4];
        std::int32_t int32[4];
        std::uint32_t uint32[4];
    };

    union VkClearValue
    {
        VkClearColorValue color;
    };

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

    struct VkClearAttachment
    {
        std::uint32_t aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        std::uint32_t colorAttachment = 0;
        VkClearValue clearValue;
    };

    struct VkClearRect
    {
        VkRect2D rect;
        std::uint32_t baseArrayLayer = 0;
        std::uint32_t layerCount = 1;
    };

    struct VkFenceCreateInfo
    {
        std::uint32_t sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
        const void* pNext = nullptr;
        std::uint32_t flags = 0;
    };

    struct VkSemaphoreCreateInfo
    {
        std::uint32_t sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
        const void* pNext = nullptr;
        std::uint32_t flags = 0;
    };

    struct VkMemoryRequirements
    {
        std::uint64_t size = 0;
        std::uint64_t alignment = 0;
        std::uint32_t memoryTypeBits = 0;
    };

    struct VkMemoryAllocateInfo
    {
        std::uint32_t sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        const void* pNext = nullptr;
        std::uint64_t allocationSize = 0;
        std::uint32_t memoryTypeIndex = 0;
    };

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
        std::uint32_t srcQueueFamilyIndex = 0xFFFFFFFFu;
        std::uint32_t dstQueueFamilyIndex = 0xFFFFFFFFu;
        void* image = nullptr;
        VkImageSubresourceRange subresourceRange;
    };

    struct VkSamplerCreateInfo
    {
        std::uint32_t sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
        const void* pNext = nullptr;
        std::uint32_t flags = 0;
        std::uint32_t magFilter = VK_FILTER_LINEAR;
        std::uint32_t minFilter = VK_FILTER_LINEAR;
        std::uint32_t mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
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
        std::uint32_t borderColor = VK_BORDER_COLOR_INT_OPAQUE_BLACK;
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

    struct VkDescriptorPoolSize
    {
        std::uint32_t type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        std::uint32_t descriptorCount = 1;
    };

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

    struct VkPushConstantRange
    {
        std::uint32_t stageFlags = 0;
        std::uint32_t offset = 0;
        std::uint32_t size = 0;
    };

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

    struct VkViewport
    {
        float x = 0.0f;
        float y = 0.0f;
        float width = 0.0f;
        float height = 0.0f;
        float minDepth = 0.0f;
        float maxDepth = 1.0f;
    };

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
        std::uint32_t colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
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
        const void* pDynamicState = nullptr;
        void* layout = nullptr;
        void* renderPass = nullptr;
        std::uint32_t subpass = 0;
        void* basePipelineHandle = nullptr;
        std::int32_t basePipelineIndex = -1;
    };

    struct VkSubmitInfo
    {
        std::uint32_t sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
        const void* pNext = nullptr;
        std::uint32_t waitSemaphoreCount = 0;
        const void* const* pWaitSemaphores = nullptr;
        const std::uint32_t* pWaitDstStageMask = nullptr;
        std::uint32_t commandBufferCount = 0;
        const void* const* pCommandBuffers = nullptr;
        std::uint32_t signalSemaphoreCount = 0;
        const void* const* pSignalSemaphores = nullptr;
    };

    using QueuePresentFn = std::int32_t(__fastcall*)(void* queue, const void* presentInfo);
    using CreateSwapchainFn = std::int32_t(__fastcall*)(void* device, const VkSwapchainCreateInfoKHR* createInfo, const void* allocator, void** swapchain);
    using GetSwapchainImagesFn = std::int32_t(__fastcall*)(void* device, void* swapchain, std::uint32_t* count, void* images);
    using GetDeviceProcAddrFn = void* (__fastcall*)(void* device, const char* name);
    using CreateImageViewFn = std::int32_t(__fastcall*)(void* device, const VkImageViewCreateInfo* createInfo, const void* allocator, void** imageView);
    using DestroyImageViewFn = void(__fastcall*)(void* device, void* imageView, const void* allocator);
    using CreateRenderPassFn = std::int32_t(__fastcall*)(void* device, const VkRenderPassCreateInfo* createInfo, const void* allocator, void** renderPass);
    using DestroyRenderPassFn = void(__fastcall*)(void* device, void* renderPass, const void* allocator);
    using CreateFramebufferFn = std::int32_t(__fastcall*)(void* device, const VkFramebufferCreateInfo* createInfo, const void* allocator, void** framebuffer);
    using DestroyFramebufferFn = void(__fastcall*)(void* device, void* framebuffer, const void* allocator);
    using CreateCommandPoolFn = std::int32_t(__fastcall*)(void* device, const VkCommandPoolCreateInfo* createInfo, const void* allocator, void** commandPool);
    using DestroyCommandPoolFn = void(__fastcall*)(void* device, void* commandPool, const void* allocator);
    using AllocateCommandBuffersFn = std::int32_t(__fastcall*)(void* device, const VkCommandBufferAllocateInfo* allocateInfo, void** commandBuffers);
    using ResetCommandBufferFn = std::int32_t(__fastcall*)(void* commandBuffer, std::uint32_t flags);
    using BeginCommandBufferFn = std::int32_t(__fastcall*)(void* commandBuffer, const VkCommandBufferBeginInfo* beginInfo);
    using EndCommandBufferFn = std::int32_t(__fastcall*)(void* commandBuffer);
    using CmdBeginRenderPassFn = void(__fastcall*)(void* commandBuffer, const VkRenderPassBeginInfo* beginInfo, std::uint32_t contents);
    using CmdEndRenderPassFn = void(__fastcall*)(void* commandBuffer);
    using CmdClearAttachmentsFn = void(__fastcall*)(void* commandBuffer, std::uint32_t attachmentCount, const VkClearAttachment* attachments, std::uint32_t rectCount, const VkClearRect* rects);
    using CreateBufferFn = std::int32_t(__fastcall*)(void* device, const VkBufferCreateInfo* createInfo, const void* allocator, void** buffer);
    using DestroyBufferFn = void(__fastcall*)(void* device, void* buffer, const void* allocator);
    using GetBufferMemoryRequirementsFn = void(__fastcall*)(void* device, void* buffer, VkMemoryRequirements* memoryRequirements);
    using CreateImageFn = std::int32_t(__fastcall*)(void* device, const VkImageCreateInfo* createInfo, const void* allocator, void** image);
    using DestroyImageFn = void(__fastcall*)(void* device, void* image, const void* allocator);
    using GetImageMemoryRequirementsFn = void(__fastcall*)(void* device, void* image, VkMemoryRequirements* memoryRequirements);
    using AllocateMemoryFn = std::int32_t(__fastcall*)(void* device, const VkMemoryAllocateInfo* allocateInfo, const void* allocator, void** memory);
    using FreeMemoryFn = void(__fastcall*)(void* device, void* memory, const void* allocator);
    using BindBufferMemoryFn = std::int32_t(__fastcall*)(void* device, void* buffer, void* memory, std::uint64_t memoryOffset);
    using BindImageMemoryFn = std::int32_t(__fastcall*)(void* device, void* image, void* memory, std::uint64_t memoryOffset);
    using MapMemoryFn = std::int32_t(__fastcall*)(void* device, void* memory, std::uint64_t offset, std::uint64_t size, std::uint32_t flags, void** data);
    using UnmapMemoryFn = void(__fastcall*)(void* device, void* memory);
    using CreateSamplerFn = std::int32_t(__fastcall*)(void* device, const VkSamplerCreateInfo* createInfo, const void* allocator, void** sampler);
    using DestroySamplerFn = void(__fastcall*)(void* device, void* sampler, const void* allocator);
    using CreateShaderModuleFn = std::int32_t(__fastcall*)(void* device, const VkShaderModuleCreateInfo* createInfo, const void* allocator, void** shaderModule);
    using DestroyShaderModuleFn = void(__fastcall*)(void* device, void* shaderModule, const void* allocator);
    using CreateDescriptorSetLayoutFn = std::int32_t(__fastcall*)(void* device, const VkDescriptorSetLayoutCreateInfo* createInfo, const void* allocator, void** setLayout);
    using DestroyDescriptorSetLayoutFn = void(__fastcall*)(void* device, void* setLayout, const void* allocator);
    using CreateDescriptorPoolFn = std::int32_t(__fastcall*)(void* device, const VkDescriptorPoolCreateInfo* createInfo, const void* allocator, void** descriptorPool);
    using DestroyDescriptorPoolFn = void(__fastcall*)(void* device, void* descriptorPool, const void* allocator);
    using AllocateDescriptorSetsFn = std::int32_t(__fastcall*)(void* device, const VkDescriptorSetAllocateInfo* allocateInfo, void** descriptorSets);
    using UpdateDescriptorSetsFn = void(__fastcall*)(void* device, std::uint32_t descriptorWriteCount, const VkWriteDescriptorSet* descriptorWrites, std::uint32_t descriptorCopyCount, const void* descriptorCopies);
    using CreatePipelineLayoutFn = std::int32_t(__fastcall*)(void* device, const VkPipelineLayoutCreateInfo* createInfo, const void* allocator, void** pipelineLayout);
    using DestroyPipelineLayoutFn = void(__fastcall*)(void* device, void* pipelineLayout, const void* allocator);
    using CreateGraphicsPipelinesFn = std::int32_t(__fastcall*)(void* device, void* pipelineCache, std::uint32_t createInfoCount, const VkGraphicsPipelineCreateInfo* createInfos, const void* allocator, void** pipelines);
    using DestroyPipelineFn = void(__fastcall*)(void* device, void* pipeline, const void* allocator);
    using CmdPipelineBarrierFn = void(__fastcall*)(void* commandBuffer, std::uint32_t srcStageMask, std::uint32_t dstStageMask, std::uint32_t dependencyFlags, std::uint32_t memoryBarrierCount, const void* memoryBarriers, std::uint32_t bufferMemoryBarrierCount, const void* bufferMemoryBarriers, std::uint32_t imageMemoryBarrierCount, const VkImageMemoryBarrier* imageMemoryBarriers);
    using CmdCopyBufferToImageFn = void(__fastcall*)(void* commandBuffer, void* srcBuffer, void* dstImage, std::uint32_t dstImageLayout, std::uint32_t regionCount, const VkBufferImageCopy* regions);
    using CmdBindPipelineFn = void(__fastcall*)(void* commandBuffer, std::uint32_t pipelineBindPoint, void* pipeline);
    using CmdBindDescriptorSetsFn = void(__fastcall*)(void* commandBuffer, std::uint32_t pipelineBindPoint, void* layout, std::uint32_t firstSet, std::uint32_t descriptorSetCount, void* const* descriptorSets, std::uint32_t dynamicOffsetCount, const std::uint32_t* dynamicOffsets);
    using CmdPushConstantsFn = void(__fastcall*)(void* commandBuffer, void* layout, std::uint32_t stageFlags, std::uint32_t offset, std::uint32_t size, const void* values);
    using CmdDrawFn = void(__fastcall*)(void* commandBuffer, std::uint32_t vertexCount, std::uint32_t instanceCount, std::uint32_t firstVertex, std::uint32_t firstInstance);
    using CreateSemaphoreFn = std::int32_t(__fastcall*)(void* device, const VkSemaphoreCreateInfo* createInfo, const void* allocator, void** semaphore);
    using DestroySemaphoreFn = void(__fastcall*)(void* device, void* semaphore, const void* allocator);
    using CreateFenceFn = std::int32_t(__fastcall*)(void* device, const VkFenceCreateInfo* createInfo, const void* allocator, void** fence);
    using DestroyFenceFn = void(__fastcall*)(void* device, void* fence, const void* allocator);
    using GetFenceStatusFn = std::int32_t(__fastcall*)(void* device, void* fence);
    using ResetFencesFn = std::int32_t(__fastcall*)(void* device, std::uint32_t fenceCount, void* const* fences);
    using QueueSubmitFn = std::int32_t(__fastcall*)(void* queue, std::uint32_t submitCount, const VkSubmitInfo* submits, void* fence);
    using DeviceWaitIdleFn = std::int32_t(__fastcall*)(void* device);
    using WaitForFencesFn = std::int32_t(__fastcall*)(void* device, std::uint32_t fenceCount, void* const* fences, std::uint32_t waitAll, std::uint64_t timeout);

    struct UiRenderSnapshot
    {
        uintptr_t source = 0;
        uintptr_t state = 0;
        std::int32_t sourceWidth = 0;
        std::int32_t sourceHeight = 0;
        std::int32_t stateWidth = 0;
        std::int32_t stateHeight = 0;
    };

    struct SwapchainRuntimeInfo
    {
        uintptr_t handle = 0;
        uintptr_t device = 0;
        std::uint64_t generation = 0;
        bool createInfoKnown = false;               // format, color space and size are from vkCreateSwapchainKHR
        std::uint32_t format = 0;
        std::uint32_t colorSpace = 0;
        std::uint32_t width = 0;
        std::uint32_t height = 0;
        std::uint32_t minImageCount = 0;
        std::uint32_t imageCount = 0;
        std::vector<uintptr_t> images;
    };

    struct VulkanRendererFns
    {
        GetSwapchainImagesFn getSwapchainImages = nullptr;
        CreateImageViewFn createImageView = nullptr;
        DestroyImageViewFn destroyImageView = nullptr;
        CreateRenderPassFn createRenderPass = nullptr;
        DestroyRenderPassFn destroyRenderPass = nullptr;
        CreateFramebufferFn createFramebuffer = nullptr;
        DestroyFramebufferFn destroyFramebuffer = nullptr;
        CreateCommandPoolFn createCommandPool = nullptr;
        DestroyCommandPoolFn destroyCommandPool = nullptr;
        AllocateCommandBuffersFn allocateCommandBuffers = nullptr;
        ResetCommandBufferFn resetCommandBuffer = nullptr;
        BeginCommandBufferFn beginCommandBuffer = nullptr;
        EndCommandBufferFn endCommandBuffer = nullptr;
        CmdBeginRenderPassFn cmdBeginRenderPass = nullptr;
        CmdEndRenderPassFn cmdEndRenderPass = nullptr;
        CmdClearAttachmentsFn cmdClearAttachments = nullptr;
        CreateBufferFn createBuffer = nullptr;
        DestroyBufferFn destroyBuffer = nullptr;
        GetBufferMemoryRequirementsFn getBufferMemoryRequirements = nullptr;
        CreateImageFn createImage = nullptr;
        DestroyImageFn destroyImage = nullptr;
        GetImageMemoryRequirementsFn getImageMemoryRequirements = nullptr;
        AllocateMemoryFn allocateMemory = nullptr;
        FreeMemoryFn freeMemory = nullptr;
        BindBufferMemoryFn bindBufferMemory = nullptr;
        BindImageMemoryFn bindImageMemory = nullptr;
        MapMemoryFn mapMemory = nullptr;
        UnmapMemoryFn unmapMemory = nullptr;
        CreateSamplerFn createSampler = nullptr;
        DestroySamplerFn destroySampler = nullptr;
        CreateShaderModuleFn createShaderModule = nullptr;
        DestroyShaderModuleFn destroyShaderModule = nullptr;
        CreateDescriptorSetLayoutFn createDescriptorSetLayout = nullptr;
        DestroyDescriptorSetLayoutFn destroyDescriptorSetLayout = nullptr;
        CreateDescriptorPoolFn createDescriptorPool = nullptr;
        DestroyDescriptorPoolFn destroyDescriptorPool = nullptr;
        AllocateDescriptorSetsFn allocateDescriptorSets = nullptr;
        UpdateDescriptorSetsFn updateDescriptorSets = nullptr;
        CreatePipelineLayoutFn createPipelineLayout = nullptr;
        DestroyPipelineLayoutFn destroyPipelineLayout = nullptr;
        CreateGraphicsPipelinesFn createGraphicsPipelines = nullptr;
        DestroyPipelineFn destroyPipeline = nullptr;
        CmdPipelineBarrierFn cmdPipelineBarrier = nullptr;
        CmdCopyBufferToImageFn cmdCopyBufferToImage = nullptr;
        CmdBindPipelineFn cmdBindPipeline = nullptr;
        CmdBindDescriptorSetsFn cmdBindDescriptorSets = nullptr;
        CmdPushConstantsFn cmdPushConstants = nullptr;
        CmdDrawFn cmdDraw = nullptr;
        CreateSemaphoreFn createSemaphore = nullptr;
        DestroySemaphoreFn destroySemaphore = nullptr;
        CreateFenceFn createFence = nullptr;
        DestroyFenceFn destroyFence = nullptr;
        GetFenceStatusFn getFenceStatus = nullptr;
        ResetFencesFn resetFences = nullptr;
        QueueSubmitFn queueSubmit = nullptr;
        DeviceWaitIdleFn deviceWaitIdle = nullptr;
        WaitForFencesFn waitForFences = nullptr;    // optional: only map_style changes need it

        bool Ready() const
        {
            return getSwapchainImages != nullptr &&
                createImageView != nullptr &&
                destroyImageView != nullptr &&
                createRenderPass != nullptr &&
                destroyRenderPass != nullptr &&
                createFramebuffer != nullptr &&
                destroyFramebuffer != nullptr &&
                createCommandPool != nullptr &&
                destroyCommandPool != nullptr &&
                allocateCommandBuffers != nullptr &&
                resetCommandBuffer != nullptr &&
                beginCommandBuffer != nullptr &&
                endCommandBuffer != nullptr &&
                cmdBeginRenderPass != nullptr &&
                cmdEndRenderPass != nullptr &&
                cmdClearAttachments != nullptr &&
                createSemaphore != nullptr &&
                destroySemaphore != nullptr &&
                createFence != nullptr &&
                destroyFence != nullptr &&
                getFenceStatus != nullptr &&
                resetFences != nullptr &&
                queueSubmit != nullptr &&
                deviceWaitIdle != nullptr;
        }

        bool TextureReady() const
        {
            return createBuffer != nullptr &&
                destroyBuffer != nullptr &&
                getBufferMemoryRequirements != nullptr &&
                createImage != nullptr &&
                destroyImage != nullptr &&
                getImageMemoryRequirements != nullptr &&
                allocateMemory != nullptr &&
                freeMemory != nullptr &&
                bindBufferMemory != nullptr &&
                bindImageMemory != nullptr &&
                mapMemory != nullptr &&
                unmapMemory != nullptr &&
                createSampler != nullptr &&
                destroySampler != nullptr &&
                createShaderModule != nullptr &&
                destroyShaderModule != nullptr &&
                createDescriptorSetLayout != nullptr &&
                destroyDescriptorSetLayout != nullptr &&
                createDescriptorPool != nullptr &&
                destroyDescriptorPool != nullptr &&
                allocateDescriptorSets != nullptr &&
                updateDescriptorSets != nullptr &&
                createPipelineLayout != nullptr &&
                destroyPipelineLayout != nullptr &&
                createGraphicsPipelines != nullptr &&
                destroyPipeline != nullptr &&
                cmdPipelineBarrier != nullptr &&
                cmdCopyBufferToImage != nullptr &&
                cmdBindPipeline != nullptr &&
                cmdBindDescriptorSets != nullptr &&
                cmdPushConstants != nullptr &&
                cmdDraw != nullptr;
        }
    };

    // Frame slots: each has its own command buffer, fence and staging memory, separate from the
    // swapchain images (framebuffers and present semaphores stay per image). Two more slots
    // than images keep an overlay submission that finishes late from costing the next frame on
    // its image. The slots are used strictly in turn, so the next one always holds the oldest
    // submission: one fence query decides. If that is still pending, the frame is skipped, so
    // at most this many submissions are ever queued.
    constexpr std::uint32_t MIN_FRAME_SLOTS = 4;
    constexpr std::uint32_t MAX_FRAME_SLOTS = 16;             // limit of the GPU modules (kMaxSwapchainImages)

    std::uint32_t FrameSlotCount(std::size_t imageCount)
    {
        const std::size_t wanted = imageCount + 2;
        return wanted < MIN_FRAME_SLOTS ? MIN_FRAME_SLOTS :
            wanted > MAX_FRAME_SLOTS ? MAX_FRAME_SLOTS : static_cast<std::uint32_t>(wanted);
    }

    std::uint32_t NextFrameSlot(std::uint32_t slot, std::size_t slotCount)
    {
        return slotCount == 0 || slot + 1 >= slotCount ? 0u : slot + 1;
    }

    struct VulkanMinimapRenderer
    {
        bool ready = false;
        bool submissionFailed = false;
        bool frameSubmitted = false;                // a command buffer of this renderer reached the queue
        uintptr_t device = 0;
        uintptr_t swapchain = 0;
        std::uint64_t swapchainGeneration = 0;
        float mapHeading = 0.0f;
        double mapHeadingMs = 0.0;                  // MonotonicMs of the last smoothing step
        std::uint64_t mapHeadingSession = 0;
        bool mapHeadingValid = false;
        std::uint32_t format = 0;
        std::uint32_t colorSpace = 0;
        MinimapColor::Output output = MinimapColor::Output::Off;
        float hdrWhite = static_cast<float>(MinimapColor::kHdrWhiteDefault);   // hdr_white_nits, read once per recorded frame
        std::unique_ptr<MinimapColor::Hdr10ColorCache> hdrColors;              // classic clear colours, Hdr10 only
        std::uint32_t width = 0;
        std::uint32_t height = 0;
        std::uint32_t queueFamilyIndex = 0;
        std::vector<uintptr_t> images;
        std::vector<uintptr_t> imageViews;
        std::vector<uintptr_t> framebuffers;
        std::vector<uintptr_t> renderCompleteSemaphores;      // per image, like imageViews and framebuffers
        std::vector<uintptr_t> commandBuffers;                // per frame slot
        std::vector<uintptr_t> submissionFences;              // per frame slot
        std::uint32_t nextFrameSlot = 0;                      // holds the oldest submission
        uintptr_t renderPass = 0;
        uintptr_t commandPool = 0;
        uintptr_t frameTextureImage = 0;
        uintptr_t frameTextureMemory = 0;
        uintptr_t frameTextureImageView = 0;
        uintptr_t frameSampler = 0;
        uintptr_t frameStagingBuffer = 0;
        uintptr_t frameStagingMemory = 0;
        uintptr_t frameDescriptorSetLayout = 0;
        uintptr_t frameDescriptorPool = 0;
        uintptr_t frameDescriptorSet = 0;
        uintptr_t framePipelineLayout = 0;
        uintptr_t framePipeline = 0;
        std::uint32_t frameTextureWidth = 0;
        std::uint32_t frameTextureHeight = 0;
        bool frameTextureUploadPending = false;
        bool frameTextureReady = false;
        // Pergament GPU path (rework/gpu_minimap.h). The classic widget below stays the
        // fallback in the same render pass whenever this path is unavailable or fails.
        std::unique_ptr<MinimapGpu::Renderer> pergament;
        bool pergamentReady = false;
        bool mapStylePergament = true;              // map_style at build time; a change rebuilds
        double createdMs = 0.0;                     // MonotonicMs when the renderer was built
        std::vector<std::uint8_t> fogScratch;
        std::uint64_t fogVersion = 0;               // 0 = nothing uploaded; the fog module starts at 1
        std::vector<MinimapGpu::MarkerInput> markerScratch;
        std::vector<MinimapGpu::AltarZoneInput> altarScratch;
        // Cave view (docs/cave-map.md 3.5): fixed size, no allocation per frame.
        std::uint64_t caveVersion = 0;              // raster copied into this renderer (0 = none)
        float caveWestX = 0.0f, caveNorthZ = 0.0f;  // window of that raster
        MinimapCaveMap::PresentFrame cavePresent;   // the last present copy (reused on contention)
        std::array<MinimapGpu::CaveSprite, MinimapGpu::kMaxCaveSprites> caveSprites{};
        // Loot menu (docs/loot-menu.md 4.4): created on the first frame that draws the menu,
        // so a session that never opens it allocates nothing. Independent of map_style and of
        // the Pergament renderer; a failure leaves the minimap untouched.
        std::unique_ptr<MinimapGpu::MenuRenderer> menu;
        bool menuReady = false;
        bool menuFailed = false;                    // create/record failed; no retry until a rebuild
        LootMenu::MenuFrame menuFrame;              // fixed size, reused every frame (no allocation)
        VulkanRendererFns fns;
    };

    struct RealMapTexture
    {
        bool attempted = false;
        bool loaded = false;
        int width = 0;
        int height = 0;
        std::string path;
        std::vector<std::uint8_t> rgba;
    };

    struct StaticPoi
    {
        float x = 0.0f;
        float y = 0.0f;
        float z = 0.0f;
        std::uint32_t kind = 0;
    };

    struct StaticPoiCatalog
    {
        bool attempted = false;
        bool loaded = false;
        std::string path;
        std::vector<StaticPoi> pois;
    };

    struct MinimapIcon
    {
        std::uint32_t key = 0;
        std::uint32_t width = 0;
        std::uint32_t height = 0;
        std::vector<std::uint8_t> rgba;
        std::vector<std::uint8_t> glyph;
    };

    struct MinimapIconAtlas
    {
        bool attempted = false;
        bool loaded = false;
        std::string path;
        std::vector<MinimapIcon> icons;
    };

    struct MinimapFrameRun
    {
        std::uint16_t x = 0;
        std::uint16_t y = 0;
        std::uint16_t width = 0;
    };

    struct MinimapFrameColorGroup
    {
        std::uint8_t red = 0;
        std::uint8_t green = 0;
        std::uint8_t blue = 0;
        std::vector<MinimapFrameRun> runs;
    };

    struct MinimapFrameAsset
    {
        bool attempted = false;
        bool loaded = false;
        int width = 0;
        int height = 0;
        std::string path;
        std::vector<std::uint8_t> rgba;
        std::vector<MinimapFrameColorGroup> groups;
    };

    ModMetaData g_metaData = {
        "minimap_mod",
        "Minimap Plus: in-game minimap with live markers and cave map for Enshrouded.",
        "1.0.0",
        "elxokker, Nick Herks, yourShika",
        "0.0.3",
        true,
        false
    };

    ModContext* g_modContext = nullptr;
    uintptr_t g_exeBase = 0;
    std::size_t g_exeImageSize = 0;
    IterInitFn g_iterInit = nullptr;
    IterNextFn g_iterNext = nullptr;
    // Job frame offset of the iterated entity ids, decoded from the camera system
    // (local_player_layout.h). 0 = unknown: no sample is ever verified.
    std::uint32_t g_cameraEntityList = 0;
    bool g_directCameraTrackingSupported = false;
    Mem::Detour* g_playerCameraTransformHook = nullptr;
    std::array<std::uint8_t, 18> g_playerCameraTransformExpected = {
        0x40, 0x55, 0x57, 0x48, 0x8D, 0xAC, 0x24, 0xD8, 0xFE, 0xFF, 0xFF,
        0x48, 0x81, 0xEC, 0x28, 0x02, 0x00, 0x00
    };
    Mem::Detour* g_localPlayerUiRenderSetupHook = nullptr;
    Mem::Detour* g_mapMarkerVisibilityHook = nullptr;

    std::mutex g_waypointMutex;
    std::vector<CapturedWaypoint> g_waypoints;
    std::mutex g_nearbyMarkerMutex;
    std::vector<CapturedNearbyMarker> g_nearbyMarkers;
    std::mutex g_visibleMapMarkerMutex;
    std::vector<CapturedMapMarkerVisibility> g_visibleMapMarkers;
    std::mutex g_playerPositionMutex;
    CapturedPlayerPosition g_playerPosition;
    std::mutex g_liveMarkerMutex;
    std::vector<MinimapLive::Marker> g_remotePlayers;
    std::vector<MinimapLive::Marker> g_pings;
    std::atomic<DWORD> g_lastWaypointTick{ 0 };
    // Remote players, pings and the old waypoint feed: no layout is known for current clients, so
    // nothing sets this and their handlers are not installed (only tests use them).
    bool g_liveMarkerLayoutSupported = false;
    Mem::Detour* g_clearMapMarkersHook = nullptr;
    // True while clear_map_markers_for_ui is hooked and at least one list (the death list)
    // decoded; the snapshot itself lives in MinimapMarkers (rework/live_map_markers.h).
    std::atomic<bool> g_worldMapLayoutSupported{ false };
    std::atomic<bool> g_deathMarkerLayoutSupported{ false };
    Mem::Detour* g_fogRevealHook = nullptr;
    // The fog system's dungeon gate, decoded at Load (MinimapFog::DecodeRevealGate); rva 0 = missing.
    MinimapFog::RevealGate g_fogGate;
    std::atomic<bool> g_pergamentFailureLogged{ false };
    // A C++ or structured exception on the present path; the frame is presented unchanged.
    std::atomic<bool> g_presentExceptionLogged{ false };
    std::atomic<bool> g_minimapPresentDisabled{ false };
    std::atomic<std::uint64_t> g_worldSessionGeneration{ 0 };
    DWORD g_lastRemoteCaptureTick = 0;
    using GetEcsWorldFn = uintptr_t(__fastcall*)(uintptr_t descriptor);
    using LookupComponentFn = uintptr_t*(__fastcall*)(uintptr_t* result, uintptr_t world, uintptr_t lookup, std::uint32_t entity);
    GetEcsWorldFn g_getEcsWorld = nullptr;
    LookupComponentFn g_lookupComponent = nullptr;
    std::atomic<uintptr_t> g_playerCameraAddress{ 0 };
    DWORD g_lastPlayerCameraScanTick = 0;
    DWORD g_lastSummaryTick = 0;
    DWORD g_lastNearbySummaryTick = 0;
    DWORD g_lastVisibleMapMarkerSummaryTick = 0;
    DWORD g_lastVisibleMapMarkerPruneTick = 0;
    DWORD g_lastVisibleMapMarkerFaultTick = 0;
    DWORD g_lastPlayerPositionSummaryTick = 0;
    DWORD g_lastRenderFrameSummaryTick = 0;
    DWORD g_lastUiRenderSummaryTick = 0;
    DWORD g_lastVulkanSummaryTick = 0;
    DWORD g_lastVulkanHookSummaryTick = 0;
    DWORD g_lastVulkanPresentHookTick = 0;
    DWORD g_lastVulkanPresentInfoTick = 0;
    DWORD g_lastVulkanSwapchainHookTick = 0;
    DWORD g_lastVulkanSwapchainImagesHookTick = 0;
    DWORD g_lastVulkanScanTick = 0;
    DWORD g_lastVulkanFunctionScanTick = 0;
    DWORD g_lastVulkanRendererLogTick = 0;
    int g_vulkanScanAttempts = 0;
    bool g_vulkanFunctionOffsetsLogged = false;
    std::atomic<uintptr_t> g_vulkanDeviceTable{ 0 };
    std::atomic<uintptr_t> g_patchedVulkanDeviceTable{ 0 };
    std::atomic<uintptr_t> g_originalQueuePresent{ 0 };
    std::atomic<uintptr_t> g_originalCreateSwapchain{ 0 };
    std::atomic<uintptr_t> g_originalGetSwapchainImages{ 0 };
    std::atomic<uintptr_t> g_lastRenderContext{ 0 };
    std::atomic<uintptr_t> g_lastVulkanDevice{ 0 };
    std::atomic<uintptr_t> g_lastGraphicsContext{ 0 };
    std::atomic<uintptr_t> g_lastSwapchainState{ 0 };
    std::atomic<std::uint32_t> g_lastVulkanQueueFamilyIndex{ 0 };
    std::atomic<int> g_visibleMapMarkerFaults{ 0 };
    std::atomic<bool> g_visibleMapMarkerCaptureDisabled{ false };
    std::mutex g_vulkanHookMutex;
    std::mutex g_vulkanFunctionScanMutex;
    std::mutex g_swapchainMutex;
    std::mutex g_rendererMutex;
    // Memory properties of the physical device behind g_layerMemoryDevice, forwarded by
    // minimap_layer.dll (EmbervaleMinimap_OnDevice). Absent with an older layer.
    std::mutex g_layerMemoryMutex;
    uintptr_t g_layerMemoryDevice = 0;
    MinimapVk::VkPhysicalDeviceMemoryProperties g_layerMemoryProperties{};
    std::vector<SwapchainRuntimeInfo> g_swapchains;
    std::uint64_t g_swapchainGeneration = 0; // Protected by g_swapchainMutex.
    VulkanMinimapRenderer g_renderer;
    // The swapchain creation last logged as unsupported (under g_rendererMutex).
    uintptr_t g_unsupportedOutputSwapchain = 0;
    std::uint64_t g_unsupportedOutputGeneration = 0;
    std::mutex g_realMapMutex;
    RealMapTexture g_realMap;
    std::mutex g_staticPoiMutex;
    StaticPoiCatalog g_staticPois;
    std::mutex g_mapLayersMutex;
    MinimapLayers::ShroudLayer g_shroudLayer;
    MinimapLayers::HeightLayer g_heightLayer;
    bool g_mapLayersAttempted = false;
    std::string g_heightLayerStatus = "not loaded";       // "ok" or why not (under g_mapLayersMutex)
    std::mutex g_minimapIconMutex;
    MinimapIconAtlas g_minimapIcons;
    std::mutex g_minimapFrameMutex;
    MinimapFrameAsset g_minimapFrame;
    std::mutex g_playerArrowMutex;
    RealMapTexture g_playerArrow;
    std::atomic<bool> g_worldSessionReady{ false };
    std::atomic<bool> g_gameSessionOnline{ false };
    std::atomic<DWORD> g_lastWorldDataTick{ 0 };
    std::atomic<int> g_minimapZoomStep{ 0 };
    std::atomic<bool> g_minimapVisible{ true };
    // Set while Shroudtopia has the mod activated; the Vulkan layer bridge only draws then.
    std::atomic<bool> g_modActivated{ false };
    std::atomic<bool> g_layerBridgeLogged{ false };
    // debug_force_frame: draw the widget without a player position to verify rendering.
    std::atomic<bool> g_debugForceFrame{ false };
    std::atomic<int> g_minimapToggleKey{ VK_F10 };
    // Loot menu (docs/loot-menu.md 4.1): open key from mods.minimap_mod.loot_menu_key. The
    // config poll stores it; Mod::Update hands it to LootMenu (loader thread).
    std::atomic<UINT> g_lootMenuKey{ VK_F9 };
    // FNV-1a of the last loot_menu_key text, so a rejected value is logged once. Atomic because
    // the config poll runs on both the present and the loader thread.
    std::atomic<std::uint32_t> g_lootMenuKeyRawHash{ 0 };
    bool g_lootMenuInitialized = false;             // loader thread only
    // Set when the menu renderer cannot draw; the present thread then keeps the menu closed
    // (no invisible menu swallowing keys). Cleared when the renderer is rebuilt.
    std::atomic<bool> g_lootMenuRendererFailed{ false };
    DWORD g_lootMenuLastPublishTick = 0;            // present thread only
    bool g_lootMenuLastUi = false;                  // present thread only
    DWORD g_lootMenuOpenedTick = 0;                 // present thread only
    DWORD g_lootMenuLastDrawTick = 0;               // present thread only (set under g_rendererMutex)
    std::atomic<bool> g_renderCameraFallbackEnabled{ true };
    std::atomic<bool> g_debugLoggingEnabled{ false };
    std::atomic<bool> g_showOtherPlayers{ true };
    std::atomic<bool> g_showPings{ true };
    std::atomic<bool> g_showWaypoints{ true };
    std::atomic<int> g_minimapMapSampleStep{ MINIMAP_DEFAULT_MAP_SAMPLE_STEP };
    std::atomic<int> g_minimapMapLight{ 55 };
    std::atomic<int> g_headingSmoothingMs{ 55 };
    std::atomic<bool> g_worldMapIconStyle{ false };
    std::atomic<bool> g_showWorldMarkers{ true };
    std::atomic<bool> g_showDeathMarkers{ true };
    std::atomic<int> g_minimapMaxDrawnPoints{ MINIMAP_DEFAULT_MAX_DRAWN_POINTS };
    // Pergament options (docs/pergament-rework.md, section 9.2).
    std::atomic<bool> g_mapStylePergament{ true };
    std::atomic<int> g_flameLevel{ 0 };
    std::atomic<bool> g_allowStaticPoiFallback{ false };
    std::atomic<bool> g_showHintMarkers{ true };
    std::atomic<bool> g_animateFog{ true };
    std::atomic<int> g_minimapSizePercent{ 100 };
    std::atomic<int> g_hdrWhiteNits{ MinimapColor::kHdrWhiteDefault };
    std::atomic<bool> g_legacyRenderHooks{ false };
    std::atomic<bool> g_debugRevealMap{ false };
    // cave_detect_log: log-only cave and Hollow Halls detector (docs/cave-detect.md).
    std::atomic<bool> g_caveDetectLog{ true };
    // Cave map (docs/cave-map.md): the cave view, its key and zoom. g_caveViewShown is the view
    // actually drawn (cave map active, view shown, renderer with cave resources); zoom keys read it.
    std::atomic<bool> g_caveMapEnabled{ true };
    std::atomic<bool> g_caveMapSave{ true };
    std::atomic<UINT> g_caveViewKey{ VK_F7 };
    std::atomic<std::uint32_t> g_caveViewKeyRawHash{ 0 };
    std::atomic<std::uint32_t> g_caveWorldHash{ 0 };
    std::atomic<int> g_caveZoomStep{ MinimapCaveMap::kDefaultZoom };
    std::atomic<bool> g_caveViewShown{ false };
    std::atomic<int> g_caveRendererState{ 0 };      // 0 pending, 1 cave resources, 2 unavailable
    // cave_layout (docs/cave-map.md, floor plan): full / near / off. The provider is created by the
    // Update thread on the first cave map service and freed only by Unload (after its loader ended).
    std::atomic<int> g_caveLayoutMode{ static_cast<int>(MinimapCaveLayout::Mode::Full) };
    MinimapCaveLayout::Provider* g_caveLayout = nullptr;
    MinimapCaveMap::WorldKeyWait g_caveKeyWait;      // Update thread: online without a world key since, the 60 s full read
    // Marked point and altar zones (docs/pins-altars.md, section 3.1).
    std::atomic<bool> g_showPinHighlight{ true };
    std::atomic<bool> g_pinRimClamp{ true };
    std::atomic<int> g_pinRimTicks{ 3 };
    std::atomic<bool> g_showAltarZones{ true };
    std::atomic<int> g_altarZoneFallback{ 0 };
    // live_hooks: read on every refresh, but only the value at Load decides which hooks exist.
    std::atomic<bool> g_liveHooks{ true };
    bool g_liveHooksLoaded = true;
    bool g_liveHooksDecided = false;            // Load has decided g_liveHooksLoaded
    DWORD g_lastConfigPollTick = 0;
    DWORD g_lastSessionLogPollTick = 0;
    DWORD g_lastRenderCameraScanTick = 0;
    std::string g_gameLogPath;
    std::string g_shroudtopiaConfigPath;

    enum class MinimapPlacement : int
    {
        TopRight = 0,
        MiddleRight = 1,
        BottomRight = 2
    };

    std::atomic<int> g_minimapPlacement{ static_cast<int>(MinimapPlacement::BottomRight) };

    std::array<std::uint8_t, LOCAL_PLAYER_UI_RENDER_SETUP_STOLEN_SIZE> g_localPlayerUiRenderSetupExpected = {
        0x48, 0x89, 0x7C, 0x24, 0x18,
        0x55,
        0x48, 0x8B, 0xEC,
        0x48, 0x83, 0xEC, 0x50
    };

    std::array<std::uint8_t, KNOWLEDGE_QUERY_MAPMARKER_VISIBILITY_STOLEN_SIZE> g_mapMarkerVisibilityExpected = {
        0x40, 0x55,
        0x41, 0x56,
        0x48, 0x8B, 0xEC,
        0x48, 0x83, 0xEC, 0x78
    };

    std::array<std::uint8_t, KNOWLEDGE_QUERY_MAPMARKER_VISIBILITY_LOOP_STOLEN_SIZE> g_mapMarkerVisibilityLoopExpected = {
        0x48, 0x89, 0x74, 0x24, 0x68
    };

    bool TryInstallVulkanTableHooks(uintptr_t table);
    void RestoreVulkanTableHooks();
    struct MinimapConfigFile                                  // shroudtopia.json as of one read
    {
        std::string path, text;
        std::size_t blockStart = 0, blockEnd = 0;             // the minimap_mod object in text
        bool valid = false;
    };
    MinimapConfigFile ReadMinimapConfigFile(ModContext* modContext);
    bool TryReadMinimapConfigString(const MinimapConfigFile& file, const char* key, std::string& outValue, std::string& outSource);
    void LogRendererThrottled(const std::string& message);

    void Log(const std::string& message)
    {
        if (g_modContext != nullptr)
            g_modContext->Log(message.c_str());
    }

    // Plain function pointer handed to the rework modules (MinimapImage::LogSink).
    void ReworkLogSink(const char* message)
    {
        if (message != nullptr)
            Log(message);
    }

    // Per-hook timing (docs/pins-altars.md 3.2.3). Always compiled; it measures only while
    // debug_logging is on (two QueryPerformanceCounter calls and three relaxed atomics per
    // scope), and Update logs and resets the slots every 15 s.
    struct TimingSlot
    {
        std::atomic<std::uint64_t> calls{ 0 };
        std::atomic<std::uint64_t> total{ 0 };                // QPC ticks
        std::atomic<std::uint64_t> max{ 0 };                  // QPC ticks
    };

    enum TimingSlotId : int
    {
        kTimingCamera = 0,
        kTimingFogReveal,
        kTimingMarkerClear,
        kTimingFogTick,
        kTimingMarks,
        kTimingPresent,
        kTimingLootMenu,                                      // menu key edges and state, every frame (present thread)
        kTimingLootMenuDraw,                                  // menu uploads, frame build and recording, only while open
        kTimingFogPresent,                                    // fog reads the present thread had to do (TickIfOverdue)
        kTimingFogUpload,                                     // new fog version: copy, staging write, recording (present thread)
        kTimingSubmit,                                        // the overlay's vkQueueSubmit
        kTimingConfig,                                        // config poll (Update thread)
        kTimingFrameMapOn,                                    // time between two presents, minimap drawn (frames line)
        kTimingFrameMapOff,                                   // the same without the minimap
        kTimingSlotCount
    };
    constexpr int kTimingFirstFrameSlot = kTimingFrameMapOn;  // from here on: frames line, not hook timing line

    constexpr const char* kTimingSlotNames[kTimingFirstFrameSlot] = {
        "camera", "fog_reveal", "marker_clear", "fog_tick", "marks_tick", "present", "loot_menu", "loot_menu_draw",
        "fog_present", "fog_upload", "submit", "config"
    };
    constexpr DWORD HOOK_TIMING_WINDOW_MS = 15000;

    TimingSlot g_timingSlots[kTimingSlotCount];
    std::atomic<bool> g_hookTimingEnabled{ false };
    DWORD g_hookTimingWindowStart = 0;                        // Update thread only; 0 = no open window

    // What became of the minimap in each presented frame (docs/minimap-performance.md).
    enum MapFrameResult : int
    {
        kMapDrawn = 0,
        kMapHidden,                                           // toggle key
        kMapCursor,                                           // world map or another cursor UI
        kMapNoPlayer,
        kMapBusy,                                             // every frame slot still in flight on the GPU
        kMapNotReady,                                         // no renderer yet, or a present it does not handle
        kMapStopped,                                          // drawing off after an error
        kMapError,                                            // exception in this frame
        kMapFrameResultCount
    };

    constexpr const char* kMapFrameResultNames[kMapFrameResultCount] = {
        "drawn", "hidden", "cursor", "no_player", "busy", "not_ready", "stopped", "error"
    };

    std::atomic<std::uint32_t> g_mapFrames[kMapFrameResultCount];
    std::atomic<std::uint32_t> g_longFrames[2];               // [0] minimap drawn, [1] not drawn
    std::atomic<bool> g_lastFrameHadMap{ false };

    // Present thread; counts only while debug_logging is on.
    void CountMapFrame(MapFrameResult result)
    {
        if (!g_hookTimingEnabled.load(std::memory_order_relaxed))
            return;
        g_mapFrames[result].fetch_add(1, std::memory_order_relaxed);
        g_lastFrameHadMap.store(result == kMapDrawn, std::memory_order_relaxed);
    }

    void AddTiming(int index, std::uint64_t elapsed)
    {
        TimingSlot& slot = g_timingSlots[index];
        slot.calls.fetch_add(1, std::memory_order_relaxed);
        slot.total.fetch_add(elapsed, std::memory_order_relaxed);
        std::uint64_t previous = slot.max.load(std::memory_order_relaxed);
        while (elapsed > previous && !slot.max.compare_exchange_weak(previous, elapsed, std::memory_order_relaxed))
        {
        }
    }

    // Time between presents. Intervals above one second (loading, alt-tab) restart it.
    struct FramePacing
    {
        std::int64_t last = 0;
        std::int64_t average = 0;                             // running average over about 16 frames
    };
    struct FramePacingStep { std::int64_t interval = 0; bool isLong = false; }; // interval 0: nothing to count

    // A frame is long when it takes more than twice the running average before it.
    FramePacingStep StepFramePacing(FramePacing& pacing, std::int64_t now, std::int64_t ticksPerSecond)
    {
        FramePacingStep step;
        const std::int64_t interval = now - pacing.last;
        const bool valid = pacing.last != 0 && interval > 0 && interval <= ticksPerSecond;
        pacing.last = now;
        if (!valid)
        {
            pacing.average = 0;
            return step;
        }
        step.interval = interval;
        step.isLong = pacing.average != 0 && interval > 2 * pacing.average;
        pacing.average = pacing.average == 0 ? interval : pacing.average + (interval - pacing.average) / 16;
        return step;
    }

    FramePacing g_framePacing;                                // guarded by g_framePacingMutex
    std::mutex g_framePacingMutex;                            // only taken while debug_logging is on

    // Present thread, at the start of each present. The interval that ends here belongs to the
    // previous frame, so it counts for what that frame drew.
    void NotePresentFrame()
    {
        if (!g_hookTimingEnabled.load(std::memory_order_relaxed))
            return;
        LARGE_INTEGER now{}, frequency{};
        QueryPerformanceCounter(&now);
        QueryPerformanceFrequency(&frequency);
        const bool hadMap = g_lastFrameHadMap.exchange(false, std::memory_order_relaxed);
        std::unique_lock<std::mutex> lock(g_framePacingMutex, std::try_to_lock);
        if (!lock.owns_lock())
            return;
        const FramePacingStep step = StepFramePacing(g_framePacing, now.QuadPart, frequency.QuadPart);
        if (step.interval == 0)
            return;
        AddTiming(hadMap ? kTimingFrameMapOn : kTimingFrameMapOff, static_cast<std::uint64_t>(step.interval));
        if (step.isLong)
            g_longFrames[hadMap ? 0 : 1].fetch_add(1, std::memory_order_relaxed);
    }

    class ScopedTiming
    {
    public:
        explicit ScopedTiming(int slot, bool measure = true) : m_slot(slot)
        {
            if (measure && g_hookTimingEnabled.load(std::memory_order_relaxed))
            {
                LARGE_INTEGER counter{};
                QueryPerformanceCounter(&counter);
                m_start = counter.QuadPart;
                m_active = true;
            }
        }

        ~ScopedTiming()
        {
            if (!m_active)
                return;
            LARGE_INTEGER counter{};
            QueryPerformanceCounter(&counter);
            AddTiming(m_slot, counter.QuadPart > m_start ? static_cast<std::uint64_t>(counter.QuadPart - m_start) : 0);
        }

        void Cancel() { m_active = false; }                   // nothing worth counting happened

        ScopedTiming(const ScopedTiming&) = delete;
        ScopedTiming& operator=(const ScopedTiming&) = delete;

    private:
        int m_slot;
        std::int64_t m_start = 0;
        bool m_active = false;
    };

    void ResetHookTimingSlots()
    {
        for (TimingSlot& slot : g_timingSlots)
        {
            slot.calls.store(0, std::memory_order_relaxed);
            slot.total.store(0, std::memory_order_relaxed);
            slot.max.store(0, std::memory_order_relaxed);
        }
        for (std::atomic<std::uint32_t>& count : g_mapFrames)
            count.store(0, std::memory_order_relaxed);
        for (std::atomic<std::uint32_t>& count : g_longFrames)
            count.store(0, std::memory_order_relaxed);
    }

    // Update thread, every 15 s while debug_logging is on; then the window restarts.
    // Hook timing line: "camera=<calls>/<total ms>/<max us>" per slot.
    // Minimap frames line: present_us=<average>/<max> (all of the mod's present work), then
    // frame_ms per mode=<frames>/<average>/<max>/<frames longer than twice the running average>,
    // then how many presented frames had the minimap, or why they did not.
    void LogHookTimingIfDue(DWORD now)
    {
        if (!g_hookTimingEnabled.load(std::memory_order_relaxed))
        {
            g_hookTimingWindowStart = 0;
            return;
        }
        if (g_hookTimingWindowStart == 0)
        {
            ResetHookTimingSlots();
            g_hookTimingWindowStart = now == 0 ? 1 : now;
            return;
        }
        const DWORD window = now - g_hookTimingWindowStart;
        if (window < HOOK_TIMING_WINDOW_MS)
            return;
        g_hookTimingWindowStart = now == 0 ? 1 : now;

        LARGE_INTEGER frequency{};
        QueryPerformanceFrequency(&frequency);
        const double ticksPerMs = frequency.QuadPart > 0 ? static_cast<double>(frequency.QuadPart) / 1000.0 : 1.0;
        unsigned long long calls[kTimingSlotCount] = {};
        double totalMs[kTimingSlotCount] = {}, maxMs[kTimingSlotCount] = {};
        for (int i = 0; i < kTimingSlotCount; ++i)
        {
            TimingSlot& slot = g_timingSlots[i];
            calls[i] = slot.calls.exchange(0, std::memory_order_relaxed);
            totalMs[i] = slot.total.exchange(0, std::memory_order_relaxed) / ticksPerMs;
            maxMs[i] = slot.max.exchange(0, std::memory_order_relaxed) / ticksPerMs;
        }
        const auto averageMs = [&](int i) { return calls[i] != 0 ? totalMs[i] / calls[i] : 0.0; };

        char text[1024];
        int length = std::snprintf(text, sizeof(text), "[Minimap] hook timing | window_s=%.1f", window / 1000.0);
        for (int i = 0; i < kTimingFirstFrameSlot && length > 0 && length < static_cast<int>(sizeof(text)); ++i)
            length += std::snprintf(text + length, sizeof(text) - static_cast<std::size_t>(length), " | %s=%llu/%.2fms/%.0fus",
                kTimingSlotNames[i], calls[i], totalMs[i], maxMs[i] * 1000.0);
        Log(text);

        length = std::snprintf(text, sizeof(text), "[Minimap] minimap frames | window_s=%.1f | present_us=%.0f/%.0f"
            " | frame_ms map_on=%llu/%.2f/%.2f/%u | frame_ms map_off=%llu/%.2f/%.2f/%u",
            window / 1000.0, averageMs(kTimingPresent) * 1000.0, maxMs[kTimingPresent] * 1000.0,
            calls[kTimingFrameMapOn], averageMs(kTimingFrameMapOn), maxMs[kTimingFrameMapOn],
            g_longFrames[0].exchange(0, std::memory_order_relaxed),
            calls[kTimingFrameMapOff], averageMs(kTimingFrameMapOff), maxMs[kTimingFrameMapOff],
            g_longFrames[1].exchange(0, std::memory_order_relaxed));
        for (int i = 0; i < kMapFrameResultCount && length > 0 && length < static_cast<int>(sizeof(text)); ++i)
            length += std::snprintf(text + length, sizeof(text) - static_cast<std::size_t>(length), " | %s=%u",
                kMapFrameResultNames[i], g_mapFrames[i].exchange(0, std::memory_order_relaxed));
        Log(text);
    }

    // Fog worker and Update thread. Only calls that got past the rate limit are counted.
    void TimedFogTick(std::uint32_t now)
    {
        ScopedTiming timing(kTimingFogTick);
        if (!MinimapFog::Tick(now))
            timing.Cancel();
    }

    // Monotonic time in ms with sub-ms steps. GetTickCount moves in steps of about 16 ms, which
    // would make everything animated per frame uneven.
    double MonotonicMs()
    {
        static const double ticksPerMs = [] {
            LARGE_INTEGER frequency{};
            QueryPerformanceFrequency(&frequency);
            return frequency.QuadPart > 0 ? static_cast<double>(frequency.QuadPart) / 1000.0 : 1.0;
        }();
        LARGE_INTEGER counter{};
        QueryPerformanceCounter(&counter);
        return static_cast<double>(counter.QuadPart) / ticksPerMs;
    }

    std::string Hex(uintptr_t value)
    {
        std::ostringstream oss;
        oss << "0x" << std::hex << value;
        return oss.str();
    }

    template <typename T>
    T MinValue(T left, T right)
    {
        return left < right ? left : right;
    }

    template <typename T>
    T MaxValue(T left, T right)
    {
        return left > right ? left : right;
    }

    template <typename T>
    T ClampValue(T value, T low, T high)
    {
        return MaxValue(low, MinValue(value, high));
    }

    std::string NormalizeConfigValue(const std::string& value)
    {
        std::string normalized;
        normalized.reserve(value.size());
        for (char ch : value)
        {
            if (ch >= 'A' && ch <= 'Z')
                ch = static_cast<char>('a' + (ch - 'A'));

            if ((ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9'))
                normalized.push_back(ch);
        }
        return normalized;
    }

    MinimapPlacement ParseMinimapPlacement(const std::string& value)
    {
        const std::string normalized = NormalizeConfigValue(value);
        if (normalized == "topright" || normalized == "top" || normalized == "tr")
            return MinimapPlacement::TopRight;

        if (normalized == "middleright" || normalized == "centerright" ||
            normalized == "middle" || normalized == "center" ||
            normalized == "right" || normalized == "mr")
        {
            return MinimapPlacement::MiddleRight;
        }

        return MinimapPlacement::BottomRight;
    }

    const char* MinimapPlacementName(MinimapPlacement placement)
    {
        switch (placement)
        {
        case MinimapPlacement::TopRight:
            return "top-right";
        case MinimapPlacement::MiddleRight:
            return "middle-right";
        case MinimapPlacement::BottomRight:
        default:
            return "bottom-right";
        }
    }

    int ParseMinimapToggleKey(const std::string& value)
    {
        const std::string normalized = NormalizeConfigValue(value);
        if (normalized.size() >= 2 && normalized[0] == 'f')
        {
            int number = 0;
            bool valid = true;
            for (std::size_t index = 1; index < normalized.size(); ++index)
            {
                const char ch = normalized[index];
                if (ch < '0' || ch > '9')
                {
                    valid = false;
                    break;
                }
                number = (number * 10) + (ch - '0');
            }
            if (valid && number >= 1 && number <= 24)
                return VK_F1 + number - 1;
        }

        if (normalized == "numpadmultiply" || normalized == "numpadstar" ||
            normalized == "multiply" || normalized == "asterisk" || normalized == "star")
            return VK_MULTIPLY;
        if (normalized == "insert" || normalized == "ins")
            return VK_INSERT;
        if (normalized == "delete" || normalized == "del")
            return VK_DELETE;
        if (normalized == "home")
            return VK_HOME;
        if (normalized == "end")
            return VK_END;
        if (normalized == "pageup" || normalized == "pgup")
            return VK_PRIOR;
        if (normalized == "pagedown" || normalized == "pgdn")
            return VK_NEXT;
        if (normalized == "backspace")
            return VK_BACK;

        return VK_F10;
    }

    bool ParseConfigBoolean(const std::string& value, bool fallback)
    {
        const std::string normalized = NormalizeConfigValue(value);
        if (normalized == "true" || normalized == "1" || normalized == "yes" ||
            normalized == "on" || normalized == "enabled" || normalized == "enable")
        {
            return true;
        }

        if (normalized == "false" || normalized == "0" || normalized == "no" ||
            normalized == "off" || normalized == "disabled" || normalized == "disable")
        {
            return false;
        }

        return fallback;
    }

    int ParseConfigInteger(const std::string& value, int fallback, int low, int high)
    {
        const auto first = value.find_first_not_of(" \t\r\n");
        if (first == std::string::npos)
            return fallback;
        const auto last = value.find_last_not_of(" \t\r\n");

        int parsed = 0;
        for (std::size_t i = first; i <= last; ++i)
        {
            const char ch = value[i];
            if (ch < '0' || ch > '9')
                return fallback;
            // Keep validating the whole value after saturation. Do not turn
            // "-1" into 1 or "1.5" into 15 by stripping punctuation.
            parsed = static_cast<int>(MinValue<std::int64_t>(high, static_cast<std::int64_t>(parsed) * 10 + (ch - '0')));
        }

        return ClampValue(parsed, low, high);
    }

    std::string MinimapToggleKeyName(int key)
    {
        if (key >= VK_F1 && key <= VK_F24)
        {
            std::ostringstream oss;
            oss << "F" << (key - VK_F1 + 1);
            return oss.str();
        }

        switch (key)
        {
        case VK_MULTIPLY:
            return "Numpad *";
        case VK_INSERT:
            return "Insert";
        case VK_DELETE:
            return "Delete";
        case VK_HOME:
            return "Home";
        case VK_END:
            return "End";
        case VK_PRIOR:
            return "PageUp";
        case VK_NEXT:
            return "PageDown";
        case VK_BACK:
            return "Backspace";
        default:
            return "F10";
        }
    }

    bool ReadMarkerVisibility(ModContext* modContext, const MinimapConfigFile& file, const char* key)
    {
        std::string value = "true", source;
        if (!TryReadMinimapConfigString(file, key, value, source) &&
            modContext != nullptr && modContext->config.GetString)
            value = modContext->config.GetString("minimap_mod", key, value);
        return ParseConfigBoolean(value, true);
    }

    // altar_zone_fallback: allowed edges 0 (off) / 40 / 80 / 120 / 160 m; anything else rounds
    // to the nearest (values above 160 clamp to 160, unparsable text means off).
    int ParseAltarZoneFallback(const std::string& value)
    {
        return ((ParseConfigInteger(value, 0, 0, 160) + 20) / 40) * 40;
    }

    // Host thread (Activate, Update), never the present thread: file access, parsing, log lines.
    void RefreshMinimapConfig(ModContext* modContext, bool forceLog = false)
    {
        const MinimapConfigFile file = ReadMinimapConfigFile(modContext); // one read for all keys
        std::string configuredPosition = "bottom-right";
        std::string positionSource = "default";
        if (!TryReadMinimapConfigString(file, "position", configuredPosition, positionSource) &&
            modContext != nullptr && modContext->config.GetString)
        {
            configuredPosition = modContext->config.GetString("minimap_mod", "position", configuredPosition);
            positionSource = "shroudtopia_config_api";
        }

        std::string configuredToggleKey = "F10";
        std::string toggleKeySource = "default";
        if (!TryReadMinimapConfigString(file, "toggle_key", configuredToggleKey, toggleKeySource) &&
            modContext != nullptr && modContext->config.GetString)
        {
            configuredToggleKey = modContext->config.GetString("minimap_mod", "toggle_key", configuredToggleKey);
            toggleKeySource = "shroudtopia_config_api";
        }

        std::string configuredRenderFallback = "true";
        std::string renderFallbackSource = "default";
        if (!TryReadMinimapConfigString(file, "render_camera_fallback", configuredRenderFallback, renderFallbackSource) &&
            modContext != nullptr && modContext->config.GetString)
        {
            configuredRenderFallback = modContext->config.GetString("minimap_mod", "render_camera_fallback", configuredRenderFallback);
            renderFallbackSource = "shroudtopia_config_api";
        }

        std::string configuredDebugLogging = "false";
        std::string debugLoggingSource = "default";
        if (!TryReadMinimapConfigString(file, "debug_logging", configuredDebugLogging, debugLoggingSource) &&
            modContext != nullptr && modContext->config.GetString)
        {
            configuredDebugLogging = modContext->config.GetString("minimap_mod", "debug_logging", configuredDebugLogging);
            debugLoggingSource = "shroudtopia_config_api";
        }

        std::string configuredMapSampleStep = "2";
        std::string mapSampleStepSource = "default";
        if (!TryReadMinimapConfigString(file, "map_sample_step", configuredMapSampleStep, mapSampleStepSource) &&
            modContext != nullptr && modContext->config.GetString)
        {
            configuredMapSampleStep = modContext->config.GetString("minimap_mod", "map_sample_step", configuredMapSampleStep);
            mapSampleStepSource = "shroudtopia_config_api";
        }

        std::string configuredMaxIcons = "64";
        std::string maxIconsSource = "default";
        if (!TryReadMinimapConfigString(file, "max_icons", configuredMaxIcons, maxIconsSource) &&
            modContext != nullptr && modContext->config.GetString)
        {
            configuredMaxIcons = modContext->config.GetString("minimap_mod", "max_icons", configuredMaxIcons);
            maxIconsSource = "shroudtopia_config_api";
        }

        std::string configuredMapLight = "55", configuredSmoothing = "55", ignoredSource;
        std::string configuredIconStyle = "original";
        const auto readOption = [&](const char* key, std::string& value) {
            if (!TryReadMinimapConfigString(file, key, value, ignoredSource) &&
                modContext != nullptr && modContext->config.GetString)
                value = modContext->config.GetString("minimap_mod", key, value);
        };
        readOption("map_light", configuredMapLight);
        readOption("heading_smoothing_ms", configuredSmoothing);
        readOption("icon_style", configuredIconStyle);
        std::string configuredMapStyle = "pergament", configuredFlameLevel = "0", configuredStaticFallback = "false";
        std::string configuredHintMarkers = "true", configuredAnimateFog = "true", configuredMinimapSize = "100";
        std::string configuredLegacyRenderHooks = "false", configuredRevealMap = "false";
        readOption("map_style", configuredMapStyle);
        readOption("flame_level", configuredFlameLevel);
        readOption("allow_static_poi_fallback", configuredStaticFallback);
        readOption("show_hint_markers", configuredHintMarkers);
        readOption("animate_fog", configuredAnimateFog);
        readOption("minimap_size", configuredMinimapSize);
        std::string configuredHdrWhite = std::to_string(MinimapColor::kHdrWhiteDefault);
        readOption("hdr_white_nits", configuredHdrWhite);
        const int hdrWhite = ParseConfigInteger(configuredHdrWhite, MinimapColor::kHdrWhiteDefault, MinimapColor::kHdrWhiteMin, MinimapColor::kHdrWhiteMax);
        const int previousHdrWhite = g_hdrWhiteNits.exchange(hdrWhite);
        readOption("legacy_render_hooks", configuredLegacyRenderHooks);
        readOption("debug_reveal_map", configuredRevealMap);
        std::string configuredCaveLog = "true";
        readOption("cave_detect_log", configuredCaveLog);
        const bool caveLog = ParseConfigBoolean(configuredCaveLog, true);
        const bool previousCaveLog = g_caveDetectLog.exchange(caveLog);
        MinimapCave::SetEnabled(caveLog);
        std::string configuredCaveMap = "true", configuredCaveViewKey = "F7", configuredCaveWorld = "", configuredCaveSave = "true";
        std::string configuredCaveLayout = "full";
        readOption("cave_map", configuredCaveMap);
        readOption("cave_view_key", configuredCaveViewKey);
        readOption("cave_world", configuredCaveWorld);
        readOption("cave_map_save", configuredCaveSave);
        readOption("cave_layout", configuredCaveLayout);
        bool caveLayoutValid = true;
        const MinimapCaveLayout::Mode caveLayout = MinimapCaveLayout::ParseMode(configuredCaveLayout, &caveLayoutValid);
        const int previousCaveLayout = g_caveLayoutMode.exchange(static_cast<int>(caveLayout));
        const bool caveMap = ParseConfigBoolean(configuredCaveMap, true);
        const bool caveSave = ParseConfigBoolean(configuredCaveSave, true);
        const std::string caveWorld = MinimapCaveMap::SanitizeWorldKey(configuredCaveWorld);
        const bool previousCaveMap = g_caveMapEnabled.exchange(caveMap);
        const bool previousCaveSave = g_caveMapSave.exchange(caveSave);
        std::string configuredLootMenuKey = "F9";
        readOption("loot_menu_key", configuredLootMenuKey);
        std::string configuredPinHighlight = "true", configuredPinRimClamp = "true", configuredPinRimTicks = "3";
        std::string configuredAltarZones = "true", configuredAltarFallback = "0", configuredLiveHooks = "true";
        readOption("show_pin_highlight", configuredPinHighlight);
        readOption("pin_rim_clamp", configuredPinRimClamp);
        readOption("pin_rim_ticks", configuredPinRimTicks);
        readOption("show_altar_zones", configuredAltarZones);
        readOption("altar_zone_fallback", configuredAltarFallback);
        readOption("live_hooks", configuredLiveHooks);
        const bool pinHighlight = ParseConfigBoolean(configuredPinHighlight, true);
        const bool pinRimClamp = ParseConfigBoolean(configuredPinRimClamp, true);
        const int pinRimTicks = ParseConfigInteger(configuredPinRimTicks, 3, 0, 8);
        const bool altarZones = ParseConfigBoolean(configuredAltarZones, true);
        const int altarFallback = ParseAltarZoneFallback(configuredAltarFallback);
        const bool liveHooks = ParseConfigBoolean(configuredLiveHooks, true);
        const bool previousPinHighlight = g_showPinHighlight.exchange(pinHighlight);
        const bool previousPinRimClamp = g_pinRimClamp.exchange(pinRimClamp);
        const int previousPinRimTicks = g_pinRimTicks.exchange(pinRimTicks);
        const bool previousAltarZones = g_showAltarZones.exchange(altarZones);
        const int previousAltarFallback = g_altarZoneFallback.exchange(altarFallback);
        const bool previousLiveHooks = g_liveHooks.exchange(liveHooks);
        // A map_style change is picked up by the present thread, which swaps only the
        // Pergament renderer after waiting on its own fences (ApplyMapStyleChangeLocked).
        const bool pergamentStyle = NormalizeConfigValue(configuredMapStyle) != "classic";
        const int flameLevel = ParseConfigInteger(configuredFlameLevel, 0, 0, 10);
        const bool staticFallback = ParseConfigBoolean(configuredStaticFallback, false);
        const bool hintMarkers = ParseConfigBoolean(configuredHintMarkers, true);
        const bool animateFog = ParseConfigBoolean(configuredAnimateFog, true);
        const int minimapSize = ParseConfigInteger(configuredMinimapSize, 100, 70, 160);
        const bool legacyRenderHooks = ParseConfigBoolean(configuredLegacyRenderHooks, false);
        const bool revealMap = ParseConfigBoolean(configuredRevealMap, false);
        const bool previousPergament = g_mapStylePergament.exchange(pergamentStyle);
        const int previousFlameLevel = g_flameLevel.exchange(flameLevel);
        const bool previousStaticFallback = g_allowStaticPoiFallback.exchange(staticFallback);
        const bool previousHintMarkers = g_showHintMarkers.exchange(hintMarkers);
        const bool previousAnimateFog = g_animateFog.exchange(animateFog);
        const int previousMinimapSize = g_minimapSizePercent.exchange(minimapSize);
        const bool previousLegacyRenderHooks = g_legacyRenderHooks.exchange(legacyRenderHooks);
        const bool previousRevealMap = g_debugRevealMap.exchange(revealMap);
        const int mapLight = ParseConfigInteger(configuredMapLight, 55, 0, 100);
        const int smoothing = ParseConfigInteger(configuredSmoothing, 55, 0, 250);
        const bool worldMapStyle = configuredIconStyle != "original";
        const bool showWorld = ReadMarkerVisibility(modContext, file, "show_world_markers");
        const int previousLight = g_minimapMapLight.exchange(mapLight);
        const int previousSmoothing = g_headingSmoothingMs.exchange(smoothing);
        const bool previousStyle = g_worldMapIconStyle.exchange(worldMapStyle);
        const bool previousWorld = g_showWorldMarkers.exchange(showWorld);

        const MinimapPlacement placement = ParseMinimapPlacement(configuredPosition);
        const int toggleKey = ParseMinimapToggleKey(configuredToggleKey);
        const bool renderFallback = ParseConfigBoolean(configuredRenderFallback, true);
        const bool debugLogging = ParseConfigBoolean(configuredDebugLogging, false);
        const int mapSampleStep = ParseConfigInteger(configuredMapSampleStep, MINIMAP_DEFAULT_MAP_SAMPLE_STEP, 1, 4);
        const int maxIcons = ParseConfigInteger(configuredMaxIcons, MINIMAP_DEFAULT_MAX_DRAWN_POINTS, 8, 128);
        const int previous = g_minimapPlacement.exchange(static_cast<int>(placement));
        const int previousToggleKey = g_minimapToggleKey.exchange(toggleKey);
        // loot_menu_key: F1, F12, the minimap toggle key and unknown names fall back to F9
        // (LootMenu::ResolveMenuKey); so does Numpad *, the legacy minimap toggle.
        // The fallback is F9, or F8 when F9 is the minimap toggle key, so the two never share a key.
        bool lootMenuKeyFellBack = false;
        const UINT lootMenuKey = static_cast<UINT>(LootMenu::ResolveMenuKey(configuredLootMenuKey.c_str(),
            static_cast<std::uint32_t>(toggleKey), &lootMenuKeyFellBack));
        const UINT previousLootMenuKey = g_lootMenuKey.exchange(lootMenuKey);
        // cave_view_key (docs/cave-map.md 1.1): F1, F12, Numpad *, the toggle key, the effective
        // loot menu key and unknown names fall back to F7, or F6 when F7 is taken.
        bool caveViewKeyFellBack = false;
        const UINT caveViewKey = static_cast<UINT>(MinimapCaveMap::ResolveViewKey(LootMenu::ParseKeyName(configuredCaveViewKey.c_str()),
            static_cast<std::uint32_t>(toggleKey), static_cast<std::uint32_t>(lootMenuKey), &caveViewKeyFellBack));
        const UINT previousCaveViewKey = g_caveViewKey.exchange(caveViewKey);
        {
            std::uint32_t hash = 2166136261u;
            for (const char ch : configuredCaveViewKey)
                hash = (hash ^ static_cast<std::uint8_t>(ch)) * 16777619u;
            hash = (hash ^ caveViewKey) * 16777619u;
            const std::uint32_t previousHash = g_caveViewKeyRawHash.exchange(hash);
            if (caveViewKeyFellBack && previousHash != hash)
            {
                char line[MinimapCaveMap::kLineSize];
                MinimapCaveMap::FormatKeyLine(line, sizeof(line), configuredCaveViewKey.c_str(), caveViewKey);
                Log(line);
            }
        }
        std::uint32_t caveWorldHash = 2166136261u;
        for (const char ch : caveWorld)
            caveWorldHash = (caveWorldHash ^ static_cast<std::uint8_t>(ch)) * 16777619u;
        const std::uint32_t previousCaveWorldHash = g_caveWorldHash.exchange(caveWorldHash);
        {
            std::uint32_t hash = 2166136261u;
            for (const char ch : configuredLootMenuKey)
                hash = (hash ^ static_cast<std::uint8_t>(ch)) * 16777619u;
            const std::uint32_t previousHash = g_lootMenuKeyRawHash.exchange(hash);
            if (lootMenuKeyFellBack && previousHash != hash)
                Log("[Minimap] loot menu | loot_menu_key \"" + configuredLootMenuKey +
                    "\" rejected (F1, F12, the minimap toggle key, Numpad * or unknown); using " +
                    (lootMenuKey == VK_F8 ? "F8" : "F9"));
        }
        const bool previousRenderFallback = g_renderCameraFallbackEnabled.exchange(renderFallback);
        const bool previousDebugLogging = g_debugLoggingEnabled.exchange(debugLogging);
        // The modules cannot see g_debugLoggingEnabled; their 15 s status lines follow it.
        MinimapFog::SetDebugLogging(debugLogging);
        MinimapMarkers::SetDebugLogging(debugLogging);
        MinimapWaypoint::SetDebugLogging(debugLogging);
        MinimapAltars::SetDebugLogging(debugLogging);
        g_hookTimingEnabled.store(debugLogging, std::memory_order_relaxed);
        const int previousMapSampleStep = g_minimapMapSampleStep.exchange(mapSampleStep);
        const int previousMaxIcons = g_minimapMaxDrawnPoints.exchange(maxIcons);
        const bool showPlayers = ReadMarkerVisibility(modContext, file, "show_other_players");
        const bool showPings = ReadMarkerVisibility(modContext, file, "show_pings");
        const bool showWaypoints = ReadMarkerVisibility(modContext, file, "show_waypoints");
        const bool showDeaths = ReadMarkerVisibility(modContext, file, "show_death_markers");
        const bool previousDeaths = g_showDeathMarkers.exchange(showDeaths);
        const bool previousPlayers = g_showOtherPlayers.exchange(showPlayers);
        const bool previousPings = g_showPings.exchange(showPings);
        const bool previousWaypoints = g_showWaypoints.exchange(showWaypoints);
        // Neither feed reads anything while disabled; altar zones exist only in the Pergament style.
        MinimapWaypoint::SetEnabled(showWaypoints);
        MinimapAltars::SetEnabled(altarZones && pergamentStyle);
        MinimapAltars::SetFallbackEdge(static_cast<float>(altarFallback));
        {
            // Cave map (docs/cave-map.md 5.1): Pergament only; switches the detector's sample ring.
            MinimapCaveMap::Config cave;
            cave.enabled = caveMap;
            cave.pergament = pergamentStyle;
            cave.save = caveSave;
            cave.log = caveLog;
            cave.debug = debugLogging;
            cave.world = caveWorld;
            cave.viewKey = caveViewKey;
            MinimapCaveMap::SetConfig(cave);
        }
        if (!forceLog &&
            previous == static_cast<int>(placement) &&
            previousToggleKey == toggleKey &&
            previousRenderFallback == renderFallback &&
            previousDebugLogging == debugLogging &&
            previousMapSampleStep == mapSampleStep &&
            previousMaxIcons == maxIcons && previousPlayers == showPlayers &&
            previousPings == showPings && previousWaypoints == showWaypoints && previousDeaths == showDeaths &&
            previousLight == mapLight && previousSmoothing == smoothing &&
            previousStyle == worldMapStyle && previousWorld == showWorld &&
            previousPergament == pergamentStyle && previousFlameLevel == flameLevel &&
            previousStaticFallback == staticFallback && previousHintMarkers == hintMarkers &&
            previousAnimateFog == animateFog && previousMinimapSize == minimapSize && previousHdrWhite == hdrWhite &&
            previousLegacyRenderHooks == legacyRenderHooks && previousRevealMap == revealMap &&
            previousPinHighlight == pinHighlight && previousPinRimClamp == pinRimClamp &&
            previousPinRimTicks == pinRimTicks && previousAltarZones == altarZones &&
            previousAltarFallback == altarFallback && previousLiveHooks == liveHooks &&
            previousLootMenuKey == lootMenuKey && previousCaveLog == caveLog &&
            previousCaveMap == caveMap && previousCaveViewKey == caveViewKey && previousCaveSave == caveSave &&
            previousCaveWorldHash == caveWorldHash && previousCaveLayout == static_cast<int>(caveLayout))
        {
            return;
        }

        std::ostringstream oss;
        oss << "[Minimap] config"
            << " | position=" << MinimapPlacementName(placement)
            << " | raw=" << configuredPosition
            << " | position_source=" << positionSource
            << " | toggle_key=" << MinimapToggleKeyName(toggleKey)
            << " | toggle_raw=" << configuredToggleKey
            << " | toggle_source=" << toggleKeySource
            << " | loot_menu_key=" << MinimapToggleKeyName(static_cast<int>(lootMenuKey))
            << " | render_camera_fallback=" << (renderFallback ? "on" : "off")
            << " | render_camera_fallback_source=" << renderFallbackSource
            << " | debug_logging=" << (debugLogging ? "on" : "off")
            << " | debug_logging_source=" << debugLoggingSource
            << " | map_sample_step=" << mapSampleStep
            << " | map_sample_step_source=" << mapSampleStepSource
            << " | max_icons=" << maxIcons
            << " | max_icons_source=" << maxIconsSource
            << " | show_other_players=" << showPlayers
            << " | show_pings=" << showPings
            << " | show_waypoints=" << showWaypoints
            << " | show_death_markers=" << showDeaths
            << " | show_world_markers=" << showWorld
            << " | map_light=" << mapLight
            << " | icon_style=" << (worldMapStyle ? "world-map" : "original")
            << " | heading_smoothing_ms=" << smoothing
            << " | map_style=" << (pergamentStyle ? "pergament" : "classic")
            << " | flame_level=" << flameLevel << (flameLevel == 0 ? " (all shroud blue)" : "")
            << " | allow_static_poi_fallback=" << staticFallback
            << " | show_hint_markers=" << hintMarkers
            << " | animate_fog=" << animateFog
            << " | minimap_size=" << minimapSize
            << " | hdr_white_nits=" << hdrWhite
            << " | legacy_render_hooks=" << legacyRenderHooks
            << " | show_pin_highlight=" << pinHighlight
            << " | pin_rim_clamp=" << pinRimClamp
            << " | pin_rim_ticks=" << pinRimTicks
            << " | show_altar_zones=" << altarZones << (altarZones && !pergamentStyle ? " (pergament only)" : "")
            << " | altar_zone_fallback=" << altarFallback
            << " | live_hooks=" << (liveHooks ? "on" : "off")
            << (g_liveHooksDecided && liveHooks != g_liveHooksLoaded ? " (restart needed)" : "")
            << " | debug_reveal_map=" << (revealMap ? "on (WARNING: debug only, unexplored areas are shown)" : "off")
            << " | cave_detect_log=" << (caveLog ? "on" : "off")
            << " | cave_map=" << (caveMap ? "on" : "off") << (caveMap && !pergamentStyle ? " (pergament only)" : "")
            << " | cave_view_key=" << MinimapCaveMap::KeyName(caveViewKey)
            << " | cave_world=" << (caveWorld.empty() ? "auto" : caveWorld)
            << " | cave_map_save=" << (caveSave ? "on" : "off")
            << " | cave_layout=" << MinimapCaveLayout::ModeName(caveLayout)
            << (caveLayoutValid ? "" : " (unknown value, full used)");
        Log(oss.str());
    }

    int ComputeMinimapCenterY(std::uint32_t height, int radius, int marginY)
    {
        const int screenHeight = static_cast<int>(height);
        const int top = marginY + radius;
        const int bottom = screenHeight - marginY - radius;
        const int safeTop = radius + 8;
        const int safeBottom = MaxValue(safeTop, screenHeight - radius - 8);

        MinimapPlacement placement = MinimapPlacement::BottomRight;
        const int rawPlacement = g_minimapPlacement.load();
        if (rawPlacement == static_cast<int>(MinimapPlacement::TopRight))
            placement = MinimapPlacement::TopRight;
        else if (rawPlacement == static_cast<int>(MinimapPlacement::MiddleRight))
            placement = MinimapPlacement::MiddleRight;

        int cy = bottom;
        if (placement == MinimapPlacement::TopRight)
            cy = top;
        else if (placement == MinimapPlacement::MiddleRight)
            cy = screenHeight / 2;

        return ClampValue(cy, safeTop, safeBottom);
    }

    bool SafeRead(uintptr_t address, void* buffer, std::size_t size)
    {
        __try
        {
            std::memcpy(buffer, reinterpret_cast<const void*>(address), size);
            return true;
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            return false;
        }
    }

    template <typename T>
    bool SafeReadValue(uintptr_t address, T& outValue)
    {
        return SafeRead(address, &outValue, sizeof(T));
    }

    std::size_t GetImageSize(uintptr_t moduleBase)
    {
        if (moduleBase == 0)
            return 0;

        auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(moduleBase);
        if (dos->e_magic != IMAGE_DOS_SIGNATURE)
            return 0;

        auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(moduleBase + dos->e_lfanew);
        if (nt->Signature != IMAGE_NT_SIGNATURE)
            return 0;

        return static_cast<std::size_t>(nt->OptionalHeader.SizeOfImage);
    }

    // Looks a system up by name in the static ECS registry ({name, length, function}),
    // so the function survives game updates that move code and data around.
    uintptr_t FindNamedSystemFunctionRva(const char* name)
    {
        if (g_exeBase == 0 || g_exeImageSize == 0)
            return 0;

        const std::size_t length = std::strlen(name);
        const auto* image = reinterpret_cast<const std::uint8_t*>(g_exeBase);
        for (std::size_t stringRva = 1; stringRva + length + 1 <= g_exeImageSize; ++stringRva)
        {
            if (image[stringRva] != static_cast<std::uint8_t>(name[0]) || image[stringRva - 1] != 0 ||
                image[stringRva + length] != 0 || std::memcmp(image + stringRva, name, length) != 0)
                continue;

            const uintptr_t stringAddress = g_exeBase + stringRva;
            for (std::size_t rva = 0; rva + 3 * sizeof(uintptr_t) <= g_exeImageSize; rva += sizeof(uintptr_t))
            {
                const auto* descriptor = reinterpret_cast<const uintptr_t*>(image + rva);
                if (descriptor[0] != stringAddress || descriptor[1] != length)
                    continue;
                if (descriptor[2] > g_exeBase && descriptor[2] - g_exeBase < g_exeImageSize)
                    return descriptor[2] - g_exeBase;
            }
        }

        return 0;
    }

    // player_camera_transform starts with push rbp/rdi, lea rbp, sub rsp; only the
    // frame sizes change between builds. Captures the live bytes as hook prologue.
    bool TryAdoptCameraTransformPrologue(uintptr_t rva)
    {
        if (rva == 0 || rva + g_playerCameraTransformExpected.size() > g_exeImageSize)
            return false;

        const auto* code = reinterpret_cast<const std::uint8_t*>(g_exeBase + rva);
        const std::uint8_t head[] = { 0x40, 0x55, 0x57, 0x48, 0x8D, 0xAC, 0x24 };
        const std::uint8_t sub[] = { 0x48, 0x81, 0xEC };
        if (std::memcmp(code, head, sizeof(head)) != 0 || std::memcmp(code + 11, sub, sizeof(sub)) != 0)
            return false;

        std::memcpy(g_playerCameraTransformExpected.data(), code, g_playerCameraTransformExpected.size());
        return true;
    }

    bool ValidatePrologue(uintptr_t address, const std::uint8_t* expected, std::size_t size, const char* label)
    {
        std::vector<std::uint8_t> current(size, 0);
        if (!SafeRead(address, current.data(), current.size()))
        {
            Log(std::string("[Minimap] failed to read prologue for ") + label);
            return false;
        }

        if (std::memcmp(current.data(), expected, size) != 0)
        {
            std::ostringstream oss;
            oss << "[Minimap] prologue mismatch for " << label
                << " at " << Hex(address - g_exeBase);
            Log(oss.str());
            return false;
        }

        return true;
    }

    bool ActivateHook(Mem::Detour* hook)
    {
        if (hook == nullptr)
            return false;

        if (hook->active)
            return true;

        return hook->activate() || hook->active;
    }

    const char* HookActivationState(Mem::Detour* hook)
    {
        if (hook == nullptr)
            return "missing";

        return hook->active ? "active" : "failed";
    }

    std::vector<std::uint8_t> BuildEntryHookShellcode(const std::uint8_t* stolenBytes, std::size_t stolenSize)
    {
        std::vector<std::uint8_t> code;
        code.reserve(128);

        auto append = [&code](std::initializer_list<std::uint8_t> bytes)
        {
            code.insert(code.end(), bytes.begin(), bytes.end());
        };

        append({ 0x48, 0x83, 0xEC, 0x48 });               // sub rsp, 48h
        append({ 0x48, 0x89, 0x4C, 0x24, 0x20 });         // mov [rsp+20h], rcx
        append({ 0x48, 0x89, 0x54, 0x24, 0x28 });         // mov [rsp+28h], rdx
        append({ 0x4C, 0x89, 0x44, 0x24, 0x30 });         // mov [rsp+30h], r8
        append({ 0x4C, 0x89, 0x4C, 0x24, 0x38 });         // mov [rsp+38h], r9
        append({ 0x48, 0xB8 });                           // mov rax, imm64

        for (int i = 0; i < 8; ++i)
            code.push_back(0x00);

        append({ 0xFF, 0xD0 });                           // call rax
        append({ 0x48, 0x8B, 0x4C, 0x24, 0x20 });         // mov rcx, [rsp+20h]
        append({ 0x48, 0x8B, 0x54, 0x24, 0x28 });         // mov rdx, [rsp+28h]
        append({ 0x4C, 0x8B, 0x44, 0x24, 0x30 });         // mov r8, [rsp+30h]
        append({ 0x4C, 0x8B, 0x4C, 0x24, 0x38 });         // mov r9, [rsp+38h]
        append({ 0x48, 0x83, 0xC4, 0x48 });               // add rsp, 48h

        code.insert(code.end(), stolenBytes, stolenBytes + stolenSize);
        append({ 0xE9, 0x00, 0x00, 0x00, 0x00 });         // jmp back
        return code;
    }

    std::vector<std::uint8_t> BuildMapMarkerVisibilityLoopHookShellcode(const std::uint8_t* stolenBytes, std::size_t stolenSize)
    {
        std::vector<std::uint8_t> code;
        code.reserve(128);

        auto append = [&code](std::initializer_list<std::uint8_t> bytes)
        {
            code.insert(code.end(), bytes.begin(), bytes.end());
        };

        append({ 0x48, 0x83, 0xEC, 0x50 });               // sub rsp, 50h
        append({ 0x48, 0x89, 0x4C, 0x24, 0x20 });         // mov [rsp+20h], rcx
        append({ 0x48, 0x89, 0x54, 0x24, 0x28 });         // mov [rsp+28h], rdx
        append({ 0x4C, 0x89, 0x44, 0x24, 0x30 });         // mov [rsp+30h], r8
        append({ 0x4C, 0x89, 0x4C, 0x24, 0x38 });         // mov [rsp+38h], r9
        append({ 0x48, 0xB8 });                           // mov rax, imm64

        for (int i = 0; i < 8; ++i)
            code.push_back(0x00);

        append({ 0x48, 0x8D, 0x4D, 0xB8 });               // lea rcx, [rbp-48h]
        append({ 0x4C, 0x89, 0xF2 });                     // mov rdx, r14
        append({ 0xFF, 0xD0 });                           // call rax
        append({ 0x48, 0x8B, 0x4C, 0x24, 0x20 });         // mov rcx, [rsp+20h]
        append({ 0x48, 0x8B, 0x54, 0x24, 0x28 });         // mov rdx, [rsp+28h]
        append({ 0x4C, 0x8B, 0x44, 0x24, 0x30 });         // mov r8, [rsp+30h]
        append({ 0x4C, 0x8B, 0x4C, 0x24, 0x38 });         // mov r9, [rsp+38h]
        append({ 0x48, 0x83, 0xC4, 0x50 });               // add rsp, 50h

        code.insert(code.end(), stolenBytes, stolenBytes + stolenSize);
        append({ 0xE9, 0x00, 0x00, 0x00, 0x00 });         // jmp back
        return code;
    }

    // A detour may only replace the first bytes of a primary function: the image's pdata
    // and the OS unwinder (RtlLookupFunctionEntry) must both report rva as a start.
    bool IsVerifiedHookTarget(uintptr_t rva, const char* label)
    {
        if (MinimapImage::IsFunctionStartRva(MinimapImage::CurrentProcessImage(), rva) &&
            MinimapImage::IsFunctionStartInProcess(rva))
            return true;

        Log(std::string("[Minimap] refusing hook ") + label + ": rva " + Hex(rva) + " is not a function start");
        return false;
    }

    template <std::size_t N>
    Mem::Detour* InstallEntryHook(uintptr_t rva, const std::array<std::uint8_t, N>& expected, void* handler, const char* label)
    {
        if (rva == 0)
        {
            Log(std::string("[Minimap] hook unavailable for ") + label);
            return nullptr;
        }

        if (!IsVerifiedHookTarget(rva, label))
            return nullptr;

        const uintptr_t address = g_exeBase + rva;
        if (!ValidatePrologue(address, expected.data(), expected.size(), label))
            return nullptr;

        std::vector<std::uint8_t> shellcode = BuildEntryHookShellcode(expected.data(), expected.size());
        auto* detour = new Mem::Detour(address, shellcode.data(), shellcode.size(), false, expected.size() - 5);

        const std::size_t handlerImmediateOffset = 26;
        const std::size_t jumpImmediateOffset = shellcode.size() - 4;
        detour->shellcode->updateValue<std::uint64_t>(handlerImmediateOffset, reinterpret_cast<std::uint64_t>(handler));

        const uintptr_t jumpSource = detour->shellcode->data->address + jumpImmediateOffset + sizeof(std::uint32_t);
        const uintptr_t jumpTarget = address + expected.size();
        detour->shellcode->updateValue<std::uint32_t>(
            jumpImmediateOffset,
            static_cast<std::uint32_t>(jumpTarget - jumpSource)
        );

        return detour;
    }

    // Same as InstallEntryHook, but the stub also preserves xmm0-xmm3: the fog reveal
    // function takes its discovery range in xmm2 (MinimapImage::BuildEntryHookShellcodeSaveXmm).
    Mem::Detour* InstallEntryHookSaveXmm(uintptr_t rva, const std::uint8_t* prologue, std::size_t size, void* handler, const char* label)
    {
        if (rva == 0 || prologue == nullptr || size < 5)
        {
            Log(std::string("[Minimap] hook unavailable for ") + label);
            return nullptr;
        }

        if (!IsVerifiedHookTarget(rva, label))
            return nullptr;

        const uintptr_t address = g_exeBase + rva;
        if (!ValidatePrologue(address, prologue, size, label))
            return nullptr;

        std::vector<std::uint8_t> shellcode = MinimapImage::BuildEntryHookShellcodeSaveXmm(prologue, size);
        auto* detour = new Mem::Detour(address, shellcode.data(), shellcode.size(), false, size - 5);

        const std::size_t jumpImmediateOffset = shellcode.size() - 4;
        detour->shellcode->updateValue<std::uint64_t>(MinimapImage::kSaveXmmHandlerImmOffset, reinterpret_cast<std::uint64_t>(handler));

        const uintptr_t jumpSource = detour->shellcode->data->address + jumpImmediateOffset + sizeof(std::uint32_t);
        const uintptr_t jumpTarget = address + size;
        detour->shellcode->updateValue<std::uint32_t>(
            jumpImmediateOffset,
            static_cast<std::uint32_t>(jumpTarget - jumpSource)
        );

        return detour;
    }

    // Not installed on any current build (the loop is mid-function, so the gate refuses it).
    Mem::Detour* InstallMapMarkerVisibilityLoopHook(uintptr_t rva, void* handler)
    {
        if (rva == 0)
        {
            Log("[Minimap] hook unavailable for map_marker_visibility_loop");
            return nullptr;
        }

        if (!IsVerifiedHookTarget(rva, "map_marker_visibility_loop"))
            return nullptr;

        const uintptr_t address = g_exeBase + rva;
        if (!ValidatePrologue(address, g_mapMarkerVisibilityLoopExpected.data(), g_mapMarkerVisibilityLoopExpected.size(), "map_marker_visibility_loop"))
            return nullptr;

        std::vector<std::uint8_t> shellcode = BuildMapMarkerVisibilityLoopHookShellcode(
            g_mapMarkerVisibilityLoopExpected.data(),
            g_mapMarkerVisibilityLoopExpected.size()
        );
        auto* detour = new Mem::Detour(address, shellcode.data(), shellcode.size(), false, g_mapMarkerVisibilityLoopExpected.size() - 5);

        const std::size_t handlerImmediateOffset = 26;
        const std::size_t jumpImmediateOffset = shellcode.size() - 4;
        detour->shellcode->updateValue<std::uint64_t>(handlerImmediateOffset, reinterpret_cast<std::uint64_t>(handler));

        const uintptr_t jumpSource = detour->shellcode->data->address + jumpImmediateOffset + sizeof(std::uint32_t);
        const uintptr_t jumpTarget = address + g_mapMarkerVisibilityLoopExpected.size();
        detour->shellcode->updateValue<std::uint32_t>(
            jumpImmediateOffset,
            static_cast<std::uint32_t>(jumpTarget - jumpSource)
        );

        return detour;
    }

    float FixedToWorld(std::int64_t value)
    {
        return static_cast<float>(static_cast<double>(value) * FIXED_32_32_TO_WORLD);
    }

    std::int64_t WorldToFixed(float value)
    {
        return static_cast<std::int64_t>(static_cast<double>(value) / FIXED_32_32_TO_WORLD);
    }

    bool SameWaypoints(const std::vector<CapturedWaypoint>& left, const std::vector<CapturedWaypoint>& right)
    {
        if (left.size() != right.size())
            return false;

        for (std::size_t index = 0; index < left.size(); ++index)
        {
            if (left[index].id != right[index].id ||
                left[index].x != right[index].x ||
                left[index].y != right[index].y ||
                left[index].z != right[index].z ||
                std::memcmp(left[index].raw, right[index].raw, sizeof(left[index].raw)) != 0)
            {
                return false;
            }
        }

        return true;
    }

    bool SameNearbyMarkers(const std::vector<CapturedNearbyMarker>& left, const std::vector<CapturedNearbyMarker>& right)
    {
        if (left.size() != right.size())
            return false;

        for (std::size_t index = 0; index < left.size(); ++index)
        {
            if (left[index].kind != right[index].kind ||
                left[index].hasWorldPosition != right[index].hasWorldPosition ||
                left[index].x != right[index].x ||
                left[index].y != right[index].y ||
                left[index].z != right[index].z ||
                std::memcmp(left[index].raw, right[index].raw, sizeof(left[index].raw)) != 0)
            {
                return false;
            }
        }

        return true;
    }

    bool SameVisibleMapMarkerIdentity(const CapturedMapMarkerVisibility& left, const CapturedMapMarkerVisibility& right)
    {
        if (left.stateAddress != 0 && right.stateAddress != 0 && left.stateAddress == right.stateAddress)
            return true;

        if (left.markerAddress != 0 && right.markerAddress != 0 && left.markerAddress == right.markerAddress)
            return true;

        if (!left.hasWorldPosition || !right.hasWorldPosition)
            return false;

        const float dx = FixedToWorld(left.x) - FixedToWorld(right.x);
        const float dz = FixedToWorld(left.z) - FixedToWorld(right.z);
        if (dx * dx + dz * dz > 16.0f)
            return false;

        return left.kind == right.kind || left.markerId == right.markerId;
    }

    bool SameWaypointPosition(const CapturedWaypoint& left, const CapturedWaypoint& right)
    {
        const float dx = FixedToWorld(left.x) - FixedToWorld(right.x);
        const float dz = FixedToWorld(left.z) - FixedToWorld(right.z);
        return std::abs(dx) < 2.0f && std::abs(dz) < 2.0f;
    }

    void PushWaypointUnique(std::vector<CapturedWaypoint>& waypoints, const CapturedWaypoint& waypoint)
    {
        for (const CapturedWaypoint& existing : waypoints)
        {
            if (SameWaypointPosition(existing, waypoint))
                return;
        }

        waypoints.push_back(waypoint);
    }

    bool IsPlausibleWorldPosition(float x, float y, float z)
    {
        return std::abs(x) < 30000.0f &&
            std::abs(z) < 30000.0f &&
            y > -5000.0f &&
            y < 8000.0f &&
            (std::abs(x) > 1.0f || std::abs(z) > 1.0f);
    }

    bool TryDecodeFixedWorldPosition(const std::uint64_t* raw, std::int64_t& outX, std::int64_t& outY, std::int64_t& outZ)
    {
        for (int first = 0; first <= 2; ++first)
        {
            const std::int64_t x = static_cast<std::int64_t>(raw[first + 0]);
            const std::int64_t y = static_cast<std::int64_t>(raw[first + 1]);
            const std::int64_t z = static_cast<std::int64_t>(raw[first + 2]);
            if (IsPlausibleWorldPosition(FixedToWorld(x), FixedToWorld(y), FixedToWorld(z)))
            {
                outX = x;
                outY = y;
                outZ = z;
                return true;
            }
        }

        return false;
    }

    void NoteWorldData(const char* reason)
    {
        const DWORD now = GetTickCount();
        g_lastWorldDataTick.store(now);

        if (!g_worldSessionReady.exchange(true))
        {
            std::ostringstream oss;
            oss << "[Minimap] world session ready | reason=" << reason;
            Log(oss.str());
        }
    }

    bool HasRecentWorldData()
    {
        const DWORD lastWorldDataTick = g_lastWorldDataTick.load();
        return lastWorldDataTick != 0 && GetTickCount() - lastWorldDataTick <= WORLD_DATA_STALE_MS;
    }

    // Age of a GetTickCount() value another thread wrote. It may be newer than `now` (read
    // earlier): that is age 0, not 49 days.
    DWORD TickAgeMs(DWORD now, DWORD tick)
    {
        const LONG age = static_cast<LONG>(now - tick);
        return age > 0 ? static_cast<DWORD>(age) : 0;
    }

    bool HasFreshPlayerPosition()
    {
        std::lock_guard<std::mutex> lock(g_playerPositionMutex);
        return g_playerPosition.valid && TickAgeMs(GetTickCount(), g_playerPosition.lastUpdateTick) <= WORLD_DATA_STALE_MS;
    }

    bool ShouldDrawMinimapInWorld()
    {
        if (!g_minimapVisible.load())
            return false;

        CURSORINFO cursorInfo{};
        cursorInfo.cbSize = sizeof(cursorInfo);
        if (GetCursorInfo(&cursorInfo) && (cursorInfo.flags & CURSOR_SHOWING) != 0)
            return false;

        return HasFreshPlayerPosition() || g_debugForceFrame.load();
    }

    std::string ResolveGameLogPath()
    {
        char modulePath[MAX_PATH] = {};
        const DWORD length = GetModuleFileNameA(nullptr, modulePath, static_cast<DWORD>(sizeof(modulePath)));
        if (length == 0 || length >= sizeof(modulePath))
            return "enshrouded.log";

        char* slash = std::strrchr(modulePath, '\\');
        if (slash == nullptr)
            return "enshrouded.log";

        *(slash + 1) = '\0';
        return std::string(modulePath) + "enshrouded.log";
    }

    bool ReadFileTail(const std::string& path, DWORD maxBytes, std::string& outText)
    {
        HANDLE file = CreateFileA(
            path.c_str(),
            GENERIC_READ,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
            nullptr,
            OPEN_EXISTING,
            FILE_ATTRIBUTE_NORMAL,
            nullptr);

        if (file == INVALID_HANDLE_VALUE)
            return false;

        LARGE_INTEGER fileSize{};
        if (!GetFileSizeEx(file, &fileSize))
        {
            CloseHandle(file);
            return false;
        }

        const LONGLONG bytesToRead64 = MinValue<LONGLONG>(fileSize.QuadPart, static_cast<LONGLONG>(maxBytes));
        if (bytesToRead64 <= 0)
        {
            CloseHandle(file);
            outText.clear();
            return true;
        }

        LARGE_INTEGER distance{};
        distance.QuadPart = fileSize.QuadPart - bytesToRead64;
        if (!SetFilePointerEx(file, distance, nullptr, FILE_BEGIN))
        {
            CloseHandle(file);
            return false;
        }

        outText.assign(static_cast<std::size_t>(bytesToRead64), '\0');
        DWORD bytesRead = 0;
        const BOOL ok = ReadFile(file, &outText[0], static_cast<DWORD>(outText.size()), &bytesRead, nullptr);
        CloseHandle(file);
        if (!ok)
            return false;

        outText.resize(bytesRead);
        return true;
    }

    bool ReadWholeTextFile(const std::string& path, std::string& outText)
    {
        std::ifstream file(path, std::ios::binary);
        if (!file)
            return false;

        std::ostringstream buffer;
        buffer << file.rdbuf();
        outText = buffer.str();
        return true;
    }

    std::string ResolveShroudtopiaConfigPath(ModContext* modContext)
    {
        if (!g_shroudtopiaConfigPath.empty())
            return g_shroudtopiaConfigPath;

        if (modContext != nullptr && !modContext->shroudtopia.config_file.empty())
            return modContext->shroudtopia.config_file;

        char modulePath[MAX_PATH] = {};
        const DWORD length = GetModuleFileNameA(nullptr, modulePath, static_cast<DWORD>(sizeof(modulePath)));
        if (length == 0 || length >= sizeof(modulePath))
            return {};

        char* slash = std::strrchr(modulePath, '\\');
        if (slash == nullptr)
            return "shroudtopia.json";

        *(slash + 1) = '\0';
        return std::string(modulePath) + "shroudtopia.json";
    }

    bool TryFindJsonObjectBlock(const std::string& text, const char* key, std::size_t& outStart, std::size_t& outEnd)
    {
        const std::string keyToken = std::string("\"") + key + "\"";
        const std::size_t keyPos = text.find(keyToken);
        if (keyPos == std::string::npos)
            return false;

        const std::size_t colon = text.find(':', keyPos + keyToken.size());
        if (colon == std::string::npos)
            return false;

        const std::size_t openBrace = text.find('{', colon + 1);
        if (openBrace == std::string::npos)
            return false;

        bool inString = false;
        bool escaped = false;
        int depth = 0;
        for (std::size_t index = openBrace; index < text.size(); ++index)
        {
            const char ch = text[index];
            if (inString)
            {
                if (escaped)
                    escaped = false;
                else if (ch == '\\')
                    escaped = true;
                else if (ch == '"')
                    inString = false;
                continue;
            }

            if (ch == '"')
                inString = true;
            else if (ch == '{')
                ++depth;
            else if (ch == '}')
            {
                --depth;
                if (depth == 0)
                {
                    outStart = openBrace;
                    outEnd = index + 1;
                    return true;
                }
            }
        }

        return false;
    }

    bool TryFindJsonStringValue(const std::string& text, std::size_t start, std::size_t end, const char* key, std::string& outValue)
    {
        const std::string keyToken = std::string("\"") + key + "\"";
        const std::size_t keyPos = text.find(keyToken, start);
        if (keyPos == std::string::npos || keyPos >= end)
            return false;

        const std::size_t colon = text.find(':', keyPos + keyToken.size());
        if (colon == std::string::npos || colon >= end)
            return false;

        std::size_t valueStart = colon + 1;
        while (valueStart < end && (text[valueStart] == ' ' || text[valueStart] == '\t' || text[valueStart] == '\r' || text[valueStart] == '\n'))
            ++valueStart;

        if (valueStart >= end)
            return false;

        if (text[valueStart] == '"')
        {
            std::string value;
            bool escaped = false;
            for (std::size_t index = valueStart + 1; index < end; ++index)
            {
                const char ch = text[index];
                if (escaped)
                {
                    value.push_back(ch);
                    escaped = false;
                }
                else if (ch == '\\')
                    escaped = true;
                else if (ch == '"')
                {
                    outValue = value;
                    return true;
                }
                else
                    value.push_back(ch);
            }
            return false;
        }

        std::size_t valueEnd = valueStart;
        while (valueEnd < end && text[valueEnd] != ',' && text[valueEnd] != '}' && text[valueEnd] != '\r' && text[valueEnd] != '\n')
            ++valueEnd;

        while (valueEnd > valueStart && (text[valueEnd - 1] == ' ' || text[valueEnd - 1] == '\t'))
            --valueEnd;

        if (valueEnd <= valueStart)
            return false;

        outValue.assign(text.begin() + valueStart, text.begin() + valueEnd);
        return true;
    }

    MinimapConfigFile ReadMinimapConfigFile(ModContext* modContext)
    {
        MinimapConfigFile file;
        file.path = ResolveShroudtopiaConfigPath(modContext);
        file.valid = !file.path.empty() && ReadWholeTextFile(file.path, file.text) &&
            TryFindJsonObjectBlock(file.text, "minimap_mod", file.blockStart, file.blockEnd);
        return file;
    }

    bool TryReadMinimapConfigString(const MinimapConfigFile& file, const char* key, std::string& outValue, std::string& outSource)
    {
        if (!file.valid || key == nullptr || key[0] == '\0')
            return false;

        std::string value;
        if (!TryFindJsonStringValue(file.text, file.blockStart, file.blockEnd, key, value))
            return false;

        outValue = value;
        outSource = file.path;
        return true;
    }

    std::size_t LatestPatternPosition(const std::string& text, std::initializer_list<const char*> patterns)
    {
        std::size_t latest = std::string::npos;
        for (const char* pattern : patterns)
        {
            const std::size_t found = text.rfind(pattern);
            if (found != std::string::npos && (latest == std::string::npos || found > latest))
                latest = found;
        }

        return latest;
    }

    void CaveMapLogSink(const char* line)
    {
        if (line != nullptr)
            Log(line);
    }

    // Cave map world key (docs/cave-map.md 2.5), Update thread, from PollGameSessionLog while the
    // session is online: the game log's local save slot or Client_Online; after 60 s without
    // either, one full read of the log (cap 16 MB), else "default" (MinimapCaveMap::ResolveWorldKey,
    // tested in cave_map_test). cave_world wins (the module).
    bool ReadFullGameLog(void*, std::string& text)
    {
        return ReadFileTail(g_gameLogPath, 16u * 1024u * 1024u, text);
    }

    void ServiceCaveWorldKey(const std::string& tail, DWORD now)
    {
        if (!MinimapCaveMap::IsActive() || MinimapCaveMap::HasWorldKey())
            return;
        std::string key;
        const MinimapCaveMap::KeySource source = MinimapCaveMap::ResolveWorldKey(tail.data(), tail.size(), static_cast<std::uint32_t>(now),
            g_caveKeyWait, &ReadFullGameLog, nullptr, key);
        if (source != MinimapCaveMap::KeySource::None)
            MinimapCaveMap::NoteWorldKey(key, source);
    }

    void ClearLiveMarkers()
    {
        ++g_worldSessionGeneration;
        // All are safe from any thread; fog publishes an all-unexplored mask. The markers reset
        // also drops its UI state, which the waypoint and altar feeds read through.
        MinimapFog::ResetSession();
        MinimapMarkers::ResetSession();
        MinimapWaypoint::ResetSession();
        MinimapAltars::ResetSession();
        // Cave map first: it saves a dirty trail (waits <= 2 s for its worker), then clears the
        // view, the trail and the world key; the detector reset drops its sample ring.
        MinimapCaveMap::ResetSession(2000, &CaveMapLogSink);
        g_caveViewShown.store(false);
        g_caveKeyWait.Reset();
        MinimapCave::ResetSession();
        {
            std::lock_guard<std::mutex> lock(g_liveMarkerMutex);
            g_remotePlayers.clear();
            g_pings.clear();
        }
        {
            std::lock_guard<std::mutex> lock(g_waypointMutex);
            g_waypoints.clear();
            g_lastWaypointTick.store(0);
        }
    }

    void ResetWorldSessionFromLog()
    {
        const bool wasOnline = g_gameSessionOnline.exchange(false);
        const bool wasReady = g_worldSessionReady.exchange(false);
        g_lastWorldDataTick.store(0);
        g_playerCameraAddress.store(0);
        g_lastPlayerCameraScanTick = 0;
        g_lastRenderCameraScanTick = 0;
        ClearLiveMarkers();

        {
            std::lock_guard<std::mutex> lock(g_playerPositionMutex);
            g_playerPosition = {};
        }
        {
            std::lock_guard<std::mutex> lock(g_visibleMapMarkerMutex);
            g_visibleMapMarkers.clear();
        }
        if (wasOnline || wasReady)
            Log("[Minimap] world session closed | reason=game_session_log");
    }

    void PollGameSessionLog()
    {
        const DWORD now = GetTickCount();
        if (now - g_lastSessionLogPollTick < SESSION_LOG_POLL_MS)
            return;

        g_lastSessionLogPollTick = now;
        if (g_gameLogPath.empty())
            g_gameLogPath = ResolveGameLogPath();

        std::string tail;
        if (!ReadFileTail(g_gameLogPath, SESSION_LOG_TAIL_BYTES, tail))
            return;

        const std::size_t joined = LatestPatternPosition(tail, {
            "[SessionPlayer] finished transition from 'Local' to 'Local_InSession'",
            "[Session] finished transition from 'Lobby' to 'Client_Online'",
            "[play] start creation step LoadingScreenDone"
        });
        const std::size_t left = LatestPatternPosition(tail, {
            "[SessionPlayer] finished transition from 'Local_InSession' to 'Local'",
            "[Session] finished transition from 'Client_Online' to 'Lobby'",
            "[play] start destruction step Session"
        });

        if (joined != std::string::npos && (left == std::string::npos || joined > left))
        {
            const bool wasOnline = g_gameSessionOnline.exchange(true);
            if (!wasOnline)
            {
                g_minimapVisible.store(true);
                Log("[Minimap] game session detected from Enshrouded log");
            }
            ServiceCaveWorldKey(tail, now);
            return;
        }

        if (left != std::string::npos && (joined == std::string::npos || left > joined))
            ResetWorldSessionFromLog();
    }

    const char* PlayerPositionChannelName(std::uint32_t channel)
    {
        switch (channel)
        {
        case 1:
            return "ui_source";
        case 2:
            return "ui_local30";
        case 3:
            return "ui_state_camera";
        case 20:
            return "cached_client_camera";
        case 21:
            return "waypoint_root_camera";
        case 22:
            return "waypoint_child_camera";
        case 23:
            return "waypoint_direct_camera";
        case 24:
            return "render_context_camera";
        case 25:
            return "render_child_camera";
        case 30:
            return "local_player_camera_transform";
        default:
            return "unknown";
        }
    }

    bool TryScoreAgainstWorldAnchors(float worldX, float worldZ, float& outScore)
    {
        bool hasAnchor = false;
        float bestScore = 1000000000000.0f;

        {
            std::lock_guard<std::mutex> lock(g_waypointMutex);
            for (const CapturedWaypoint& waypoint : g_waypoints)
            {
                const float dx = FixedToWorld(waypoint.x) - worldX;
                const float dz = FixedToWorld(waypoint.z) - worldZ;
                bestScore = MinValue(bestScore, dx * dx + dz * dz);
                hasAnchor = true;
            }
        }

        {
            std::lock_guard<std::mutex> lock(g_nearbyMarkerMutex);
            for (const CapturedNearbyMarker& marker : g_nearbyMarkers)
            {
                if (!marker.hasWorldPosition)
                    continue;

                const float dx = FixedToWorld(marker.x) - worldX;
                const float dz = FixedToWorld(marker.z) - worldZ;
                bestScore = MinValue(bestScore, dx * dx + dz * dz);
                hasAnchor = true;
            }
        }

        outScore = hasAnchor ? bestScore : 0.0f;
        return hasAnchor;
    }

    bool IsAcceptablePlayerPositionCandidate(float worldX, float worldZ, float& outScore)
    {
        const bool hasAnchor = TryScoreAgainstWorldAnchors(worldX, worldZ, outScore);
        if (hasAnchor)
            return outScore <= 12000.0f * 12000.0f;

        if (worldX < -512.0f || worldZ < -512.0f ||
            worldX > REAL_MAP_WORLD_SIZE + 512.0f ||
            worldZ > REAL_MAP_WORLD_SIZE + 512.0f)
        {
            return false;
        }

        const float dx = worldX - REAL_MAP_WORLD_SIZE * 0.5f;
        const float dz = worldZ - REAL_MAP_WORLD_SIZE * 0.5f;
        outScore = dx * dx + dz * dz;
        return true;
    }

    struct PlayerPositionCandidate
    {
        std::int64_t x = 0;
        std::int64_t y = 0;
        std::int64_t z = 0;
        uintptr_t source = 0;
        std::uint32_t offset = 0;
        std::uint32_t channel = 0;
        float score = 0.0f;
        float headingRadians = 0.0f;
        bool hasHeading = false;
        bool valid = false;
    };

    bool TryCapturePlayerPositionFromBlock(uintptr_t base, std::uint32_t channel, std::size_t scanBytes, PlayerPositionCandidate& best)
    {
        if (base == 0 || scanBytes < sizeof(std::uint64_t) * 5)
            return false;

        bool captured = false;
        for (std::size_t offset = 0; offset + sizeof(std::uint64_t) * 5 <= scanBytes; offset += sizeof(std::uint64_t))
        {
            std::uint64_t raw[5] = {};
            if (!SafeRead(base + offset, raw, sizeof(raw)))
                continue;

            std::int64_t x = 0;
            std::int64_t y = 0;
            std::int64_t z = 0;
            if (!TryDecodeFixedWorldPosition(raw, x, y, z))
                continue;

            float score = 0.0f;
            if (!IsAcceptablePlayerPositionCandidate(FixedToWorld(x), FixedToWorld(z), score))
                continue;

            if (!best.valid || score < best.score)
            {
                best.x = x;
                best.y = y;
                best.z = z;
                best.source = base;
                best.offset = static_cast<std::uint32_t>(offset);
                best.channel = channel;
                best.score = score;
                best.valid = true;
            }
            captured = true;
        }

        return captured;
    }

    void PublishPlayerPosition(const CapturedPlayerPosition& position)
    {
        {
            std::lock_guard<std::mutex> lock(g_playerPositionMutex);
            // A heuristic UI/render candidate must not overwrite the local camera feed.
            if (g_directCameraTrackingSupported && position.channel != 30)
                return;
            g_playerPosition = position;
        }
        // Cave log and cave map: a relaxed load while both are off, else at most one Step per
        // 100 ms (never blocks).
        if (position.valid)
            MinimapCave::OnPosition(position.lastUpdateTick, position.x, position.y, position.z, position.channel,
                position.playerId);

        NoteWorldData("player_position");

        if (!g_debugLoggingEnabled.load())
            return;

        const DWORD now = position.lastUpdateTick;
        if (now - g_lastPlayerPositionSummaryTick < 3000)
            return;

        g_lastPlayerPositionSummaryTick = now;

        std::ostringstream oss;
        oss << "[Minimap] player/map position feed"
            << " | channel=" << PlayerPositionChannelName(position.channel)
            << " | source=" << Hex(position.source)
            << " | offset=0x" << std::hex << position.offset << std::dec
            << " | world=("
            << FixedToWorld(position.x) << ", "
            << FixedToWorld(position.y) << ", "
            << FixedToWorld(position.z) << ")"
            << " | heading=" << position.headingRadians
            << " | heading_valid=" << (position.hasHeading ? "yes" : "no");
        Log(oss.str());
    }

    bool TryGetPlayerPosition(CapturedPlayerPosition& outPosition)
    {
        std::lock_guard<std::mutex> lock(g_playerPositionMutex);
        if (!g_playerPosition.valid || TickAgeMs(GetTickCount(), g_playerPosition.lastUpdateTick) > WORLD_DATA_STALE_MS)
            return false;

        outPosition = g_playerPosition;
        return true;
    }

    // The last accepted sample whatever its age (TryGetPlayerPosition hides samples older than 15 s).
    bool PeekPlayerPosition(CapturedPlayerPosition& outPosition)
    {
        std::lock_guard<std::mutex> lock(g_playerPositionMutex);
        if (!g_playerPosition.valid)
            return false;
        outPosition = g_playerPosition;
        return true;
    }

    bool TryCapturePlayerPositionFromUiRecord(const UiRenderSetupIterationRecord& record)
    {
        PlayerPositionCandidate best{};
        TryCapturePlayerPositionFromBlock(reinterpret_cast<uintptr_t>(record.source), 1, 0x340, best);
        TryCapturePlayerPositionFromBlock(reinterpret_cast<uintptr_t>(record.local30), 2, 0x40, best);
        TryCapturePlayerPositionFromBlock(reinterpret_cast<uintptr_t>(record.state + 0x16158), 3, 0x40, best);

        if (!best.valid)
            return false;

        CapturedPlayerPosition position{};
        position.x = best.x;
        position.y = best.y;
        position.z = best.z;
        position.source = best.source;
        position.offset = best.offset;
        position.channel = best.channel;
        position.lastUpdateTick = GetTickCount();
        position.valid = true;
        PublishPlayerPosition(position);
        return true;
    }

    bool IsLikelyRuntimePointer(uintptr_t value)
    {
        return value > 0x10000 && value < 0x0000800000000000;
    }

    bool IsOnMapWorldPosition(float x, float y, float z)
    {
        return x > 1.0f && x < REAL_MAP_WORLD_SIZE + 64.0f &&
            z > 1.0f && z < REAL_MAP_WORLD_SIZE + 64.0f &&
            y > -2000.0f && y < 5000.0f;
    }

    // World-map, custom and tombstone markers are the game's own map UI lists, captured by
    // MinimapMarkers at the entry of clear_map_markers_for_ui. Tests replace the source.
    using WorldMapSnapshotSource = bool (*)(MinimapMarkers::Snapshot& snapshot, DWORD now);

    bool CopyWorldMapSnapshotFromModule(MinimapMarkers::Snapshot& snapshot, DWORD now)
    {
        return MinimapMarkers::CopySnapshot(snapshot, now);
    }

    WorldMapSnapshotSource g_worldMapSnapshotSource = &CopyWorldMapSnapshotFromModule;

    bool TryCopyWorldMapSnapshot(MinimapMarkers::Snapshot& snapshot, DWORD now)
    {
        // An invalid or stale snapshot draws no POIs at all (no static fallback here).
        return g_worldMapLayoutSupported.load() && g_worldMapSnapshotSource != nullptr &&
            g_worldMapSnapshotSource(snapshot, now) && snapshot.valid;
    }

    CapturedWorldMapMarker ToCapturedWorldMapMarker(const MinimapMarkers::MapMarker& marker)
    {
        CapturedWorldMapMarker captured{};
        captured.x = WorldToFixed(marker.x);
        captured.y = WorldToFixed(marker.y);
        captured.z = WorldToFixed(marker.z);
        captured.key = marker.key;
        captured.custom = marker.category == MinimapMarkers::Category::Custom;
        return captured;
    }

    // The world map hides list markers under fog of war unless their marker type sets
    // showAboveFogOfWar (not read here), so discovered entries (Visible, Completed) of the Main
    // and Extra lists need an explored position. Extra holds the big dungeons, which follow the
    // same rule as other dungeons. Hints (visibility 1, in either list) exist to point into
    // unexplored land and the game's knowledge state already filters them, so they pass,
    // as do player-made entries (custom pins) and tombstones; show_hint_markers still
    // governs hints. Fog that is not live counts as unexplored; debug_reveal_map lifts the gate.
    constexpr float WORLD_MARKER_FOG_THRESHOLD = 128.0f / 255.0f;

    bool IsWorldMapMarkerHiddenByFog(const MinimapMarkers::MapMarker& marker, bool fogLive)
    {
        if (marker.category == MinimapMarkers::Category::Custom || marker.category == MinimapMarkers::Category::Death ||
            marker.visibility == MinimapMarkers::Hint || g_debugRevealMap.load())
            return false;
        return !fogLive || MinimapFog::SampleRevealed(marker.x, marker.z) < WORLD_MARKER_FOG_THRESHOLD;
    }

    // Classic adapter: Main, Custom and Extra lists. Custom pins come first so they win
    // the deduplication against a coincident POI in BuildWorldPoints.
    std::vector<CapturedWorldMapMarker> CopyWorldMapMarkers(DWORD now)
    {
        std::vector<CapturedWorldMapMarker> markers;
        MinimapMarkers::Snapshot snapshot;
        if (!TryCopyWorldMapSnapshot(snapshot, now))
            return markers;

        const bool showHints = g_showHintMarkers.load();
        const bool fogLive = MinimapFog::IsLive();
        for (int pass = 0; pass < 2; ++pass)
            for (const MinimapMarkers::MapMarker& marker : snapshot.markers)
            {
                if (marker.category == MinimapMarkers::Category::Death ||
                    (marker.category == MinimapMarkers::Category::Custom) != (pass == 0))
                    continue;
                if (marker.visibility == MinimapMarkers::Hint && !showHints)
                    continue;
                if (IsWorldMapMarkerHiddenByFog(marker, fogLive))
                    continue;
                markers.push_back(ToCapturedWorldMapMarker(marker));
            }
        return markers;
    }

    std::vector<CapturedWorldMapMarker> CopyDeathMarkers(DWORD now)
    {
        std::vector<CapturedWorldMapMarker> deaths;
        if (!g_deathMarkerLayoutSupported || !g_showDeathMarkers.load())
            return deaths;

        MinimapMarkers::Snapshot snapshot;
        if (!TryCopyWorldMapSnapshot(snapshot, now))
            return deaths;

        for (const MinimapMarkers::MapMarker& marker : snapshot.markers)
            if (marker.category == MinimapMarkers::Category::Death)
                deaths.push_back(ToCapturedWorldMapMarker(marker));
        return deaths;
    }

    float QuaternionYawFromMemory(const float quaternion[4])
    {
        const float qx = quaternion[0];
        const float qy = quaternion[1];
        const float qz = quaternion[2];
        const float qw = quaternion[3];
        return std::atan2(2.0f * (qw * qy + qx * qz), 1.0f - 2.0f * (qy * qy + qz * qz));
    }

    bool TryPublishLocalCameraTransform(uintptr_t playerAddress, uintptr_t cameraAddress, std::uint32_t playerId = 0)
    {
        struct Transform
        {
            std::int64_t xyz[3];
            float quaternion[4];
        } player{}, camera{};
        static_assert(sizeof(Transform) == 0x28, "Unexpected transform prefix size");
        if (!SafeRead(playerAddress, &player, sizeof(player)) ||
            !SafeRead(cameraAddress, &camera, sizeof(camera)))
            return false;
        const float* q = camera.quaternion;
        const float normSq = q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3];
        const float dx = FixedToWorld(player.xyz[0]) - FixedToWorld(camera.xyz[0]);
        const float dz = FixedToWorld(player.xyz[2]) - FixedToWorld(camera.xyz[2]);
        if (!IsOnMapWorldPosition(FixedToWorld(player.xyz[0]), FixedToWorld(player.xyz[1]), FixedToWorld(player.xyz[2])) ||
            !IsOnMapWorldPosition(FixedToWorld(camera.xyz[0]), FixedToWorld(camera.xyz[1]), FixedToWorld(camera.xyz[2])) ||
            !std::isfinite(normSq) || normSq < 0.90f || normSq > 1.10f || dx * dx + dz * dz > 256.0f * 256.0f)
            return false;
        const float invNorm = 1.0f / std::sqrt(normSq);
        const float normalized[4] = { q[0] * invNorm, q[1] * invNorm, q[2] * invNorm, q[3] * invNorm };
        CapturedPlayerPosition position{};
        position.x = player.xyz[0];
        position.y = player.xyz[1];
        position.z = player.xyz[2];
        position.source = cameraAddress;
        position.channel = 30;
        position.playerId = playerId;
        position.headingRadians = QuaternionYawFromMemory(normalized);
        position.hasHeading = true;
        position.valid = true;
        position.lastUpdateTick = GetTickCount();
        PublishPlayerPosition(position);
        return true;
    }

    // verifiedId: the local player's entity id when the record is proven to be theirs, else 0.
    bool TryReadLocalCameraRecord(void* ctx, uintptr_t (&record)[10], std::uint32_t* verifiedId = nullptr)
    {
        if (verifiedId != nullptr)
            *verifiedId = 0;
        if (g_iterInit == nullptr || g_iterNext == nullptr || ctx == nullptr)
            return false;

        // The verified iterator mutates ctx+8. Only advance our private context.
        std::uint64_t privateContext[2] = {};
        if (!SafeRead(reinterpret_cast<uintptr_t>(ctx), privateContext, sizeof(privateContext)))
            return false;
        // LocalPlayerData (+0x18) and LocalPlayerCameraTransform (+0x30) are world resources:
        // every networked player's record points at them, and only the entity-id filter below
        // picks our own player. The first record stays as a display fallback when the filter finds
        // nobody or its layout is unknown; it is never verified (docs/loot-menu.md 9.9).
        uintptr_t fallback[10] = {};
        bool hasFallback = false;
        __try
        {
            g_iterInit(privateContext, record, sizeof(record));
            while (g_iterNext(privateContext, record, sizeof(record)))
            {
                const auto index = static_cast<std::uint32_t>(privateContext[1]);
                if (index == 0 || index > 256 || record[3] == 0)
                    break;
                if (!hasFallback && record[2] != 0 && record[6] != 0)
                {
                    std::memcpy(fallback, record, sizeof(fallback));
                    hasFallback = true;
                }
                if (g_cameraEntityList == 0)
                    continue;
                const auto entities = *reinterpret_cast<uintptr_t*>(privateContext[0] + g_cameraEntityList);
                const auto id = *reinterpret_cast<std::uint32_t*>(entities + (index - 1) * 0x10);
                // Same local-player filter used by player_camera_transform.
                if (id == *reinterpret_cast<std::uint32_t*>(record[3] + LocalPlayerLayout::kLocalIdOffset))
                {
                    if (verifiedId != nullptr)
                        *verifiedId = id;
                    return true;
                }
            }
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
        }

        if (!hasFallback)
            return false;
        std::memcpy(record, fallback, sizeof(fallback));
        return true;
    }

    // Timed entry handlers for the two live hooks; same 4-argument signature as the module
    // handlers they call. The fog reveal takes its range in xmm2, so its stub
    // (InstallEntryHookSaveXmm) saves xmm0-xmm3 around this call as before.
    void __fastcall TimedFogRevealEntry(void* fogOfWar, void* positionXZ, void* r8, void* r9)
    {
        ScopedTiming timing(kTimingFogReveal);
        MinimapFog::RevealEntryHandler(fogOfWar, positionXZ, r8, r9);
    }

    void __fastcall TimedClearEntry(void* ctx, void* rdx, void* r8, void* r9)
    {
        ScopedTiming timing(kTimingMarkerClear);
        MinimapMarkers::ClearEntryHandler(ctx, rdx, r8, r9);
    }

    void __fastcall CapturePlayerCameraTransformHook(void* ctx, void*, void*, void*)
    {
        ScopedTiming timing(kTimingCamera);
        uintptr_t record[10] = {};
        std::uint32_t playerId = 0;
        // player_camera_transform: +0x10 RenderTransform, +0x18 LocalPlayerData,
        // +0x30 LocalPlayerCameraTransform. Both transforms have fixed xyz + quaternion.
        const bool captured = TryReadLocalCameraRecord(ctx, record, &playerId) &&
            TryPublishLocalCameraTransform(record[2], record[6], playerId);
        static DWORD lastDiagnosticTick = 0;
        const DWORD now = GetTickCount();
        if (!captured && g_debugLoggingEnabled.load() && now - lastDiagnosticTick >= 5000)
        {
            lastDiagnosticTick = now;
            std::ostringstream message;
            message << "[Minimap] named camera awaiting valid transforms | player=" << Hex(record[2])
                << " | camera=" << Hex(record[6]) << " | record=";
            for (uintptr_t value : record)
                message << Hex(value) << ",";
            std::int64_t probe[3] = {};
            for (int slot = 0; slot < 10; ++slot)
            {
                if (record[slot] != 0 && SafeRead(record[slot], probe, sizeof(probe)))
                    message << " | [" << slot << "]=" << FixedToWorld(probe[0]) << "/" << FixedToWorld(probe[1]) << "/" << FixedToWorld(probe[2]);
            }
            Log(message.str());
        }
    }

    bool TryScoreCameraPosition(float worldX, float worldZ, std::uint32_t offset, float& outScore)
    {
        if (worldX < -512.0f || worldZ < -512.0f ||
            worldX > REAL_MAP_WORLD_SIZE + 512.0f ||
            worldZ > REAL_MAP_WORLD_SIZE + 512.0f)
        {
            return false;
        }

        outScore = static_cast<float>(offset);
        return true;
    }

    bool TryCaptureClientCameraAt(uintptr_t cameraAddress, uintptr_t source, std::uint32_t offset, std::uint32_t channel, PlayerPositionCandidate& best)
    {
        if (!IsLikelyRuntimePointer(cameraAddress))
            return false;

        std::int64_t x = 0;
        std::int64_t y = 0;
        std::int64_t z = 0;
        if (!SafeReadValue(cameraAddress + 0x00, x) ||
            !SafeReadValue(cameraAddress + 0x08, y) ||
            !SafeReadValue(cameraAddress + 0x10, z))
        {
            return false;
        }

        const float worldX = FixedToWorld(x);
        const float worldY = FixedToWorld(y);
        const float worldZ = FixedToWorld(z);
        if (!IsPlausibleWorldPosition(worldX, worldY, worldZ))
            return false;

        float orientation[4] = {};
        if (!SafeRead(cameraAddress + 0x18, orientation, sizeof(orientation)))
            return false;

        const float quaternionLengthSquared =
            orientation[0] * orientation[0] +
            orientation[1] * orientation[1] +
            orientation[2] * orientation[2] +
            orientation[3] * orientation[3];
        if (!std::isfinite(quaternionLengthSquared) || quaternionLengthSquared < 0.35f || quaternionLengthSquared > 1.75f)
            return false;

        float distance = 0.0f;
        float fovY = 0.0f;
        float aspect = 0.0f;
        float nearPlane = 0.0f;
        float farPlane = 0.0f;
        if (!SafeReadValue(cameraAddress + 0x28, distance) ||
            !SafeReadValue(cameraAddress + 0x2C, fovY) ||
            !SafeReadValue(cameraAddress + 0x30, aspect) ||
            !SafeReadValue(cameraAddress + 0x34, nearPlane) ||
            !SafeReadValue(cameraAddress + 0x38, farPlane))
        {
            return false;
        }

        if (!std::isfinite(distance) || !std::isfinite(fovY) || !std::isfinite(aspect) ||
            !std::isfinite(nearPlane) || !std::isfinite(farPlane))
        {
            return false;
        }

        if (distance < 0.0f || distance > 512.0f ||
            fovY < 0.10f || fovY > 3.20f ||
            aspect < 0.35f || aspect > 5.00f ||
            nearPlane < 0.0f || nearPlane > 32.0f ||
            farPlane <= nearPlane + 1.0f || farPlane < 16.0f || farPlane > 10000000.0f)
        {
            return false;
        }

        float score = 0.0f;
        if (!TryScoreCameraPosition(worldX, worldZ, offset, score))
            return false;

        if (!best.valid || score < best.score)
        {
            const float invLength = 1.0f / std::sqrt(quaternionLengthSquared);
            float normalized[4] = {
                orientation[0] * invLength,
                orientation[1] * invLength,
                orientation[2] * invLength,
                orientation[3] * invLength
            };

            best.x = x;
            best.y = y;
            best.z = z;
            best.source = source;
            best.offset = offset;
            best.channel = channel;
            best.score = score;
            best.headingRadians = QuaternionYawFromMemory(normalized);
            best.hasHeading = std::isfinite(best.headingRadians);
            best.valid = true;
        }

        return true;
    }

    bool TryCaptureCameraPositionFromBlock(uintptr_t base, std::uint32_t channel, std::size_t scanBytes, PlayerPositionCandidate& best)
    {
        if (!IsLikelyRuntimePointer(base) || scanBytes < CLIENT_CAMERA_SIZE)
            return false;

        bool captured = false;
        for (std::size_t offset = 0; offset + CLIENT_CAMERA_SIZE <= scanBytes; offset += sizeof(uintptr_t))
        {
            captured = TryCaptureClientCameraAt(base + offset, base, static_cast<std::uint32_t>(offset), channel, best) || captured;
        }

        return captured;
    }

    bool PublishBestPlayerPosition(const PlayerPositionCandidate& best)
    {
        if (!best.valid)
            return false;

        CapturedPlayerPosition position{};
        position.x = best.x;
        position.y = best.y;
        position.z = best.z;
        position.source = best.source;
        position.offset = best.offset;
        position.channel = best.channel;
        position.headingRadians = best.headingRadians;
        position.hasHeading = best.hasHeading;
        position.lastUpdateTick = GetTickCount();
        position.valid = true;
        PublishPlayerPosition(position);
        return true;
    }

    bool TryRefreshPlayerPositionFromCachedCamera()
    {
        const uintptr_t cachedCamera = g_playerCameraAddress.load();
        if (!IsLikelyRuntimePointer(cachedCamera))
            return false;

        PlayerPositionCandidate best{};
        if (!TryCaptureClientCameraAt(cachedCamera, cachedCamera, 0, 20, best))
        {
            g_playerCameraAddress.store(0);
            return false;
        }

        return PublishBestPlayerPosition(best);
    }

    void ScanCameraRootWithLimits(
        uintptr_t root,
        PlayerPositionCandidate& best,
        std::uint32_t rootChannel,
        std::uint32_t childChannel,
        std::size_t rootScanBytes,
        std::size_t pointerScanBytes,
        std::size_t childScanBytes)
    {
        if (!IsLikelyRuntimePointer(root))
            return;

        TryCaptureCameraPositionFromBlock(root, rootChannel, rootScanBytes, best);

        for (std::size_t pointerOffset = 0; pointerOffset + sizeof(uintptr_t) <= pointerScanBytes; pointerOffset += sizeof(uintptr_t))
        {
            uintptr_t child = 0;
            if (!SafeReadValue(root + pointerOffset, child) || !IsLikelyRuntimePointer(child))
                continue;

            TryCaptureCameraPositionFromBlock(child, childChannel, childScanBytes, best);
        }
    }

    void ScanCameraRoot(uintptr_t root, PlayerPositionCandidate& best)
    {
        ScanCameraRootWithLimits(
            root,
            best,
            21,
            22,
            PLAYER_CAMERA_ROOT_SCAN_BYTES,
            PLAYER_CAMERA_POINTER_SCAN_BYTES,
            PLAYER_CAMERA_CHILD_SCAN_BYTES);
    }

    bool TryCapturePlayerCameraFromRenderRoots()
    {
        if (g_directCameraTrackingSupported)
            return false;

        const DWORD now = GetTickCount();
        if (now - g_lastRenderCameraScanTick < RENDER_CAMERA_SCAN_INTERVAL_MS)
            return false;

        g_lastRenderCameraScanTick = now;

        PlayerPositionCandidate best{};
        const std::array<uintptr_t, 3> roots = {
            g_lastRenderContext.load(),
            g_lastGraphicsContext.load(),
            g_lastSwapchainState.load()
        };

        for (uintptr_t root : roots)
        {
            ScanCameraRootWithLimits(
                root,
                best,
                24,
                25,
                RENDER_CAMERA_ROOT_SCAN_BYTES,
                RENDER_CAMERA_POINTER_SCAN_BYTES,
                RENDER_CAMERA_CHILD_SCAN_BYTES);
        }

        if (!best.valid)
            return false;

        const uintptr_t cameraAddress = best.source + best.offset;
        if (IsLikelyRuntimePointer(cameraAddress))
            g_playerCameraAddress.store(cameraAddress);

        return PublishBestPlayerPosition(best);
    }

    bool TryCapturePlayerCameraFromWaypointRecord(const WaypointsUiIterationRecord& record)
    {
        if (g_directCameraTrackingSupported)
            return false;

        if (TryRefreshPlayerPositionFromCachedCamera())
            return true;

        const DWORD now = GetTickCount();
        if (now - g_lastPlayerCameraScanTick < PLAYER_CAMERA_SCAN_INTERVAL_MS)
            return false;

        g_lastPlayerCameraScanTick = now;

        PlayerPositionCandidate best{};
        const std::array<uintptr_t, 6> roots = {
            reinterpret_cast<uintptr_t>(record.unknown0),
            reinterpret_cast<uintptr_t>(record.unknown8),
            reinterpret_cast<uintptr_t>(record.state),
            reinterpret_cast<uintptr_t>(record.lookupContext),
            reinterpret_cast<uintptr_t>(record.pingEvents),
            reinterpret_cast<uintptr_t>(record.pingInputEvents)
        };

        for (uintptr_t root : roots)
            ScanCameraRoot(root, best);

        if (!best.valid)
            return false;

        const uintptr_t cameraAddress = best.source + best.offset;
        if (IsLikelyRuntimePointer(cameraAddress))
            g_playerCameraAddress.store(cameraAddress);

        return PublishBestPlayerPosition(best);
    }

    bool SameMarkerPosition(const CapturedNearbyMarker& left, const CapturedNearbyMarker& right)
    {
        if (!left.hasWorldPosition || !right.hasWorldPosition)
            return std::memcmp(left.raw, right.raw, sizeof(left.raw)) == 0;

        const float dx = FixedToWorld(left.x) - FixedToWorld(right.x);
        const float dz = FixedToWorld(left.z) - FixedToWorld(right.z);
        return std::abs(dx) < 2.0f && std::abs(dz) < 2.0f;
    }

    void PushNearbyMarkerUnique(std::vector<CapturedNearbyMarker>& markers, const CapturedNearbyMarker& marker)
    {
        for (const CapturedNearbyMarker& existing : markers)
        {
            if (SameMarkerPosition(existing, marker))
                return;
        }

        markers.push_back(marker);
    }

    bool TryReadNearbyMarker(uintptr_t entryAddress, std::uint32_t kind, CapturedNearbyMarker& marker)
    {
        marker = {};
        marker.kind = kind;
        if (!SafeRead(entryAddress, marker.raw, sizeof(marker.raw)))
            return false;

        marker.hasWorldPosition = TryDecodeFixedWorldPosition(marker.raw, marker.x, marker.y, marker.z);
        return true;
    }

    std::size_t CountDecodedMarkerPreview(std::uint8_t* entries, std::uint64_t count, std::size_t stride, std::uint32_t kind)
    {
        if (!IsLikelyRuntimePointer(reinterpret_cast<uintptr_t>(entries)) || count == 0 || count > NEARBY_MARKER_MAX_ENTRIES || stride < sizeof(std::uint64_t) * 3)
            return 0;

        const std::uint64_t previewCount = MinValue<std::uint64_t>(count, 5);
        std::size_t decoded = 0;
        for (std::uint64_t index = 0; index < previewCount; ++index)
        {
            CapturedNearbyMarker marker{};
            if (TryReadNearbyMarker(reinterpret_cast<uintptr_t>(entries + index * stride), kind, marker) && marker.hasWorldPosition)
                ++decoded;
        }

        return decoded;
    }

    void AppendNearbyMarkerEntriesWithStride(std::vector<CapturedNearbyMarker>& markers, std::uint8_t* entries, std::uint64_t count, std::uint32_t kind, std::size_t stride)
    {
        if (entries == nullptr || count == 0 || count > NEARBY_MARKER_MAX_ENTRIES)
            return;

        const std::uint64_t limitedCount = MinValue<std::uint64_t>(count, 96);
        markers.reserve(markers.size() + static_cast<std::size_t>(limitedCount));
        for (std::uint64_t index = 0; index < limitedCount; ++index)
        {
            CapturedNearbyMarker marker{};
            if (!TryReadNearbyMarker(reinterpret_cast<uintptr_t>(entries + index * stride), kind, marker))
                continue;

            PushNearbyMarkerUnique(markers, marker);
        }
    }

    void AppendNearbyMarkerEntries(std::vector<CapturedNearbyMarker>& markers, std::uint8_t* entries, std::uint64_t count, std::uint32_t kind)
    {
        AppendNearbyMarkerEntriesWithStride(markers, entries, count, kind, NEARBY_MARKER_ENTRY_STRIDE);
    }

    bool AppendNearbyMarkersFromCandidateArray(std::vector<CapturedNearbyMarker>& markers, std::uint8_t* entries, std::uint64_t count, std::uint32_t kind)
    {
        static const std::size_t kStrideCandidates[] = { 0x20, 0x28, 0x30, 0x38, 0x40, 0x48, 0x50, 0x60, 0x80 };
        for (std::size_t stride : kStrideCandidates)
        {
            if (CountDecodedMarkerPreview(entries, count, stride, kind) < 2)
                continue;

            AppendNearbyMarkerEntriesWithStride(markers, entries, count, kind, stride);
            return true;
        }

        return false;
    }

    void AppendNearbyMarkersFromObjectScan(uintptr_t objectAddress, std::size_t scanStart, std::size_t scanBytes, std::vector<CapturedNearbyMarker>& markers, std::uint32_t kind)
    {
        if (!IsLikelyRuntimePointer(objectAddress))
            return;

        const std::size_t scanEnd = scanStart + scanBytes;
        for (std::size_t pointerOffset = scanStart; pointerOffset + sizeof(uintptr_t) <= scanEnd; pointerOffset += sizeof(uintptr_t))
        {
            std::uint8_t* entries = nullptr;
            if (!SafeReadValue(objectAddress + pointerOffset, entries) ||
                !IsLikelyRuntimePointer(reinterpret_cast<uintptr_t>(entries)))
            {
                continue;
            }

            const std::size_t countStart = pointerOffset + sizeof(uintptr_t);
            const std::size_t countEnd = MinValue(scanEnd, pointerOffset + 0x28);
            for (std::size_t countOffset = countStart; countOffset + sizeof(std::uint32_t) <= countEnd; countOffset += sizeof(std::uint32_t))
            {
                std::uint32_t count32 = 0;
                if (!SafeReadValue(objectAddress + countOffset, count32) || count32 == 0 || count32 > NEARBY_MARKER_MAX_ENTRIES)
                    continue;

                if (AppendNearbyMarkersFromCandidateArray(markers, entries, count32, kind))
                    return;
            }
        }
    }

    void AppendNearbyMarkersFromState(std::uint8_t* state, std::vector<CapturedNearbyMarker>& markers)
    {
        std::uint8_t* entries = nullptr;
        std::uint64_t count = 0;
        if (SafeReadValue(reinterpret_cast<uintptr_t>(state + NEARBY_MARKER_ARRAY_OFFSET), entries) &&
            SafeReadValue(reinterpret_cast<uintptr_t>(state + NEARBY_MARKER_COUNT_OFFSET), count))
        {
            AppendNearbyMarkerEntries(markers, entries, count, 1);
        }

    }

    void AppendNearbyMarkersFromInputList(void* list, std::vector<CapturedNearbyMarker>& markers, std::uint32_t kind)
    {
        if (list == nullptr)
            return;

        std::uint8_t* entries = nullptr;
        std::uint32_t count = 0;
        const uintptr_t listAddress = reinterpret_cast<uintptr_t>(list);
        if (SafeReadValue(listAddress + INPUT_MARKER_ARRAY_OFFSET, entries) &&
            SafeReadValue(listAddress + INPUT_MARKER_COUNT_OFFSET, count))
        {
            AppendNearbyMarkerEntries(markers, entries, count, kind);
        }

        AppendNearbyMarkersFromObjectScan(reinterpret_cast<uintptr_t>(list), 0, DYNAMIC_MARKER_SCAN_BYTES, markers, kind + 10);
    }

    void PublishNearbyMarkers(std::vector<CapturedNearbyMarker>&& markers)
    {
        bool changed = false;
        std::size_t markerCount = 0;
        std::size_t decodedCount = 0;
        CapturedNearbyMarker firstDecoded{};
        bool hasFirstDecoded = false;
        {
            std::lock_guard<std::mutex> lock(g_nearbyMarkerMutex);
            changed = !SameNearbyMarkers(g_nearbyMarkers, markers);
            if (changed)
                g_nearbyMarkers = std::move(markers);

            markerCount = g_nearbyMarkers.size();
            for (const CapturedNearbyMarker& marker : g_nearbyMarkers)
            {
                if (marker.hasWorldPosition)
                {
                    ++decodedCount;
                    if (!hasFirstDecoded)
                    {
                        firstDecoded = marker;
                        hasFirstDecoded = true;
                    }
                }
            }
        }

        const DWORD now = GetTickCount();
        if (!g_debugLoggingEnabled.load())
            return;

        if (now - g_lastNearbySummaryTick < 5000)
            return;

        g_lastNearbySummaryTick = now;

        std::ostringstream oss;
        oss << "[Minimap] internal nearby marker feed: " << markerCount
            << " entries | decoded_world=" << decodedCount;
        if (hasFirstDecoded)
        {
            oss << " | first_kind=" << firstDecoded.kind
                << " | first world=("
                << FixedToWorld(firstDecoded.x) << ", "
                << FixedToWorld(firstDecoded.y) << ", "
                << FixedToWorld(firstDecoded.z) << ")"
                << " | first_raw="
                << std::hex << firstDecoded.raw[0] << ","
                << firstDecoded.raw[1] << ","
                << firstDecoded.raw[2] << ","
                << firstDecoded.raw[3] << ","
                << firstDecoded.raw[4] << std::dec;
        }
        Log(oss.str());
    }

    bool TryInitWaypointRecord(void* ctx, WaypointsUiIterationRecord& record)
    {
        __try
        {
            // Iteration helpers may update the cursor in the context.
            uintptr_t privateContext[2] = {};
            std::memcpy(privateContext, ctx, sizeof(privateContext));
            g_iterInit(privateContext, &record, static_cast<std::uint32_t>(sizeof(record)));
            record.unknown0 = ctx;
            return true;
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            return false;
        }
    }

    bool TryInitUiRenderSetupRecord(void* ctx, UiRenderSetupIterationRecord& record)
    {
        __try
        {
            g_iterInit(ctx, &record, static_cast<std::uint32_t>(sizeof(record)));
            return true;
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            return false;
        }
    }

    void PublishUiRenderSnapshot(const UiRenderSnapshot& snapshot)
    {
        if (!g_debugLoggingEnabled.load())
            return;

        const DWORD now = GetTickCount();
        if (now - g_lastUiRenderSummaryTick < 5000)
            return;

        g_lastUiRenderSummaryTick = now;

        std::ostringstream oss;
        oss << "[Minimap] internal UI render setup"
            << " | source=" << Hex(snapshot.source)
            << " | state=" << Hex(snapshot.state)
            << " | source_size=" << snapshot.sourceWidth << "x" << snapshot.sourceHeight
            << " | state_size=" << snapshot.stateWidth << "x" << snapshot.stateHeight;
        Log(oss.str());
    }

    bool TryCaptureUiRenderSetup(void* ctx)
    {
        if (g_directCameraTrackingSupported)
            return false;

        if (g_iterInit == nullptr || ctx == nullptr)
            return false;

        UiRenderSetupIterationRecord record{};
        if (!TryInitUiRenderSetupRecord(ctx, record))
            return false;

        if (record.source == nullptr || record.state == nullptr)
            return false;

        UiRenderSnapshot snapshot{};
        snapshot.source = reinterpret_cast<uintptr_t>(record.source);
        snapshot.state = reinterpret_cast<uintptr_t>(record.state);

        SafeReadValue(reinterpret_cast<uintptr_t>(record.source + 0x30C), snapshot.sourceWidth);
        SafeReadValue(reinterpret_cast<uintptr_t>(record.source + 0x304), snapshot.sourceHeight);
        SafeReadValue(reinterpret_cast<uintptr_t>(record.state + 0x16180), snapshot.stateWidth);
        SafeReadValue(reinterpret_cast<uintptr_t>(record.state + 0x16184), snapshot.stateHeight);

        PublishUiRenderSnapshot(snapshot);
        TryCapturePlayerPositionFromUiRecord(record);
        return true;
    }

    // Client 1076226 (not installed any more): update_ui_data's declared RenderTransform lookup.
    // Keep all foreign calls and pointer access on the ECS callback thread.
    // The POD output survives the SEH boundary; no foreign pointer is published.
    bool ReadRemotePlayers(void* ctx, MinimapLive::Marker* output, std::size_t& count, DWORD now)
    {
        count = 0;
        if (!g_liveMarkerLayoutSupported || !ctx || !g_iterInit || !g_getEcsWorld || !g_lookupComponent)
            return false;
        __try
        {
            uintptr_t privateContext[2] = {};
            uintptr_t record[19] = {};
            std::memcpy(privateContext, ctx, sizeof(privateContext));
            g_iterInit(privateContext, record, sizeof(record));
            if (!record[1] || !record[2] || !record[6])
                return false;
            const auto localId = *reinterpret_cast<const std::uint32_t*>(record[2] + 4);
            if (localId == 0 || localId > 1023)
                return false;
            const uintptr_t world = g_getEcsWorld(privateContext[0]);
            if (!world)
                return false;
            for (std::uint32_t id = 1; id <= 1023 && count < MinimapLive::MaxPlayers; ++id)
            {
                if (id == localId || *reinterpret_cast<const std::uint32_t*>(record[1] + (id - 1) * 0x60) != id)
                    continue;
                uintptr_t result[2] = {};
                g_lookupComponent(result, world, record[6], id);
                if (!result[0])
                    continue;
                std::int64_t xyz[3] = {};
                float quaternion[4] = {};
                if (!SafeRead(result[0], xyz, sizeof(xyz)) ||
                    !SafeRead(result[0] + 0x18, quaternion, sizeof(quaternion)) ||
                    !IsOnMapWorldPosition(FixedToWorld(xyz[0]), FixedToWorld(xyz[1]), FixedToWorld(xyz[2])))
                    continue;
                const float norm = quaternion[0] * quaternion[0] + quaternion[1] * quaternion[1] +
                    quaternion[2] * quaternion[2] + quaternion[3] * quaternion[3];
                if (!std::isfinite(norm) || norm < 0.90f || norm > 1.10f)
                    continue;
                const float scale = 1.0f / std::sqrt(norm);
                for (float& value : quaternion) value *= scale;
                output[count++] = { id, xyz[0], xyz[1], xyz[2], now, QuaternionYawFromMemory(quaternion) };
            }
            return true;
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            count = 0;
            return false;
        }
    }

    void __fastcall CapturePlayerUiDataHook(void* ctx, void*, void*, void*)
    {
        const DWORD now = GetTickCount();
        if (now - g_lastRemoteCaptureTick < 100)
            return;
        g_lastRemoteCaptureTick = now;
        MinimapLive::Marker markers[MinimapLive::MaxPlayers] = {};
        std::size_t count = 0;
        ReadRemotePlayers(ctx, markers, count, now);
        std::lock_guard<std::mutex> lock(g_liveMarkerMutex);
        g_remotePlayers.assign(markers, markers + count);
    }

    void CapturePingEvents(void* list, std::uint32_t excludedSender, DWORD now)
    {
        const uintptr_t address = reinterpret_cast<uintptr_t>(list);
        uintptr_t entries = 0;
        std::uint32_t count = 0;
        if (!address || !SafeReadValue(address + 0x18, entries) ||
            !SafeReadValue(address + 0x28, count) || !entries || count > 1024)
            return;
        std::lock_guard<std::mutex> lock(g_liveMarkerMutex);
        MinimapLive::Prune(g_pings, now, MinimapLive::PingLifetimeMs);
        for (std::uint32_t i = 0; i < count; ++i)
        {
            // UiPingEvent and UiPingInputEvent share a 0x28-byte layout.
            const uintptr_t entry = entries + i * 0x28;
            MinimapLive::Marker ping{};
            std::int64_t xyz[3] = {};
            if (!SafeReadValue(entry + 8, ping.id) || ping.id == 0 || ping.id > 1023 ||
                ping.id == excludedSender || !SafeRead(entry + 0x10, xyz, sizeof(xyz)) ||
                !IsOnMapWorldPosition(FixedToWorld(xyz[0]), FixedToWorld(xyz[1]), FixedToWorld(xyz[2])))
                continue;
            ping.x = xyz[0]; ping.y = xyz[1]; ping.z = xyz[2]; ping.updated = now;
            MinimapLive::UpsertPing(g_pings, ping);
        }
    }

    void CopyLiveMarkers(std::vector<MinimapLive::Marker>& players, std::vector<MinimapLive::Marker>& pings, DWORD now)
    {
        players.clear();
        pings.clear();
        std::lock_guard<std::mutex> lock(g_liveMarkerMutex);
        MinimapLive::Prune(g_remotePlayers, now, MinimapLive::PlayerStaleMs);
        MinimapLive::Prune(g_pings, now, MinimapLive::PingLifetimeMs);
        if (g_showOtherPlayers.load()) players = g_remotePlayers;
        if (g_showPings.load()) pings = g_pings;
    }

    bool TryReadLocalWaypoint(void* ctx, const WaypointsUiIterationRecord& record, CapturedWaypoint& waypoint)
    {
        if (!g_liveMarkerLayoutSupported || !ctx || !record.unknown8 || !record.lookupContext ||
            !g_getEcsWorld || !g_lookupComponent)
            return false;
        __try
        {
            const auto localId = *reinterpret_cast<const std::uint32_t*>(
                reinterpret_cast<uintptr_t>(record.unknown8) + 4);
            if (localId == 0 || localId > 1023)
                return false;
            const uintptr_t world = g_getEcsWorld(*static_cast<const uintptr_t*>(ctx));
            if (!world)
                return false;
            uintptr_t result[2] = {};
            g_lookupComponent(result, world, reinterpret_cast<uintptr_t>(record.lookupContext), localId);
            // PlayerWaypoint: enabled at +0, signed 32.32 coordinates at +8.
            // The UI player list is rebuilt before this system runs, so its
            // +0x48 active flags are still zero at our entry hook.
            if (!result[0] || !*reinterpret_cast<const std::uint8_t*>(result[0]))
                return false;
            std::int64_t xyz[3] = {};
            if (!SafeRead(result[0] + 8, xyz, sizeof(xyz)) ||
                !IsPlausibleWorldPosition(FixedToWorld(xyz[0]), FixedToWorld(xyz[1]), FixedToWorld(xyz[2])))
                return false;
            waypoint.id = localId;
            waypoint.x = xyz[0]; waypoint.y = xyz[1]; waypoint.z = xyz[2];
            return true;
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            return false;
        }
    }

    void PublishWaypoints(std::vector<CapturedWaypoint>&& waypoints)
    {
        bool changed = false;
        std::size_t waypointCount = 0;
        CapturedWaypoint firstWaypoint{};
        bool hasFirstWaypoint = false;
        {
            std::lock_guard<std::mutex> lock(g_waypointMutex);
            g_lastWaypointTick.store(GetTickCount());
            changed = !SameWaypoints(g_waypoints, waypoints);
            if (changed)
                g_waypoints = std::move(waypoints);

            waypointCount = g_waypoints.size();
            if (!g_waypoints.empty())
            {
                firstWaypoint = g_waypoints.front();
                hasFirstWaypoint = true;
            }
        }

        const DWORD now = GetTickCount();
        if (!g_debugLoggingEnabled.load())
            return;

        if (!changed && now - g_lastSummaryTick < 5000)
            return;

        g_lastSummaryTick = now;

        std::ostringstream oss;
        oss << "[Minimap] internal waypoint feed: " << waypointCount << " active";
        if (hasFirstWaypoint)
        {
            oss << " | first_id=" << firstWaypoint.id
                << " | first world=("
                << FixedToWorld(firstWaypoint.x) << ", "
                << FixedToWorld(firstWaypoint.y) << ", "
                << FixedToWorld(firstWaypoint.z) << ")";
        }
        Log(oss.str());
    }

    bool TryCaptureWaypointsFromPlayerWaypointsUi(void* ctx)
    {
        if (g_iterInit == nullptr || ctx == nullptr)
            return false;

        WaypointsUiIterationRecord record{};
        if (!TryInitWaypointRecord(ctx, record))
        {
            PublishWaypoints({});
            return false;
        }

        TryCapturePlayerCameraFromWaypointRecord(record);

        std::vector<CapturedNearbyMarker> nearbyMarkers;
        if (g_liveMarkerLayoutSupported)
        {
            std::uint32_t localId = 0;
            SafeReadValue(reinterpret_cast<uintptr_t>(record.unknown8) + 4, localId);
            const DWORD now = GetTickCount();
            CapturePingEvents(record.pingEvents, localId, now);
            CapturePingEvents(record.pingInputEvents, 0, now);

            CapturedWaypoint waypoint{};
            std::vector<CapturedWaypoint> waypoints;
            if (TryReadLocalWaypoint(ctx, record, waypoint))
                waypoints.push_back(waypoint);
            PublishWaypoints(std::move(waypoints));
            PublishNearbyMarkers({});
            return true;
        }

        std::uint8_t* state = record.state;
        if (state == nullptr)
        {
            PublishWaypoints({});
            return false;
        }
        if (g_showPings.load())
        {
            AppendNearbyMarkersFromState(state, nearbyMarkers);
            AppendNearbyMarkersFromInputList(record.pingEvents, nearbyMarkers, 2);
            AppendNearbyMarkersFromInputList(record.pingInputEvents, nearbyMarkers, 3);
        }
        PublishNearbyMarkers(std::move(nearbyMarkers));

        std::uint8_t* entries = nullptr;
        std::uint64_t count = 0;
        const std::size_t arrayOffset = g_directCameraTrackingSupported ? 0x305550 : WAYPOINT_ARRAY_OFFSET;
        if (!SafeReadValue(reinterpret_cast<uintptr_t>(state + arrayOffset), entries) ||
            !SafeReadValue(reinterpret_cast<uintptr_t>(state + arrayOffset + 8), count))
        {
            PublishWaypoints({});
            return false;
        }

        if (entries == nullptr || count == 0 || count > WAYPOINT_MAX_ENTRIES)
        {
            PublishWaypoints({});
            return true;
        }

        std::vector<CapturedWaypoint> waypoints;
        waypoints.reserve(static_cast<std::size_t>(std::min<std::uint64_t>(count, 64)));
        const std::size_t activeFlagOffsets[] = { WAYPOINT_ENTRY_ACTIVE_OFFSET, 0x40, 0x50, 0x58, 0x60 };

        for (std::uint64_t index = 0; index < count; ++index)
        {
            std::uint8_t* entry = entries + (index * WAYPOINT_ENTRY_STRIDE);

            CapturedWaypoint waypoint{};
            SafeRead(reinterpret_cast<uintptr_t>(entry), waypoint.raw, sizeof(waypoint.raw));
            if (!SafeReadValue(reinterpret_cast<uintptr_t>(entry + WAYPOINT_ENTRY_POSITION_OFFSET + 0x00), waypoint.x) ||
                !SafeReadValue(reinterpret_cast<uintptr_t>(entry + WAYPOINT_ENTRY_POSITION_OFFSET + 0x08), waypoint.y) ||
                !SafeReadValue(reinterpret_cast<uintptr_t>(entry + WAYPOINT_ENTRY_POSITION_OFFSET + 0x10), waypoint.z))
            {
                continue;
            }

            SafeReadValue(reinterpret_cast<uintptr_t>(entry), waypoint.id);
            if (!IsPlausibleWorldPosition(FixedToWorld(waypoint.x), FixedToWorld(waypoint.y), FixedToWorld(waypoint.z)))
                continue;

            bool active = waypoint.id != 0;
            for (std::size_t activeOffset : activeFlagOffsets)
            {
                std::uint8_t activeByte = 0;
                if (SafeReadValue(reinterpret_cast<uintptr_t>(entry + activeOffset), activeByte) && activeByte != 0)
                {
                    active = true;
                    break;
                }
            }

            if (!active)
                continue;

            PushWaypointUnique(waypoints, waypoint);
        }

        PublishWaypoints(std::move(waypoints));
        return true;
    }

    void __fastcall CaptureUiRenderSetupHook(void* ctx, void*, void*, void*)
    {
        TryCaptureUiRenderSetup(ctx);
    }

    void __fastcall CaptureWaypointsHook(void* ctx, void*, void*, void*)
    {
        if (!TryCaptureWaypointsFromPlayerWaypointsUi(ctx))
        {
            static DWORD lastFailureTick = 0;
            const DWORD now = GetTickCount();
            if (g_debugLoggingEnabled.load() && now - lastFailureTick >= 5000)
            {
                lastFailureTick = now;
                Log("[Minimap] awaiting internal player_waypoints_ui state");
            }
        }
    }

    void __fastcall CaptureRenderPresentFrameHook(void* renderContext, void*, void* swapchainState, void*)
    {
        const DWORD now = GetTickCount();
        if (now - g_lastRenderFrameSummaryTick < 5000)
            return;

        g_lastRenderFrameSummaryTick = now;

        uintptr_t table = 0;
        uintptr_t device = 0;
        uintptr_t graphicsContext = 0;
        uintptr_t queueState = 0;
        std::uint32_t queueIndex = 0;
        std::uint64_t presentCount = 0;
        uintptr_t presentSwapchains = 0;

        if (renderContext != nullptr)
        {
            SafeReadValue(reinterpret_cast<uintptr_t>(renderContext) + 0x08, table);
            SafeReadValue(reinterpret_cast<uintptr_t>(renderContext) + 0x10, device);
            SafeReadValue(reinterpret_cast<uintptr_t>(renderContext) + 0x28, graphicsContext);
        }

        g_lastRenderContext.store(reinterpret_cast<uintptr_t>(renderContext));
        g_lastVulkanDevice.store(device);
        g_lastGraphicsContext.store(graphicsContext);
        g_lastSwapchainState.store(reinterpret_cast<uintptr_t>(swapchainState));

        if (table != 0)
            TryInstallVulkanTableHooks(table);

        if (graphicsContext != 0)
        {
            SafeReadValue(graphicsContext + 0xD98, queueState);
            SafeReadValue(graphicsContext + 0xDFC, queueIndex);
            g_lastVulkanQueueFamilyIndex.store(queueIndex);
        }

        if (swapchainState != nullptr)
        {
            SafeReadValue(reinterpret_cast<uintptr_t>(swapchainState) + 0x120, presentCount);
            SafeReadValue(reinterpret_cast<uintptr_t>(swapchainState) + 0x118, presentSwapchains);
        }

        if (!g_debugLoggingEnabled.load())
            return;

        std::ostringstream oss;
        oss << "[Minimap] render present frame"
            << " | render_context=" << Hex(reinterpret_cast<uintptr_t>(renderContext))
            << " | table=" << Hex(table)
            << " | device=" << Hex(device)
            << " | graphics_context=" << Hex(graphicsContext)
            << " | queue_state=" << Hex(queueState)
            << " | queue_index=" << queueIndex
            << " | swapchain_state=" << Hex(reinterpret_cast<uintptr_t>(swapchainState))
            << " | present_count=" << presentCount
            << " | present_swapchains=" << Hex(presentSwapchains);
        Log(oss.str());
    }

    bool ReadVulkanTableFunction(uintptr_t table, std::size_t offset, uintptr_t& outValue)
    {
        outValue = 0;
        if (table == 0)
            return false;
        return SafeReadValue(table + offset, outValue);
    }

    bool IsReadablePage(DWORD protect)
    {
        if ((protect & PAGE_GUARD) != 0 || (protect & PAGE_NOACCESS) != 0)
            return false;

        switch (protect & 0xFF)
        {
        case PAGE_READONLY:
        case PAGE_READWRITE:
        case PAGE_WRITECOPY:
        case PAGE_EXECUTE_READ:
        case PAGE_EXECUTE_READWRITE:
        case PAGE_EXECUTE_WRITECOPY:
            return true;
        default:
            return false;
        }
    }

    bool WritePointer(uintptr_t address, uintptr_t value)
    {
        DWORD oldProtect = 0;
        if (!VirtualProtect(reinterpret_cast<void*>(address), sizeof(value), PAGE_READWRITE, &oldProtect))
            return false;

        bool wrote = false;
        __try
        {
            *reinterpret_cast<uintptr_t*>(address) = value;
            wrote = true;
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            wrote = false;
        }

        DWORD ignored = 0;
        VirtualProtect(reinterpret_cast<void*>(address), sizeof(value), oldProtect, &ignored);
        return wrote;
    }

    SwapchainRuntimeInfo* FindSwapchainLocked(uintptr_t handle)
    {
        auto found = std::find_if(
            g_swapchains.begin(),
            g_swapchains.end(),
            [handle](const SwapchainRuntimeInfo& info)
            {
                return info.handle == handle;
            });

        return found != g_swapchains.end() ? &(*found) : nullptr;
    }

    bool TryCopySwapchainCreateInfo(const VkSwapchainCreateInfoKHR* createInfo, VkSwapchainCreateInfoKHR& outInfo)
    {
        if (createInfo == nullptr)
            return false;

        return SafeReadValue(reinterpret_cast<uintptr_t>(createInfo), outInfo);
    }

    void ForgetSwapchainLocked(uintptr_t handle)
    {
        g_swapchains.erase(
            std::remove_if(
                g_swapchains.begin(),
                g_swapchains.end(),
                [handle](const SwapchainRuntimeInfo& existing)
                {
                    return existing.handle == handle;
                }),
            g_swapchains.end());
    }

    void RememberSwapchainCreate(void* device, const VkSwapchainCreateInfoKHR* createInfo, void* swapchain, std::int32_t result)
    {
        if (result != 0 || swapchain == nullptr)
            return;

        const uintptr_t handle = reinterpret_cast<uintptr_t>(swapchain);
        VkSwapchainCreateInfoKHR info{};
        const bool known = TryCopySwapchainCreateInfo(createInfo, info);

        std::lock_guard<std::mutex> lock(g_swapchainMutex);
        if (!known)
        {
            // Handles are reused: an older record would give this swapchain a wrong color space.
            ForgetSwapchainLocked(handle);
            return;
        }
        if (info.oldSwapchain != nullptr)
            ForgetSwapchainLocked(reinterpret_cast<uintptr_t>(info.oldSwapchain));

        SwapchainRuntimeInfo* runtime = FindSwapchainLocked(handle);
        if (runtime == nullptr)
        {
            g_swapchains.push_back({});
            runtime = &g_swapchains.back();
        }

        runtime->handle = handle;
        runtime->device = reinterpret_cast<uintptr_t>(device);
        runtime->generation = ++g_swapchainGeneration;
        runtime->createInfoKnown = true;
        runtime->format = info.imageFormat;
        runtime->colorSpace = info.imageColorSpace;
        runtime->width = info.imageExtent.width;
        runtime->height = info.imageExtent.height;
        runtime->minImageCount = info.minImageCount;
        runtime->imageCount = 0;
        runtime->images.clear();
    }

    void RememberSwapchainImages(void* device, void* swapchain, std::uint32_t* count, void* images, std::int32_t result)
    {
        if (result != 0 || swapchain == nullptr || count == nullptr)
            return;

        std::uint32_t imageCount = 0;
        if (!SafeReadValue(reinterpret_cast<uintptr_t>(count), imageCount) || imageCount > 16)
            return;

        std::vector<uintptr_t> imageHandles;
        if (images != nullptr && imageCount != 0)
        {
            imageHandles.resize(imageCount);
            if (!SafeRead(reinterpret_cast<uintptr_t>(images), imageHandles.data(), sizeof(uintptr_t) * imageHandles.size()))
                imageHandles.clear();
        }

        std::lock_guard<std::mutex> lock(g_swapchainMutex);
        const uintptr_t handle = reinterpret_cast<uintptr_t>(swapchain);
        SwapchainRuntimeInfo* runtime = FindSwapchainLocked(handle);
        if (runtime == nullptr)
        {
            g_swapchains.push_back({});
            runtime = &g_swapchains.back();
            runtime->handle = handle;
        }

        if (device != nullptr)
            runtime->device = reinterpret_cast<uintptr_t>(device);

        runtime->imageCount = imageCount;
        if (!imageHandles.empty())
            runtime->images = std::move(imageHandles);
    }

    bool TryGetSwapchainSnapshot(uintptr_t handle, SwapchainRuntimeInfo& outInfo)
    {
        std::lock_guard<std::mutex> lock(g_swapchainMutex);
        SwapchainRuntimeInfo* runtime = FindSwapchainLocked(handle);
        if (runtime == nullptr)
            return false;

        outInfo = *runtime;
        return true;
    }

    // True when BuildVulkanMinimapRendererLocked can draw on this swapchain as it is now. Nothing
    // is remembered, so a recreated swapchain counts at once, also while no frame draws anything.
    bool HasSupportedOutput(uintptr_t swapchain)
    {
        std::lock_guard<std::mutex> lock(g_swapchainMutex);
        const SwapchainRuntimeInfo* runtime = FindSwapchainLocked(swapchain);
        return runtime != nullptr &&
            MinimapColor::Classify(runtime->createInfoKnown, runtime->format, runtime->colorSpace) != MinimapColor::Output::Off;
    }

    std::size_t FindVulkanTableOffset(uintptr_t table, uintptr_t function)
    {
        if (table == 0 || function == 0)
            return static_cast<std::size_t>(-1);

        for (std::size_t offset = 0; offset <= VULKAN_DEVICE_TABLE_SCAN_LIMIT; offset += sizeof(uintptr_t))
        {
            uintptr_t current = 0;
            if (SafeReadValue(table + offset, current) && current == function)
                return offset;
        }

        return static_cast<std::size_t>(-1);
    }

    void AppendFunctionLookup(std::ostringstream& oss, uintptr_t table, GetDeviceProcAddrFn getDeviceProcAddr, void* device, const char* name)
    {
        const uintptr_t pointer = reinterpret_cast<uintptr_t>(getDeviceProcAddr(device, name));
        const std::size_t offset = FindVulkanTableOffset(table, pointer);

        oss << " | " << name << "=" << Hex(pointer);
        if (offset != static_cast<std::size_t>(-1))
            oss << "@" << Hex(static_cast<uintptr_t>(offset));
        else if (pointer != 0)
            oss << "@external";
        else
            oss << "@missing";
    }

    void TryScanVulkanDeviceFunctions()
    {
        const DWORD now = GetTickCount();
        if (g_vulkanFunctionOffsetsLogged || now - g_lastVulkanFunctionScanTick < 10000)
            return;

        std::lock_guard<std::mutex> lock(g_vulkanFunctionScanMutex);
        if (g_vulkanFunctionOffsetsLogged || now - g_lastVulkanFunctionScanTick < 10000)
            return;

        g_lastVulkanFunctionScanTick = now;

        const uintptr_t table = g_vulkanDeviceTable.load();
        const uintptr_t device = g_lastVulkanDevice.load();
        if (table == 0 || device == 0)
            return;

        uintptr_t getDeviceProcAddrValue = 0;
        if (!ReadVulkanTableFunction(table, VULKAN_TABLE_GET_DEVICE_PROC_ADDR_OFFSET, getDeviceProcAddrValue) ||
            getDeviceProcAddrValue == 0)
        {
            return;
        }

        auto* getDeviceProcAddr = reinterpret_cast<GetDeviceProcAddrFn>(getDeviceProcAddrValue);
        void* deviceHandle = reinterpret_cast<void*>(device);

        const std::array<const char*, 30> names = {
            "vkCreateCommandPool",
            "vkDestroyCommandPool",
            "vkAllocateCommandBuffers",
            "vkFreeCommandBuffers",
            "vkBeginCommandBuffer",
            "vkEndCommandBuffer",
            "vkResetCommandBuffer",
            "vkCreateImageView",
            "vkDestroyImageView",
            "vkCreateRenderPass",
            "vkDestroyRenderPass",
            "vkCreateFramebuffer",
            "vkDestroyFramebuffer",
            "vkCreateShaderModule",
            "vkDestroyShaderModule",
            "vkCreatePipelineLayout",
            "vkDestroyPipelineLayout",
            "vkCreateGraphicsPipelines",
            "vkDestroyPipeline",
            "vkCreateSemaphore",
            "vkDestroySemaphore",
            "vkDeviceWaitIdle",
            "vkQueueSubmit",
            "vkCmdBeginRenderPass",
            "vkCmdEndRenderPass",
            "vkCmdSetViewport",
            "vkCmdSetScissor",
            "vkCmdBindPipeline",
            "vkCmdDraw",
            "vkCmdClearAttachments"
        };

        std::ostringstream oss;
        oss << "[Minimap] Vulkan renderer function offsets"
            << " | table=" << Hex(table)
            << " | device=" << Hex(device)
            << " | getDeviceProcAddr=" << Hex(getDeviceProcAddrValue)
            << "@" << Hex(static_cast<uintptr_t>(VULKAN_TABLE_GET_DEVICE_PROC_ADDR_OFFSET));

        int inLine = 0;
        for (const char* name : names)
        {
            if (inLine == 4)
            {
                Log(oss.str());
                oss.str("");
                oss.clear();
                oss << "[Minimap] Vulkan renderer function offsets";
                inLine = 0;
            }

            AppendFunctionLookup(oss, table, getDeviceProcAddr, deviceHandle, name);
            ++inLine;
        }

        if (inLine != 0)
            Log(oss.str());

        g_vulkanFunctionOffsetsLogged = true;
    }

    bool IsExecutableAddress(uintptr_t address)
    {
        if (address == 0)
            return false;

        MEMORY_BASIC_INFORMATION info{};
        if (VirtualQuery(reinterpret_cast<const void*>(address), &info, sizeof(info)) != sizeof(info))
            return false;

        if (info.State != MEM_COMMIT)
            return false;

        const DWORD protect = info.Protect & 0xFF;
        return protect == PAGE_EXECUTE ||
            protect == PAGE_EXECUTE_READ ||
            protect == PAGE_EXECUTE_READWRITE ||
            protect == PAGE_EXECUTE_WRITECOPY;
    }

    GetDeviceProcAddrFn GetExportedVulkanGetDeviceProcAddr()
    {
        HMODULE vulkanModule = GetModuleHandleW(L"vulkan-1.dll");
        if (vulkanModule == nullptr)
            vulkanModule = LoadLibraryW(L"vulkan-1.dll");

        if (vulkanModule == nullptr)
            return nullptr;

        auto* proc = reinterpret_cast<GetDeviceProcAddrFn>(GetProcAddress(vulkanModule, "vkGetDeviceProcAddr"));
        return IsExecutableAddress(reinterpret_cast<uintptr_t>(proc)) ? proc : nullptr;
    }

    GetDeviceProcAddrFn GetTableVulkanGetDeviceProcAddr(uintptr_t table)
    {
        uintptr_t getDeviceProcAddrValue = 0;
        if (!ReadVulkanTableFunction(table, VULKAN_TABLE_GET_DEVICE_PROC_ADDR_OFFSET, getDeviceProcAddrValue) ||
            !IsExecutableAddress(getDeviceProcAddrValue))
        {
            return nullptr;
        }

        return reinterpret_cast<GetDeviceProcAddrFn>(getDeviceProcAddrValue);
    }

    void* ResolveDeviceFunctionPtr(GetDeviceProcAddrFn getDeviceProcAddr, void* device, const char* name)
    {
        if (getDeviceProcAddr == nullptr || device == nullptr || name == nullptr)
            return nullptr;

        __try
        {
            void* pointer = getDeviceProcAddr(device, name);
            return IsExecutableAddress(reinterpret_cast<uintptr_t>(pointer)) ? pointer : nullptr;
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            return nullptr;
        }
    }

    template <typename T>
    T ResolveDeviceFunction(GetDeviceProcAddrFn getDeviceProcAddr, void* device, const char* name)
    {
        return reinterpret_cast<T>(ResolveDeviceFunctionPtr(getDeviceProcAddr, device, name));
    }

    bool LoadVulkanRendererFnsWithResolver(VulkanRendererFns& fns, void* device, GetDeviceProcAddrFn getDeviceProcAddr)
    {
        if (getDeviceProcAddr == nullptr)
            return false;

        const uintptr_t originalGetImages = g_originalGetSwapchainImages.load();
        fns.getSwapchainImages = originalGetImages != 0
            ? reinterpret_cast<GetSwapchainImagesFn>(originalGetImages)
            : ResolveDeviceFunction<GetSwapchainImagesFn>(getDeviceProcAddr, device, "vkGetSwapchainImagesKHR");

        fns.createImageView = ResolveDeviceFunction<CreateImageViewFn>(getDeviceProcAddr, device, "vkCreateImageView");
        fns.destroyImageView = ResolveDeviceFunction<DestroyImageViewFn>(getDeviceProcAddr, device, "vkDestroyImageView");
        fns.createRenderPass = ResolveDeviceFunction<CreateRenderPassFn>(getDeviceProcAddr, device, "vkCreateRenderPass");
        fns.destroyRenderPass = ResolveDeviceFunction<DestroyRenderPassFn>(getDeviceProcAddr, device, "vkDestroyRenderPass");
        fns.createFramebuffer = ResolveDeviceFunction<CreateFramebufferFn>(getDeviceProcAddr, device, "vkCreateFramebuffer");
        fns.destroyFramebuffer = ResolveDeviceFunction<DestroyFramebufferFn>(getDeviceProcAddr, device, "vkDestroyFramebuffer");
        fns.createCommandPool = ResolveDeviceFunction<CreateCommandPoolFn>(getDeviceProcAddr, device, "vkCreateCommandPool");
        fns.destroyCommandPool = ResolveDeviceFunction<DestroyCommandPoolFn>(getDeviceProcAddr, device, "vkDestroyCommandPool");
        fns.allocateCommandBuffers = ResolveDeviceFunction<AllocateCommandBuffersFn>(getDeviceProcAddr, device, "vkAllocateCommandBuffers");
        fns.resetCommandBuffer = ResolveDeviceFunction<ResetCommandBufferFn>(getDeviceProcAddr, device, "vkResetCommandBuffer");
        fns.beginCommandBuffer = ResolveDeviceFunction<BeginCommandBufferFn>(getDeviceProcAddr, device, "vkBeginCommandBuffer");
        fns.endCommandBuffer = ResolveDeviceFunction<EndCommandBufferFn>(getDeviceProcAddr, device, "vkEndCommandBuffer");
        fns.cmdBeginRenderPass = ResolveDeviceFunction<CmdBeginRenderPassFn>(getDeviceProcAddr, device, "vkCmdBeginRenderPass");
        fns.cmdEndRenderPass = ResolveDeviceFunction<CmdEndRenderPassFn>(getDeviceProcAddr, device, "vkCmdEndRenderPass");
        fns.cmdClearAttachments = ResolveDeviceFunction<CmdClearAttachmentsFn>(getDeviceProcAddr, device, "vkCmdClearAttachments");
        fns.createBuffer = ResolveDeviceFunction<CreateBufferFn>(getDeviceProcAddr, device, "vkCreateBuffer");
        fns.destroyBuffer = ResolveDeviceFunction<DestroyBufferFn>(getDeviceProcAddr, device, "vkDestroyBuffer");
        fns.getBufferMemoryRequirements = ResolveDeviceFunction<GetBufferMemoryRequirementsFn>(getDeviceProcAddr, device, "vkGetBufferMemoryRequirements");
        fns.createImage = ResolveDeviceFunction<CreateImageFn>(getDeviceProcAddr, device, "vkCreateImage");
        fns.destroyImage = ResolveDeviceFunction<DestroyImageFn>(getDeviceProcAddr, device, "vkDestroyImage");
        fns.getImageMemoryRequirements = ResolveDeviceFunction<GetImageMemoryRequirementsFn>(getDeviceProcAddr, device, "vkGetImageMemoryRequirements");
        fns.allocateMemory = ResolveDeviceFunction<AllocateMemoryFn>(getDeviceProcAddr, device, "vkAllocateMemory");
        fns.freeMemory = ResolveDeviceFunction<FreeMemoryFn>(getDeviceProcAddr, device, "vkFreeMemory");
        fns.bindBufferMemory = ResolveDeviceFunction<BindBufferMemoryFn>(getDeviceProcAddr, device, "vkBindBufferMemory");
        fns.bindImageMemory = ResolveDeviceFunction<BindImageMemoryFn>(getDeviceProcAddr, device, "vkBindImageMemory");
        fns.mapMemory = ResolveDeviceFunction<MapMemoryFn>(getDeviceProcAddr, device, "vkMapMemory");
        fns.unmapMemory = ResolveDeviceFunction<UnmapMemoryFn>(getDeviceProcAddr, device, "vkUnmapMemory");
        fns.createSampler = ResolveDeviceFunction<CreateSamplerFn>(getDeviceProcAddr, device, "vkCreateSampler");
        fns.destroySampler = ResolveDeviceFunction<DestroySamplerFn>(getDeviceProcAddr, device, "vkDestroySampler");
        fns.createShaderModule = ResolveDeviceFunction<CreateShaderModuleFn>(getDeviceProcAddr, device, "vkCreateShaderModule");
        fns.destroyShaderModule = ResolveDeviceFunction<DestroyShaderModuleFn>(getDeviceProcAddr, device, "vkDestroyShaderModule");
        fns.createDescriptorSetLayout = ResolveDeviceFunction<CreateDescriptorSetLayoutFn>(getDeviceProcAddr, device, "vkCreateDescriptorSetLayout");
        fns.destroyDescriptorSetLayout = ResolveDeviceFunction<DestroyDescriptorSetLayoutFn>(getDeviceProcAddr, device, "vkDestroyDescriptorSetLayout");
        fns.createDescriptorPool = ResolveDeviceFunction<CreateDescriptorPoolFn>(getDeviceProcAddr, device, "vkCreateDescriptorPool");
        fns.destroyDescriptorPool = ResolveDeviceFunction<DestroyDescriptorPoolFn>(getDeviceProcAddr, device, "vkDestroyDescriptorPool");
        fns.allocateDescriptorSets = ResolveDeviceFunction<AllocateDescriptorSetsFn>(getDeviceProcAddr, device, "vkAllocateDescriptorSets");
        fns.updateDescriptorSets = ResolveDeviceFunction<UpdateDescriptorSetsFn>(getDeviceProcAddr, device, "vkUpdateDescriptorSets");
        fns.createPipelineLayout = ResolveDeviceFunction<CreatePipelineLayoutFn>(getDeviceProcAddr, device, "vkCreatePipelineLayout");
        fns.destroyPipelineLayout = ResolveDeviceFunction<DestroyPipelineLayoutFn>(getDeviceProcAddr, device, "vkDestroyPipelineLayout");
        fns.createGraphicsPipelines = ResolveDeviceFunction<CreateGraphicsPipelinesFn>(getDeviceProcAddr, device, "vkCreateGraphicsPipelines");
        fns.destroyPipeline = ResolveDeviceFunction<DestroyPipelineFn>(getDeviceProcAddr, device, "vkDestroyPipeline");
        fns.cmdPipelineBarrier = ResolveDeviceFunction<CmdPipelineBarrierFn>(getDeviceProcAddr, device, "vkCmdPipelineBarrier");
        fns.cmdCopyBufferToImage = ResolveDeviceFunction<CmdCopyBufferToImageFn>(getDeviceProcAddr, device, "vkCmdCopyBufferToImage");
        fns.cmdBindPipeline = ResolveDeviceFunction<CmdBindPipelineFn>(getDeviceProcAddr, device, "vkCmdBindPipeline");
        fns.cmdBindDescriptorSets = ResolveDeviceFunction<CmdBindDescriptorSetsFn>(getDeviceProcAddr, device, "vkCmdBindDescriptorSets");
        fns.cmdPushConstants = ResolveDeviceFunction<CmdPushConstantsFn>(getDeviceProcAddr, device, "vkCmdPushConstants");
        fns.cmdDraw = ResolveDeviceFunction<CmdDrawFn>(getDeviceProcAddr, device, "vkCmdDraw");
        fns.createSemaphore = ResolveDeviceFunction<CreateSemaphoreFn>(getDeviceProcAddr, device, "vkCreateSemaphore");
        fns.destroySemaphore = ResolveDeviceFunction<DestroySemaphoreFn>(getDeviceProcAddr, device, "vkDestroySemaphore");
        fns.createFence = ResolveDeviceFunction<CreateFenceFn>(getDeviceProcAddr, device, "vkCreateFence");
        fns.destroyFence = ResolveDeviceFunction<DestroyFenceFn>(getDeviceProcAddr, device, "vkDestroyFence");
        fns.getFenceStatus = ResolveDeviceFunction<GetFenceStatusFn>(getDeviceProcAddr, device, "vkGetFenceStatus");
        fns.resetFences = ResolveDeviceFunction<ResetFencesFn>(getDeviceProcAddr, device, "vkResetFences");
        fns.queueSubmit = ResolveDeviceFunction<QueueSubmitFn>(getDeviceProcAddr, device, "vkQueueSubmit");
        fns.deviceWaitIdle = ResolveDeviceFunction<DeviceWaitIdleFn>(getDeviceProcAddr, device, "vkDeviceWaitIdle");
        fns.waitForFences = ResolveDeviceFunction<WaitForFencesFn>(getDeviceProcAddr, device, "vkWaitForFences");
        return fns.Ready();
    }

    bool TryLoadVulkanRendererFns(VulkanRendererFns& fns, void* device)
    {
        VulkanRendererFns tableFns{};
        GetDeviceProcAddrFn tableGetDeviceProcAddr = GetTableVulkanGetDeviceProcAddr(g_vulkanDeviceTable.load());
        if (LoadVulkanRendererFnsWithResolver(tableFns, device, tableGetDeviceProcAddr))
        {
            fns = tableFns;
            return true;
        }

        VulkanRendererFns exportedFns{};
        GetDeviceProcAddrFn exportedGetDeviceProcAddr = GetExportedVulkanGetDeviceProcAddr();
        if (exportedGetDeviceProcAddr != tableGetDeviceProcAddr &&
            LoadVulkanRendererFnsWithResolver(exportedFns, device, exportedGetDeviceProcAddr))
        {
            fns = exportedFns;
            LogRendererThrottled("[Minimap] Vulkan device functions resolved via vulkan-1.dll export fallback");
            return true;
        }

        return false;
    }

    void LogRendererThrottled(const std::string& message)
    {
        const DWORD now = GetTickCount();
        if (now - g_lastVulkanRendererLogTick < 5000)
            return;

        g_lastVulkanRendererLogTick = now;
        Log(message);
    }

    std::string JoinPath(const std::string& base, const std::string& name);
    std::string GetExecutableDirectory();
    void EnsureMinimapFrameLoaded();
    void EnsureRealMapLoaded();
    void EnsureMinimapIconsLoaded();
    void EnsurePlayerArrowLoaded();
    void EnsureMapLayersLoaded();

    bool TryReadBinaryFile(const std::string& path, std::vector<std::uint8_t>& bytes)
    {
        std::ifstream file(path, std::ios::binary | std::ios::ate);
        if (!file)
            return false;

        const std::streamoff size = file.tellg();
        if (size <= 0 || size > 1024 * 1024)
            return false;

        file.seekg(0, std::ios::beg);
        bytes.resize(static_cast<std::size_t>(size));
        return file.read(reinterpret_cast<char*>(bytes.data()), bytes.size()).good();
    }

    void AddFrameShaderCandidates(std::vector<std::string>& candidates, const std::string& directory, const char* name)
    {
        candidates.push_back(JoinPath(directory, name));
    }

    bool TryReadFrameShader(const char* name, std::vector<std::uint8_t>& bytes)
    {
        std::vector<std::string> candidates;
        if (g_modContext != nullptr && !g_modContext->shroudtopia.mod_folder.empty())
        {
            const std::string modRoot = JoinPath(g_modContext->shroudtopia.mod_folder, "minimap_mod");
            AddFrameShaderCandidates(candidates, modRoot, name);
            AddFrameShaderCandidates(candidates, JoinPath(modRoot, "assets"), name);
        }

        const std::string gameDir = GetExecutableDirectory();
        if (!gameDir.empty())
        {
            const std::string installedModRoot = JoinPath(JoinPath(JoinPath(gameDir, "mods"), "minimap_mod"), "");
            AddFrameShaderCandidates(candidates, installedModRoot, name);
            AddFrameShaderCandidates(candidates, JoinPath(installedModRoot, "assets"), name);
        }

        AddFrameShaderCandidates(candidates, "", name);

        for (const std::string& path : candidates)
        {
            if (TryReadBinaryFile(path, bytes))
                return true;
        }

        return false;
    }

    bool TryCreateShaderModule(VulkanMinimapRenderer& renderer, const std::vector<std::uint8_t>& bytes, void** shaderModule)
    {
        *shaderModule = nullptr;
        if (bytes.empty() || (bytes.size() % sizeof(std::uint32_t)) != 0)
            return false;

        std::vector<std::uint32_t> words(bytes.size() / sizeof(std::uint32_t));
        std::memcpy(words.data(), bytes.data(), bytes.size());

        VkShaderModuleCreateInfo shaderInfo{};
        shaderInfo.codeSize = bytes.size();
        shaderInfo.pCode = words.data();
        return renderer.fns.createShaderModule(
            reinterpret_cast<void*>(renderer.device),
            &shaderInfo,
            nullptr,
            shaderModule) == VK_SUCCESS && *shaderModule != nullptr;
    }

    bool TryAllocateMemoryByTrial(VulkanMinimapRenderer& renderer, const VkMemoryRequirements& requirements, bool requireMappable, void** memory, void** mapped)
    {
        *memory = nullptr;
        if (mapped != nullptr)
            *mapped = nullptr;

        void* device = reinterpret_cast<void*>(renderer.device);
        for (std::uint32_t index = 0; index < 32; ++index)
        {
            if ((requirements.memoryTypeBits & (1u << index)) == 0)
                continue;

            VkMemoryAllocateInfo alloc{};
            alloc.allocationSize = requirements.size;
            alloc.memoryTypeIndex = index;

            void* candidate = nullptr;
            if (renderer.fns.allocateMemory(device, &alloc, nullptr, &candidate) != VK_SUCCESS || candidate == nullptr)
                continue;

            void* mappedCandidate = nullptr;
            if (requireMappable)
            {
                if (renderer.fns.mapMemory(device, candidate, 0, requirements.size, 0, &mappedCandidate) != VK_SUCCESS || mappedCandidate == nullptr)
                {
                    renderer.fns.freeMemory(device, candidate, nullptr);
                    continue;
                }
            }

            *memory = candidate;
            if (mapped != nullptr)
                *mapped = mappedCandidate;
            return true;
        }

        return false;
    }

    bool TryCreateTexturedFrameResourcesLocked(VulkanMinimapRenderer& renderer)
    {
        if (renderer.frameTextureReady)
            return true;
        if (!renderer.fns.TextureReady())
            return false;

        EnsureMinimapFrameLoaded();

        std::vector<std::uint8_t> rgba;
        int textureWidth = 0;
        int textureHeight = 0;
        {
            std::lock_guard<std::mutex> lock(g_minimapFrameMutex);
            if (!g_minimapFrame.loaded || g_minimapFrame.rgba.empty() || g_minimapFrame.width <= 0 || g_minimapFrame.height <= 0)
                return false;

            rgba = g_minimapFrame.rgba;
            textureWidth = g_minimapFrame.width;
            textureHeight = g_minimapFrame.height;
        }

        void* device = reinterpret_cast<void*>(renderer.device);
        const std::uint64_t textureBytes = static_cast<std::uint64_t>(rgba.size());

        VkBufferCreateInfo bufferInfo{};
        bufferInfo.size = textureBytes;
        bufferInfo.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
        void* stagingBuffer = nullptr;
        if (renderer.fns.createBuffer(device, &bufferInfo, nullptr, &stagingBuffer) != VK_SUCCESS || stagingBuffer == nullptr)
            return false;

        VkMemoryRequirements bufferRequirements{};
        renderer.fns.getBufferMemoryRequirements(device, stagingBuffer, &bufferRequirements);
        void* stagingMemory = nullptr;
        void* mapped = nullptr;
        if (!TryAllocateMemoryByTrial(renderer, bufferRequirements, true, &stagingMemory, &mapped))
        {
            renderer.fns.destroyBuffer(device, stagingBuffer, nullptr);
            return false;
        }
        std::memcpy(mapped, rgba.data(), rgba.size());
        renderer.fns.unmapMemory(device, stagingMemory);
        if (renderer.fns.bindBufferMemory(device, stagingBuffer, stagingMemory, 0) != VK_SUCCESS)
        {
            renderer.fns.freeMemory(device, stagingMemory, nullptr);
            renderer.fns.destroyBuffer(device, stagingBuffer, nullptr);
            return false;
        }

        VkImageCreateInfo imageInfo{};
        imageInfo.extent.width = static_cast<std::uint32_t>(textureWidth);
        imageInfo.extent.height = static_cast<std::uint32_t>(textureHeight);
        imageInfo.extent.depth = 1;
        void* textureImage = nullptr;
        if (renderer.fns.createImage(device, &imageInfo, nullptr, &textureImage) != VK_SUCCESS || textureImage == nullptr)
        {
            renderer.fns.freeMemory(device, stagingMemory, nullptr);
            renderer.fns.destroyBuffer(device, stagingBuffer, nullptr);
            return false;
        }

        VkMemoryRequirements imageRequirements{};
        renderer.fns.getImageMemoryRequirements(device, textureImage, &imageRequirements);
        void* textureMemory = nullptr;
        if (!TryAllocateMemoryByTrial(renderer, imageRequirements, false, &textureMemory, nullptr) ||
            renderer.fns.bindImageMemory(device, textureImage, textureMemory, 0) != VK_SUCCESS)
        {
            if (textureMemory != nullptr)
                renderer.fns.freeMemory(device, textureMemory, nullptr);
            renderer.fns.destroyImage(device, textureImage, nullptr);
            renderer.fns.freeMemory(device, stagingMemory, nullptr);
            renderer.fns.destroyBuffer(device, stagingBuffer, nullptr);
            return false;
        }

        VkImageViewCreateInfo textureViewInfo{};
        textureViewInfo.image = textureImage;
        textureViewInfo.format = VK_FORMAT_R8G8B8A8_UNORM;
        textureViewInfo.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        textureViewInfo.subresourceRange.levelCount = 1;
        textureViewInfo.subresourceRange.layerCount = 1;
        void* textureImageView = nullptr;
        if (renderer.fns.createImageView(device, &textureViewInfo, nullptr, &textureImageView) != VK_SUCCESS || textureImageView == nullptr)
            return false;

        VkSamplerCreateInfo samplerInfo{};
        void* sampler = nullptr;
        if (renderer.fns.createSampler(device, &samplerInfo, nullptr, &sampler) != VK_SUCCESS || sampler == nullptr)
            return false;

        VkDescriptorSetLayoutBinding binding{};
        VkDescriptorSetLayoutCreateInfo setLayoutInfo{};
        setLayoutInfo.bindingCount = 1;
        setLayoutInfo.pBindings = &binding;
        void* setLayout = nullptr;
        if (renderer.fns.createDescriptorSetLayout(device, &setLayoutInfo, nullptr, &setLayout) != VK_SUCCESS || setLayout == nullptr)
            return false;

        VkDescriptorPoolSize poolSize{};
        VkDescriptorPoolCreateInfo poolInfo{};
        poolInfo.maxSets = 1;
        poolInfo.poolSizeCount = 1;
        poolInfo.pPoolSizes = &poolSize;
        void* descriptorPool = nullptr;
        if (renderer.fns.createDescriptorPool(device, &poolInfo, nullptr, &descriptorPool) != VK_SUCCESS || descriptorPool == nullptr)
            return false;

        void* descriptorSet = nullptr;
        void* setLayoutForAlloc = setLayout;
        VkDescriptorSetAllocateInfo setAlloc{};
        setAlloc.descriptorPool = descriptorPool;
        setAlloc.descriptorSetCount = 1;
        setAlloc.pSetLayouts = &setLayoutForAlloc;
        if (renderer.fns.allocateDescriptorSets(device, &setAlloc, &descriptorSet) != VK_SUCCESS || descriptorSet == nullptr)
            return false;

        VkDescriptorImageInfo imageDescriptor{};
        imageDescriptor.sampler = sampler;
        imageDescriptor.imageView = textureImageView;
        imageDescriptor.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        VkWriteDescriptorSet write{};
        write.dstSet = descriptorSet;
        write.descriptorCount = 1;
        write.pImageInfo = &imageDescriptor;
        renderer.fns.updateDescriptorSets(device, 1, &write, 0, nullptr);

        // HDR10: same vertex shader, texture and descriptor, but a built-in fragment shader
        // (shaders/classic_frame_hdr.hlsl) with premultiplied output and the white level.
        const bool hdr = renderer.output == MinimapColor::Output::Hdr10;
        std::vector<std::uint8_t> vertexShader;
        std::vector<std::uint8_t> fragmentShader;
        if (!TryReadFrameShader("embervale_minimap_frame.vert.spv", vertexShader) ||
            (!hdr && !TryReadFrameShader("embervale_minimap_frame.frag.spv", fragmentShader)))
        {
            return false;
        }
        if (hdr)
        {
            const auto* code = reinterpret_cast<const std::uint8_t*>(MinimapGpu::kClassicFrameHdrFragSpv);
            fragmentShader.assign(code, code + MinimapGpu::kClassicFrameHdrFragSpvSize);
        }

        void* vertexModule = nullptr;
        void* fragmentModule = nullptr;
        if (!TryCreateShaderModule(renderer, vertexShader, &vertexModule) ||
            !TryCreateShaderModule(renderer, fragmentShader, &fragmentModule))
        {
            if (vertexModule != nullptr)
                renderer.fns.destroyShaderModule(device, vertexModule, nullptr);
            if (fragmentModule != nullptr)
                renderer.fns.destroyShaderModule(device, fragmentModule, nullptr);
            return false;
        }

        VkPushConstantRange pushRanges[2]{};
        pushRanges[0].stageFlags = VK_SHADER_STAGE_VERTEX_BIT;
        pushRanges[0].size = sizeof(float) * 8;
        pushRanges[1].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
        pushRanges[1].offset = pushRanges[0].size;
        pushRanges[1].size = sizeof(float);
        void* setLayoutForPipeline = setLayout;
        VkPipelineLayoutCreateInfo pipelineLayoutInfo{};
        pipelineLayoutInfo.setLayoutCount = 1;
        pipelineLayoutInfo.pSetLayouts = &setLayoutForPipeline;
        pipelineLayoutInfo.pushConstantRangeCount = hdr ? 2 : 1;
        pipelineLayoutInfo.pPushConstantRanges = pushRanges;
        void* pipelineLayout = nullptr;
        if (renderer.fns.createPipelineLayout(device, &pipelineLayoutInfo, nullptr, &pipelineLayout) != VK_SUCCESS || pipelineLayout == nullptr)
        {
            renderer.fns.destroyShaderModule(device, vertexModule, nullptr);
            renderer.fns.destroyShaderModule(device, fragmentModule, nullptr);
            return false;
        }

        VkPipelineShaderStageCreateInfo stages[2]{};
        stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
        stages[0].module = vertexModule;
        stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
        stages[1].module = fragmentModule;

        VkPipelineVertexInputStateCreateInfo vertexInput{};
        VkPipelineInputAssemblyStateCreateInfo inputAssembly{};
        VkViewport viewport{};
        viewport.width = static_cast<float>(renderer.width);
        viewport.height = static_cast<float>(renderer.height);
        VkRect2D scissor{};
        scissor.extent.width = renderer.width;
        scissor.extent.height = renderer.height;
        VkPipelineViewportStateCreateInfo viewportState{};
        viewportState.viewportCount = 1;
        viewportState.pViewports = &viewport;
        viewportState.scissorCount = 1;
        viewportState.pScissors = &scissor;
        VkPipelineRasterizationStateCreateInfo raster{};
        VkPipelineMultisampleStateCreateInfo multisample{};
        VkPipelineColorBlendAttachmentState blendAttachment{};
        blendAttachment.blendEnable = 1;
        blendAttachment.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
        blendAttachment.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        blendAttachment.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
        blendAttachment.dstAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
        if (hdr)
        {
            blendAttachment.srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
            blendAttachment.srcAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;     // keep the swapchain alpha
            blendAttachment.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
        }
        VkPipelineColorBlendStateCreateInfo blend{};
        blend.attachmentCount = 1;
        blend.pAttachments = &blendAttachment;

        VkGraphicsPipelineCreateInfo pipelineInfo{};
        pipelineInfo.stageCount = 2;
        pipelineInfo.pStages = stages;
        pipelineInfo.pVertexInputState = &vertexInput;
        pipelineInfo.pInputAssemblyState = &inputAssembly;
        pipelineInfo.pViewportState = &viewportState;
        pipelineInfo.pRasterizationState = &raster;
        pipelineInfo.pMultisampleState = &multisample;
        pipelineInfo.pColorBlendState = &blend;
        pipelineInfo.layout = pipelineLayout;
        pipelineInfo.renderPass = reinterpret_cast<void*>(renderer.renderPass);

        void* pipeline = nullptr;
        const bool pipelineOk = renderer.fns.createGraphicsPipelines(device, nullptr, 1, &pipelineInfo, nullptr, &pipeline) == VK_SUCCESS && pipeline != nullptr;
        renderer.fns.destroyShaderModule(device, vertexModule, nullptr);
        renderer.fns.destroyShaderModule(device, fragmentModule, nullptr);
        if (!pipelineOk)
            return false;

        renderer.frameStagingBuffer = reinterpret_cast<uintptr_t>(stagingBuffer);
        renderer.frameStagingMemory = reinterpret_cast<uintptr_t>(stagingMemory);
        renderer.frameTextureImage = reinterpret_cast<uintptr_t>(textureImage);
        renderer.frameTextureMemory = reinterpret_cast<uintptr_t>(textureMemory);
        renderer.frameTextureImageView = reinterpret_cast<uintptr_t>(textureImageView);
        renderer.frameSampler = reinterpret_cast<uintptr_t>(sampler);
        renderer.frameDescriptorSetLayout = reinterpret_cast<uintptr_t>(setLayout);
        renderer.frameDescriptorPool = reinterpret_cast<uintptr_t>(descriptorPool);
        renderer.frameDescriptorSet = reinterpret_cast<uintptr_t>(descriptorSet);
        renderer.framePipelineLayout = reinterpret_cast<uintptr_t>(pipelineLayout);
        renderer.framePipeline = reinterpret_cast<uintptr_t>(pipeline);
        renderer.frameTextureWidth = static_cast<std::uint32_t>(textureWidth);
        renderer.frameTextureHeight = static_cast<std::uint32_t>(textureHeight);
        renderer.frameTextureUploadPending = true;
        renderer.frameTextureReady = true;
        return true;
    }

    // waitForDeviceIdle=false is only for a renderer none of whose work reached a queue:
    // vkDeviceWaitIdle needs every queue of the game's device, not just the presenting one.
    void DestroyVulkanMinimapRendererLocked(bool waitForDeviceIdle = true)
    {
        void* device = reinterpret_cast<void*>(g_renderer.device);
        const VulkanRendererFns fns = g_renderer.fns;

        if (waitForDeviceIdle && device != nullptr && fns.deviceWaitIdle != nullptr)
            fns.deviceWaitIdle(device);

        if (g_renderer.pergament)
            g_renderer.pergament->Destroy();
        if (g_renderer.menu)
            g_renderer.menu->Destroy();

        if (device != nullptr)
        {
            if (g_renderer.framePipeline != 0 && fns.destroyPipeline != nullptr)
                fns.destroyPipeline(device, reinterpret_cast<void*>(g_renderer.framePipeline), nullptr);
            if (g_renderer.framePipelineLayout != 0 && fns.destroyPipelineLayout != nullptr)
                fns.destroyPipelineLayout(device, reinterpret_cast<void*>(g_renderer.framePipelineLayout), nullptr);
            if (g_renderer.frameDescriptorPool != 0 && fns.destroyDescriptorPool != nullptr)
                fns.destroyDescriptorPool(device, reinterpret_cast<void*>(g_renderer.frameDescriptorPool), nullptr);
            if (g_renderer.frameDescriptorSetLayout != 0 && fns.destroyDescriptorSetLayout != nullptr)
                fns.destroyDescriptorSetLayout(device, reinterpret_cast<void*>(g_renderer.frameDescriptorSetLayout), nullptr);
            if (g_renderer.frameSampler != 0 && fns.destroySampler != nullptr)
                fns.destroySampler(device, reinterpret_cast<void*>(g_renderer.frameSampler), nullptr);
            if (g_renderer.frameTextureImageView != 0 && fns.destroyImageView != nullptr)
                fns.destroyImageView(device, reinterpret_cast<void*>(g_renderer.frameTextureImageView), nullptr);
            if (g_renderer.frameTextureImage != 0 && fns.destroyImage != nullptr)
                fns.destroyImage(device, reinterpret_cast<void*>(g_renderer.frameTextureImage), nullptr);
            if (g_renderer.frameTextureMemory != 0 && fns.freeMemory != nullptr)
                fns.freeMemory(device, reinterpret_cast<void*>(g_renderer.frameTextureMemory), nullptr);
            if (g_renderer.frameStagingBuffer != 0 && fns.destroyBuffer != nullptr)
                fns.destroyBuffer(device, reinterpret_cast<void*>(g_renderer.frameStagingBuffer), nullptr);
            if (g_renderer.frameStagingMemory != 0 && fns.freeMemory != nullptr)
                fns.freeMemory(device, reinterpret_cast<void*>(g_renderer.frameStagingMemory), nullptr);

            if (fns.destroySemaphore != nullptr)
            {
                for (uintptr_t semaphore : g_renderer.renderCompleteSemaphores)
                {
                    if (semaphore != 0)
                        fns.destroySemaphore(device, reinterpret_cast<void*>(semaphore), nullptr);
                }
            }

            if (fns.destroyFence != nullptr)
            {
                for (uintptr_t fence : g_renderer.submissionFences)
                {
                    if (fence != 0)
                        fns.destroyFence(device, reinterpret_cast<void*>(fence), nullptr);
                }
            }

            if (fns.destroyFramebuffer != nullptr)
            {
                for (uintptr_t framebuffer : g_renderer.framebuffers)
                {
                    if (framebuffer != 0)
                        fns.destroyFramebuffer(device, reinterpret_cast<void*>(framebuffer), nullptr);
                }
            }

            if (g_renderer.renderPass != 0 && fns.destroyRenderPass != nullptr)
                fns.destroyRenderPass(device, reinterpret_cast<void*>(g_renderer.renderPass), nullptr);

            if (fns.destroyImageView != nullptr)
            {
                for (uintptr_t imageView : g_renderer.imageViews)
                {
                    if (imageView != 0)
                        fns.destroyImageView(device, reinterpret_cast<void*>(imageView), nullptr);
                }
            }

            if (g_renderer.commandPool != 0 && fns.destroyCommandPool != nullptr)
                fns.destroyCommandPool(device, reinterpret_cast<void*>(g_renderer.commandPool), nullptr);
        }

        g_renderer = VulkanMinimapRenderer{};
        g_lootMenuRendererFailed.store(false);      // the next renderer may try the menu again
    }

    bool FetchRendererSwapchainImages(VulkanMinimapRenderer& renderer, const SwapchainRuntimeInfo& snapshot)
    {
        if (!snapshot.images.empty())
        {
            renderer.images = snapshot.images;
            return true;
        }

        std::uint32_t count = snapshot.imageCount;
        void* device = reinterpret_cast<void*>(renderer.device);
        void* swapchain = reinterpret_cast<void*>(renderer.swapchain);
        if (count == 0)
        {
            if (renderer.fns.getSwapchainImages(device, swapchain, &count, nullptr) != VK_SUCCESS)
                return false;
        }

        if (count == 0 || count > 16)
            return false;

        renderer.images.assign(count, 0);
        return renderer.fns.getSwapchainImages(device, swapchain, &count, renderer.images.data()) == VK_SUCCESS;
    }

    bool CreateRendererCommandPoolLocked(std::uint32_t preferredFamily)
    {
        std::vector<std::uint32_t> candidates;
        candidates.push_back(preferredFamily);
        for (std::uint32_t family = 0; family < 8; ++family)
        {
            if (std::find(candidates.begin(), candidates.end(), family) == candidates.end())
                candidates.push_back(family);
        }

        void* device = reinterpret_cast<void*>(g_renderer.device);
        for (std::uint32_t family : candidates)
        {
            VkCommandPoolCreateInfo commandPoolInfo{};
            commandPoolInfo.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
            commandPoolInfo.queueFamilyIndex = family;

            void* commandPool = nullptr;
            if (g_renderer.fns.createCommandPool(device, &commandPoolInfo, nullptr, &commandPool) == VK_SUCCESS && commandPool != nullptr)
            {
                g_renderer.commandPool = reinterpret_cast<uintptr_t>(commandPool);
                g_renderer.queueFamilyIndex = family;
                return true;
            }
        }

        return false;
    }

    bool RendererMatchesSwapchain(const VulkanMinimapRenderer& renderer,
        const SwapchainRuntimeInfo& snapshot, std::uint32_t width, std::uint32_t height, std::uint32_t format)
    {
        // Handles and dimensions can be reused after scene/resolution changes.
        // A known creation or changed image set must invalidate cached resources.
        return renderer.ready && renderer.device == snapshot.device &&
            renderer.swapchain == snapshot.handle && renderer.format == format &&
            renderer.colorSpace == snapshot.colorSpace &&
            renderer.width == width && renderer.height == height &&
            renderer.swapchainGeneration == snapshot.generation &&
            (snapshot.images.empty() || renderer.images == snapshot.images);
    }

    bool LoadPergamentDeviceApiGuarded(MinimapGpu::DeviceApi& api, void* device, GetDeviceProcAddrFn getDeviceProcAddr)
    {
        // The loader is called with the swapchain's device handle; never let a fault escape.
        __try { return MinimapGpu::LoadDeviceApi(api, device, getDeviceProcAddr); }
        __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
    }

    void LogPergamentUnavailableOnce(const char* reason)
    {
        if (!g_pergamentFailureLogged.exchange(true))
            Log(std::string("[Minimap] Pergament renderer unavailable; using classic widget | reason=") + reason);
    }

    // Builds the GPU renderer on the classic renderer's device, render pass and extent.
    // On any failure nothing stays allocated and the classic widget draws instead.
    bool TryCreatePergamentRendererLocked(VulkanMinimapRenderer& renderer)
    {
        void* device = reinterpret_cast<void*>(renderer.device);
        MinimapGpu::DeviceApi api{};
        const GetDeviceProcAddrFn resolvers[] = {
            GetTableVulkanGetDeviceProcAddr(g_vulkanDeviceTable.load()),
            GetExportedVulkanGetDeviceProcAddr()
        };
        bool apiReady = false;
        for (GetDeviceProcAddrFn resolver : resolvers)
        {
            if (resolver != nullptr && LoadPergamentDeviceApiGuarded(api, device, resolver) && api.Ready())
            {
                apiReady = true;
                break;
            }
        }
        if (!apiReady)
        {
            LogPergamentUnavailableOnce("device functions missing");
            return false;
        }

        EnsureRealMapLoaded();
        EnsureMinimapIconsLoaded();
        EnsurePlayerArrowLoaded();
        EnsureMapLayersLoaded();

        MinimapGpu::TargetInfo target{};
        target.device = device;
        target.queueFamilyIndex = renderer.queueFamilyIndex;
        target.renderPass = reinterpret_cast<void*>(renderer.renderPass);
        target.colorFormat = renderer.format;
        target.hdr10 = renderer.output == MinimapColor::Output::Hdr10;
        target.width = renderer.width;
        target.height = renderer.height;
        target.imageCount = static_cast<std::uint32_t>(renderer.commandBuffers.size()); // frame slots
        // Without these the renderer tries memory types in index order, which can place the
        // textures in system memory and maps non-host-visible types on the way.
        MinimapVk::VkPhysicalDeviceMemoryProperties memoryProperties{};
        {
            std::lock_guard<std::mutex> memoryLock(g_layerMemoryMutex);
            if (g_layerMemoryDevice != 0 && g_layerMemoryDevice == renderer.device)
            {
                memoryProperties = g_layerMemoryProperties;
                target.memoryProperties = &memoryProperties;
            }
        }
        if (target.memoryProperties == nullptr)
            Log("[Minimap] Pergament renderer: no device memory properties from minimap_layer.dll; trying memory types in order");

        auto pergament = std::make_unique<MinimapGpu::Renderer>();
        bool created = false;
        {
            // Create copies everything it needs; the pointers are only read here.
            std::lock_guard<std::mutex> mapLock(g_realMapMutex);
            std::lock_guard<std::mutex> iconLock(g_minimapIconMutex);
            std::lock_guard<std::mutex> arrowLock(g_playerArrowMutex);
            std::lock_guard<std::mutex> layerLock(g_mapLayersMutex);

            MinimapGpu::StaticData data{};
            if (g_realMap.loaded && g_realMap.width == g_realMap.height &&
                g_realMap.rgba.size() == static_cast<std::size_t>(g_realMap.width) * g_realMap.height * 4)
            {
                data.mapRgba = g_realMap.rgba.data();
                data.mapSize = static_cast<std::uint32_t>(g_realMap.width);
            }

            std::vector<MinimapGpu::IconInput> icons;
            icons.reserve(g_minimapIcons.icons.size());
            for (const MinimapIcon& icon : g_minimapIcons.icons)
            {
                if (icon.rgba.size() != static_cast<std::size_t>(icon.width) * icon.height * 4)
                    continue;
                icons.push_back({ icon.key, icon.width, icon.height, icon.rgba.data() });
            }
            data.icons = icons.empty() ? nullptr : icons.data();
            data.iconCount = static_cast<std::uint32_t>(icons.size());
            data.removeIconBackplates = false; // TryLoadMinimapIconsFromPath already removed them

            if (g_playerArrow.loaded && g_playerArrow.width == g_playerArrow.height &&
                g_playerArrow.rgba.size() == static_cast<std::size_t>(g_playerArrow.width) * g_playerArrow.height * 4)
            {
                data.arrowRgba = g_playerArrow.rgba.data();
                data.arrowSize = static_cast<std::uint32_t>(g_playerArrow.width);
            }

            if (g_heightLayer.size != 0 && !g_heightLayer.values.empty())
            {
                data.height = g_heightLayer.values.data();
                data.heightSize = g_heightLayer.size;
                data.heightMin = g_heightLayer.minValue;
                data.heightMax = g_heightLayer.maxValue;
            }

            // The GPU renderer only accepts the 1280 shroud layer.
            if (g_shroudLayer.size == MinimapCoords::kLayerSize && !g_shroudLayer.level.empty())
            {
                data.shroudLevel = g_shroudLayer.level.data();
                data.shroudSize = g_shroudLayer.size;
            }

            created = pergament->Create(api, target, data, ReworkLogSink);
        }

        if (!created)
        {
            LogPergamentUnavailableOnce("create failed");
            return false;
        }

        renderer.pergament = std::move(pergament);
        renderer.fogScratch.clear();
        renderer.fogVersion = 0;
        renderer.caveVersion = 0;                   // a new renderer gets the cave raster again
        return true;
    }

    // Asset loading and the CPU-side copies allocate tens of MB on the present thread;
    // an exception leaves the classic widget in charge (Renderer::Create cleans up itself).
    bool TryCreatePergamentRendererGuarded(VulkanMinimapRenderer& renderer)
    {
        try { return TryCreatePergamentRendererLocked(renderer); }
        catch (...) {}
        renderer.pergament.reset();
        try { LogPergamentUnavailableOnce("exception during create"); }
        catch (...) {}
        return false;
    }

    std::int32_t WaitForFencesGuarded(WaitForFencesFn waitForFences, void* device, std::uint32_t count, void* const* fences, std::uint64_t timeout)
    {
        __try { return waitForFences(device, count, fences, 1, timeout); }
        __except (GetExceptionCode() == EXCEPTION_ACCESS_VIOLATION ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH)
        {
            return -1000; // Driver access violation, not a Vulkan result.
        }
    }

    // Waits for this renderer's own submissions only. The fences are created signaled and
    // each one signals when its overlay command buffer has finished, so an idle renderer
    // returns at once. A fence left unsignaled by a failed submit times out instead.
    bool WaitForRendererSubmissionsLocked(const VulkanMinimapRenderer& renderer, std::uint64_t timeoutNs)
    {
        if (renderer.device == 0 || renderer.fns.waitForFences == nullptr)
            return false;

        std::vector<void*> fences;
        for (uintptr_t fence : renderer.submissionFences)
        {
            if (fence != 0)
                fences.push_back(reinterpret_cast<void*>(fence));
        }
        if (fences.empty())
            return true;
        return WaitForFencesGuarded(renderer.fns.waitForFences, reinterpret_cast<void*>(renderer.device),
            static_cast<std::uint32_t>(fences.size()), fences.data(), timeoutNs) == VK_SUCCESS;
    }

    constexpr std::uint64_t MAP_STYLE_FENCE_TIMEOUT_NS = 250ull * 1000 * 1000;

    // A map_style change swaps only the Pergament renderer. Its objects are referenced by
    // our own command buffers alone, so waiting on our fences is enough: no vkDeviceWaitIdle
    // (which needs every queue of the game's device), and the classic resources and the
    // present semaphores stay as they are, because the swapchain has not changed.
    void ApplyMapStyleChangeLocked(VulkanMinimapRenderer& renderer, bool pergamentStyle)
    {
        renderer.mapStylePergament = pergamentStyle;
        renderer.pergamentReady = false; // the classic widget draws from the next recording on

        if (renderer.pergament)
        {
            if (!WaitForRendererSubmissionsLocked(renderer, MAP_STYLE_FENCE_TIMEOUT_NS))
            {
                // Possibly still in flight: keep the objects until the next full teardown and
                // draw the classic widget. Leaked until then is better than destroyed in use.
                Log("[Minimap] map_style change: overlay work did not finish; classic widget until the swapchain is rebuilt");
                return;
            }
            renderer.pergament->Destroy();
            renderer.pergament.reset();
        }

        if (pergamentStyle)
            renderer.pergamentReady = TryCreatePergamentRendererGuarded(renderer);

        Log(std::string("[Minimap] map_style changed | draw=") +
            (renderer.pergamentReady ? "pergament-gpu" : "clear-attachment-widget"));
    }

    void LogUnsupportedOutputOnceLocked(const SwapchainRuntimeInfo& snapshot)
    {
        if (g_unsupportedOutputSwapchain == snapshot.handle && g_unsupportedOutputGeneration == snapshot.generation)
            return;
        g_unsupportedOutputSwapchain = snapshot.handle;
        g_unsupportedOutputGeneration = snapshot.generation;
        std::ostringstream oss;
        oss << "[Minimap] overlay off: unsupported swapchain output | swapchain=" << Hex(snapshot.handle);
        if (snapshot.createInfoKnown)
            oss << " | format=" << snapshot.format << " | color_space=" << snapshot.colorSpace;
        else
            oss << " | create info missing";
        Log(oss.str());
    }

    bool BuildVulkanMinimapRendererLocked(const SwapchainRuntimeInfo& snapshot)
    {
        const std::uint32_t fallbackWidth = static_cast<std::uint32_t>(MaxValue(1, GetSystemMetrics(SM_CXSCREEN)));
        const std::uint32_t fallbackHeight = static_cast<std::uint32_t>(MaxValue(1, GetSystemMetrics(SM_CYSCREEN)));
        const std::uint32_t width = snapshot.width != 0 ? snapshot.width : fallbackWidth;
        const std::uint32_t height = snapshot.height != 0 ? snapshot.height : fallbackHeight;

        if (RendererMatchesSwapchain(g_renderer, snapshot, width, height, snapshot.format))
        {
            const bool pergamentStyle = g_mapStylePergament.load();
            if (g_renderer.mapStylePergament != pergamentStyle)
                ApplyMapStyleChangeLocked(g_renderer, pergamentStyle);
            return true;
        }

        DestroyVulkanMinimapRendererLocked();

        // After the teardown: no pipeline made for another output survives. Off creates nothing
        // and submits nothing; the next frame checks again, so a supported swapchain works at once.
        const MinimapColor::Output output = MinimapColor::Classify(snapshot.createInfoKnown, snapshot.format, snapshot.colorSpace);
        if (output == MinimapColor::Output::Off)
        {
            LogUnsupportedOutputOnceLocked(snapshot);
            return false;
        }

        g_renderer.device = snapshot.device;
        g_renderer.swapchain = snapshot.handle;
        g_renderer.swapchainGeneration = snapshot.generation;
        g_renderer.format = snapshot.format;
        g_renderer.colorSpace = snapshot.colorSpace;
        g_renderer.output = output;
        g_renderer.hdrWhite = static_cast<float>(g_hdrWhiteNits.load());
        g_renderer.width = width;
        g_renderer.height = height;

        void* device = reinterpret_cast<void*>(g_renderer.device);
        if (device == nullptr || g_renderer.swapchain == 0 || !TryLoadVulkanRendererFns(g_renderer.fns, device))
        {
            LogRendererThrottled("[Minimap] Vulkan minimap renderer not ready: missing device functions");
            DestroyVulkanMinimapRendererLocked();
            return false;
        }

        if (!FetchRendererSwapchainImages(g_renderer, snapshot))
        {
            LogRendererThrottled("[Minimap] Vulkan minimap renderer not ready: swapchain images unavailable");
            DestroyVulkanMinimapRendererLocked();
            return false;
        }

        if (g_renderer.images.empty())
        {
            DestroyVulkanMinimapRendererLocked();
            return false;
        }

        if (!CreateRendererCommandPoolLocked(g_lastVulkanQueueFamilyIndex.load()))
        {
            LogRendererThrottled("[Minimap] Vulkan minimap renderer not ready: command pool creation failed");
            DestroyVulkanMinimapRendererLocked();
            return false;
        }

        VkAttachmentDescription colorAttachment{};
        colorAttachment.format = g_renderer.format;
        VkAttachmentReference colorReference{};
        VkSubpassDescription subpass{};
        subpass.colorAttachmentCount = 1;
        subpass.pColorAttachments = &colorReference;
        VkRenderPassCreateInfo renderPassInfo{};
        renderPassInfo.attachmentCount = 1;
        renderPassInfo.pAttachments = &colorAttachment;
        renderPassInfo.subpassCount = 1;
        renderPassInfo.pSubpasses = &subpass;

        void* renderPass = nullptr;
        if (g_renderer.fns.createRenderPass(device, &renderPassInfo, nullptr, &renderPass) != VK_SUCCESS || renderPass == nullptr)
        {
            LogRendererThrottled("[Minimap] Vulkan minimap renderer not ready: render pass creation failed");
            DestroyVulkanMinimapRendererLocked();
            return false;
        }
        g_renderer.renderPass = reinterpret_cast<uintptr_t>(renderPass);

        const bool texturedFrameReady = TryCreateTexturedFrameResourcesLocked(g_renderer);
        if (!texturedFrameReady)
            LogRendererThrottled("[Minimap] textured minimap frame unavailable; using clear-rect frame fallback");

        g_renderer.imageViews.assign(g_renderer.images.size(), 0);
        g_renderer.framebuffers.assign(g_renderer.images.size(), 0);
        for (std::size_t index = 0; index < g_renderer.images.size(); ++index)
        {
            VkImageViewCreateInfo imageViewInfo{};
            imageViewInfo.image = reinterpret_cast<void*>(g_renderer.images[index]);
            imageViewInfo.format = g_renderer.format;
            imageViewInfo.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
            imageViewInfo.subresourceRange.levelCount = 1;
            imageViewInfo.subresourceRange.layerCount = 1;

            void* imageView = nullptr;
            if (g_renderer.fns.createImageView(device, &imageViewInfo, nullptr, &imageView) != VK_SUCCESS || imageView == nullptr)
            {
                LogRendererThrottled("[Minimap] Vulkan minimap renderer not ready: image view creation failed");
                DestroyVulkanMinimapRendererLocked();
                return false;
            }
            g_renderer.imageViews[index] = reinterpret_cast<uintptr_t>(imageView);

            void* attachment = imageView;
            VkFramebufferCreateInfo framebufferInfo{};
            framebufferInfo.renderPass = renderPass;
            framebufferInfo.attachmentCount = 1;
            framebufferInfo.pAttachments = &attachment;
            framebufferInfo.width = g_renderer.width;
            framebufferInfo.height = g_renderer.height;
            framebufferInfo.layers = 1;

            void* framebuffer = nullptr;
            if (g_renderer.fns.createFramebuffer(device, &framebufferInfo, nullptr, &framebuffer) != VK_SUCCESS || framebuffer == nullptr)
            {
                LogRendererThrottled("[Minimap] Vulkan minimap renderer not ready: framebuffer creation failed");
                DestroyVulkanMinimapRendererLocked();
                return false;
            }
            g_renderer.framebuffers[index] = reinterpret_cast<uintptr_t>(framebuffer);
        }

        g_renderer.commandBuffers.assign(FrameSlotCount(g_renderer.images.size()), 0);
        VkCommandBufferAllocateInfo allocateInfo{};
        allocateInfo.commandPool = reinterpret_cast<void*>(g_renderer.commandPool);
        allocateInfo.commandBufferCount = static_cast<std::uint32_t>(g_renderer.commandBuffers.size());
        if (g_renderer.fns.allocateCommandBuffers(device, &allocateInfo, reinterpret_cast<void**>(g_renderer.commandBuffers.data())) != VK_SUCCESS)
        {
            LogRendererThrottled("[Minimap] Vulkan minimap renderer not ready: command buffer allocation failed");
            DestroyVulkanMinimapRendererLocked();
            return false;
        }

        g_renderer.renderCompleteSemaphores.assign(g_renderer.images.size(), 0);
        VkSemaphoreCreateInfo semaphoreInfo{};
        for (std::size_t index = 0; index < g_renderer.renderCompleteSemaphores.size(); ++index)
        {
            void* semaphore = nullptr;
            if (g_renderer.fns.createSemaphore(device, &semaphoreInfo, nullptr, &semaphore) != VK_SUCCESS || semaphore == nullptr)
            {
                LogRendererThrottled("[Minimap] Vulkan minimap renderer not ready: semaphore creation failed");
                DestroyVulkanMinimapRendererLocked();
                return false;
            }
            g_renderer.renderCompleteSemaphores[index] = reinterpret_cast<uintptr_t>(semaphore);
        }

        g_renderer.submissionFences.assign(g_renderer.commandBuffers.size(), 0);
        VkFenceCreateInfo fenceInfo{};
        fenceInfo.flags = VK_FENCE_CREATE_SIGNALED_BIT;
        for (std::size_t index = 0; index < g_renderer.submissionFences.size(); ++index)
        {
            void* fence = nullptr;
            if (g_renderer.fns.createFence(device, &fenceInfo, nullptr, &fence) != VK_SUCCESS || fence == nullptr)
            {
                LogRendererThrottled("[Minimap] Vulkan minimap renderer not ready: fence creation failed");
                DestroyVulkanMinimapRendererLocked();
                return false;
            }
            g_renderer.submissionFences[index] = reinterpret_cast<uintptr_t>(fence);
        }

        g_renderer.mapStylePergament = g_mapStylePergament.load();
        g_renderer.createdMs = MonotonicMs();
        g_renderer.pergamentReady = g_renderer.mapStylePergament && TryCreatePergamentRendererGuarded(g_renderer);
        g_renderer.ready = true;

        std::ostringstream oss;
        oss << "[Minimap] Vulkan minimap renderer ready"
            << " | swapchain=" << Hex(g_renderer.swapchain)
            << " | extent=" << g_renderer.width << "x" << g_renderer.height
            << " | format=" << g_renderer.format
            << " | color_space=" << g_renderer.colorSpace
            << " | output=" << MinimapColor::OutputName(g_renderer.output);
        if (g_renderer.output == MinimapColor::Output::Hdr10)
            oss << " | hdr_white=" << g_renderer.hdrWhite;
        oss << " | images=" << g_renderer.images.size()
            << " | queue_family=" << g_renderer.queueFamilyIndex
            << " | command_sync=frame-slot-fence | frame_slots=" << g_renderer.commandBuffers.size()
            << " | draw=" << (g_renderer.pergamentReady ? "pergament-gpu" : "clear-attachment-widget")
            << " | shroud=" << (g_renderer.pergamentReady && g_renderer.pergament->HasShroud() ? "on" : "off")
            << " | contours=" << (g_renderer.pergamentReady && g_renderer.pergament->HasContours() ? "on" : "off");
        Log(oss.str());
        return true;
    }

    bool AppendClippedClearRect(VulkanMinimapRenderer& renderer, std::vector<VkClearRect>& rects, int x, int y, int width, int height)
    {
        if (width <= 0 || height <= 0)
            return false;

        const int maxWidth = static_cast<int>(renderer.width);
        const int maxHeight = static_cast<int>(renderer.height);
        if (x < 0)
        {
            width += x;
            x = 0;
        }
        if (y < 0)
        {
            height += y;
            y = 0;
        }
        if (x >= maxWidth || y >= maxHeight)
            return false;

        width = MinValue(width, maxWidth - x);
        height = MinValue(height, maxHeight - y);
        if (width <= 0 || height <= 0)
            return false;

        VkClearRect rect{};
        rect.rect.offset.x = x;
        rect.rect.offset.y = y;
        rect.rect.extent.width = static_cast<std::uint32_t>(width);
        rect.rect.extent.height = static_cast<std::uint32_t>(height);
        rects.push_back(rect);
        return true;
    }

    // Every classic colour goes through here. The colours are sRGB values.
    VkClearAttachment ClearAttachmentFor(VulkanMinimapRenderer& renderer, float red, float green, float blue, float alpha)
    {
        VkClearAttachment attachment{};
        attachment.clearValue.color.float32[0] = red;
        attachment.clearValue.color.float32[1] = green;
        attachment.clearValue.color.float32[2] = blue;
        attachment.clearValue.color.float32[3] = alpha;
        if (renderer.output == MinimapColor::Output::Hdr10)
        {
            if (!renderer.hdrColors)
                renderer.hdrColors = std::make_unique<MinimapColor::Hdr10ColorCache>();
            const float* pq = renderer.hdrColors->Get(red, green, blue, renderer.hdrWhite);
            std::copy(pq, pq + 3, attachment.clearValue.color.float32);
        }
        return attachment;
    }

    void CmdClearRects(VulkanMinimapRenderer& renderer, void* commandBuffer, float red, float green, float blue, float alpha, const std::vector<VkClearRect>& rects)
    {
        if (rects.empty())
            return;

        const VkClearAttachment attachment = ClearAttachmentFor(renderer, red, green, blue, alpha);

        renderer.fns.cmdClearAttachments(commandBuffer, 1, &attachment, static_cast<std::uint32_t>(rects.size()), rects.data());
    }

    void CmdClearRect(VulkanMinimapRenderer& renderer, void* commandBuffer, float red, float green, float blue, float alpha, int x, int y, int width, int height)
    {
        if (width <= 0 || height <= 0)
            return;

        const int maxWidth = static_cast<int>(renderer.width);
        const int maxHeight = static_cast<int>(renderer.height);
        if (x < 0)
        {
            width += x;
            x = 0;
        }
        if (y < 0)
        {
            height += y;
            y = 0;
        }
        if (x >= maxWidth || y >= maxHeight)
            return;

        width = MinValue(width, maxWidth - x);
        height = MinValue(height, maxHeight - y);
        if (width <= 0 || height <= 0)
            return;

        const VkClearAttachment attachment = ClearAttachmentFor(renderer, red, green, blue, alpha);

        VkClearRect rect{};
        rect.rect.offset.x = x;
        rect.rect.offset.y = y;
        rect.rect.extent.width = static_cast<std::uint32_t>(width);
        rect.rect.extent.height = static_cast<std::uint32_t>(height);
        renderer.fns.cmdClearAttachments(commandBuffer, 1, &attachment, 1, &rect);
    }

    void CmdClearCircle(VulkanMinimapRenderer& renderer, void* commandBuffer, float red, float green, float blue, float alpha, int cx, int cy, int radius, int stripHeight)
    {
        if (radius <= 0)
            return;

        stripHeight = MaxValue(1, stripHeight);
        const int radiusSquared = radius * radius;
        std::vector<VkClearRect> rects;
        rects.reserve(static_cast<std::size_t>((radius * 2) / stripHeight + 3));
        for (int dy = -radius; dy <= radius; dy += stripHeight)
        {
            const int sampleY = MinValue(radius, dy + (stripHeight / 2));
            const int halfWidth = static_cast<int>(std::sqrt(static_cast<float>(MaxValue(0, radiusSquared - sampleY * sampleY))));
            AppendClippedClearRect(renderer, rects, cx - halfWidth, cy + dy, halfWidth * 2 + 1, stripHeight);
        }
        CmdClearRects(renderer, commandBuffer, red, green, blue, alpha, rects);
    }

    void CmdClearDotInCircle(VulkanMinimapRenderer& renderer, void* commandBuffer, int cx, int cy, int radius, int x, int y, int size, float red, float green, float blue)
    {
        const int dx = x - cx;
        const int dy = y - cy;
        if (dx * dx + dy * dy > (radius - size) * (radius - size))
            return;

        CmdClearRect(renderer, commandBuffer, red, green, blue, 1.0f, x - size / 2, y - size / 2, size, size);
    }

    void CmdClearPolyline(VulkanMinimapRenderer& renderer, void* commandBuffer, int cx, int cy, int radius, int x0, int y0, int x1, int y1, int size, float red, float green, float blue)
    {
        const int steps = MaxValue(1, MaxValue(std::abs(x1 - x0), std::abs(y1 - y0)) / MaxValue(1, size / 2));
        for (int step = 0; step <= steps; ++step)
        {
            const float t = static_cast<float>(step) / static_cast<float>(steps);
            const int x = static_cast<int>(static_cast<float>(x0) + static_cast<float>(x1 - x0) * t);
            const int y = static_cast<int>(static_cast<float>(y0) + static_cast<float>(y1 - y0) * t);
            CmdClearDotInCircle(renderer, commandBuffer, cx, cy, radius, x, y, size, red, green, blue);
        }
    }

    void CmdClearMarker(VulkanMinimapRenderer& renderer, void* commandBuffer, int cx, int cy, int radius, int x, int y, float red, float green, float blue)
    {
        CmdClearDotInCircle(renderer, commandBuffer, cx, cy, radius, x, y - 5, 6, red, green, blue);
        CmdClearDotInCircle(renderer, commandBuffer, cx, cy, radius, x - 5, y, 6, red, green, blue);
        CmdClearDotInCircle(renderer, commandBuffer, cx, cy, radius, x, y, 8, 1.0f, 0.94f, 0.72f);
        CmdClearDotInCircle(renderer, commandBuffer, cx, cy, radius, x + 5, y, 6, red, green, blue);
        CmdClearDotInCircle(renderer, commandBuffer, cx, cy, radius, x, y + 5, 6, red, green, blue);
    }

    void CmdClearSolidDiamond(VulkanMinimapRenderer& renderer, void* commandBuffer, int x, int y, int size, float red, float green, float blue, float alpha = 1.0f)
    {
        if (size <= 0)
            return;

        std::vector<VkClearRect> rects;
        rects.reserve(static_cast<std::size_t>(size + 2));
        for (int dy = -size; dy <= size; dy += 2)
        {
            const int halfWidth = size - std::abs(dy);
            AppendClippedClearRect(renderer, rects, x - halfWidth, y + dy, halfWidth * 2 + 1, 2);
        }
        CmdClearRects(renderer, commandBuffer, red, green, blue, alpha, rects);
    }

    void CmdClearDiamond(VulkanMinimapRenderer& renderer, void* commandBuffer, int cx, int cy, int radius, int x, int y, int size, float red, float green, float blue)
    {
        CmdClearSolidDiamond(renderer, commandBuffer, x, y, size, red, green, blue);
        CmdClearDotInCircle(renderer, commandBuffer, cx, cy, radius, x, y, MaxValue(3, size / 2), 1.0f, 0.95f, 0.72f);
    }

    void CmdClearOutlinedDiamond(VulkanMinimapRenderer& renderer, void* commandBuffer, int cx, int cy, int radius, int x, int y, int size, float red, float green, float blue)
    {
        CmdClearSolidDiamond(renderer, commandBuffer, x, y, size + 2, 0.035f, 0.028f, 0.020f);
        CmdClearSolidDiamond(renderer, commandBuffer, x, y, size, red, green, blue);
        CmdClearDotInCircle(renderer, commandBuffer, cx, cy, radius, x, y, MaxValue(3, size / 2), 1.0f, 0.95f, 0.76f);
    }

    void CmdClearVerticalTriangle(VulkanMinimapRenderer& renderer, void* commandBuffer, int centerX, int tipY, int baseY, int baseHalfWidth, float red, float green, float blue)
    {
        const int height = MaxValue(1, baseY - tipY);
        std::vector<VkClearRect> rects;
        rects.reserve(static_cast<std::size_t>(height / 2 + 3));
        for (int y = tipY; y <= baseY; y += 2)
        {
            const float t = static_cast<float>(y - tipY) / static_cast<float>(height);
            const int halfWidth = MaxValue(1, static_cast<int>(t * static_cast<float>(baseHalfWidth)));
            AppendClippedClearRect(renderer, rects, centerX - halfWidth, y, halfWidth * 2 + 1, 2);
        }
        CmdClearRects(renderer, commandBuffer, red, green, blue, 1.0f, rects);
    }

    void CmdClearSmallCircle(VulkanMinimapRenderer& renderer, void* commandBuffer, int cx, int cy, int radius, int x, int y, int drawRadius, float red, float green, float blue, float alpha = 1.0f)
    {
        if (drawRadius <= 0)
            return;

        const int dx = x - cx;
        const int dy = y - cy;
        const int allowedRadius = MaxValue(1, radius - drawRadius);
        if (dx * dx + dy * dy > allowedRadius * allowedRadius)
            return;

        const int radiusSq = drawRadius * drawRadius;
        std::vector<VkClearRect> rects;
        rects.reserve(static_cast<std::size_t>(drawRadius + 2));
        for (int offsetY = -drawRadius; offsetY <= drawRadius; offsetY += 2)
        {
            const int halfWidth = static_cast<int>(std::sqrt(static_cast<float>(MaxValue(0, radiusSq - offsetY * offsetY))));
            AppendClippedClearRect(renderer, rects, x - halfWidth, y + offsetY, halfWidth * 2 + 1, 2);
        }
        CmdClearRects(renderer, commandBuffer, red, green, blue, alpha, rects);
    }

    bool TryDrawMinimapRasterIcon(VulkanMinimapRenderer& renderer, void* commandBuffer, int cx, int cy, int radius, int x, int y, std::uint32_t kind, bool clipped);
    bool HasLoadedMinimapIconAtlas();

    void CmdClearPoiBackplate(VulkanMinimapRenderer& renderer, void* commandBuffer, int cx, int cy, int radius, int x, int y, int size, float red, float green, float blue)
    {
        if (g_worldMapIconStyle.load())
        {
            CmdClearSmallCircle(renderer, commandBuffer, cx, cy, radius, x, y, size + 4, 0.99f, 0.97f, 0.90f, 1.0f);
            CmdClearSmallCircle(renderer, commandBuffer, cx, cy, radius, x, y, size + 2, red, green, blue, 1.0f);
            CmdClearSmallCircle(renderer, commandBuffer, cx, cy, radius, x, y, size, 0.99f, 0.97f, 0.90f, 1.0f);
            return;
        }
        CmdClearSmallCircle(renderer, commandBuffer, cx, cy, radius, x + 1, y + 2, size + 5, 0.0f, 0.0f, 0.0f, 0.72f);
        CmdClearSmallCircle(renderer, commandBuffer, cx, cy, radius, x, y, size + 4, 0.055f, 0.045f, 0.034f, 0.98f);
        CmdClearSmallCircle(renderer, commandBuffer, cx, cy, radius, x, y, size + 2, red, green, blue, 0.95f);
        CmdClearSmallCircle(renderer, commandBuffer, cx, cy, radius, x, y, size, 0.055f, 0.048f, 0.040f, 0.96f);
    }

    void CmdClearQuestIcon(VulkanMinimapRenderer& renderer, void* commandBuffer, int cx, int cy, int radius, int x, int y, int size, float red, float green, float blue)
    {
        CmdClearPoiBackplate(renderer, commandBuffer, cx, cy, radius, x, y, size, red, green, blue);
        CmdClearSolidDiamond(renderer, commandBuffer, x, y, MaxValue(4, size - 1), red, green, blue);
        CmdClearRect(renderer, commandBuffer, 1.0f, 0.93f, 0.72f, 1.0f, x - 1, y - size + 2, 3, MaxValue(4, size));
        CmdClearSmallCircle(renderer, commandBuffer, cx, cy, radius, x, y + size - 2, 2, 1.0f, 0.93f, 0.72f);
    }

    void CmdClearHomeIcon(VulkanMinimapRenderer& renderer, void* commandBuffer, int cx, int cy, int radius, int x, int y, int size, float red, float green, float blue)
    {
        CmdClearPoiBackplate(renderer, commandBuffer, cx, cy, radius, x, y, size, red, green, blue);
        CmdClearVerticalTriangle(renderer, commandBuffer, x, y - size - 3, y, size, red, green, blue);
        CmdClearRect(renderer, commandBuffer, red, green, blue, 1.0f, x - size + 2, y - 1, MaxValue(3, size * 2 - 3), size);
        CmdClearRect(renderer, commandBuffer, 0.035f, 0.030f, 0.026f, 1.0f, x - 1, y + 1, 3, size - 1);
    }

    void CmdClearFlameIcon(VulkanMinimapRenderer& renderer, void* commandBuffer, int cx, int cy, int radius, int x, int y, int size)
    {
        CmdClearPoiBackplate(renderer, commandBuffer, cx, cy, radius, x, y, size, 1.0f, 0.74f, 0.10f);
        CmdClearSolidDiamond(renderer, commandBuffer, x, y + 1, MaxValue(4, size - 1), 1.0f, 0.66f, 0.08f);
        CmdClearVerticalTriangle(renderer, commandBuffer, x, y - size - 4, y + size - 1, MaxValue(4, size - 2), 1.0f, 0.80f, 0.16f);
        CmdClearVerticalTriangle(renderer, commandBuffer, x, y - size + 1, y + 2, MaxValue(2, size / 2), 1.0f, 0.96f, 0.50f);
    }

    void CmdClearSpireIcon(VulkanMinimapRenderer& renderer, void* commandBuffer, int cx, int cy, int radius, int x, int y, int size, float red, float green, float blue)
    {
        CmdClearPoiBackplate(renderer, commandBuffer, cx, cy, radius, x, y, size, red, green, blue);
        CmdClearVerticalTriangle(renderer, commandBuffer, x, y - size - 5, y + size, MaxValue(4, size - 1), red, green, blue);
        CmdClearRect(renderer, commandBuffer, 1.0f, 0.94f, 0.78f, 1.0f, x - 1, y - size + 1, 3, size * 2 - 1);
        CmdClearRect(renderer, commandBuffer, red, green, blue, 1.0f, x - size, y + size - 1, size * 2 + 1, 3);
    }

    void CmdClearMineIcon(VulkanMinimapRenderer& renderer, void* commandBuffer, int cx, int cy, int radius, int x, int y, int size)
    {
        CmdClearPoiBackplate(renderer, commandBuffer, cx, cy, radius, x, y, size, 0.98f, 0.48f, 0.62f);
        CmdClearPolyline(renderer, commandBuffer, cx, cy, radius, x - size, y + size, x + size, y - size, 3, 1.0f, 0.92f, 0.78f);
        CmdClearPolyline(renderer, commandBuffer, cx, cy, radius, x - size, y - 1, x + size, y - size - 2, 3, 0.98f, 0.56f, 0.68f);
    }

    void CmdClearCampIcon(VulkanMinimapRenderer& renderer, void* commandBuffer, int cx, int cy, int radius, int x, int y, int size)
    {
        CmdClearPoiBackplate(renderer, commandBuffer, cx, cy, radius, x, y, size, 0.90f, 0.66f, 0.36f);
        CmdClearVerticalTriangle(renderer, commandBuffer, x, y - size - 1, y + size, size, 0.98f, 0.92f, 0.78f);
        CmdClearVerticalTriangle(renderer, commandBuffer, x, y, y + size, MaxValue(2, size / 2), 0.055f, 0.045f, 0.034f);
    }

    void CmdClearDangerIcon(VulkanMinimapRenderer& renderer, void* commandBuffer, int cx, int cy, int radius, int x, int y, int size, float red, float green, float blue)
    {
        CmdClearPoiBackplate(renderer, commandBuffer, cx, cy, radius, x, y, size, red, green, blue);
        CmdClearPolyline(renderer, commandBuffer, cx, cy, radius, x - size, y - size, x + size, y + size, 4, red, green, blue);
        CmdClearPolyline(renderer, commandBuffer, cx, cy, radius, x - size, y + size, x + size, y - size, 4, red, green, blue);
        CmdClearSmallCircle(renderer, commandBuffer, cx, cy, radius, x, y, 2, 1.0f, 0.92f, 0.76f);
    }

    void CmdClearWaterIcon(VulkanMinimapRenderer& renderer, void* commandBuffer, int cx, int cy, int radius, int x, int y, int size)
    {
        CmdClearPoiBackplate(renderer, commandBuffer, cx, cy, radius, x, y, size, 0.22f, 0.78f, 1.0f);
        CmdClearSmallCircle(renderer, commandBuffer, cx, cy, radius, x, y + 1, MaxValue(3, size - 2), 0.22f, 0.78f, 1.0f);
        CmdClearVerticalTriangle(renderer, commandBuffer, x, y - size - 3, y + 2, MaxValue(3, size - 3), 0.70f, 0.96f, 1.0f);
    }

    void CmdClearGenericPoiIcon(VulkanMinimapRenderer& renderer, void* commandBuffer, int cx, int cy, int radius, int x, int y, int size, float red, float green, float blue)
    {
        CmdClearPoiBackplate(renderer, commandBuffer, cx, cy, radius, x, y, size, red, green, blue);
        CmdClearOutlinedDiamond(renderer, commandBuffer, cx, cy, radius, x, y, MaxValue(3, size - 2), red, green, blue);
    }

    void CmdClearPoiIcon(VulkanMinimapRenderer& renderer, void* commandBuffer, int cx, int cy, int radius, int x, int y, std::uint32_t kind, bool clipped)
    {
        if (kind != 11 && kind != 12 && kind != 13 &&
            TryDrawMinimapRasterIcon(renderer, commandBuffer, cx, cy, radius, x, y, kind, clipped))
            return;

        const int size = clipped ? 5 : 7;
        if (kind == MAP_MARKER_QUEST_IMPORTANT_KIND)
        {
            CmdClearQuestIcon(renderer, commandBuffer, cx, cy, radius, x, y, clipped ? 8 : 12, 1.0f, 0.74f, 0.10f);
            return;
        }

        if (kind == MAP_MARKER_QUEST_KIND)
        {
            CmdClearQuestIcon(renderer, commandBuffer, cx, cy, radius, x, y, clipped ? 6 : 9, 1.0f, 0.86f, 0.18f);
            return;
        }

        if (kind > 0xFFFFu && HasLoadedMinimapIconAtlas())
            return;

        switch (kind)
        {
        case 10:
            CmdClearQuestIcon(renderer, commandBuffer, cx, cy, radius, x, y, clipped ? 7 : 10, 1.0f, 0.72f, 0.10f);
            break;
        case 11: // Custom map pin, distinct from the selected waypoint outline.
            CmdClearPoiBackplate(renderer, commandBuffer, cx, cy, radius, x, y, size, 0.92f, 0.18f, 0.14f);
            CmdClearRect(renderer, commandBuffer, 0.97f, 0.94f, 0.86f, 1.0f, x - 1, y - size, 2, size * 2);
            CmdClearRect(renderer, commandBuffer, 0.96f, 0.16f, 0.12f, 1.0f, x + 1, y - size, size, size);
            break;
        case 12: // Untyped world-map/NPC marker.
            CmdClearSmallCircle(renderer, commandBuffer, cx, cy, radius, x, y, 5, 0.99f, 0.97f, 0.90f, 1.0f);
            CmdClearSmallCircle(renderer, commandBuffer, cx, cy, radius, x, y, 3, 0.30f, 0.66f, 0.96f, 1.0f);
            break;
        case 13:
            CmdClearSolidDiamond(renderer, commandBuffer, x, y, size, 0.20f, 0.82f, 0.32f);
            break;
        case 2:
        case 40:
            CmdClearQuestIcon(renderer, commandBuffer, cx, cy, radius, x, y, size, 1.0f, 0.24f, 0.18f);
            break;
        case 3:
        case 30:
        case 42:
        case 47:
            CmdClearHomeIcon(renderer, commandBuffer, cx, cy, radius, x, y, size, 0.30f, 0.88f, 1.0f);
            break;
        case 31:
        case 32:
        case 44:
        case 53:
            CmdClearFlameIcon(renderer, commandBuffer, cx, cy, radius, x, y, size);
            break;
        case 33:
        case 45:
        case 54:
            CmdClearWaterIcon(renderer, commandBuffer, cx, cy, radius, x, y, size);
            break;
        case 34:
        case 43:
        case 49:
        case 50:
            CmdClearSpireIcon(renderer, commandBuffer, cx, cy, radius, x, y, size, 0.72f, 0.36f, 0.98f);
            break;
        case 41:
            CmdClearDangerIcon(renderer, commandBuffer, cx, cy, radius, x, y, size, 0.98f, 0.42f, 0.16f);
            break;
        case 46:
            CmdClearMineIcon(renderer, commandBuffer, cx, cy, radius, x, y, size);
            break;
        case 48:
            CmdClearSpireIcon(renderer, commandBuffer, cx, cy, radius, x, y, size, 0.95f, 0.62f, 0.18f);
            break;
        case 51:
            CmdClearCampIcon(renderer, commandBuffer, cx, cy, radius, x, y, size);
            break;
        case 52:
            CmdClearDangerIcon(renderer, commandBuffer, cx, cy, radius, x, y, size, 1.0f, 0.22f, 0.30f);
            break;
        case 55:
            CmdClearGenericPoiIcon(renderer, commandBuffer, cx, cy, radius, x, y, size, 0.84f, 0.78f, 0.58f);
            break;
        default:
            CmdClearGenericPoiIcon(renderer, commandBuffer, cx, cy, radius, x, y, size, 0.78f, 0.60f, 1.0f);
            break;
        }
    }

    void EnsurePlayerArrowLoaded();

    void CmdClearPlayerArrow(VulkanMinimapRenderer& renderer, void* commandBuffer, int cx, int cy, int radius)
    {
        CmdClearSmallCircle(renderer, commandBuffer, cx, cy, radius, cx, cy, 12, 0.02f, 0.13f, 0.16f, 0.34f);
        CmdClearSmallCircle(renderer, commandBuffer, cx, cy, radius, cx, cy + 1, 8, 0.0f, 0.0f, 0.0f, 0.52f);
        CmdClearVerticalTriangle(renderer, commandBuffer, cx, cy - 17, cy + 9, 9, 0.030f, 0.020f, 0.014f);
        CmdClearVerticalTriangle(renderer, commandBuffer, cx, cy - 14, cy + 6, 6, 0.98f, 0.88f, 0.62f);
        CmdClearVerticalTriangle(renderer, commandBuffer, cx, cy - 10, cy + 1, 4, 1.0f, 0.98f, 0.84f);
        CmdClearVerticalTriangle(renderer, commandBuffer, cx, cy + 1, cy + 6, 2, 0.33f, 0.92f, 1.0f);
        CmdClearSmallCircle(renderer, commandBuffer, cx, cy, radius - 10, cx, cy + 4, 1, 0.035f, 0.026f, 0.018f);
    }

    bool TryDrawPremiumPlayerArrow(VulkanMinimapRenderer& renderer, void* commandBuffer, int cx, int cy, int radius)
    {
        EnsurePlayerArrowLoaded();

        std::lock_guard<std::mutex> lock(g_playerArrowMutex);
        if (!g_playerArrow.loaded || g_playerArrow.rgba.empty() || g_playerArrow.width <= 0 || g_playerArrow.height <= 0)
            return false;

        const int targetSize = ClampValue(radius / 4, 26, 34);
        const int left = cx - targetSize / 2;
        const int top = cy - targetSize / 2;
        const int clipRadius = MaxValue(1, radius - 18);
        const int clipRadiusSq = clipRadius * clipRadius;

        for (int dstY = 0; dstY < targetSize; ++dstY)
        {
            const int screenY = top + dstY;
            const int dy = screenY - cy;
            const int srcY = MinValue(
                g_playerArrow.height - 1,
                static_cast<int>((static_cast<std::int64_t>(dstY) * g_playerArrow.height) / targetSize));
            int runStart = -1;
            float runRed = 0.0f;
            float runGreen = 0.0f;
            float runBlue = 0.0f;

            const auto flushRun = [&](int endX)
            {
                if (runStart < 0 || endX <= runStart)
                    return;

                CmdClearRect(renderer, commandBuffer, runRed, runGreen, runBlue, 1.0f, runStart, screenY, endX - runStart, 1);
                runStart = -1;
            };

            for (int dstX = 0; dstX < targetSize; ++dstX)
            {
                const int screenX = left + dstX;
                const int dx = screenX - cx;
                if (dx * dx + dy * dy > clipRadiusSq)
                {
                    flushRun(screenX);
                    continue;
                }

                const int srcX = MinValue(
                    g_playerArrow.width - 1,
                    static_cast<int>((static_cast<std::int64_t>(dstX) * g_playerArrow.width) / targetSize));
                const std::size_t offset =
                    (static_cast<std::size_t>(srcY) * static_cast<std::size_t>(g_playerArrow.width) + static_cast<std::size_t>(srcX)) *
                    4u;
                if (g_playerArrow.rgba[offset + 3] <= 48)
                {
                    flushRun(screenX);
                    continue;
                }

                const float red = static_cast<float>((g_playerArrow.rgba[offset + 0] / 8u) * 8u) / 255.0f;
                const float green = static_cast<float>((g_playerArrow.rgba[offset + 1] / 8u) * 8u) / 255.0f;
                const float blue = static_cast<float>((g_playerArrow.rgba[offset + 2] / 8u) * 8u) / 255.0f;

                if (runStart >= 0 &&
                    std::fabs(runRed - red) < 0.020f &&
                    std::fabs(runGreen - green) < 0.020f &&
                    std::fabs(runBlue - blue) < 0.020f)
                {
                    continue;
                }

                flushRun(screenX);
                runStart = screenX;
                runRed = red;
                runGreen = green;
                runBlue = blue;
            }

            flushRun(left + targetSize);
        }

        return true;
    }

    std::vector<CapturedWaypoint> CopyWaypoints()
    {
        std::lock_guard<std::mutex> lock(g_waypointMutex);
        if (!g_showWaypoints.load() ||
            (g_liveMarkerLayoutSupported && GetTickCount() - g_lastWaypointTick.load() >= MinimapLive::PlayerStaleMs))
            return {};
        return g_waypoints;
    }

    std::vector<CapturedNearbyMarker> CopyNearbyMarkers()
    {
        std::lock_guard<std::mutex> lock(g_nearbyMarkerMutex);
        return g_nearbyMarkers;
    }

    std::vector<CapturedMapMarkerVisibility> CopyVisibleMapMarkers()
    {
        const DWORD now = GetTickCount();
        std::lock_guard<std::mutex> lock(g_visibleMapMarkerMutex);

        std::vector<CapturedMapMarkerVisibility> result;
        result.reserve(g_visibleMapMarkers.size());
        for (const CapturedMapMarkerVisibility& marker : g_visibleMapMarkers)
        {
            if (marker.visibility == 0 || now - marker.lastUpdateTick > VISIBLE_MAP_MARKER_STALE_MS)
                continue;

            result.push_back(marker);
        }

        return result;
    }

    std::string JoinPath(const std::string& base, const std::string& name)
    {
        if (base.empty())
            return name;

        const char last = base.back();
        if (last == '\\' || last == '/')
            return base + name;

        return base + "\\" + name;
    }

    std::string GetExecutableDirectory()
    {
        char path[MAX_PATH] = {};
        const DWORD length = GetModuleFileNameA(nullptr, path, static_cast<DWORD>(sizeof(path)));
        if (length == 0 || length >= sizeof(path))
            return {};

        char* slash = std::strrchr(path, '\\');
        if (slash != nullptr)
            *slash = '\0';

        return path;
    }

    bool TryResolveRgbaMapDimensions(std::streamoff byteSize, int& outTextureSize)
    {
        if (byteSize <= 0 || (byteSize % 4) != 0)
            return false;

        const std::uint64_t pixelCount = static_cast<std::uint64_t>(byteSize / 4);
        const int textureSize = static_cast<int>(std::sqrt(static_cast<double>(pixelCount)) + 0.5);
        if (textureSize < REAL_MAP_MIN_TEXTURE_SIZE || textureSize > REAL_MAP_MAX_TEXTURE_SIZE)
            return false;

        if (static_cast<std::uint64_t>(textureSize) * static_cast<std::uint64_t>(textureSize) != pixelCount)
            return false;

        outTextureSize = textureSize;
        return true;
    }

    void AddRealMapCandidates(std::vector<std::string>& candidates, const std::string& directory)
    {
        const char* names[] = {
            "embervale_realmap_1280.rgba",
            "embervale_realmap_1024.rgba",
            "embervale_realmap_768.rgba",
            "embervale_realmap_512.rgba"
        };

        for (const char* name : names)
            candidates.push_back(JoinPath(directory, name));
    }

    bool TryLoadRealMapFromPath(const std::string& path, RealMapTexture& map)
    {
        std::ifstream file(path, std::ios::binary | std::ios::ate);
        if (!file)
            return false;

        const std::streamoff size = file.tellg();
        int textureSize = 0;
        if (!TryResolveRgbaMapDimensions(size, textureSize))
            return false;

        file.seekg(0, std::ios::beg);
        std::vector<std::uint8_t> pixels(static_cast<std::size_t>(size));
        if (!file.read(reinterpret_cast<char*>(pixels.data()), pixels.size()))
            return false;

        map.loaded = true;
        map.width = textureSize;
        map.height = textureSize;
        map.path = path;
        map.rgba = std::move(pixels);
        return true;
    }

    void EnsureRealMapLoaded()
    {
        std::lock_guard<std::mutex> lock(g_realMapMutex);
        if (g_realMap.attempted)
            return;

        g_realMap.attempted = true;

        std::vector<std::string> candidates;
        if (g_modContext != nullptr && !g_modContext->shroudtopia.mod_folder.empty())
        {
            const std::string modRoot = JoinPath(g_modContext->shroudtopia.mod_folder, "minimap_mod");
            AddRealMapCandidates(candidates, modRoot);
            AddRealMapCandidates(candidates, JoinPath(modRoot, "assets"));
        }

        const std::string gameDir = GetExecutableDirectory();
        if (!gameDir.empty())
        {
            const std::string installedModRoot = JoinPath(JoinPath(JoinPath(gameDir, "mods"), "minimap_mod"), "");
            AddRealMapCandidates(candidates, installedModRoot);
            AddRealMapCandidates(candidates, JoinPath(installedModRoot, "assets"));
        }

        AddRealMapCandidates(candidates, "");

        for (const std::string& path : candidates)
        {
            if (TryLoadRealMapFromPath(path, g_realMap))
            {
                std::ostringstream oss;
                oss << "[Minimap] loaded real Embervale map texture"
                    << " | path=" << path
                    << " | size=" << g_realMap.width << "x" << g_realMap.height
                    << " | source=UiMapResource 01bcbd07-bdbf-41c0-9999-5d58fb1a3aa1";
                Log(oss.str());
                return;
            }
        }

        Log("[Minimap] real Embervale map texture missing; fake procedural map is disabled");
    }

    bool TryLoadStaticPoisFromPath(const std::string& path, StaticPoiCatalog& catalog)
    {
        std::ifstream file(path, std::ios::binary | std::ios::ate);
        if (!file)
            return false;

        const std::streamoff size = file.tellg();
        if (size < 12)
            return false;

        file.seekg(0, std::ios::beg);
        std::vector<std::uint8_t> bytes(static_cast<std::size_t>(size));
        if (!file.read(reinterpret_cast<char*>(bytes.data()), bytes.size()))
            return false;

        const char expectedMagicV1[8] = { 'E', 'M', 'P', 'O', 'I', '0', '0', '1' };
        const char expectedMagicV2[8] = { 'E', 'M', 'P', 'O', 'I', '0', '0', '2' };
        if (std::memcmp(bytes.data(), expectedMagicV1, sizeof(expectedMagicV1)) != 0 &&
            std::memcmp(bytes.data(), expectedMagicV2, sizeof(expectedMagicV2)) != 0)
        {
            return false;
        }

        std::uint32_t count = 0;
        std::memcpy(&count, bytes.data() + 8, sizeof(count));
        if (count == 0 || count > STATIC_POI_MAX_ENTRIES)
            return false;

        const std::size_t expectedSize = 12 + static_cast<std::size_t>(count) * STATIC_POI_ENTRY_SIZE;
        if (bytes.size() != expectedSize)
            return false;

        std::vector<StaticPoi> pois;
        pois.reserve(count);
        for (std::uint32_t index = 0; index < count; ++index)
        {
            const std::uint8_t* entry = bytes.data() + 12 + static_cast<std::size_t>(index) * STATIC_POI_ENTRY_SIZE;
            StaticPoi poi{};
            std::memcpy(&poi.x, entry + 0, sizeof(poi.x));
            std::memcpy(&poi.y, entry + 4, sizeof(poi.y));
            std::memcpy(&poi.z, entry + 8, sizeof(poi.z));
            std::memcpy(&poi.kind, entry + 12, sizeof(poi.kind));

            if (!std::isfinite(poi.x) || !std::isfinite(poi.y) || !std::isfinite(poi.z))
                continue;

            if (poi.x < -512.0f || poi.z < -512.0f ||
                poi.x > REAL_MAP_WORLD_SIZE + 768.0f ||
                poi.z > REAL_MAP_WORLD_SIZE + 768.0f)
            {
                continue;
            }

            pois.push_back(poi);
        }

        if (pois.empty())
            return false;

        catalog.loaded = true;
        catalog.path = path;
        catalog.pois = std::move(pois);
        return true;
    }

    void EnsureStaticPoisLoaded()
    {
        std::lock_guard<std::mutex> lock(g_staticPoiMutex);
        if (g_staticPois.attempted)
            return;

        g_staticPois.attempted = true;

        std::vector<std::string> candidates;
        if (g_modContext != nullptr && !g_modContext->shroudtopia.mod_folder.empty())
        {
            const std::string modRoot = JoinPath(g_modContext->shroudtopia.mod_folder, "minimap_mod");
            candidates.push_back(JoinPath(modRoot, "embervale_pois.bin"));
            candidates.push_back(JoinPath(JoinPath(modRoot, "assets"), "embervale_pois.bin"));
        }

        const std::string gameDir = GetExecutableDirectory();
        if (!gameDir.empty())
        {
            candidates.push_back(JoinPath(JoinPath(JoinPath(gameDir, "mods"), "minimap_mod"), "embervale_pois.bin"));
            candidates.push_back(JoinPath(JoinPath(JoinPath(JoinPath(gameDir, "mods"), "minimap_mod"), "assets"), "embervale_pois.bin"));
        }

        candidates.push_back("embervale_pois.bin");

        for (const std::string& path : candidates)
        {
            if (TryLoadStaticPoisFromPath(path, g_staticPois))
            {
                std::ostringstream oss;
                oss << "[Minimap] loaded real Embervale POI catalog"
                    << " | path=" << path
                    << " | count=" << g_staticPois.pois.size()
                    << " | source=SceneResource/MapMarker asset extraction";
                Log(oss.str());
                return;
            }
        }

        Log("[Minimap] real Embervale POI catalog missing; runtime marker feed only");
    }

    // Classic path only (static POI opt-in). Live, north-up fog of war; everything counts
    // as unexplored while the fog feed is unavailable.
    bool IsWorldPointRevealedByFogOfWar(float worldX, float worldZ)
    {
        return MinimapFog::IsLive() && MinimapFog::SampleRevealed(worldX, worldZ) >= 128.0f / 255.0f;
    }

    void AddMinimapIconCandidates(std::vector<std::string>& candidates, const std::string& directory)
    {
        candidates.push_back(JoinPath(directory, "embervale_minimap_icons.bin"));
    }

    void AddPlayerArrowCandidates(std::vector<std::string>& candidates, const std::string& directory)
    {
        candidates.push_back(JoinPath(directory, "embervale_player_arrow.rgba"));
    }

    void PrepareMapIconGlyph(MinimapIcon& icon)
    {
        const std::size_t count = icon.rgba.size() / 4;
        std::size_t opaque = 0, light = 0, border = 0, lightBorder = 0;
        for (std::size_t i = 0; i < count; ++i)
            if (icon.rgba[i * 4 + 3] > 24)
            {
                ++opaque;
                const bool lit = icon.rgba[i * 4] * 0.30f + icon.rgba[i * 4 + 1] * 0.59f + icon.rgba[i * 4 + 2] * 0.11f > 127.5f;
                if (lit) ++light;
                const auto x = i % icon.width, y = i / icon.width;
                if (x == 0 || y == 0 || x + 1 == icon.width || y + 1 == icon.height ||
                    icon.rgba[(i - 1) * 4 + 3] <= 24 || icon.rgba[(i + 1) * 4 + 3] <= 24 ||
                    icon.rgba[(i - icon.width) * 4 + 3] <= 24 || icon.rgba[(i + icon.width) * 4 + 3] <= 24)
                { ++border; if (lit) ++lightBorder; }
            }
        // Infer two-tone tile backgrounds from the opaque edge, not total fill:
        // a large glyph can cover most of its tile. Uniform transparent glyphs
        // retain their alpha shape. Cache once rather than each drawn frame.
        const bool useLuminance = light > 0 && light < opaque;
        const bool darkGlyph = border > 0 ? lightBorder * 2 > border : light * 2 > opaque;
        icon.glyph.resize(count);
        for (std::size_t i = 0; i < count; ++i)
        {
            const float luminance = (icon.rgba[i * 4] * 0.30f + icon.rgba[i * 4 + 1] * 0.59f + icon.rgba[i * 4 + 2] * 0.11f) / 255.0f;
            icon.glyph[i] = icon.rgba[i * 4 + 3] > 24 &&
                (!useLuminance || (darkGlyph ? luminance < 0.45f : luminance > 0.55f));
        }
    }

    // The atlas bakes an opaque near-black plate behind every glyph. The widget draws
    // with clear rects (no blending), so the plate shows as a black box. Flood-fill from
    // the icon border through transparent or dark pixels and drop the dark ones; dark
    // details enclosed by the coloured glyph are kept.
    void RemoveDarkIconBackplate(MinimapIcon& icon)
    {
        const int width = static_cast<int>(icon.width);
        const int height = static_cast<int>(icon.height);
        const auto isDark = [&](int index)
        {
            const std::uint8_t* pixel = icon.rgba.data() + static_cast<std::size_t>(index) * 4u;
            return MaxValue(MaxValue(pixel[0], pixel[1]), pixel[2]) < 60;
        };
        const auto passable = [&](int index)
        {
            return icon.rgba[static_cast<std::size_t>(index) * 4u + 3u] <= 24 || isDark(index);
        };

        std::vector<std::uint8_t> visited(static_cast<std::size_t>(width) * static_cast<std::size_t>(height), 0);
        std::vector<int> stack;
        for (int x = 0; x < width; ++x)
        {
            stack.push_back(x);
            stack.push_back((height - 1) * width + x);
        }
        for (int y = 0; y < height; ++y)
        {
            stack.push_back(y * width);
            stack.push_back(y * width + width - 1);
        }

        while (!stack.empty())
        {
            const int index = stack.back();
            stack.pop_back();
            if (visited[static_cast<std::size_t>(index)] || !passable(index))
                continue;

            visited[static_cast<std::size_t>(index)] = 1;
            if (isDark(index))
                icon.rgba[static_cast<std::size_t>(index) * 4u + 3u] = 0;

            const int x = index % width;
            const int y = index / width;
            if (x > 0) stack.push_back(index - 1);
            if (x + 1 < width) stack.push_back(index + 1);
            if (y > 0) stack.push_back(index - width);
            if (y + 1 < height) stack.push_back(index + width);
        }
    }

    bool TryLoadMinimapIconsFromPath(const std::string& path, MinimapIconAtlas& atlas)
    {
        std::ifstream file(path, std::ios::binary | std::ios::ate);
        if (!file)
            return false;

        const std::streamoff fileSize = file.tellg();
        if (fileSize < 12)
            return false;

        file.seekg(0, std::ios::beg);
        std::vector<std::uint8_t> bytes(static_cast<std::size_t>(fileSize));
        if (!file.read(reinterpret_cast<char*>(bytes.data()), bytes.size()))
            return false;

        const char expectedMagic[8] = { 'E', 'M', 'I', 'C', 'O', '0', '0', '1' };
        if (std::memcmp(bytes.data(), expectedMagic, sizeof(expectedMagic)) != 0)
            return false;

        std::uint32_t count = 0;
        std::memcpy(&count, bytes.data() + 8, sizeof(count));
        if (count == 0 || count > MINIMAP_ICON_MAX_ENTRIES)
            return false;

        std::size_t cursor = 12;
        std::vector<MinimapIcon> icons;
        icons.reserve(count);
        for (std::uint32_t index = 0; index < count; ++index)
        {
            if (cursor + 12 > bytes.size())
                return false;

            MinimapIcon icon{};
            std::memcpy(&icon.key, bytes.data() + cursor + 0, sizeof(icon.key));
            std::memcpy(&icon.width, bytes.data() + cursor + 4, sizeof(icon.width));
            std::memcpy(&icon.height, bytes.data() + cursor + 8, sizeof(icon.height));
            cursor += 12;

            if (icon.width < MINIMAP_ICON_MIN_SIZE || icon.width > MINIMAP_ICON_MAX_SIZE ||
                icon.height < MINIMAP_ICON_MIN_SIZE || icon.height > MINIMAP_ICON_MAX_SIZE)
            {
                return false;
            }

            const std::size_t pixelBytes =
                static_cast<std::size_t>(icon.width) *
                static_cast<std::size_t>(icon.height) *
                4u;
            if (pixelBytes == 0 || cursor + pixelBytes > bytes.size())
                return false;

            icon.rgba.assign(bytes.begin() + static_cast<std::ptrdiff_t>(cursor), bytes.begin() + static_cast<std::ptrdiff_t>(cursor + pixelBytes));
            RemoveDarkIconBackplate(icon);
            PrepareMapIconGlyph(icon);
            cursor += pixelBytes;
            icons.push_back(std::move(icon));
        }

        if (cursor != bytes.size() || icons.empty())
            return false;

        atlas.loaded = true;
        atlas.path = path;
        atlas.icons = std::move(icons);
        return true;
    }

    void EnsureMinimapIconsLoaded()
    {
        std::lock_guard<std::mutex> lock(g_minimapIconMutex);
        if (g_minimapIcons.attempted)
            return;

        g_minimapIcons.attempted = true;

        std::vector<std::string> candidates;
        if (g_modContext != nullptr && !g_modContext->shroudtopia.mod_folder.empty())
        {
            const std::string modRoot = JoinPath(g_modContext->shroudtopia.mod_folder, "minimap_mod");
            AddMinimapIconCandidates(candidates, modRoot);
            AddMinimapIconCandidates(candidates, JoinPath(modRoot, "assets"));
        }

        const std::string gameDir = GetExecutableDirectory();
        if (!gameDir.empty())
        {
            const std::string installedModRoot = JoinPath(JoinPath(JoinPath(gameDir, "mods"), "minimap_mod"), "");
            AddMinimapIconCandidates(candidates, installedModRoot);
            AddMinimapIconCandidates(candidates, JoinPath(installedModRoot, "assets"));
        }

        AddMinimapIconCandidates(candidates, "");

        for (const std::string& path : candidates)
        {
            if (TryLoadMinimapIconsFromPath(path, g_minimapIcons))
            {
                std::ostringstream oss;
                oss << "[Minimap] loaded real map marker icon atlas"
                    << " | path=" << path
                    << " | count=" << g_minimapIcons.icons.size()
                    << " | source=MapMarkerRegistryResource/UiTextureResource";
                Log(oss.str());
                return;
            }
        }

        Log("[Minimap] real marker icon atlas missing; legacy primitive marker fallback remains active");
    }

    bool TryLoadPlayerArrowFromPath(const std::string& path, RealMapTexture& arrow)
    {
        std::ifstream file(path, std::ios::binary | std::ios::ate);
        if (!file)
            return false;

        const std::streamoff size = file.tellg();
        int textureSize = 0;
        if (!TryResolveRgbaMapDimensions(size, textureSize))
            return false;

        file.seekg(0, std::ios::beg);
        std::vector<std::uint8_t> pixels(static_cast<std::size_t>(size));
        if (!file.read(reinterpret_cast<char*>(pixels.data()), pixels.size()))
            return false;

        arrow.loaded = true;
        arrow.width = textureSize;
        arrow.height = textureSize;
        arrow.path = path;
        arrow.rgba = std::move(pixels);
        return true;
    }

    void EnsurePlayerArrowLoaded()
    {
        std::lock_guard<std::mutex> lock(g_playerArrowMutex);
        if (g_playerArrow.attempted)
            return;

        g_playerArrow.attempted = true;

        std::vector<std::string> candidates;
        if (g_modContext != nullptr && !g_modContext->shroudtopia.mod_folder.empty())
        {
            const std::string modRoot = JoinPath(g_modContext->shroudtopia.mod_folder, "minimap_mod");
            AddPlayerArrowCandidates(candidates, modRoot);
            AddPlayerArrowCandidates(candidates, JoinPath(modRoot, "assets"));
        }

        const std::string gameDir = GetExecutableDirectory();
        if (!gameDir.empty())
        {
            const std::string installedModRoot = JoinPath(JoinPath(JoinPath(gameDir, "mods"), "minimap_mod"), "");
            AddPlayerArrowCandidates(candidates, installedModRoot);
            AddPlayerArrowCandidates(candidates, JoinPath(installedModRoot, "assets"));
        }

        AddPlayerArrowCandidates(candidates, "");

        for (const std::string& path : candidates)
        {
            if (TryLoadPlayerArrowFromPath(path, g_playerArrow))
            {
                std::ostringstream oss;
                oss << "[Minimap] loaded premium player arrow"
                    << " | path=" << path
                    << " | size=" << g_playerArrow.width << "x" << g_playerArrow.height;
                Log(oss.str());
                return;
            }
        }

        Log("[Minimap] premium player arrow missing; vector fallback enabled");
    }

    template <typename Layer>
    std::string TryLoadMapLayer(const std::vector<std::string>& directories, const char* name,
        bool (*loader)(const std::string&, Layer&, std::string&), Layer& layer)
    {
        std::string reason = "file not found";
        for (const std::string& directory : directories)
        {
            std::string error;
            if (loader(JoinPath(directory, name), layer, error))
                return "ok";
            // Report a broken file rather than a later missing candidate.
            if (error != "cannot open file" && reason == "file not found")
                reason = error;
        }

        Log(std::string("[Minimap] map layer unavailable | file=") + name + " | reason=" + reason);
        return reason;
    }

    // The folders of the map layer files, in order: the mod folder (and its assets), the installed
    // mods\minimap_mod (and its assets), the working directory.
    std::vector<std::string> MapLayerDirectories()
    {
        std::vector<std::string> directories;
        if (g_modContext != nullptr && !g_modContext->shroudtopia.mod_folder.empty())
        {
            const std::string modRoot = JoinPath(g_modContext->shroudtopia.mod_folder, "minimap_mod");
            directories.push_back(modRoot);
            directories.push_back(JoinPath(modRoot, "assets"));
        }

        const std::string gameDir = GetExecutableDirectory();
        if (!gameDir.empty())
        {
            const std::string installedModRoot = JoinPath(JoinPath(gameDir, "mods"), "minimap_mod");
            directories.push_back(installedModRoot);
            directories.push_back(JoinPath(installedModRoot, "assets"));
        }

        directories.push_back("");
        return directories;
    }

    // Static shroud zones and terrain height for the Pergament renderer (rework/map_layers.h).
    // Missing or invalid files only disable shroud clouds or contour lines.
    void EnsureMapLayersLoaded()
    {
        std::lock_guard<std::mutex> lock(g_mapLayersMutex);
        if (g_mapLayersAttempted)
            return;

        g_mapLayersAttempted = true;

        const std::vector<std::string> directories = MapLayerDirectories();

        const std::string shroud = TryLoadMapLayer(directories, "embervale_shroud_1280.bin", &MinimapLayers::LoadShroudLayer, g_shroudLayer);
        const std::string height = TryLoadMapLayer(directories, "embervale_height_1280.u16", &MinimapLayers::LoadHeightLayer, g_heightLayer);
        g_heightLayerStatus = height;
        Log("[Minimap] loaded map layers | shroud=" + shroud + " | height=" + height);
    }

    void CaveLogSink(const char* line)
    {
        if (line != nullptr)
            Log(line);
    }

    // Cave detection, step 1 (docs/cave-detect.md): log lines only, nothing is drawn. Update
    // thread. No game read: the position comes from PublishPlayerPosition, the rest from the
    // fog and marker modules' own state.
    void ServiceCaveMap(DWORD now);

    void ServiceCaveDetect(DWORD now)
    {
        // The detector steps for the log (cave_detect_log) and for the cave map (docs/cave-map.md).
        const bool caveMap = MinimapCaveMap::IsActive();
        if (!MinimapCave::IsEnabled() && !caveMap)
            return;
        CapturedPlayerPosition position{};
        const bool havePosition = PeekPlayerPosition(position);

        // Once per process: the layers are loaded once and never freed, so the pointers stay valid.
        static bool layersPublished = false;
        static std::string heightStatus;
        if (!layersPublished && (g_worldSessionReady.load() || havePosition))
        {
            EnsureMapLayersLoaded();
            constexpr std::size_t cells = static_cast<std::size_t>(MinimapCoords::kLayerSize) * MinimapCoords::kLayerSize;
            std::lock_guard<std::mutex> lock(g_mapLayersMutex);
            heightStatus = g_heightLayerStatus;
            if (g_heightLayer.size == MinimapCoords::kLayerSize && g_heightLayer.values.size() == cells)
                MinimapCave::SetHeightLayer(g_heightLayer.values.data(), g_heightLayer.size, g_heightLayer.worldSize);
            else if (heightStatus == "ok")
                heightStatus = "unexpected size";
            if (g_shroudLayer.size == MinimapCoords::kLayerSize && g_shroudLayer.level.size() == cells)
                MinimapCave::SetShroudLevels(g_shroudLayer.level.data(), g_shroudLayer.size);
            layersPublished = true;
        }

        MinimapCave::Context ctx;
        if (havePosition)
        {
            ctx.posValid = true;
            ctx.posAgeMs = TickAgeMs(now, position.lastUpdateTick);
            ctx.channel = position.channel;
            ctx.channelName = position.channel == 30 ? "camera" : PlayerPositionChannelName(position.channel);
            ctx.posVerified = position.playerId != 0;
        }
        const bool fogCapture = MinimapFog::GetStatus().enabled;
        ctx.fogGate = !fogCapture ? -1 : (g_fogGate.rva != 0 ? 1 : 0);
        ctx.gateRva = g_fogGate.rva;
        ctx.gateOffset = g_fogGate.flagOffset;
        ctx.gateMask = g_fogGate.mask;
        if (fogCapture)
            ctx.revealKnown = MinimapFog::LocalRevealAge(now, ctx.revealAgeMs);
        const MinimapMarkers::Status markers = MinimapMarkers::GetStatus();
        ctx.markerHookAgeMs = markers.lastAttemptTick != 0 ? TickAgeMs(now, markers.lastAttemptTick) : MinimapCave::kNever;
        ctx.markerValidAgeMs = markers.lastValidTick != 0 ? TickAgeMs(now, markers.lastValidTick) : MinimapCave::kNever;
        ctx.markers = !markers.enabled ? 0 : markers.disabled ? 1 : ctx.markerValidAgeMs <= 2000 ? 2 : 3;
        ctx.heightStatus = heightStatus.empty() ? nullptr : heightStatus.c_str();
        if (MinimapCave::IsEnabled())
            MinimapCave::Service(now, ctx, &CaveLogSink);
        if (caveMap)
            ServiceCaveMap(now);
    }

    // Cave layout (docs/cave-map.md, floor plan), Update thread: creates the underlay provider once,
    // passes the cave_layout mode, starts the one background load of embervale_caves.bin (never on
    // this thread or the present thread) and logs its one result line. Failures leave the trail view.
    void ServiceCaveLayout()
    {
        const auto mode = static_cast<MinimapCaveLayout::Mode>(g_caveLayoutMode.load());
        try
        {
            if (g_caveLayout == nullptr)
            {
                g_caveLayout = new MinimapCaveLayout::Provider();
                MinimapCaveMap::SetUnderlay(g_caveLayout);
            }
            g_caveLayout->SetMode(mode);
            if (mode != MinimapCaveLayout::Mode::Off && g_caveLayout->GetState() == MinimapCaveLayout::Provider::State::Idle)
            {
                std::vector<std::string> candidates;
                for (const std::string& directory : MapLayerDirectories())
                    candidates.push_back(JoinPath(directory, MinimapCaveLayout::kFileName));
                g_caveLayout->StartLoad(candidates);
            }
            char line[MinimapCaveMap::kLineSize];
            if (g_caveLayout->TakeLine(line, sizeof(line)))
                Log(line);
        }
        catch (...)
        {
            // bad_alloc before the load started: the provider stays idle (Fill draws nothing).
        }
    }

    // Cave map (docs/cave-map.md 4), Update thread: samples, view, trail, raster, saves. Any
    // exception turns the cave map off for the process; the surface map stays.
    void ServiceCaveMap(DWORD now)
    {
        ServiceCaveLayout();
        MinimapCaveMap::UpdateContext ctx;
        ctx.zoomStep = ClampValue(g_caveZoomStep.load(), MinimapCaveMap::kMinZoom, MinimapCaveMap::kMaxZoom);
        const int renderer = g_caveRendererState.load();
        ctx.renderer = renderer == 1 ? "cave" : renderer == 2 ? "unavailable" : "pending";
        const char* failure = nullptr;
        try { MinimapCaveMap::Update(static_cast<std::uint32_t>(now), ctx, &CaveMapLogSink); }
        catch (const std::bad_alloc&) { failure = "exception in update (bad_alloc)"; }
        catch (...) { failure = "exception in update"; }
        if (failure != nullptr)
        {
            try { MinimapCaveMap::SetBroken(failure, &CaveMapLogSink); }
            catch (...) {}
        }
        g_caveViewShown.store(MinimapCaveMap::IsViewShown() && g_caveRendererState.load() == 1);
    }

    bool TryResolveFrameRgbaDimensions(std::streamoff byteSize, int& outTextureSize)
    {
        if (byteSize <= 0 || (byteSize % 4) != 0)
            return false;

        const std::uint64_t pixelCount = static_cast<std::uint64_t>(byteSize / 4);
        const int textureSize = static_cast<int>(std::sqrt(static_cast<double>(pixelCount)) + 0.5);
        if (textureSize < MINIMAP_FRAME_MIN_SIZE || textureSize > MINIMAP_FRAME_MAX_SIZE)
            return false;

        if (static_cast<std::uint64_t>(textureSize) * static_cast<std::uint64_t>(textureSize) != pixelCount)
            return false;

        outTextureSize = textureSize;
        return true;
    }

    void AddMinimapFrameCandidates(std::vector<std::string>& candidates, const std::string& directory)
    {
        const char* names[] = {
            "embervale_minimap_frame.rgba",
            "embervale_minimap_frame_512.rgba",
            "embervale_minimap_frame_384.rgba",
            "embervale_minimap_frame_320.rgba"
        };

        for (const char* name : names)
            candidates.push_back(JoinPath(directory, name));
    }

    bool TryLoadMinimapFrameFromPath(const std::string& path, MinimapFrameAsset& asset)
    {
        std::ifstream file(path, std::ios::binary | std::ios::ate);
        if (!file)
            return false;

        const std::streamoff fileSize = file.tellg();
        int textureSize = 0;
        if (!TryResolveFrameRgbaDimensions(fileSize, textureSize))
            return false;

        file.seekg(0, std::ios::beg);
        std::vector<std::uint8_t> rgba(static_cast<std::size_t>(fileSize));
        if (!file.read(reinterpret_cast<char*>(rgba.data()), rgba.size()))
            return false;

        constexpr int kColorLevels = 64;
        constexpr int kColorMapSize = kColorLevels * kColorLevels * kColorLevels;
        std::vector<int> colorToGroup(kColorMapSize, -1);
        std::vector<MinimapFrameColorGroup> groups;
        groups.reserve(96);

        const auto quantize = [](std::uint8_t value) -> std::uint8_t
        {
            return static_cast<std::uint8_t>(value >> 2);
        };
        const auto expand = [](std::uint8_t value) -> std::uint8_t
        {
            return static_cast<std::uint8_t>((static_cast<unsigned int>(value) * 255u + 31u) / 63u);
        };
        const auto makeKey = [](std::uint8_t red, std::uint8_t green, std::uint8_t blue) -> int
        {
            return (static_cast<int>(red) << 12) | (static_cast<int>(green) << 6) | static_cast<int>(blue);
        };
        const auto appendRun = [&](int y, int startX, int endX, int colorKey)
        {
            if (endX <= startX || colorKey < 0 || colorKey >= kColorMapSize)
                return;

            int groupIndex = colorToGroup[static_cast<std::size_t>(colorKey)];
            if (groupIndex < 0)
            {
                const std::uint8_t red = static_cast<std::uint8_t>((colorKey >> 12) & 0x3F);
                const std::uint8_t green = static_cast<std::uint8_t>((colorKey >> 6) & 0x3F);
                const std::uint8_t blue = static_cast<std::uint8_t>(colorKey & 0x3F);

                MinimapFrameColorGroup group{};
                group.red = expand(red);
                group.green = expand(green);
                group.blue = expand(blue);
                groups.push_back(std::move(group));
                groupIndex = static_cast<int>(groups.size() - 1);
                colorToGroup[static_cast<std::size_t>(colorKey)] = groupIndex;
            }

            MinimapFrameRun run{};
            run.x = static_cast<std::uint16_t>(startX);
            run.y = static_cast<std::uint16_t>(y);
            run.width = static_cast<std::uint16_t>(endX - startX);
            groups[static_cast<std::size_t>(groupIndex)].runs.push_back(run);
        };

        for (int y = 0; y < textureSize; ++y)
        {
            int runStart = -1;
            int runKey = -1;
            for (int x = 0; x < textureSize; ++x)
            {
                const std::size_t offset =
                    (static_cast<std::size_t>(y) * static_cast<std::size_t>(textureSize) + static_cast<std::size_t>(x)) *
                    4u;
                const std::uint8_t alpha = rgba[offset + 3];
                if (alpha <= 40)
                {
                    appendRun(y, runStart, x, runKey);
                    runStart = -1;
                    runKey = -1;
                    continue;
                }

                const int colorKey = makeKey(
                    quantize(rgba[offset + 0]),
                    quantize(rgba[offset + 1]),
                    quantize(rgba[offset + 2]));

                if (runStart >= 0 && runKey == colorKey)
                    continue;

                appendRun(y, runStart, x, runKey);
                runStart = x;
                runKey = colorKey;
            }
            appendRun(y, runStart, textureSize, runKey);
        }

        if (groups.empty())
            return false;

        asset.loaded = true;
        asset.width = textureSize;
        asset.height = textureSize;
        asset.path = path;
        asset.rgba = std::move(rgba);
        asset.groups = std::move(groups);
        return true;
    }

    void EnsureMinimapFrameLoaded()
    {
        std::lock_guard<std::mutex> lock(g_minimapFrameMutex);
        if (g_minimapFrame.attempted)
            return;

        g_minimapFrame.attempted = true;

        std::vector<std::string> candidates;
        if (g_modContext != nullptr && !g_modContext->shroudtopia.mod_folder.empty())
        {
            const std::string modRoot = JoinPath(g_modContext->shroudtopia.mod_folder, "minimap_mod");
            AddMinimapFrameCandidates(candidates, modRoot);
            AddMinimapFrameCandidates(candidates, JoinPath(modRoot, "assets"));
        }

        const std::string gameDir = GetExecutableDirectory();
        if (!gameDir.empty())
        {
            const std::string installedModRoot = JoinPath(JoinPath(JoinPath(gameDir, "mods"), "minimap_mod"), "");
            AddMinimapFrameCandidates(candidates, installedModRoot);
            AddMinimapFrameCandidates(candidates, JoinPath(installedModRoot, "assets"));
        }

        AddMinimapFrameCandidates(candidates, "");

        for (const std::string& path : candidates)
        {
            if (TryLoadMinimapFrameFromPath(path, g_minimapFrame))
            {
                std::size_t runCount = 0;
                for (const MinimapFrameColorGroup& group : g_minimapFrame.groups)
                    runCount += group.runs.size();

                std::ostringstream oss;
                oss << "[Minimap] loaded raster minimap frame"
                    << " | path=" << path
                    << " | size=" << g_minimapFrame.width << "x" << g_minimapFrame.height
                    << " | colors=" << g_minimapFrame.groups.size()
                    << " | runs=" << runCount;
                Log(oss.str());
                return;
            }
        }

        Log("[Minimap] raster minimap frame missing; using vector fallback frame");
    }

    bool HasLoadedMinimapFrame()
    {
        EnsureMinimapFrameLoaded();
        std::lock_guard<std::mutex> lock(g_minimapFrameMutex);
        return g_minimapFrame.loaded;
    }

    bool HasLoadedMinimapIconAtlas()
    {
        std::lock_guard<std::mutex> lock(g_minimapIconMutex);
        return g_minimapIcons.loaded;
    }

    bool TryCopyMinimapIconExact(std::uint32_t key, MinimapIcon& outIcon)
    {
        EnsureMinimapIconsLoaded();

        std::lock_guard<std::mutex> lock(g_minimapIconMutex);
        if (!g_minimapIcons.loaded)
            return false;

        for (const MinimapIcon& icon : g_minimapIcons.icons)
        {
            if (icon.key == key)
            {
                outIcon = icon;
                return true;
            }
        }

        return false;
    }

    std::uint32_t ResolveMinimapIconKey(std::uint32_t key)
    {
        return key;
    }

    bool TryCopyMinimapIcon(std::uint32_t key, MinimapIcon& outIcon)
    {
        const std::uint32_t resolvedKey = ResolveMinimapIconKey(key);
        if (TryCopyMinimapIconExact(resolvedKey, outIcon))
            return true;

        return resolvedKey != key && TryCopyMinimapIconExact(key, outIcon);
    }

    void DrawMapIconDiamond(VulkanMinimapRenderer& renderer, void* commandBuffer,
        int cx, int cy, int radius, int x, int y, int size, float r, float g, float b)
    {
        for (int dy = -size; dy <= size; ++dy)
        {
            const int mapY = y + dy - cy;
            if (std::abs(mapY) > radius) continue;
            const int half = static_cast<int>(std::sqrt(static_cast<float>(radius * radius - mapY * mapY)));
            const int left = MaxValue(x - size + std::abs(dy), cx - half);
            const int right = MinValue(x + size - std::abs(dy), cx + half);
            if (left <= right) CmdClearRect(renderer, commandBuffer, r, g, b, 1.0f, left, y + dy, right - left + 1, 1);
        }
    }

    bool TryDrawMinimapRasterIcon(VulkanMinimapRenderer& renderer, void* commandBuffer, int cx, int cy, int radius, int x, int y, std::uint32_t kind, bool clipped)
    {
        MinimapIcon icon{};
        if (!TryCopyMinimapIcon(kind, icon))
            return false;

        const int targetWidth = clipped ? MaxValue(18, static_cast<int>(icon.width * 3u / 4u)) : static_cast<int>(icon.width);
        const int targetHeight = clipped ? MaxValue(18, static_cast<int>(icon.height * 3u / 4u)) : static_cast<int>(icon.height);
        const int left = x - targetWidth / 2;
        const int top = y - targetHeight / 2;
        const int radiusSq = radius * radius;

        const bool styled = g_worldMapIconStyle.load();
        if (styled)
        {
            const int diamond = MaxValue(6, MaxValue(targetWidth, targetHeight) / 2 + 1);
            DrawMapIconDiamond(renderer, commandBuffer, cx, cy, radius, x, y, diamond + 2, 0.99f, 0.95f, 0.78f);
            DrawMapIconDiamond(renderer, commandBuffer, cx, cy, radius, x, y, diamond, 0.97f, 0.75f, 0.16f);
        }
        for (int dstY = 0; dstY < targetHeight; ++dstY)
        {
            const int screenY = top + dstY;
            const int dy = screenY - cy;
            const std::uint32_t srcY = MinValue<std::uint32_t>(
                icon.height - 1u,
                static_cast<std::uint32_t>((static_cast<std::uint64_t>(dstY) * icon.height) / static_cast<std::uint32_t>(targetHeight)));
            int runStart = -1;
            float runRed = 0.0f;
            float runGreen = 0.0f;
            float runBlue = 0.0f;

            const auto flushRun = [&](int endX)
            {
                if (runStart < 0 || endX <= runStart)
                    return;

                CmdClearRect(renderer, commandBuffer, runRed, runGreen, runBlue, 1.0f, runStart, screenY, endX - runStart, 1);
                runStart = -1;
            };

            for (int dstX = 0; dstX < targetWidth; ++dstX)
            {
                const int screenX = left + dstX;
                const int dx = screenX - cx;
                if (dx * dx + dy * dy > radiusSq)
                {
                    flushRun(screenX);
                    continue;
                }

                const std::uint32_t srcX = MinValue<std::uint32_t>(
                    icon.width - 1u,
                    static_cast<std::uint32_t>((static_cast<std::uint64_t>(dstX) * icon.width) / static_cast<std::uint32_t>(targetWidth)));
                const std::size_t offset =
                    (static_cast<std::size_t>(srcY) * static_cast<std::size_t>(icon.width) + static_cast<std::size_t>(srcX)) *
                    4u;
                const std::uint8_t alpha = icon.rgba[offset + 3];
                if (alpha <= 24 || (styled && (offset / 4 >= icon.glyph.size() || !icon.glyph[offset / 4])))
                {
                    flushRun(screenX);
                    continue;
                }

                const float red = styled ? 0.33f : static_cast<float>(icon.rgba[offset + 0]) / 255.0f;
                const float green = styled ? 0.20f : static_cast<float>(icon.rgba[offset + 1]) / 255.0f;
                const float blue = styled ? 0.05f : static_cast<float>(icon.rgba[offset + 2]) / 255.0f;

                if (runStart >= 0 &&
                    std::fabs(runRed - red) < 0.002f &&
                    std::fabs(runGreen - green) < 0.002f &&
                    std::fabs(runBlue - blue) < 0.002f)
                {
                    continue;
                }

                flushRun(screenX);
                runStart = screenX;
                runRed = red;
                runGreen = green;
                runBlue = blue;
            }

            flushRun(left + targetWidth);
        }

        return true;
    }

    bool SampleRealMapColor(float worldX, float worldZ, float& red, float& green, float& blue)
    {
        std::lock_guard<std::mutex> lock(g_realMapMutex);
        if (!g_realMap.loaded || g_realMap.rgba.empty())
            return false;

        const float u = ClampValue(worldX / REAL_MAP_WORLD_SIZE, 0.0f, 1.0f);
        const float v = ClampValue(1.0f - (worldZ / REAL_MAP_WORLD_SIZE), 0.0f, 1.0f);
        const int x = ClampValue(static_cast<int>(u * static_cast<float>(g_realMap.width - 1)), 0, g_realMap.width - 1);
        const int y = ClampValue(static_cast<int>(v * static_cast<float>(g_realMap.height - 1)), 0, g_realMap.height - 1);
        const std::size_t offset = (static_cast<std::size_t>(y) * static_cast<std::size_t>(g_realMap.width) + static_cast<std::size_t>(x)) * 4;

        red = static_cast<float>(g_realMap.rgba[offset + 0]) / 255.0f;
        green = static_cast<float>(g_realMap.rgba[offset + 1]) / 255.0f;
        blue = static_cast<float>(g_realMap.rgba[offset + 2]) / 255.0f;
        return true;
    }

    struct MinimapWorldPoint
    {
        float x = 0.0f;
        float z = 0.0f;
        std::uint32_t kind = 0;
    };

    bool TryResolveKnownMarkerIconKey(std::uint32_t candidate, std::uint32_t& outKey)
    {
        if (candidate <= 0xFFFFu)
            return false;

        EnsureMinimapIconsLoaded();

        std::lock_guard<std::mutex> lock(g_minimapIconMutex);
        if (!g_minimapIcons.loaded)
            return false;

        for (const MinimapIcon& icon : g_minimapIcons.icons)
        {
            if (icon.key == candidate)
            {
                outKey = candidate;
                return true;
            }
        }

        return false;
    }

    bool IsKnownMarkerIconKeyLocked(std::uint32_t candidate)
    {
        if (candidate <= 0xFFFFu || !g_minimapIcons.loaded)
            return false;

        for (const MinimapIcon& icon : g_minimapIcons.icons)
        {
            if (icon.key == candidate)
                return true;
        }

        return false;
    }

    bool IsSpecialMapMarkerKind(std::uint32_t candidate)
    {
        return candidate == MAP_MARKER_QUEST_IMPORTANT_KIND ||
            candidate == MAP_MARKER_QUEST_KIND;
    }

    bool TryReadMapMarkerTypeFromRawWords(const std::uint64_t* words, std::size_t wordCount, std::uint32_t& outKind)
    {
        if (words == nullptr || wordCount < 3)
            return false;

        outKind = static_cast<std::uint32_t>(words[2] & 0xFFFFFFFFu);
        return outKind != 0;
    }

    std::uint32_t ResolveIconKeyFromRawWordsIfAtlasLoaded(const std::uint64_t* words, std::size_t wordCount, std::uint32_t fallback)
    {
        std::lock_guard<std::mutex> lock(g_minimapIconMutex);
        if (!g_minimapIcons.loaded)
        {
            std::uint32_t markerType = 0;
            if (TryReadMapMarkerTypeFromRawWords(words, wordCount, markerType) && IsSpecialMapMarkerKind(markerType))
                return markerType;
            return fallback;
        }

        std::uint32_t markerType = 0;
        if (TryReadMapMarkerTypeFromRawWords(words, wordCount, markerType) &&
            (IsSpecialMapMarkerKind(markerType) || IsKnownMarkerIconKeyLocked(markerType)))
        {
            return markerType;
        }

        if (IsKnownMarkerIconKeyLocked(fallback))
            return fallback;

        for (std::size_t index = 0; index < wordCount; ++index)
        {
            const std::uint32_t low = static_cast<std::uint32_t>(words[index] & 0xFFFFFFFFu);
            const std::uint32_t high = static_cast<std::uint32_t>((words[index] >> 32u) & 0xFFFFFFFFu);
            if (IsKnownMarkerIconKeyLocked(low))
                return low;
            if (IsKnownMarkerIconKeyLocked(high))
                return high;
        }

        return fallback;
    }

    std::uint32_t ResolveIconKeyFromRawWords(const std::uint64_t* words, std::size_t wordCount, std::uint32_t fallback)
    {
        EnsureMinimapIconsLoaded();

        std::lock_guard<std::mutex> lock(g_minimapIconMutex);
        if (!g_minimapIcons.loaded)
        {
            std::uint32_t markerType = 0;
            if (TryReadMapMarkerTypeFromRawWords(words, wordCount, markerType) && IsSpecialMapMarkerKind(markerType))
                return markerType;
            return fallback;
        }

        std::uint32_t markerType = 0;
        if (TryReadMapMarkerTypeFromRawWords(words, wordCount, markerType) &&
            (IsSpecialMapMarkerKind(markerType) || IsKnownMarkerIconKeyLocked(markerType)))
        {
            return markerType;
        }

        if (IsKnownMarkerIconKeyLocked(fallback))
            return fallback;

        for (std::size_t index = 0; index < wordCount; ++index)
        {
            const std::uint32_t low = static_cast<std::uint32_t>(words[index] & 0xFFFFFFFFu);
            const std::uint32_t high = static_cast<std::uint32_t>((words[index] >> 32u) & 0xFFFFFFFFu);
            if (IsKnownMarkerIconKeyLocked(low))
                return low;
            if (IsKnownMarkerIconKeyLocked(high))
                return high;
        }

        return fallback;
    }

    std::uint32_t ResolveCapturedWaypointKind(const CapturedWaypoint& waypoint)
    {
        std::uint32_t key = 0;
        if (TryResolveKnownMarkerIconKey(waypoint.id, key))
            return key;

        return ResolveIconKeyFromRawWords(waypoint.raw, sizeof(waypoint.raw) / sizeof(waypoint.raw[0]), 10);
    }

    std::uint32_t ResolveCapturedMarkerKind(const CapturedNearbyMarker& marker)
    {
        return ResolveIconKeyFromRawWords(marker.raw, sizeof(marker.raw) / sizeof(marker.raw[0]), marker.kind);
    }

    std::uint32_t ResolveCapturedVisibleMapMarkerKind(const CapturedMapMarkerVisibility& marker)
    {
        return ResolveIconKeyFromRawWords(marker.raw, sizeof(marker.raw) / sizeof(marker.raw[0]), marker.kind);
    }

    bool TryInitMapMarkerVisibilityRecord(void* ctx, MapMarkerVisibilityIterationRecord& record)
    {
        __try
        {
            g_iterInit(ctx, &record, static_cast<std::uint32_t>(sizeof(record)));
            return g_iterNext(ctx, &record, static_cast<std::uint32_t>(sizeof(record)));
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            return false;
        }
    }

    bool IsPlausibleMapMarkerPosition(float x, float y, float z)
    {
        return IsPlausibleWorldPosition(x, y, z) &&
            x >= -512.0f &&
            z >= -512.0f &&
            x <= REAL_MAP_WORLD_SIZE + 768.0f &&
            z <= REAL_MAP_WORLD_SIZE + 768.0f;
    }

    bool TryCaptureMarkerWorldPositionFromBlock(uintptr_t base, std::size_t scanBytes, std::int64_t& outX, std::int64_t& outY, std::int64_t& outZ, std::size_t& bestOffset)
    {
        if (!IsLikelyRuntimePointer(base) || scanBytes < sizeof(std::uint64_t) * 5)
            return false;

        bool found = false;
        for (std::size_t offset = 0; offset + sizeof(std::uint64_t) * 5 <= scanBytes; offset += sizeof(std::uint64_t))
        {
            std::uint64_t raw[5] = {};
            if (!SafeRead(base + offset, raw, sizeof(raw)))
                continue;

            std::int64_t x = 0;
            std::int64_t y = 0;
            std::int64_t z = 0;
            if (!TryDecodeFixedWorldPosition(raw, x, y, z))
                continue;

            if (!IsPlausibleMapMarkerPosition(FixedToWorld(x), FixedToWorld(y), FixedToWorld(z)))
                continue;

            if (!found || offset < bestOffset)
            {
                outX = x;
                outY = y;
                outZ = z;
                bestOffset = offset;
                found = true;
            }
        }

        return found;
    }

    bool TryCaptureMarkerWorldPositionFromPointerChildren(uintptr_t root, std::int64_t& outX, std::int64_t& outY, std::int64_t& outZ, std::size_t& bestOffset)
    {
        if (!IsLikelyRuntimePointer(root))
            return false;

        bool found = false;
        for (std::size_t pointerOffset = 0; pointerOffset < 0x40; pointerOffset += sizeof(uintptr_t))
        {
            uintptr_t child = 0;
            if (!SafeReadValue(root + pointerOffset, child) || !IsLikelyRuntimePointer(child))
                continue;

            std::size_t childOffset = 0;
            if (!TryCaptureMarkerWorldPositionFromBlock(child, 0x100, outX, outY, outZ, childOffset))
                continue;

            const std::size_t combinedOffset = 0x1000 + pointerOffset * 0x100 + childOffset;
            if (!found || combinedOffset < bestOffset)
            {
                bestOffset = combinedOffset;
                found = true;
            }
        }

        return found;
    }

    bool TryResolveVisibleMapMarkerWorldPosition(const MapMarkerVisibilityIterationRecord& record, CapturedMapMarkerVisibility& marker)
    {
        std::size_t bestOffset = static_cast<std::size_t>(-1);
        bool found = false;

        const auto tryRoot = [&](uintptr_t root, std::size_t bytes)
        {
            std::size_t offset = bestOffset;
            std::int64_t x = 0;
            std::int64_t y = 0;
            std::int64_t z = 0;
            if (TryCaptureMarkerWorldPositionFromBlock(root, bytes, x, y, z, offset) && (!found || offset < bestOffset))
            {
                marker.x = x;
                marker.y = y;
                marker.z = z;
                bestOffset = offset;
                found = true;
            }
        };

        const uintptr_t markerAddress = reinterpret_cast<uintptr_t>(record.marker);
        const uintptr_t entityAddress = reinterpret_cast<uintptr_t>(record.entity);
        const uintptr_t unknownAddress = reinterpret_cast<uintptr_t>(record.unknown0);
        const uintptr_t stateAddress = reinterpret_cast<uintptr_t>(record.visibilityState);

        tryRoot(markerAddress, 0x100);
        tryRoot(entityAddress, 0x180);
        tryRoot(unknownAddress, 0x100);
        tryRoot(stateAddress, 0x60);

        marker.hasWorldPosition = found;
        return found;
    }

    void PruneVisibleMapMarkersLocked(DWORD now)
    {
        if (now - g_lastVisibleMapMarkerPruneTick < VISIBLE_MAP_MARKER_PRUNE_MS)
            return;

        g_lastVisibleMapMarkerPruneTick = now;
        g_visibleMapMarkers.erase(
            std::remove_if(g_visibleMapMarkers.begin(), g_visibleMapMarkers.end(), [now](const CapturedMapMarkerVisibility& marker)
            {
                return now - marker.lastUpdateTick > VISIBLE_MAP_MARKER_STALE_MS;
            }),
            g_visibleMapMarkers.end());
    }

    void PublishVisibleMapMarker(CapturedMapMarkerVisibility&& marker)
    {
        const DWORD now = GetTickCount();
        marker.lastUpdateTick = now;

        std::size_t visibleCount = 0;
        std::size_t positionedCount = 0;
        bool changed = false;
        {
            std::lock_guard<std::mutex> lock(g_visibleMapMarkerMutex);
            PruneVisibleMapMarkersLocked(now);

            auto existing = std::find_if(g_visibleMapMarkers.begin(), g_visibleMapMarkers.end(), [&marker](const CapturedMapMarkerVisibility& current)
            {
                return SameVisibleMapMarkerIdentity(current, marker);
            });

            if (existing != g_visibleMapMarkers.end())
            {
                const bool hadPosition = existing->hasWorldPosition;
                if (!marker.hasWorldPosition && hadPosition)
                {
                    marker.x = existing->x;
                    marker.y = existing->y;
                    marker.z = existing->z;
                    marker.hasWorldPosition = true;
                }

                changed = existing->visibility != marker.visibility ||
                    existing->kind != marker.kind ||
                    existing->hasWorldPosition != marker.hasWorldPosition ||
                    existing->x != marker.x ||
                    existing->z != marker.z;
                *existing = marker;
            }
            else if (marker.visibility != 0 && g_visibleMapMarkers.size() < VISIBLE_MAP_MARKER_MAX_ENTRIES)
            {
                g_visibleMapMarkers.push_back(marker);
                changed = true;
            }

            for (const CapturedMapMarkerVisibility& current : g_visibleMapMarkers)
            {
                if (current.visibility == 0 || now - current.lastUpdateTick > VISIBLE_MAP_MARKER_STALE_MS)
                    continue;

                ++visibleCount;
                if (current.hasWorldPosition)
                    ++positionedCount;
            }
        }

        if (!changed || now - g_lastVisibleMapMarkerSummaryTick < 5000)
            return;

        if (!g_debugLoggingEnabled.load())
            return;

        g_lastVisibleMapMarkerSummaryTick = now;
        std::ostringstream oss;
        oss << "[Minimap] real map marker visibility feed"
            << " | visible=" << visibleCount
            << " | positioned=" << positionedCount
            << " | kind=0x" << std::hex << marker.kind << std::dec
            << " | visibility=" << static_cast<int>(marker.visibility);
        if (marker.hasWorldPosition)
        {
            oss << " | world=("
                << FixedToWorld(marker.x) << ", "
                << FixedToWorld(marker.y) << ", "
                << FixedToWorld(marker.z) << ")";
        }
        Log(oss.str());
    }

    bool TryPublishMapMarkerVisibilityRecord(const MapMarkerVisibilityIterationRecord& record)
    {
        if (record.marker == nullptr || record.visibilityState == nullptr)
            return false;

        CapturedMapMarkerVisibility marker{};
        marker.markerAddress = reinterpret_cast<uintptr_t>(record.marker);
        marker.stateAddress = reinterpret_cast<uintptr_t>(record.visibilityState);
        marker.entityAddress = reinterpret_cast<uintptr_t>(record.entity);

        if (!SafeRead(marker.markerAddress, marker.raw, sizeof(marker.raw)))
            return false;

        SafeReadValue(marker.stateAddress, marker.visibility);
        marker.markerId = static_cast<std::uint32_t>(marker.raw[0] & 0xFFFFFFFFu);
        TryReadMapMarkerTypeFromRawWords(marker.raw, sizeof(marker.raw) / sizeof(marker.raw[0]), marker.markerType);
        marker.kind = ResolveIconKeyFromRawWordsIfAtlasLoaded(marker.raw, sizeof(marker.raw) / sizeof(marker.raw[0]), marker.markerType != 0 ? marker.markerType : marker.markerId);

        CapturedMapMarkerVisibility existing{};
        bool hasExistingPosition = false;
        {
            std::lock_guard<std::mutex> lock(g_visibleMapMarkerMutex);
            auto existingIt = std::find_if(g_visibleMapMarkers.begin(), g_visibleMapMarkers.end(), [&marker](const CapturedMapMarkerVisibility& current)
            {
                return SameVisibleMapMarkerIdentity(current, marker);
            });
            if (existingIt != g_visibleMapMarkers.end() && existingIt->hasWorldPosition)
            {
                existing = *existingIt;
                hasExistingPosition = true;
            }
        }

        if (hasExistingPosition)
        {
            marker.x = existing.x;
            marker.y = existing.y;
            marker.z = existing.z;
            marker.hasWorldPosition = true;
        }
        else if (marker.visibility != 0)
        {
            TryResolveVisibleMapMarkerWorldPosition(record, marker);
        }

        PublishVisibleMapMarker(std::move(marker));
        g_visibleMapMarkerFaults.store(0, std::memory_order_relaxed);
        return true;
    }

    bool TryCaptureMapMarkerVisibility(void* ctx)
    {
        if (g_iterInit == nullptr || g_iterNext == nullptr || ctx == nullptr)
            return false;

        MapMarkerVisibilityIterationRecord record{};
        if (!TryInitMapMarkerVisibilityRecord(ctx, record))
            return false;

        return TryPublishMapMarkerVisibilityRecord(record);
    }

    void __fastcall CaptureMapMarkerVisibilityHook(void* ctx, void*, void*, void*)
    {
        TryCaptureMapMarkerVisibility(ctx);
    }

    void RegisterVisibleMapMarkerCaptureFault()
    {
        const int faults = g_visibleMapMarkerFaults.fetch_add(1, std::memory_order_relaxed) + 1;
        if (faults >= 3)
            g_visibleMapMarkerCaptureDisabled.store(true, std::memory_order_relaxed);

        const DWORD now = GetTickCount();
        if (now - g_lastVisibleMapMarkerFaultTick < 5000)
            return;

        g_lastVisibleMapMarkerFaultTick = now;
        std::ostringstream oss;
        oss << "[Minimap] map marker visibility capture fault"
            << " | faults=" << faults
            << " | disabled=" << (g_visibleMapMarkerCaptureDisabled.load(std::memory_order_relaxed) ? 1 : 0);
        Log(oss.str());
    }

    void __fastcall CaptureMapMarkerVisibilityRecordHook(MapMarkerVisibilityIterationRecord* recordPtr, void*)
    {
        if (g_visibleMapMarkerCaptureDisabled.load(std::memory_order_relaxed) || recordPtr == nullptr)
            return;

        MapMarkerVisibilityIterationRecord record{};
        bool copied = false;
        __try
        {
            record = *recordPtr;
            copied = true;
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            RegisterVisibleMapMarkerCaptureFault();
            return;
        }

        if (copied)
            TryPublishMapMarkerVisibilityRecord(record);
    }

    bool IsPersonalMarkerKind(std::uint32_t kind)
    {
        return kind == 1 || kind == 2 || kind == 10 || kind == 11 || kind == 12;
    }

    bool IsRuntimeMarkerKind(std::uint32_t kind)
    {
        return kind == 1 || kind == 2 || kind == 3 || kind == 11 || kind == 12 || kind == 13;
    }

    bool IsVisibleMapMarkerDrawable(const CapturedMapMarkerVisibility& marker)
    {
        if (marker.visibility < 2 || !marker.hasWorldPosition)
            return false;

        const std::uint32_t kind = ResolveCapturedVisibleMapMarkerKind(marker);
        if (kind <= 0xFFFFu || IsSpecialMapMarkerKind(kind))
            return true;

        std::uint32_t knownKey = 0;
        return TryResolveKnownMarkerIconKey(kind, knownKey);
    }

    void PushWorldPointUnique(std::vector<MinimapWorldPoint>& points, const MinimapWorldPoint& point)
    {
        for (const MinimapWorldPoint& existing : points)
        {
            const float dx = existing.x - point.x;
            const float dz = existing.z - point.z;
            if (dx * dx + dz * dz < 16.0f)
                return;
        }

        points.push_back(point);
    }

    bool HasVisibleMapMarkerNear(const std::vector<MinimapWorldPoint>& visibleMarkers, float x, float z, std::uint32_t kind);

    void BuildWorldPoints(
        std::vector<MinimapWorldPoint>& points,
        const std::vector<CapturedWaypoint>& waypoints,
        const std::vector<CapturedNearbyMarker>& nearbyMarkers,
        const std::vector<CapturedMapMarkerVisibility>& visibleMapMarkers)
    {
        if (g_worldMapLayoutSupported && g_showWorldMarkers.load())
        {
            const DWORD now = GetTickCount();
            static DWORD lastUnknownLog = 0;
            const bool debugKeys = g_debugLoggingEnabled.load() && now - lastUnknownLog >= 15000;
            std::ostringstream unknownKeys;
            int unknownCount = 0;
            for (const auto& marker : CopyWorldMapMarkers(now))
            {
                std::uint32_t known = 0;
                const std::uint32_t kind = marker.custom ? 11 :
                    marker.key == WORLD_MAP_FLAME_ALTAR || marker.key == WORLD_MAP_START_FLAME ? 31 :
                    marker.key == 0 ? 12 : TryResolveKnownMarkerIconKey(marker.key, known) ? known : 55;
                if (debugKeys && kind == 55 && unknownCount < 6)
                {
                    if (unknownCount++) unknownKeys << ',';
                    unknownKeys << Hex(marker.key);
                }
                PushWorldPointUnique(points, { FixedToWorld(marker.x), FixedToWorld(marker.z), kind });
            }
            if (debugKeys)
            {
                lastUnknownLog = now;
                if (unknownCount) Log("[Minimap] world-map unknown icon keys | " + unknownKeys.str());
            }
            return; // An empty/expired snapshot must not resurrect cached POIs.
        }
        std::vector<MinimapWorldPoint> visibleMarkerPoints;
        visibleMarkerPoints.reserve(visibleMapMarkers.size());
        for (const CapturedMapMarkerVisibility& marker : visibleMapMarkers)
        {
            if (!IsVisibleMapMarkerDrawable(marker))
                continue;

            visibleMarkerPoints.push_back({ FixedToWorld(marker.x), FixedToWorld(marker.z), ResolveCapturedVisibleMapMarkerKind(marker) });
        }

        if (!g_liveMarkerLayoutSupported)
            for (const CapturedWaypoint& waypoint : waypoints)
                PushWorldPointUnique(points, { FixedToWorld(waypoint.x), FixedToWorld(waypoint.z), ResolveCapturedWaypointKind(waypoint) });

        for (const CapturedNearbyMarker& marker : nearbyMarkers)
        {
            if (!marker.hasWorldPosition)
                continue;

            const std::uint32_t resolvedKind = ResolveCapturedMarkerKind(marker);
            if (!IsRuntimeMarkerKind(marker.kind) && resolvedKind <= 0xFFFFu)
                continue;

            if (!visibleMarkerPoints.empty() &&
                !IsPersonalMarkerKind(marker.kind) &&
                !HasVisibleMapMarkerNear(visibleMarkerPoints, FixedToWorld(marker.x), FixedToWorld(marker.z), resolvedKind))
            {
                continue;
            }

            PushWorldPointUnique(points, { FixedToWorld(marker.x), FixedToWorld(marker.z), resolvedKind });
        }

        for (const MinimapWorldPoint& marker : visibleMarkerPoints)
        {
            PushWorldPointUnique(points, marker);
        }
    }

    bool HasVisibleRuntimeMarkerNear(const std::vector<MinimapWorldPoint>& genericRuntimeMarkers, float x, float z)
    {
        constexpr float kMatchRadiusWorld = 72.0f;
        constexpr float kMatchRadiusSq = kMatchRadiusWorld * kMatchRadiusWorld;
        for (const MinimapWorldPoint& marker : genericRuntimeMarkers)
        {
            const float dx = marker.x - x;
            const float dz = marker.z - z;
            if (dx * dx + dz * dz <= kMatchRadiusSq)
                return true;
        }

        return false;
    }

    bool HasRuntimeMarkersNearCenter(const std::vector<MinimapWorldPoint>& genericRuntimeMarkers, float centerX, float centerZ, float radiusWorld)
    {
        const float usableRadius = radiusWorld + 96.0f;
        const float usableRadiusSq = usableRadius * usableRadius;
        for (const MinimapWorldPoint& marker : genericRuntimeMarkers)
        {
            const float dx = marker.x - centerX;
            const float dz = marker.z - centerZ;
            if (dx * dx + dz * dz <= usableRadiusSq)
                return true;
        }

        return false;
    }

    bool HasWorldPointsNearCenter(const std::vector<MinimapWorldPoint>& markers, float centerX, float centerZ, float radiusWorld)
    {
        const float usableRadius = radiusWorld + 96.0f;
        const float usableRadiusSq = usableRadius * usableRadius;
        for (const MinimapWorldPoint& marker : markers)
        {
            const float dx = marker.x - centerX;
            const float dz = marker.z - centerZ;
            if (dx * dx + dz * dz <= usableRadiusSq)
                return true;
        }

        return false;
    }

    bool HasVisibleMapMarkerNear(const std::vector<MinimapWorldPoint>& visibleMarkers, float x, float z, std::uint32_t kind)
    {
        constexpr float kMatchRadiusWorld = 56.0f;
        constexpr float kMatchRadiusSq = kMatchRadiusWorld * kMatchRadiusWorld;
        for (const MinimapWorldPoint& marker : visibleMarkers)
        {
            const float dx = marker.x - x;
            const float dz = marker.z - z;
            if (dx * dx + dz * dz > kMatchRadiusSq)
                continue;

            if (kind > 0xFFFFu)
            {
                if (marker.kind == kind)
                    return true;
                continue;
            }

            return true;
        }

        return false;
    }

    void AppendVisibleStaticPoiPoints(
        std::vector<MinimapWorldPoint>& points,
        const std::vector<CapturedNearbyMarker>& nearbyMarkers,
        const std::vector<CapturedMapMarkerVisibility>& visibleMapMarkers,
        float centerX,
        float centerZ,
        float radiusWorld)
    {
        EnsureStaticPoisLoaded();

        std::vector<MinimapWorldPoint> genericRuntimeMarkers;
        genericRuntimeMarkers.reserve(nearbyMarkers.size());
        for (const CapturedNearbyMarker& marker : nearbyMarkers)
        {
            if (!marker.hasWorldPosition || !IsRuntimeMarkerKind(marker.kind))
                continue;

            const std::uint32_t resolvedKind = ResolveCapturedMarkerKind(marker);
            if (resolvedKind > 0xFFFFu)
                continue;

            genericRuntimeMarkers.push_back({ FixedToWorld(marker.x), FixedToWorld(marker.z), resolvedKind });
        }

        std::vector<MinimapWorldPoint> visibleMarkerPoints;
        visibleMarkerPoints.reserve(visibleMapMarkers.size());
        for (const CapturedMapMarkerVisibility& marker : visibleMapMarkers)
        {
            if (!IsVisibleMapMarkerDrawable(marker))
                continue;

            visibleMarkerPoints.push_back({ FixedToWorld(marker.x), FixedToWorld(marker.z), ResolveCapturedVisibleMapMarkerKind(marker) });
        }

        const bool requireRuntimeMatch = HasRuntimeMarkersNearCenter(genericRuntimeMarkers, centerX, centerZ, radiusWorld);
        const bool requireVisibilityMatch = HasWorldPointsNearCenter(visibleMarkerPoints, centerX, centerZ, radiusWorld);

        struct StaticPoiCandidate
        {
            MinimapWorldPoint point;
            float distanceSq = 0.0f;
        };

        std::vector<StaticPoiCandidate> candidates;
        {
            std::lock_guard<std::mutex> lock(g_staticPoiMutex);
            if (!g_staticPois.loaded)
                return;

            const float radiusSq = radiusWorld * radiusWorld;
            candidates.reserve(MinValue(g_staticPois.pois.size(), STATIC_POI_MAX_DRAWN));
            for (const StaticPoi& poi : g_staticPois.pois)
            {
                if (!IsWorldPointRevealedByFogOfWar(poi.x, poi.z))
                    continue;

                const float dx = poi.x - centerX;
                const float dz = poi.z - centerZ;
                const float distanceSq = dx * dx + dz * dz;
                if (distanceSq > radiusSq)
                    continue;

                if (requireVisibilityMatch && !HasVisibleMapMarkerNear(visibleMarkerPoints, poi.x, poi.z, poi.kind))
                    continue;

                if (requireRuntimeMatch && !HasVisibleRuntimeMarkerNear(genericRuntimeMarkers, poi.x, poi.z))
                    continue;

                candidates.push_back({ { poi.x, poi.z, poi.kind }, distanceSq });
            }
        }

        std::sort(candidates.begin(), candidates.end(), [](const StaticPoiCandidate& left, const StaticPoiCandidate& right)
        {
            return left.distanceSq < right.distanceSq;
        });

        const std::size_t count = MinValue(candidates.size(), STATIC_POI_MAX_DRAWN);
        for (std::size_t index = 0; index < count; ++index)
        {
            points.push_back(candidates[index].point);
        }
    }

    bool ComputeMapCenter(const std::vector<MinimapWorldPoint>& points, float& centerX, float& centerZ)
    {
        if (points.empty())
            return false;

        if (points.size() == 1)
        {
            centerX = points[0].x - 260.0f;
            centerZ = points[0].z + 170.0f;
            return true;
        }

        float sumX = 0.0f;
        float sumZ = 0.0f;
        for (const MinimapWorldPoint& point : points)
        {
            sumX += point.x;
            sumZ += point.z;
        }

        centerX = sumX / static_cast<float>(points.size());
        centerZ = sumZ / static_cast<float>(points.size());
        return true;
    }

    void LimitMinimapWorldPoints(std::vector<MinimapWorldPoint>& points, float centerX, float centerZ)
    {
        const int maxPoints = ClampValue(g_minimapMaxDrawnPoints.load(), 8, 128);
        if (points.size() <= static_cast<std::size_t>(maxPoints))
            return;

        std::stable_sort(points.begin(), points.end(), [centerX, centerZ](const MinimapWorldPoint& left, const MinimapWorldPoint& right)
        {
            const float leftDx = left.x - centerX;
            const float leftDz = left.z - centerZ;
            const float rightDx = right.x - centerX;
            const float rightDz = right.z - centerZ;
            return (leftDx * leftDx + leftDz * leftDz) < (rightDx * rightDx + rightDz * rightDz);
        });
        points.resize(static_cast<std::size_t>(maxPoints));
    }

    bool ProjectWorldToMinimap(float worldX, float worldZ, float centerX, float centerZ, float unitsPerPixel, float headingRadians, int cx, int cy, int radius, int& outX, int& outY, bool& clipped)
    {
        const float dx = (worldX - centerX) / unitsPerPixel;
        const float dz = (worldZ - centerZ) / unitsPerPixel;
        const float cosHeading = std::cos(headingRadians);
        const float sinHeading = std::sin(headingRadians);
        const float northUpX = dx;
        const float northUpY = -dz;
        float screenX = cosHeading * northUpX + sinHeading * northUpY;
        float screenY = -sinHeading * northUpX + cosHeading * northUpY;
        const float distance = std::sqrt(dx * dx + dz * dz);
        clipped = distance > static_cast<float>(radius - 18);
        if (clipped && distance > 0.01f)
        {
            const float scale = static_cast<float>(radius - 18) / distance;
            screenX *= scale;
            screenY *= scale;
        }

        outX = cx + static_cast<int>(screenX);
        outY = cy + static_cast<int>(screenY);
        return true;
    }

    void ApplyMapLighting(float& red, float& green, float& blue, float distance, int light)
    {
        const float strength = static_cast<float>(ClampValue(light, 0, 100)) / 100.0f;
        const float lift = strength * 0.62f;
        const float style = MinValue(1.0f, strength / 0.55f);
        red += (1.0f - red) * lift;
        green = (green + (1.0f - green) * lift) * (1.0f - 0.035f * style);
        blue = (blue + (1.0f - blue) * lift) * (1.0f - 0.115f * style);
        const float vignette = (1.02f - 0.01f * style) - (0.34f - 0.24f * style) * distance * distance;
        red = ClampValue(red * vignette + 0.004f, 0.0f, 1.0f);
        green = ClampValue(green * vignette + 0.004f, 0.0f, 1.0f);
        blue = ClampValue(blue * vignette + 0.004f, 0.0f, 1.0f);
    }

    // Explored share 0..1 at a world position from the renderer's copy of the live mask
    // (north-up, texel centres, clamp to edge; same mapping as MinimapFog::SampleRevealed).
    float SampleRendererFog(const std::vector<std::uint8_t>& mask, float worldX, float worldZ)
    {
        if (!std::isfinite(worldX) || !std::isfinite(worldZ))
            return 0.0f;
        constexpr std::uint32_t size = MinimapFog::kMaskSize;
        const float maxIndex = static_cast<float>(size - 1);
        const float fx = ClampValue(worldX / MinimapFog::kExpectedWorldSize * size - 0.5f, 0.0f, maxIndex);
        const float fy = ClampValue((MinimapFog::kExpectedWorldSize - worldZ) / MinimapFog::kExpectedWorldSize * size - 0.5f, 0.0f, maxIndex);
        const auto x0 = static_cast<std::uint32_t>(fx);
        const auto y0 = static_cast<std::uint32_t>(fy);
        const std::uint32_t x1 = MinValue(x0 + 1, size - 1);
        const std::uint32_t y1 = MinValue(y0 + 1, size - 1);
        const float tx = fx - static_cast<float>(x0);
        const float ty = fy - static_cast<float>(y0);
        const float top = mask[y0 * size + x0] * (1.0f - tx) + mask[y0 * size + x1] * tx;
        const float bottom = mask[y1 * size + x0] * (1.0f - tx) + mask[y1 * size + x1] * tx;
        return (top * (1.0f - ty) + bottom * ty) / 255.0f;
    }

    void DrawRealMap(VulkanMinimapRenderer& renderer, void* commandBuffer, int cx, int cy, int radius, float centerX, float centerZ, float unitsPerPixel, float headingRadians)
    {
        EnsureRealMapLoaded();

        // Fog of war like the Pergament path: unexplored terrain is smoke, and so is
        // everything while the live fog is unavailable. With Pergament ready its uploads
        // already refreshed fogScratch this frame; consuming a version here would hide it
        // from the GPU path.
        const bool revealAll = g_debugRevealMap.load();
        const bool fogLive = !revealAll && MinimapFog::IsLive();
        if (fogLive && !renderer.pergamentReady)
            MinimapFog::CopyMaskIfNewer(renderer.fogScratch, renderer.fogVersion);
        const bool hasFog = fogLive &&
            renderer.fogScratch.size() == static_cast<std::size_t>(MinimapFog::kMaskSize) * MinimapFog::kMaskSize;
        constexpr float kSmokeRed = 0.170f;
        constexpr float kSmokeGreen = 0.164f;
        constexpr float kSmokeBlue = 0.158f;

        const int innerRadius = MaxValue(8, radius);
        const float cosHeading = std::cos(headingRadians);
        const float sinHeading = std::sin(headingRadians);
        std::lock_guard<std::mutex> lock(g_realMapMutex);
        const bool hasMap = g_realMap.loaded && !g_realMap.rgba.empty();
        const int sampleStep = ClampValue(g_minimapMapSampleStep.load(), 1, 4);
        const int mapLight = g_minimapMapLight.load();
        const auto quantizeColor = [mapLight](float value) -> float
        {
            const float kSteps = mapLight == 0 ? 34.0f : 48.0f;
            return std::round(ClampValue(value, 0.0f, 1.0f) * kSteps) / kSteps;
        };

        for (int y = -innerRadius; y <= innerRadius; y += sampleStep)
        {
            const int rowHeight = MinValue(sampleStep, innerRadius - y + 1);
            const int sampleY = y + rowHeight / 2;
            int runStart = 0;
            float runRed = 0.0f;
            float runGreen = 0.0f;
            float runBlue = 0.0f;
            bool inRun = false;

            const auto flushRun = [&](int endX)
            {
                if (!inRun || endX <= runStart)
                    return;

                CmdClearRect(renderer, commandBuffer, runRed, runGreen, runBlue, 1.0f, cx + runStart, cy + y, endX - runStart, rowHeight);
                inRun = false;
            };

            for (int x = -innerRadius; x <= innerRadius; x += sampleStep)
            {
                const int columnWidth = MinValue(sampleStep, innerRadius - x + 1);
                const int sampleX = x + columnWidth / 2;
                const int distanceSq = sampleX * sampleX + sampleY * sampleY;
                if (distanceSq > innerRadius * innerRadius)
                {
                    flushRun(x);
                    continue;
                }

                float red = 0.045f;
                float green = 0.048f;
                float blue = 0.042f;
                const float northUpX = cosHeading * static_cast<float>(sampleX) - sinHeading * static_cast<float>(sampleY);
                const float northUpY = sinHeading * static_cast<float>(sampleX) + cosHeading * static_cast<float>(sampleY);
                const float worldX = centerX + northUpX * unitsPerPixel;
                const float worldZ = centerZ - northUpY * unitsPerPixel;
                // Explored edge as in the Pergament shader, without its noise.
                float explored = 1.0f;
                if (!revealAll)
                {
                    const float fog = hasFog ? SampleRendererFog(renderer.fogScratch, worldX, worldZ) : 0.0f;
                    const float t = ClampValue((fog - 0.40f) / 0.18f, 0.0f, 1.0f);
                    explored = t * t * (3.0f - 2.0f * t);
                }
                if (hasMap && explored > 0.0f)
                {
                    const float u = ClampValue(worldX / REAL_MAP_WORLD_SIZE, 0.0f, 1.0f);
                    const float v = ClampValue(1.0f - (worldZ / REAL_MAP_WORLD_SIZE), 0.0f, 1.0f);
                    const float mapFx = u * static_cast<float>(g_realMap.width - 1);
                    const float mapFy = v * static_cast<float>(g_realMap.height - 1);
                    const int x0 = ClampValue(static_cast<int>(std::floor(mapFx)), 0, g_realMap.width - 1);
                    const int y0 = ClampValue(static_cast<int>(std::floor(mapFy)), 0, g_realMap.height - 1);
                    const int x1 = ClampValue(x0 + 1, 0, g_realMap.width - 1);
                    const int y1 = ClampValue(y0 + 1, 0, g_realMap.height - 1);
                    const float tx = mapFx - static_cast<float>(x0);
                    const float ty = mapFy - static_cast<float>(y0);

                    const auto sampleChannel = [&](int x, int y, int channel) -> float
                    {
                        const std::size_t offset = (static_cast<std::size_t>(y) * static_cast<std::size_t>(g_realMap.width) + static_cast<std::size_t>(x)) * 4;
                        return static_cast<float>(g_realMap.rgba[offset + static_cast<std::size_t>(channel)]) / 255.0f;
                    };

                    const float redTop = sampleChannel(x0, y0, 0) * (1.0f - tx) + sampleChannel(x1, y0, 0) * tx;
                    const float redBottom = sampleChannel(x0, y1, 0) * (1.0f - tx) + sampleChannel(x1, y1, 0) * tx;
                    const float greenTop = sampleChannel(x0, y0, 1) * (1.0f - tx) + sampleChannel(x1, y0, 1) * tx;
                    const float greenBottom = sampleChannel(x0, y1, 1) * (1.0f - tx) + sampleChannel(x1, y1, 1) * tx;
                    const float blueTop = sampleChannel(x0, y0, 2) * (1.0f - tx) + sampleChannel(x1, y0, 2) * tx;
                    const float blueBottom = sampleChannel(x0, y1, 2) * (1.0f - tx) + sampleChannel(x1, y1, 2) * tx;

                    red = redTop * (1.0f - ty) + redBottom * ty;
                    green = greenTop * (1.0f - ty) + greenBottom * ty;
                    blue = blueTop * (1.0f - ty) + blueBottom * ty;

                    red = ClampValue((red - 0.42f) * 1.20f + 0.42f, 0.0f, 1.0f);
                    green = ClampValue((green - 0.42f) * 1.22f + 0.42f, 0.0f, 1.0f);
                    blue = ClampValue((blue - 0.42f) * 1.16f + 0.42f, 0.0f, 1.0f);

                    const float distance = std::sqrt(static_cast<float>(distanceSq)) / static_cast<float>(innerRadius);
                    ApplyMapLighting(red, green, blue, distance, mapLight);
                }
                if (explored < 1.0f)
                {
                    red = kSmokeRed + (red - kSmokeRed) * explored;
                    green = kSmokeGreen + (green - kSmokeGreen) * explored;
                    blue = kSmokeBlue + (blue - kSmokeBlue) * explored;
                }

                red = quantizeColor(red);
                green = quantizeColor(green);
                blue = quantizeColor(blue);

                if (inRun &&
                    std::fabs(runRed - red) < 0.0001f &&
                    std::fabs(runGreen - green) < 0.0001f &&
                    std::fabs(runBlue - blue) < 0.0001f)
                {
                    continue;
                }

                flushRun(x);
                runStart = x;
                runRed = red;
                runGreen = green;
                runBlue = blue;
                inRun = true;
            }

            flushRun(innerRadius + 1);
        }
    }

    void CmdClearRingBand(VulkanMinimapRenderer& renderer, void* commandBuffer, float red, float green, float blue, float alpha, int cx, int cy, int outerRadius, int innerRadius, int stripHeight)
    {
        if (outerRadius <= 0)
            return;

        innerRadius = MaxValue(0, innerRadius);
        stripHeight = MaxValue(1, stripHeight);
        if (outerRadius <= innerRadius)
            outerRadius = innerRadius + 1;

        const int outerSq = outerRadius * outerRadius;
        const int innerSq = innerRadius * innerRadius;
        std::vector<VkClearRect> rects;
        rects.reserve(static_cast<std::size_t>(((outerRadius * 2) / stripHeight + 3) * 2));
        for (int dy = -outerRadius; dy <= outerRadius; dy += stripHeight)
        {
            const int sampleY = MinValue(outerRadius, dy + (stripHeight / 2));
            const int outerHalf = static_cast<int>(std::sqrt(static_cast<float>(MaxValue(0, outerSq - sampleY * sampleY))));
            const int innerHalf = std::abs(sampleY) < innerRadius
                ? static_cast<int>(std::sqrt(static_cast<float>(MaxValue(0, innerSq - sampleY * sampleY))))
                : -1;

            if (innerHalf <= 0)
            {
                AppendClippedClearRect(renderer, rects, cx - outerHalf, cy + dy, outerHalf * 2 + 1, stripHeight);
                continue;
            }

            AppendClippedClearRect(renderer, rects, cx - outerHalf, cy + dy, MaxValue(1, outerHalf - innerHalf), stripHeight);
            AppendClippedClearRect(renderer, rects, cx + innerHalf, cy + dy, MaxValue(1, outerHalf - innerHalf), stripHeight);
        }
        CmdClearRects(renderer, commandBuffer, red, green, blue, alpha, rects);
    }

    void CmdClearFreeLine(VulkanMinimapRenderer& renderer, void* commandBuffer, int x0, int y0, int x1, int y1, int size, float red, float green, float blue)
    {
        const int steps = MaxValue(1, MaxValue(std::abs(x1 - x0), std::abs(y1 - y0)));
        const int half = MaxValue(1, size / 2);
        std::vector<VkClearRect> rects;
        rects.reserve(static_cast<std::size_t>(steps / MaxValue(1, half) + 2));
        for (int step = 0; step <= steps; step += MaxValue(1, half))
        {
            const float t = static_cast<float>(step) / static_cast<float>(steps);
            const int x = static_cast<int>(static_cast<float>(x0) + static_cast<float>(x1 - x0) * t);
            const int y = static_cast<int>(static_cast<float>(y0) + static_cast<float>(y1 - y0) * t);
            AppendClippedClearRect(renderer, rects, x - half, y - half, half * 2 + 1, half * 2 + 1);
        }
        CmdClearRects(renderer, commandBuffer, red, green, blue, 1.0f, rects);
    }

    int MinimapRasterFrameExtra(int radius)
    {
        return ClampValue((radius * 45) / 100, 46, 64);
    }

    int MinimapRasterMapRadius(int radius, int frameExtra)
    {
        return MaxValue(radius, (((radius + frameExtra) * 188) + 255) / 256 + 3);
    }

    bool TryDrawMinimapRasterFrame(VulkanMinimapRenderer& renderer, void* commandBuffer, int cx, int cy, int radius, int frameExtra)
    {
        EnsureMinimapFrameLoaded();

        std::lock_guard<std::mutex> lock(g_minimapFrameMutex);
        if (!g_minimapFrame.loaded || g_minimapFrame.width <= 0 || g_minimapFrame.height <= 0)
            return false;

        const int targetSize = (radius + frameExtra) * 2;
        const int visualCenterYOffset = -MaxValue(1, (targetSize + 128) / 256);
        const int left = cx - targetSize / 2;
        const int top = cy - targetSize / 2 + visualCenterYOffset;
        constexpr std::size_t kChunkSize = 1024;

        for (const MinimapFrameColorGroup& group : g_minimapFrame.groups)
        {
            std::vector<VkClearRect> rects;
            rects.reserve(kChunkSize);

            const auto flush = [&]()
            {
                if (rects.empty())
                    return;

                CmdClearRects(
                    renderer,
                    commandBuffer,
                    static_cast<float>(group.red) / 255.0f,
                    static_cast<float>(group.green) / 255.0f,
                    static_cast<float>(group.blue) / 255.0f,
                    1.0f,
                    rects);
                rects.clear();
            };

            for (const MinimapFrameRun& run : group.runs)
            {
                const int x0 = left + (static_cast<int>(run.x) * targetSize) / g_minimapFrame.width;
                const int x1 = left + ((static_cast<int>(run.x) + static_cast<int>(run.width)) * targetSize + g_minimapFrame.width - 1) / g_minimapFrame.width;
                const int y0 = top + (static_cast<int>(run.y) * targetSize) / g_minimapFrame.height;
                const int y1 = top + ((static_cast<int>(run.y) + 1) * targetSize + g_minimapFrame.height - 1) / g_minimapFrame.height;
                AppendClippedClearRect(renderer, rects, x0, y0, MaxValue(1, x1 - x0), MaxValue(1, y1 - y0));

                if (rects.size() >= kChunkSize)
                    flush();
            }

            flush();
        }

        return true;
    }

    void RecordFrameTextureUploadIfNeeded(VulkanMinimapRenderer& renderer, void* commandBuffer)
    {
        if (!renderer.frameTextureReady || !renderer.frameTextureUploadPending)
            return;

        void* image = reinterpret_cast<void*>(renderer.frameTextureImage);
        void* buffer = reinterpret_cast<void*>(renderer.frameStagingBuffer);
        if (image == nullptr || buffer == nullptr)
            return;

        VkImageMemoryBarrier toTransfer{};
        toTransfer.srcAccessMask = 0;
        toTransfer.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        toTransfer.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        toTransfer.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        toTransfer.image = image;
        toTransfer.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        toTransfer.subresourceRange.levelCount = 1;
        toTransfer.subresourceRange.layerCount = 1;
        renderer.fns.cmdPipelineBarrier(
            commandBuffer,
            VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
            VK_PIPELINE_STAGE_TRANSFER_BIT,
            0,
            0,
            nullptr,
            0,
            nullptr,
            1,
            &toTransfer);

        VkBufferImageCopy copy{};
        copy.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        copy.imageSubresource.layerCount = 1;
        copy.imageExtent.width = renderer.frameTextureWidth;
        copy.imageExtent.height = renderer.frameTextureHeight;
        copy.imageExtent.depth = 1;
        renderer.fns.cmdCopyBufferToImage(
            commandBuffer,
            buffer,
            image,
            VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            1,
            &copy);

        VkImageMemoryBarrier toShader{};
        toShader.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        toShader.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        toShader.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        toShader.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        toShader.image = image;
        toShader.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        toShader.subresourceRange.levelCount = 1;
        toShader.subresourceRange.layerCount = 1;
        renderer.fns.cmdPipelineBarrier(
            commandBuffer,
            VK_PIPELINE_STAGE_TRANSFER_BIT,
            VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
            0,
            0,
            nullptr,
            0,
            nullptr,
            1,
            &toShader);

        renderer.frameTextureUploadPending = false;
    }

    bool TryDrawMinimapTexturedFrame(VulkanMinimapRenderer& renderer, void* commandBuffer, int cx, int cy, int radius, int frameExtra, float headingRadians)
    {
        if (!renderer.frameTextureReady || renderer.framePipeline == 0 || renderer.framePipelineLayout == 0 || renderer.frameDescriptorSet == 0)
            return false;

        const int targetSize = (radius + frameExtra) * 2;
        const int visualCenterYOffset = -MaxValue(1, (targetSize + 128) / 256);
        const int left = cx - targetSize / 2;
        const int top = cy - targetSize / 2 + visualCenterYOffset;
        const int right = left + targetSize;
        const int bottom = top + targetSize;

        const float cosHeading = std::cos(headingRadians);
        const float sinHeading = std::sin(headingRadians);
        const float push[8] = {
            (static_cast<float>(left) / static_cast<float>(renderer.width)) * 2.0f - 1.0f,
            (static_cast<float>(top) / static_cast<float>(renderer.height)) * 2.0f - 1.0f,
            (static_cast<float>(right) / static_cast<float>(renderer.width)) * 2.0f - 1.0f,
            (static_cast<float>(bottom) / static_cast<float>(renderer.height)) * 2.0f - 1.0f,
            cosHeading,
            sinHeading,
            static_cast<float>(renderer.height) / static_cast<float>(renderer.width),
            static_cast<float>(renderer.width) / static_cast<float>(renderer.height)
        };

        void* descriptorSet = reinterpret_cast<void*>(renderer.frameDescriptorSet);
        renderer.fns.cmdBindPipeline(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, reinterpret_cast<void*>(renderer.framePipeline));
        renderer.fns.cmdBindDescriptorSets(
            commandBuffer,
            VK_PIPELINE_BIND_POINT_GRAPHICS,
            reinterpret_cast<void*>(renderer.framePipelineLayout),
            0,
            1,
            &descriptorSet,
            0,
            nullptr);
        renderer.fns.cmdPushConstants(
            commandBuffer,
            reinterpret_cast<void*>(renderer.framePipelineLayout),
            VK_SHADER_STAGE_VERTEX_BIT,
            0,
            sizeof(push),
            push);
        if (renderer.output == MinimapColor::Output::Hdr10)
        {
            renderer.fns.cmdPushConstants(commandBuffer, reinterpret_cast<void*>(renderer.framePipelineLayout),
                VK_SHADER_STAGE_FRAGMENT_BIT, sizeof(push), sizeof(renderer.hdrWhite), &renderer.hdrWhite);
        }
        renderer.fns.cmdDraw(commandBuffer, 6, 1, 0, 0);
        return true;
    }

    void CmdClearCompassLetter(VulkanMinimapRenderer& renderer, void* commandBuffer, char letter, int x, int y, int size, float red, float green, float blue)
    {
        const int w = MaxValue(10, size);
        const int h = MaxValue(14, size + 4);
        const int t = MaxValue(2, size / 6);
        const int left = x - w / 2;
        const int top = y - h / 2;
        const int right = left + w;
        const int bottom = top + h;
        const int midY = y;

        switch (letter)
        {
        case 'N':
            CmdClearRect(renderer, commandBuffer, red, green, blue, 1.0f, left, top, t, h);
            CmdClearRect(renderer, commandBuffer, red, green, blue, 1.0f, right - t, top, t, h);
            CmdClearFreeLine(renderer, commandBuffer, left + t, bottom - 1, right - t, top, t, red, green, blue);
            break;
        case 'E':
            CmdClearRect(renderer, commandBuffer, red, green, blue, 1.0f, left, top, t, h);
            CmdClearRect(renderer, commandBuffer, red, green, blue, 1.0f, left, top, w, t);
            CmdClearRect(renderer, commandBuffer, red, green, blue, 1.0f, left, midY - t / 2, w - 2, t);
            CmdClearRect(renderer, commandBuffer, red, green, blue, 1.0f, left, bottom - t, w, t);
            break;
        case 'S':
            CmdClearRect(renderer, commandBuffer, red, green, blue, 1.0f, left + 1, top, w - 1, t);
            CmdClearRect(renderer, commandBuffer, red, green, blue, 1.0f, left, top, t, h / 2);
            CmdClearRect(renderer, commandBuffer, red, green, blue, 1.0f, left + 1, midY - t / 2, w - 1, t);
            CmdClearRect(renderer, commandBuffer, red, green, blue, 1.0f, right - t, midY, t, h / 2);
            CmdClearRect(renderer, commandBuffer, red, green, blue, 1.0f, left, bottom - t, w - 1, t);
            break;
        case 'W':
            CmdClearFreeLine(renderer, commandBuffer, left, top, left + w / 4, bottom, t, red, green, blue);
            CmdClearFreeLine(renderer, commandBuffer, left + w / 4, bottom, x, top + h / 3, t, red, green, blue);
            CmdClearFreeLine(renderer, commandBuffer, x, top + h / 3, left + (w * 3) / 4, bottom, t, red, green, blue);
            CmdClearFreeLine(renderer, commandBuffer, left + (w * 3) / 4, bottom, right, top, t, red, green, blue);
            break;
        default:
            break;
        }
    }

    void CmdClearCompassBadge(VulkanMinimapRenderer& renderer, void* commandBuffer, int x, int y, char letter)
    {
        CmdClearSolidDiamond(renderer, commandBuffer, x + 2, y + 3, 17, 0.0f, 0.0f, 0.0f, 0.58f);
        CmdClearSolidDiamond(renderer, commandBuffer, x, y, 16, 0.76f, 0.57f, 0.30f);
        CmdClearSolidDiamond(renderer, commandBuffer, x, y, 13, 0.080f, 0.062f, 0.044f);
        CmdClearCircle(renderer, commandBuffer, 0.82f, 0.63f, 0.34f, 1.0f, x, y, 9, 2);
        CmdClearCircle(renderer, commandBuffer, 0.026f, 0.024f, 0.022f, 1.0f, x, y, 7, 2);
        CmdClearCompassLetter(renderer, commandBuffer, letter, x, y + 1, letter == 'W' ? 13 : 12, 0.96f, 0.86f, 0.63f);
    }

    void CmdClearRimJewel(VulkanMinimapRenderer& renderer, void* commandBuffer, int x, int y)
    {
        CmdClearCircle(renderer, commandBuffer, 0.0f, 0.0f, 0.0f, 0.50f, x + 1, y + 1, 7, 2);
        CmdClearSolidDiamond(renderer, commandBuffer, x, y, 6, 0.76f, 0.56f, 0.27f);
        CmdClearSolidDiamond(renderer, commandBuffer, x, y, 4, 0.045f, 0.115f, 0.125f);
        CmdClearSolidDiamond(renderer, commandBuffer, x, y, 3, 0.32f, 0.90f, 0.96f);
        CmdClearSolidDiamond(renderer, commandBuffer, x, y, 1, 0.86f, 1.0f, 1.0f);
    }

    void CmdClearCompassFrameBase(VulkanMinimapRenderer& renderer, void* commandBuffer, int cx, int cy, int radius)
    {
        CmdClearRingBand(renderer, commandBuffer, 0.0f, 0.0f, 0.0f, 0.50f, cx + 2, cy + 3, radius + 15, radius + 2, 4);
        CmdClearRingBand(renderer, commandBuffer, 0.016f, 0.015f, 0.014f, 1.0f, cx, cy, radius + 13, radius + 1, 3);
        CmdClearRingBand(renderer, commandBuffer, 0.45f, 0.32f, 0.17f, 1.0f, cx, cy, radius + 13, radius + 12, 2);
        CmdClearRingBand(renderer, commandBuffer, 0.086f, 0.072f, 0.054f, 1.0f, cx, cy, radius + 11, radius + 6, 2);
        CmdClearRingBand(renderer, commandBuffer, 0.28f, 0.20f, 0.11f, 1.0f, cx, cy, radius + 6, radius + 5, 2);
        CmdClearRingBand(renderer, commandBuffer, 0.026f, 0.025f, 0.023f, 1.0f, cx, cy, radius + 3, radius + 1, 2);
    }

    void CmdClearCompassFrameOverlay(VulkanMinimapRenderer& renderer, void* commandBuffer, int cx, int cy, int radius)
    {
        CmdClearRingBand(renderer, commandBuffer, 0.90f, 0.71f, 0.38f, 1.0f, cx, cy, radius + 14, radius + 13, 2);
        CmdClearRingBand(renderer, commandBuffer, 0.25f, 0.17f, 0.085f, 1.0f, cx, cy, radius + 11, radius + 10, 2);
        CmdClearRingBand(renderer, commandBuffer, 0.76f, 0.56f, 0.28f, 1.0f, cx, cy, radius + 5, radius + 4, 2);
        CmdClearRingBand(renderer, commandBuffer, 0.96f, 0.78f, 0.45f, 1.0f, cx, cy, radius + 1, radius, 2);
        CmdClearRingBand(renderer, commandBuffer, 0.040f, 0.045f, 0.043f, 1.0f, cx, cy, radius - 6, radius - 8, 2);
        CmdClearRingBand(renderer, commandBuffer, 0.45f, 0.41f, 0.32f, 1.0f, cx, cy, radius - 40, radius - 41, 2);

        constexpr float kPi = 3.14159265358979323846f;
        for (int index = 0; index < 32; ++index)
        {
            const bool cardinalTick = (index % 8) == 0;
            const bool major = (index % 4) == 0;
            const float angle = (static_cast<float>(index) / 32.0f) * 2.0f * kPi;
            const int outer = radius + 11;
            const int inner = cardinalTick ? radius + 2 : (major ? radius + 5 : radius + 8);
            const int x0 = cx + static_cast<int>(std::sin(angle) * static_cast<float>(inner));
            const int y0 = cy - static_cast<int>(std::cos(angle) * static_cast<float>(inner));
            const int x1 = cx + static_cast<int>(std::sin(angle) * static_cast<float>(outer));
            const int y1 = cy - static_cast<int>(std::cos(angle) * static_cast<float>(outer));
            CmdClearFreeLine(renderer, commandBuffer, x0, y0, x1, y1, cardinalTick ? 2 : 1, major ? 0.70f : 0.46f, major ? 0.52f : 0.34f, major ? 0.28f : 0.17f);
        }

        const int badge = radius + 13;
        CmdClearCompassBadge(renderer, commandBuffer, cx, cy - badge, 'N');
        CmdClearCompassBadge(renderer, commandBuffer, cx + badge, cy, 'E');
        CmdClearCompassBadge(renderer, commandBuffer, cx, cy + badge, 'S');
        CmdClearCompassBadge(renderer, commandBuffer, cx - badge, cy, 'W');

        const int jewel = radius + 9;
        const std::array<float, 4> jewelAngles = {
            kPi * 0.25f,
            kPi * 0.75f,
            kPi * 1.25f,
            kPi * 1.75f
        };
        for (const float angle : jewelAngles)
        {
            const int x = cx + static_cast<int>(std::sin(angle) * static_cast<float>(jewel));
            const int y = cy - static_cast<int>(std::cos(angle) * static_cast<float>(jewel));
            CmdClearRimJewel(renderer, commandBuffer, x, y);
        }
    }

    void DrawRemotePlayerArrow(VulkanMinimapRenderer& renderer, void* commandBuffer, int x, int y, float heading)
    {
        EnsurePlayerArrowLoaded();
        std::lock_guard<std::mutex> lock(g_playerArrowMutex);
        const bool textured = g_playerArrow.loaded && !g_playerArrow.rgba.empty() &&
            g_playerArrow.width > 0 && g_playerArrow.height > 0;
        const float c = std::cos(heading), s = std::sin(heading);
        std::array<std::vector<VkClearRect>, 8> shades;
        // Rotate the same arrow asset used for the local player. Quantize the
        // green tint and batch rectangles so each arrow needs at most 8 clears.
        for (int dy = -17; dy <= 17; ++dy)
        {
            int runStart = -17, previous = -1;
            for (int dx = -17; dx <= 18; ++dx)
            {
                const float sx = c * dx + s * dy;
                const float sy = -s * dx + c * dy;
                int shade = -1;
                if (dx < 18 && sx >= -12 && sx < 12 && sy >= -12 && sy < 12)
                {
                    if (textured)
                    {
                        const int tx = MinValue(g_playerArrow.width - 1, static_cast<int>((sx + 12) * g_playerArrow.width / 24));
                        const int ty = MinValue(g_playerArrow.height - 1, static_cast<int>((sy + 12) * g_playerArrow.height / 24));
                        const std::size_t offset = (static_cast<std::size_t>(ty) * g_playerArrow.width + tx) * 4;
                        if (g_playerArrow.rgba[offset + 3] > 48)
                            shade = MaxValue(g_playerArrow.rgba[offset], MaxValue(g_playerArrow.rgba[offset + 1], g_playerArrow.rgba[offset + 2])) / 32;
                    }
                    else if (sy <= 7 && std::fabs(sx) <= (sy + 12) * 0.38f)
                        shade = std::fabs(sx) < (sy + 10) * 0.30f && sy < 5 ? 6 : 0;
                }
                if (shade != previous || dx == 18)
                {
                    if (previous >= 0)
                        AppendClippedClearRect(renderer, shades[previous], x + runStart, y + dy, dx - runStart, 1);
                    runStart = dx;
                    previous = shade;
                }
            }
        }
        for (std::size_t i = 0; i < shades.size(); ++i)
        {
            const float brightness = static_cast<float>(i) / 7.0f;
            CmdClearRects(renderer, commandBuffer, 0.03f + brightness * 0.32f,
                0.08f + brightness * 0.92f, 0.025f + brightness * 0.20f, 1.0f, shades[i]);
        }
    }

    void DrawPingDiamond(VulkanMinimapRenderer& renderer, void* commandBuffer, int x, int y)
    {
        // Small-scale version of the game's green ping: bright diamond rim,
        // green fill, and a dark downward arrow. Clear attachments do not blend.
        CmdClearSolidDiamond(renderer, commandBuffer, x, y, 13, 0.02f, 0.10f, 0.03f);
        CmdClearSolidDiamond(renderer, commandBuffer, x, y, 11, 0.64f, 1.0f, 0.48f);
        CmdClearSolidDiamond(renderer, commandBuffer, x, y, 8, 0.12f, 0.66f, 0.18f);
        CmdClearRect(renderer, commandBuffer, 0.02f, 0.15f, 0.03f, 1.0f, x - 1, y - 5, 3, 7);
        for (int row = 0; row < 5; ++row)
            CmdClearRect(renderer, commandBuffer, 0.02f, 0.15f, 0.03f, 1.0f, x - 4 + row, y + row, 9 - 2 * row, 1);
    }

    void DrawWaypointDiamond(VulkanMinimapRenderer& renderer, void* commandBuffer, int x, int y,
        float red = 1.0f, float green = 0.86f, float blue = 0.28f)
    {
        // Draw only the yellow outline. Clearing/filling the centre would erase
        // the map or POI icon underneath, even with a zero alpha clear value.
        std::vector<VkClearRect> outline;
        outline.reserve(62);
        for (int dy = -15; dy <= 15; ++dy)
        {
            const int outer = 15 - std::abs(dy);
            const int inner = 12 - std::abs(dy);
            if (inner < 0)
                AppendClippedClearRect(renderer, outline, x - outer, y + dy, outer * 2 + 1, 1);
            else
            {
                AppendClippedClearRect(renderer, outline, x - outer, y + dy, outer - inner, 1);
                AppendClippedClearRect(renderer, outline, x + inner + 1, y + dy, outer - inner, 1);
            }
        }
        CmdClearRects(renderer, commandBuffer, red, green, blue, 1.0f, outline);
    }

    void DrawDeathMarker(VulkanMinimapRenderer& renderer, void* commandBuffer,
        int cx, int cy, int radius, int x, int y, std::uint32_t key)
    {
        if (TryDrawMinimapRasterIcon(renderer, commandBuffer, cx, cy, radius, x, y, key, false)) return;
        // The bundled atlas predates tombstones. A compact skull remains readable
        // without an extra asset, including with an older installed icon atlas.
        static constexpr const char* skull[] = {
            "   #######   ", " ########### ", "#############", "#############",
            "###  ###  ###", "##   ###   ##", "##   ###   ##", "#############",
            " #### # #### ", "  #########  ", "   # # # #   ", "   #######   "
        };
        std::vector<VkClearRect> outline, bone;
        outline.reserve(156); bone.reserve(156);
        for (int row = 0; row < 12; ++row)
            for (int col = 0; col < 13; ++col)
                if (skull[row][col] == '#')
                {
                    AppendClippedClearRect(renderer, outline, x + col - 7, y + row - 7, 3, 3);
                    AppendClippedClearRect(renderer, bone, x + col - 6, y + row - 6, 1, 1);
                }
        CmdClearRects(renderer, commandBuffer, 0.05f, 0.04f, 0.035f, 1.0f, outline);
        CmdClearRects(renderer, commandBuffer, 0.98f, 0.94f, 0.80f, 1.0f, bone);
    }

    void DrawLiveMarkers(VulkanMinimapRenderer& renderer, void* commandBuffer,
        const std::vector<CapturedWaypoint>& waypoints, float centerX, float centerZ,
        float unitsPerPixel, float heading, int cx, int cy, int radius)
    {
        std::vector<MinimapLive::Marker> players, pings;
        CopyLiveMarkers(players, pings, GetTickCount());
        auto project = [&](std::int64_t x, std::int64_t z, int& px, int& py)
        {
            bool clipped = false;
            ProjectWorldToMinimap(FixedToWorld(x), FixedToWorld(z), centerX, centerZ,
                unitsPerPixel, heading, cx, cy, radius, px, py, clipped);
        };
        // Keep live markers separate from POI deduplication and the icon limit.
        for (const auto& player : players)
        {
            int x, y;
            project(player.x, player.z, x, y);
            DrawRemotePlayerArrow(renderer, commandBuffer, x, y, player.heading - heading);
        }
        // Deaths bypass ordinary POI limits/deduplication and stay at the rim
        // when distant. Draw before the selected-waypoint outline.
        for (const auto& death : CopyDeathMarkers(GetTickCount()))
        {
            int x, y;
            project(death.x, death.z, x, y);
            DrawDeathMarker(renderer, commandBuffer, cx, cy, radius, x, y, death.key);
        }
        if (g_liveMarkerLayoutSupported)
            for (const auto& waypoint : waypoints)
            {
                int x, y;
                project(waypoint.x, waypoint.z, x, y);
                DrawWaypointDiamond(renderer, commandBuffer, x, y);
            }
        else
        {
            // Marked point from the UI player array (live_waypoint). ProjectWorldToMinimap
            // already clamps to radius - 18 along the rotated direction (the classic rim clamp).
            // Clear-rects cannot blend, so the pulse is a colour breathing.
            MinimapWaypoint::Waypoint marked{};
            const DWORD now = GetTickCount();
            if (g_showWaypoints.load() && MinimapWaypoint::CopyWaypoint(marked, now))
            {
                int x = cx, y = cy;
                bool clipped = false;
                ProjectWorldToMinimap(marked.x, marked.z, centerX, centerZ, unitsPerPixel, heading, cx, cy, radius, x, y, clipped);
                if (!clipped || g_pinRimClamp.load())
                {
                    const float b = g_showPinHighlight.load() ? 0.4f + 0.6f * MinimapGpu::PinBreath(static_cast<float>(now % 3600000u) / 1000.0f) : 1.0f;
                    DrawWaypointDiamond(renderer, commandBuffer, x, y,
                        0.70f + (1.0f - 0.70f) * b, 0.56f + (0.86f - 0.56f) * b, 0.20f + (0.28f - 0.20f) * b);
                }
            }
        }
        for (const auto& ping : pings)
        {
            int x, y;
            project(ping.x, ping.z, x, y);
            DrawPingDiamond(renderer, commandBuffer, x, y);
        }
    }

    // nowMs comes from MonotonicMs. With GetTickCount, frames shorter than its 16 ms step would
    // not turn the map at all and the next one would turn it twice as far.
    float SmoothMapHeading(VulkanMinimapRenderer& renderer, float heading, bool valid, double nowMs)
    {
        const int smoothingMs = g_headingSmoothingMs.load();
        const auto session = g_worldSessionGeneration.load();
        const double elapsedMs = nowMs - renderer.mapHeadingMs;
        if (!valid || !renderer.mapHeadingValid || renderer.mapHeadingSession != session ||
            elapsedMs < 0.0 || elapsedMs > 1000.0 || smoothingMs == 0)
            renderer.mapHeading = valid ? heading : 0.0f;
        else
        {
            constexpr float turn = 6.28318530718f;
            const float delta = std::remainder(heading - renderer.mapHeading, turn);
            const float alpha = 1.0f - std::exp(-static_cast<float>(elapsedMs) / smoothingMs);
            renderer.mapHeading = std::remainder(renderer.mapHeading + delta * alpha, turn);
        }
        renderer.mapHeadingValid = valid;
        renderer.mapHeadingMs = nowMs;
        renderer.mapHeadingSession = session;
        return renderer.mapHeading;
    }

    void DrawMinimapWidget(VulkanMinimapRenderer& renderer, void* commandBuffer)
    {
        const int shortEdge = static_cast<int>(MinValue(renderer.width, renderer.height));
        const int radius = ClampValue(shortEdge / 11, 104, 142);
        const int marginX = MaxValue(58, static_cast<int>(renderer.width) / 58);
        const int marginY = MaxValue(52, static_cast<int>(renderer.height) / 42);
        const int cx = static_cast<int>(renderer.width) - marginX - radius;
        const int cy = ComputeMinimapCenterY(renderer.height, radius, marginY);
        const int zoomStep = ClampValue(g_minimapZoomStep.load(), MINIMAP_MIN_ZOOM, MINIMAP_MAX_ZOOM);
        const float zoom = std::pow(1.32f, static_cast<float>(zoomStep));
        const float unitsPerPixel = MINIMAP_BASE_UNITS_PER_PIXEL / zoom;

        const std::vector<CapturedWaypoint> waypoints = CopyWaypoints();
        const std::vector<CapturedNearbyMarker> nearbyMarkers = CopyNearbyMarkers();
        const std::vector<CapturedMapMarkerVisibility> visibleMapMarkers = CopyVisibleMapMarkers();
        std::vector<MinimapWorldPoint> points;
        BuildWorldPoints(points, waypoints, nearbyMarkers, visibleMapMarkers);

        CapturedPlayerPosition playerPosition{};
        if (!TryGetPlayerPosition(playerPosition))
        {
            if (!g_debugForceFrame.load())
                return;
            playerPosition.valid = true;
        }

        const float centerX = FixedToWorld(playerPosition.x);
        const float centerZ = FixedToWorld(playerPosition.z);
        MinimapFog::SetLocalPlayerPosition(centerX, centerZ, GetTickCount());
        const float mapHeading = SmoothMapHeading(renderer, playerPosition.headingRadians, playerPosition.hasHeading, MonotonicMs());
        // The static catalog ignores discovery; it is an explicit opt-in for when the game's
        // own world-map list cannot be read.
        if (g_allowStaticPoiFallback.load() && g_showWorldMarkers.load() && !MinimapMarkers::IsAvailable())
            AppendVisibleStaticPoiPoints(points, nearbyMarkers, visibleMapMarkers, centerX, centerZ, unitsPerPixel * static_cast<float>(radius) * STATIC_POI_DRAW_RADIUS_FACTOR);
        LimitMinimapWorldPoints(points, centerX, centerZ);

        const bool hasRasterFrame = HasLoadedMinimapFrame();
        const int frameExtra = MinimapRasterFrameExtra(radius);
        const int frameMapRadius = hasRasterFrame ? MinimapRasterMapRadius(radius, frameExtra) : radius - 6;
        if (!hasRasterFrame)
            CmdClearCompassFrameBase(renderer, commandBuffer, cx, cy, radius);

        DrawRealMap(renderer, commandBuffer, cx, cy, frameMapRadius, centerX, centerZ, unitsPerPixel, mapHeading);

        if (hasRasterFrame)
        {
            if (!TryDrawMinimapTexturedFrame(renderer, commandBuffer, cx, cy, radius, frameExtra, mapHeading))
                TryDrawMinimapRasterFrame(renderer, commandBuffer, cx, cy, radius, frameExtra);
        }
        else
            CmdClearCompassFrameOverlay(renderer, commandBuffer, cx, cy, radius);

        const int pointProjectionRadius = hasRasterFrame ? frameMapRadius : radius;
        const int pointClipRadius = hasRasterFrame ? frameMapRadius : radius - 14;
        for (const MinimapWorldPoint& point : points)
        {
            int px = cx;
            int py = cy;
            bool clipped = false;
            ProjectWorldToMinimap(point.x, point.z, centerX, centerZ, unitsPerPixel, mapHeading, cx, cy, pointProjectionRadius, px, py, clipped);

            if (clipped && point.kind != 11 && point.kind != 12 && point.kind != 13)
                continue;
            CmdClearPoiIcon(renderer, commandBuffer, cx, cy, pointClipRadius, px, py, point.kind, clipped);
        }

        DrawLiveMarkers(renderer, commandBuffer, waypoints, centerX, centerZ,
            unitsPerPixel, mapHeading, cx, cy, pointProjectionRadius);

        if (!TryDrawPremiumPlayerArrow(renderer, commandBuffer, cx, cy, radius))
            CmdClearPlayerArrow(renderer, commandBuffer, cx, cy, radius);
    }

    // Disc radius of the Pergament widget: 125 px at 1080p with minimap_size=100.
    int ComputePergamentRadius(std::uint32_t width, std::uint32_t height)
    {
        const float shortEdge = static_cast<float>(MinValue(width, height));
        const float size = static_cast<float>(ClampValue(g_minimapSizePercent.load(), 70, 160));
        return ClampValue(static_cast<int>(std::lround(shortEdge * 0.1157f * size / 100.0f)), 80, 240);
    }

    // Only entries of the game's own world-map lists; an unavailable list draws none.
    void AppendPergamentWorldMapMarkers(std::vector<MinimapGpu::MarkerInput>& markers, DWORD now)
    {
        const bool showWorld = g_showWorldMarkers.load();
        const bool showDeaths = g_showDeathMarkers.load() && g_deathMarkerLayoutSupported.load();
        if (!showWorld && !showDeaths)
            return;

        MinimapMarkers::Snapshot snapshot;
        if (!TryCopyWorldMapSnapshot(snapshot, now))
            return;

        const bool fogLive = MinimapFog::IsLive();
        for (const MinimapMarkers::MapMarker& marker : snapshot.markers)
        {
            if (IsWorldMapMarkerHiddenByFog(marker, fogLive))
                continue;
            MinimapGpu::MarkerInput input{};
            input.x = marker.x;
            input.z = marker.z;
            input.key = marker.key;
            input.visibility = marker.visibility;
            switch (marker.category)
            {
            case MinimapMarkers::Category::Death:
                if (!showDeaths)
                    continue;
                input.kind = MinimapGpu::MarkerKind::Death;
                break;
            case MinimapMarkers::Category::Custom:
                if (!showWorld)
                    continue;
                input.kind = MinimapGpu::MarkerKind::CustomPin;
                // Player pins survive the maxMarkers cut; outside the disc they become rim ticks.
                input.markerFlags = static_cast<std::uint8_t>(MinimapGpu::MarkerNoCap |
                    (g_pinRimClamp.load() && g_pinRimTicks.load() > 0 ? MinimapGpu::MarkerRimClamp : 0));
                break;
            case MinimapMarkers::Category::Extra:
                if (!showWorld)
                    continue;
                input.kind = MinimapGpu::MarkerKind::BigDungeon;
                break;
            case MinimapMarkers::Category::Main:
            default:
                if (!showWorld)
                    continue;
                input.kind = MinimapGpu::MarkerKind::MapMarker;
                break;
            }
            markers.push_back(input);
        }

        // Debug: list world-map keys the icon atlas cannot draw (they become diamonds).
        static DWORD lastMissingKeyLog = 0;
        if (!g_debugLoggingEnabled.load() || now - lastMissingKeyLog < 15000)
            return;
        lastMissingKeyLog = now;
        std::vector<std::uint32_t> missing;
        for (const MinimapMarkers::MapMarker& marker : snapshot.markers)
        {
            std::uint32_t known = 0;
            if (missing.size() < 8 && marker.key != 0 &&
                std::find(missing.begin(), missing.end(), marker.key) == missing.end() &&
                !TryResolveKnownMarkerIconKey(marker.key, known))
                missing.push_back(marker.key);
        }
        if (missing.empty())
            return;
        std::ostringstream oss;
        oss << "[Minimap] world-map keys without atlas icon (drawn as diamonds) |";
        for (std::uint32_t key : missing)
            oss << ' ' << Hex(key);
        Log(oss.str());
    }

    // Records the Pergament disc. False means "use the classic widget for this frame".
    bool DrawMinimapWidgetPergament(VulkanMinimapRenderer& renderer, void* commandBuffer, std::uint32_t frameSlot)
    {
        if (!renderer.pergament || !renderer.pergamentReady)
            return false;

        const DWORD now = GetTickCount();
        const double frameMs = MonotonicMs();
        CapturedPlayerPosition playerPosition{};
        if (!TryGetPlayerPosition(playerPosition))
        {
            if (!g_debugForceFrame.load())
                return true; // Nothing to draw yet; the classic widget would skip as well.
            playerPosition.valid = true;
        }

        const int radius = ComputePergamentRadius(renderer.width, renderer.height);
        const float uiScale = static_cast<float>(radius) / MinimapCoords::kDesignRadiusPx;
        const int rimExtent = static_cast<int>(std::lround(12.0f * uiScale));
        const int marginX = MaxValue(58, static_cast<int>(renderer.width) / 58) + rimExtent;
        const int marginY = MaxValue(52, static_cast<int>(renderer.height) / 42);
        const int cx = static_cast<int>(renderer.width) - marginX - radius;
        const int cy = ComputeMinimapCenterY(renderer.height, radius + rimExtent, marginY);
        // Cave view (docs/cave-map.md 3.5): on contention the renderer's last copy stays.
        MinimapCaveMap::PresentFrame& cavePresent = renderer.cavePresent;
        MinimapCaveMap::CopyPresentFrame(cavePresent);
        const bool caveShown = cavePresent.viewShown && renderer.pergament->HasCave();
        g_caveViewShown.store(caveShown);
        const int zoomStep = caveShown ? ClampValue(g_caveZoomStep.load(), MinimapCaveMap::kMinZoom, MinimapCaveMap::kMaxZoom) :
            ClampValue(g_minimapZoomStep.load(), MINIMAP_MIN_ZOOM, MINIMAP_MAX_ZOOM);

        const float playerX = FixedToWorld(playerPosition.x);
        const float playerZ = FixedToWorld(playerPosition.z);
        MinimapFog::SetLocalPlayerPosition(playerX, playerZ, now);
        const float heading = SmoothMapHeading(renderer, playerPosition.headingRadians, playerPosition.hasHeading, frameMs);

        std::vector<MinimapGpu::MarkerInput>& markers = renderer.markerScratch;
        markers.clear();
        AppendPergamentWorldMapMarkers(markers, now);

        std::vector<MinimapLive::Marker> players, pings;
        CopyLiveMarkers(players, pings, now);
        for (const MinimapLive::Marker& player : players)
        {
            MinimapGpu::MarkerInput input{};
            input.x = FixedToWorld(player.x);
            input.z = FixedToWorld(player.z);
            input.kind = MinimapGpu::MarkerKind::RemotePlayer;
            input.heading = player.heading;
            markers.push_back(input);
        }
        for (const MinimapLive::Marker& ping : pings)
        {
            MinimapGpu::MarkerInput input{};
            input.x = FixedToWorld(ping.x);
            input.z = FixedToWorld(ping.z);
            input.kind = MinimapGpu::MarkerKind::Ping;
            markers.push_back(input);
        }
        if (g_liveMarkerLayoutSupported)
            for (const CapturedWaypoint& waypoint : CopyWaypoints())
            {
                MinimapGpu::MarkerInput input{};
                input.x = FixedToWorld(waypoint.x);
                input.z = FixedToWorld(waypoint.z);
                input.kind = MinimapGpu::MarkerKind::Waypoint;
                markers.push_back(input);
            }
        else
        {
            // Marked point from the UI player array (live_waypoint): pulse and rim clamp.
            MinimapWaypoint::Waypoint marked{};
            if (g_showWaypoints.load() && MinimapWaypoint::CopyWaypoint(marked, now))
            {
                MinimapGpu::MarkerInput input{};
                input.x = marked.x;
                input.z = marked.z;
                input.kind = MinimapGpu::MarkerKind::Waypoint;
                input.markerFlags = static_cast<std::uint8_t>((g_showPinHighlight.load() ? MinimapGpu::MarkerPulse : 0) |
                    (g_pinRimClamp.load() ? MinimapGpu::MarkerRimClamp : 0));
                markers.push_back(input);
            }
        }

        // Flame-altar build areas (live_altars); the module is enabled only in the Pergament style.
        std::vector<MinimapGpu::AltarZoneInput>& altarZones = renderer.altarScratch;
        altarZones.clear();
        {
            MinimapAltars::Snapshot altars;
            if (g_showAltarZones.load() && MinimapAltars::CopySnapshot(altars, now))
                for (const MinimapAltars::Zone& zone : altars.zones)
                {
                    MinimapGpu::AltarZoneInput input{};
                    input.x = zone.x;
                    input.z = zone.z;
                    input.halfExtent = zone.half;
                    input.level = static_cast<std::uint8_t>(MinValue<std::uint32_t>(zone.level, 255u));
                    altarZones.push_back(input);
                }
        }

        // The game's world-map markers belong to the surface; the cave view keeps deaths, custom
        // pins, the marked point, other players and pings.
        MinimapGpu::CaveFrame caveFrame{};
        if (caveShown)
        {
            markers.erase(std::remove_if(markers.begin(), markers.end(), [](const MinimapGpu::MarkerInput& m) {
                return m.kind != MinimapGpu::MarkerKind::Death && m.kind != MinimapGpu::MarkerKind::CustomPin &&
                    m.kind != MinimapGpu::MarkerKind::Waypoint && m.kind != MinimapGpu::MarkerKind::RemotePlayer &&
                    m.kind != MinimapGpu::MarkerKind::Ping;
            }), markers.end());
            // The renderer's raster is this session's once its version is not older than the
            // session's first one; before that (forced Cave, a new session) an empty dark disc.
            const bool current = cavePresent.raster && renderer.caveVersion != 0 && renderer.caveVersion >= cavePresent.firstVersion;
            caveFrame.size = MinimapGpu::kCaveRasterSize;
            caveFrame.texelMetres = 1.0f;
            caveFrame.westX = current ? renderer.caveWestX : playerX + 100000.0f;
            caveFrame.northZ = current ? renderer.caveNorthZ : playerZ;
            caveFrame.tail = cavePresent.tail;
            caveFrame.tailX = cavePresent.tailX;
            caveFrame.tailZ = cavePresent.tailZ;
            caveFrame.underlay = current && cavePresent.underlay;
            const std::uint32_t count = current ? MinValue<std::uint32_t>(cavePresent.spriteCount, MinimapGpu::kMaxCaveSprites) : 0u;
            for (std::uint32_t i = 0; i < count; ++i)
            {
                renderer.caveSprites[i].x = cavePresent.sprites[i].x;
                renderer.caveSprites[i].z = cavePresent.sprites[i].z;
                renderer.caveSprites[i].kind = cavePresent.sprites[i].kind;
            }
            caveFrame.sprites = count != 0 ? renderer.caveSprites.data() : nullptr;
            caveFrame.spriteCount = count;
        }

        MinimapGpu::FrameParams frame{};
        frame.centerX = static_cast<float>(cx);
        frame.centerY = static_cast<float>(cy);
        frame.radiusPx = static_cast<float>(radius);
        frame.playerX = playerX;
        frame.playerZ = playerZ;
        frame.headingRad = heading;
        frame.unitsPerPixel = MinimapCoords::UnitsPerScreenPixel(static_cast<float>(radius), zoomStep);
        frame.timeSeconds = static_cast<float>((frameMs - renderer.createdMs) / 1000.0);
        frame.flags = (g_animateFog.load() ? MinimapGpu::FrameAnimate : 0u) |
            (g_debugRevealMap.load() ? MinimapGpu::FrameRevealAll : 0u) |
            (g_showHintMarkers.load() ? MinimapGpu::FrameShowHintMarkers : 0u);
        frame.maxMarkers = static_cast<std::uint32_t>(ClampValue(g_minimapMaxDrawnPoints.load(), 8, 128));
        frame.markers = markers.empty() ? nullptr : markers.data();
        frame.markerCount = static_cast<std::uint32_t>(markers.size());
        frame.altarZones = altarZones.empty() ? nullptr : altarZones.data();
        frame.altarZoneCount = static_cast<std::uint32_t>(altarZones.size());
        frame.maxRimTicks = g_pinRimClamp.load() ? static_cast<std::uint32_t>(ClampValue(g_pinRimTicks.load(), 0, 8)) : 0u;
        frame.cave = caveShown ? &caveFrame : nullptr;
        // A forced cave view key mode shows a badge opposite the N badge (Auto: none).
        frame.forcedView = static_cast<std::uint8_t>(cavePresent.mode);
        return renderer.pergament->RecordDraw(commandBuffer, frameSlot, frame);
    }

    // Present thread, under the cave module's shared publish lock: one copy front buffer -> renderer.
    void CopyCaveRasterToRenderer(void* ctx, const std::uint8_t* rgba, std::uint32_t size, std::uint64_t version,
        std::int32_t westX, std::int32_t northZ)
    {
        VulkanMinimapRenderer& renderer = *static_cast<VulkanMinimapRenderer*>(ctx);
        renderer.pergament->SetCaveRaster(rgba, size, version);
        renderer.caveWestX = static_cast<float>(westX);
        renderer.caveNorthZ = static_cast<float>(northZ);
    }

    // Outside the render pass: flame level, fog mask and pending texture uploads.
    bool RecordPergamentUploadsLocked(VulkanMinimapRenderer& renderer, void* commandBuffer, std::uint32_t frameSlot)
    {
        if (!renderer.pergament || !renderer.pergamentReady)
            return false;

        renderer.pergament->SetFlameLevel(g_flameLevel.load());
        renderer.pergament->SetHdrWhite(renderer.hdrWhite);
        // Only the rows that changed since this renderer's copy go through the three copies
        // (fogScratch, the renderer's mask, staging) and the GPU upload.
        ScopedTiming fogTiming(kTimingFogUpload);
        MinimapFog::RowRange rows;
        if (MinimapFog::CopyMaskIfNewer(renderer.fogScratch, renderer.fogVersion, &rows))
            renderer.pergament->SetFogMask(renderer.fogScratch.data(), MinimapFog::kMaskSize, renderer.fogVersion, rows.first, rows.end);
        else
            fogTiming.Cancel();

        // Cave raster (docs/cave-map.md 3.5): at most once per published version (<= 2 Hz).
        const bool hasCave = renderer.pergament->HasCave();
        g_caveRendererState.store(hasCave ? 1 : 2);
        if (hasCave && MinimapCaveMap::IsActive() &&
            MinimapCaveMap::CopyRasterIfNewer(renderer.caveVersion, &CopyCaveRasterToRenderer, &renderer))
            MinimapCaveMap::NoteUpload();

        if (renderer.pergament->RecordUploads(commandBuffer, frameSlot))
            return true;

        // RecordUploads records nothing on failure; the classic widget takes over for good.
        renderer.pergamentReady = false;
        LogPergamentUnavailableOnce("texture upload failed");
        return false;
    }

    // ------------------------------------------------------------------ loot menu (docs/loot-menu.md 4.4)

    void LogLootMenuRendererFailureOnce(VulkanMinimapRenderer& renderer, const char* reason)
    {
        renderer.menuReady = false;
        renderer.menuFailed = true;
        g_lootMenuRendererFailed.store(true);
        LootMenu::NoteRenderer(false);
        static std::atomic<bool> logged{ false };
        if (!logged.exchange(true))
            Log(std::string("[Minimap] loot menu | renderer=failed (") + reason + "); menu off, minimap unaffected");
    }

    bool LoadMenuDeviceApiGuarded(MinimapGpu::DeviceApi& api, void* device, GetDeviceProcAddrFn getDeviceProcAddr)
    {
        __try { return MinimapGpu::LoadDeviceApi(api, device, getDeviceProcAddr); }
        __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
    }

    // Lazily, on the first frame that draws the menu: a session that never opens it creates
    // nothing. One attempt per renderer build; a failure keeps the menu closed until the
    // swapchain is rebuilt. Present thread, under g_rendererMutex.
    bool EnsureLootMenuRendererLocked(VulkanMinimapRenderer& renderer)
    {
        if (renderer.menuReady)
            return true;
        if (renderer.menuFailed)
            return false;

        void* device = reinterpret_cast<void*>(renderer.device);
        MinimapGpu::DeviceApi api{};
        const GetDeviceProcAddrFn resolvers[] = {
            GetTableVulkanGetDeviceProcAddr(g_vulkanDeviceTable.load()),
            GetExportedVulkanGetDeviceProcAddr()
        };
        bool apiReady = false;
        for (GetDeviceProcAddrFn resolver : resolvers)
        {
            if (resolver != nullptr && LoadMenuDeviceApiGuarded(api, device, resolver) && api.Ready())
            {
                apiReady = true;
                break;
            }
        }
        if (!apiReady)
        {
            LogLootMenuRendererFailureOnce(renderer, "device functions missing");
            return false;
        }

        MinimapGpu::TargetInfo target{};
        target.device = device;
        target.queueFamilyIndex = renderer.queueFamilyIndex;
        target.renderPass = reinterpret_cast<void*>(renderer.renderPass);
        target.colorFormat = renderer.format;
        target.hdr10 = renderer.output == MinimapColor::Output::Hdr10;
        target.width = renderer.width;
        target.height = renderer.height;
        target.imageCount = static_cast<std::uint32_t>(renderer.commandBuffers.size()); // frame slots
        MinimapVk::VkPhysicalDeviceMemoryProperties memoryProperties{};
        {
            std::lock_guard<std::mutex> memoryLock(g_layerMemoryMutex);
            if (g_layerMemoryDevice != 0 && g_layerMemoryDevice == renderer.device)
            {
                memoryProperties = g_layerMemoryProperties;
                target.memoryProperties = &memoryProperties;
            }
        }

        // An exception here must not reach HandleMinimapFrameExceptionLocked, which would
        // switch the minimap's own Pergament path off.
        std::unique_ptr<MinimapGpu::MenuRenderer> menu;
        bool created = false;
        try
        {
            menu = std::make_unique<MinimapGpu::MenuRenderer>();
            created = menu->Create(api, target, ReworkLogSink);
        }
        catch (...)
        {
            created = false;
        }
        if (!created)
        {
            LogLootMenuRendererFailureOnce(renderer, "create failed");
            return false;
        }
        renderer.menu = std::move(menu);
        renderer.menuReady = true;
        LootMenu::NoteRenderer(true);
        return true;
    }

    // Minimap rectangle (frame and shadow included) as the widget draws it this frame, so the
    // menu panel can avoid it (docs/loot-menu.md 4.3). Mirrors DrawMinimapWidgetPergament and
    // DrawMinimapWidget; the minimap is always on the right side.
    void ComputeMinimapScreenRect(const VulkanMinimapRenderer& renderer, bool pergament, float& x0, float& y0, float& x1, float& y1)
    {
        int cx = 0, cy = 0, extent = 0;
        if (pergament)
        {
            const int radius = ComputePergamentRadius(renderer.width, renderer.height);
            const float uiScale = static_cast<float>(radius) / MinimapCoords::kDesignRadiusPx;
            const int rimExtent = static_cast<int>(std::lround(12.0f * uiScale));
            const int marginX = MaxValue(58, static_cast<int>(renderer.width) / 58) + rimExtent;
            const int marginY = MaxValue(52, static_cast<int>(renderer.height) / 42);
            cx = static_cast<int>(renderer.width) - marginX - radius;
            cy = ComputeMinimapCenterY(renderer.height, radius + rimExtent, marginY);
            extent = radius + static_cast<int>(std::lround(16.0f * uiScale));   // disc + rim + shadow
        }
        else
        {
            const int shortEdge = static_cast<int>(MinValue(renderer.width, renderer.height));
            const int radius = ClampValue(shortEdge / 11, 104, 142);
            const int marginX = MaxValue(58, static_cast<int>(renderer.width) / 58);
            const int marginY = MaxValue(52, static_cast<int>(renderer.height) / 42);
            cx = static_cast<int>(renderer.width) - marginX - radius;
            cy = ComputeMinimapCenterY(renderer.height, radius, marginY);
            extent = radius + MinimapRasterFrameExtra(radius) + 8;              // raster frame + margin
        }
        // Clipped to the screen: the shadow margin may reach past an edge at small sizes.
        x0 = static_cast<float>(MaxValue(0, cx - extent));
        x1 = static_cast<float>(MinValue(static_cast<int>(renderer.width), cx + extent));
        y0 = static_cast<float>(MaxValue(0, cy - extent));
        y1 = static_cast<float>(MinValue(static_cast<int>(renderer.height), cy + extent));
    }

    // Outside the render pass. False: the menu is not drawn this frame.
    bool RecordLootMenuUploadsLocked(VulkanMinimapRenderer& renderer, void* commandBuffer, std::uint32_t frameSlot)
    {
        if (!EnsureLootMenuRendererLocked(renderer))
            return false;
        renderer.menu->SetHdrWhite(renderer.hdrWhite);
        if (renderer.menu->RecordUploads(commandBuffer, frameSlot))
            return true;
        LogLootMenuRendererFailureOnce(renderer, "label upload failed");
        return false;
    }

    // Inside the render pass, after the minimap: the menu is drawn last.
    void DrawLootMenuLocked(VulkanMinimapRenderer& renderer, void* commandBuffer, std::uint32_t frameSlot, bool minimapDrawn, bool pergament)
    {
        LootMenu::MenuViewport viewport;
        viewport.width = renderer.width;
        viewport.height = renderer.height;
        viewport.minimapVisible = minimapDrawn;
        if (minimapDrawn)
            ComputeMinimapScreenRect(renderer, pergament, viewport.mapX0, viewport.mapY0, viewport.mapX1, viewport.mapY1);
        viewport.placeRight = true;
        viewport.placeBottom = g_minimapPlacement.load() == static_cast<int>(MinimapPlacement::BottomRight);
        viewport.labels = renderer.menu->UploadedLabels();
        viewport.nowMs = GetTickCount();
        if (!LootMenu::BuildMenuFrame(viewport, renderer.menuFrame))
            return;
        if (renderer.menu->RecordDraw(commandBuffer, frameSlot, renderer.menuFrame))
            g_lootMenuLastDrawTick = viewport.nowMs;
        else
            LogLootMenuRendererFailureOnce(renderer, "draw failed");
    }

    // The frame slot owns the command buffer and the staging memory, the image the framebuffer.
    bool RecordVulkanMinimapCommandLocked(std::uint32_t imageIndex, std::uint32_t frameSlot, bool drawMap, bool drawMenu)
    {
        if (!g_renderer.ready || frameSlot >= g_renderer.commandBuffers.size() || imageIndex >= g_renderer.framebuffers.size())
            return false;

        void* commandBuffer = reinterpret_cast<void*>(g_renderer.commandBuffers[frameSlot]);
        if (g_renderer.fns.resetCommandBuffer(commandBuffer, 0) != VK_SUCCESS)
            return false;

        VkCommandBufferBeginInfo beginInfo{};
        if (g_renderer.fns.beginCommandBuffer(commandBuffer, &beginInfo) != VK_SUCCESS)
            return false;

        // One white level for everything in this frame; a changed hdr_white_nits needs no rebuild.
        g_renderer.hdrWhite = static_cast<float>(g_hdrWhiteNits.load());
        // With the minimap hidden (F10) only the menu records; nothing of the minimap is uploaded.
        bool pergamentActive = false;
        if (drawMap)
        {
            RecordFrameTextureUploadIfNeeded(g_renderer, commandBuffer);
            pergamentActive = RecordPergamentUploadsLocked(g_renderer, commandBuffer, frameSlot);
        }
        bool menuActive = false;
        if (drawMenu)
        {
            ScopedTiming timing(kTimingLootMenuDraw);
            menuActive = RecordLootMenuUploadsLocked(g_renderer, commandBuffer, frameSlot);
        }

        VkRenderPassBeginInfo renderPassBegin{};
        renderPassBegin.renderPass = reinterpret_cast<void*>(g_renderer.renderPass);
        renderPassBegin.framebuffer = reinterpret_cast<void*>(g_renderer.framebuffers[imageIndex]);
        renderPassBegin.renderArea.offset.x = 0;
        renderPassBegin.renderArea.offset.y = 0;
        renderPassBegin.renderArea.extent.width = g_renderer.width;
        renderPassBegin.renderArea.extent.height = g_renderer.height;

        g_renderer.fns.cmdBeginRenderPass(commandBuffer, &renderPassBegin, 0);
        // RecordDraw sets its own viewport, scissor and pipelines; the classic widget
        // binds everything it uses itself, so it can follow in the same pass.
        bool pergamentDrawn = false;
        if (drawMap)
        {
            pergamentDrawn = pergamentActive && DrawMinimapWidgetPergament(g_renderer, commandBuffer, frameSlot);
            if (!pergamentDrawn)
                DrawMinimapWidget(g_renderer, commandBuffer);
        }
        if (menuActive)
        {
            ScopedTiming timing(kTimingLootMenuDraw);
            DrawLootMenuLocked(g_renderer, commandBuffer, frameSlot, drawMap, pergamentDrawn);
        }
        g_renderer.fns.cmdEndRenderPass(commandBuffer);
        return g_renderer.fns.endCommandBuffer(commandBuffer) == VK_SUCCESS;
    }

    bool TryReadPresentTargets(const VkPresentInfoKHR& info, uintptr_t& firstSwapchain, std::uint32_t& imageIndex)
    {
        firstSwapchain = 0;
        imageIndex = 0;

        if (info.swapchainCount == 0 || info.swapchainCount > 8 || info.pSwapchains == nullptr || info.pImageIndices == nullptr)
            return false;

        return SafeReadValue(reinterpret_cast<uintptr_t>(info.pSwapchains), firstSwapchain) &&
            SafeReadValue(reinterpret_cast<uintptr_t>(info.pImageIndices), imageIndex) &&
            firstSwapchain != 0;
    }

    bool StopVulkanMinimapSubmissionLocked(const char* operation, std::int32_t result, std::uint32_t imageIndex)
    {
        // A failed submission leaves completion/upload state uncertain. Resume
        // only after the renderer is rebuilt for a new swapchain or device.
        g_renderer.submissionFailed = true;
        std::ostringstream oss;
        oss << "[Minimap] Vulkan minimap drawing stopped: " << operation
            << " | result=" << result
            << " | image_index=" << imageIndex;
        Log(oss.str());
        return false;
    }

    bool RecordVulkanMinimapCommandGuarded(std::uint32_t imageIndex, std::uint32_t frameSlot, bool drawMap, bool drawMenu)
    {
        __try { return RecordVulkanMinimapCommandLocked(imageIndex, frameSlot, drawMap, drawMenu); }
        __except (GetExceptionCode() == EXCEPTION_ACCESS_VIOLATION ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH)
        {
            return false;
        }
    }

    std::int32_t SubmitVulkanMinimapCommandGuarded(void* queue, const VkSubmitInfo* info, void* fence)
    {
        __try { return g_renderer.fns.queueSubmit(queue, 1, info, fence); }
        __except (GetExceptionCode() == EXCEPTION_ACCESS_VIOLATION ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH)
        {
            return -1000; // Driver access violation, not a Vulkan result.
        }
    }

    bool SubmitVulkanMinimapFrameLocked(void* queue, const VkPresentInfoKHR& info, std::uint32_t imageIndex, VkPresentInfoKHR& adjustedInfo, const void** adjustedWaitSemaphore,
        bool drawMap = true, bool drawMenu = false)
    {
        const std::uint32_t frameSlot = g_renderer.nextFrameSlot;
        if (!g_renderer.ready || g_renderer.submissionFailed ||
            imageIndex >= g_renderer.framebuffers.size() || imageIndex >= g_renderer.renderCompleteSemaphores.size() ||
            frameSlot >= g_renderer.commandBuffers.size() || frameSlot >= g_renderer.submissionFences.size())
            return false;

        void* device = reinterpret_cast<void*>(g_renderer.device);
        void* fence = reinterpret_cast<void*>(g_renderer.submissionFences[frameSlot]);
        // Waiting on the game's semaphore orders GPU work, but does not make
        // resetting a pending command buffer on the CPU safe. Skip this overlay
        // frame while the oldest slot is busy (then all of them are); the caller
        // presents using the original semaphores.
        const std::int32_t fenceStatus = g_renderer.fns.getFenceStatus(device, fence);
        if (fenceStatus == VK_NOT_READY)
            return false;
        if (fenceStatus != VK_SUCCESS)
            return StopVulkanMinimapSubmissionLocked("fence status failed", fenceStatus, imageIndex);

        if (!RecordVulkanMinimapCommandGuarded(imageIndex, frameSlot, drawMap, drawMenu))
        {
            g_renderer.submissionFailed = true;
            Log("[Minimap] Vulkan minimap drawing stopped: command recording failed");
            return false;
        }

        std::vector<std::uint32_t> waitStages(info.waitSemaphoreCount, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);
        const void* commandBuffer = reinterpret_cast<void*>(g_renderer.commandBuffers[frameSlot]);
        // Per image: an image is only presented again after it was acquired again, so the
        // earlier present has consumed this semaphore before it is signaled the next time.
        const void* signalSemaphore = reinterpret_cast<void*>(g_renderer.renderCompleteSemaphores[imageIndex]);

        VkSubmitInfo submitInfo{};
        submitInfo.waitSemaphoreCount = info.waitSemaphoreCount;
        submitInfo.pWaitSemaphores = info.pWaitSemaphores;
        submitInfo.pWaitDstStageMask = waitStages.empty() ? nullptr : waitStages.data();
        submitInfo.commandBufferCount = 1;
        submitInfo.pCommandBuffers = &commandBuffer;
        submitInfo.signalSemaphoreCount = 1;
        submitInfo.pSignalSemaphores = &signalSemaphore;

        // Leave the fence signaled until recording has succeeded.
        const std::int32_t resetResult = g_renderer.fns.resetFences(device, 1, &fence);
        if (resetResult != VK_SUCCESS)
            return StopVulkanMinimapSubmissionLocked("fence reset failed", resetResult, imageIndex);

        std::int32_t submitResult = VK_SUCCESS;
        {
            ScopedTiming timing(kTimingSubmit);
            submitResult = SubmitVulkanMinimapCommandGuarded(queue, &submitInfo, fence);
        }
        if (submitResult != VK_SUCCESS)
            return StopVulkanMinimapSubmissionLocked("queue submit failed", submitResult, imageIndex);
        g_renderer.frameSubmitted = true;
        g_renderer.nextFrameSlot = NextFrameSlot(frameSlot, g_renderer.commandBuffers.size());

        adjustedWaitSemaphore[0] = signalSemaphore;
        adjustedInfo = info;
        adjustedInfo.waitSemaphoreCount = 1;
        adjustedInfo.pWaitSemaphores = adjustedWaitSemaphore;
        return true;
    }

    void LogPresentExceptionOnce(const char* stage)
    {
        if (g_presentExceptionLogged.exchange(true))
            return;
        try { Log(std::string("[Minimap] exception on the present path; frame presented unchanged | stage=") + stage); }
        catch (...) {}
    }

    // Fail closed in steps: first the Pergament path, then the classic widget until the
    // renderer is rebuilt for a new swapchain. A renderer that threw while being built is
    // torn down, and drawing stays off for this session (no rebuild loop).
    void HandleMinimapFrameExceptionLocked()
    {
        try
        {
            if (!g_renderer.ready)
            {
                g_renderer.pergamentReady = false;
                g_minimapPresentDisabled.store(true);
                // ready is set last in the build, so nothing of this renderer reached a queue
                // and its objects can go without vkDeviceWaitIdle on the game's device. If that
                // ever does not hold, the objects stay until the unload teardown.
                if (!g_renderer.frameSubmitted)
                    DestroyVulkanMinimapRendererLocked(false);
                LogPresentExceptionOnce("renderer build; minimap drawing off for this session");
            }
            else if (g_renderer.pergamentReady)
            {
                g_renderer.pergamentReady = false;
                // The first frame's frame-texture upload may have been in the discarded buffer.
                if (!g_renderer.frameSubmitted)
                    g_renderer.frameTextureUploadPending = g_renderer.frameTextureReady;
                LogPergamentUnavailableOnce("exception while recording");
            }
            else
            {
                g_renderer.submissionFailed = true;
                LogPresentExceptionOnce("classic recording; drawing stopped until the swapchain is rebuilt");
            }
        }
        catch (...)
        {
            g_renderer.pergamentReady = false;
            g_renderer.submissionFailed = true;
            g_minimapPresentDisabled.store(true);
        }
    }

    // Present thread, once per frame (the single consumer of the menu's key edges). A menu
    // that cannot be drawn is kept closed, so it never swallows keys unseen: the swapchain's
    // output is unsupported (the caller passes hasPlayer = false), the renderer failed, or the
    // open menu has not reached the screen for a second (submissions stopped, no device).
    void PumpLootMenu(DWORD now, bool cursorVisible, bool hasPlayer)
    {
        ScopedTiming timing(kTimingLootMenu);
        const bool wasOpen = LootMenu::IsOpen();
        const DWORD sinceShown = MinValue<DWORD>(now - g_lootMenuOpenedTick, now - g_lootMenuLastDrawTick);
        const bool undrawn = wasOpen && sinceShown > 1000;
        LootMenu::Pump(now, cursorVisible, hasPlayer && !undrawn && !g_lootMenuRendererFailed.load());
        if (!wasOpen && LootMenu::IsOpen())
            g_lootMenuOpenedTick = now;
    }

    // Present thread. minimapHeartbeat, the world-map/cursor flag and our own player's sample for
    // loot_mod (docs/loot-menu.md 1.4 and 9.9): at most 10 Hz, at once when the flag changes. The
    // sample keeps the tick of its capture: the minimap draws a position for up to 15 s after the
    // camera feed stopped, but loot_mod must not take such a position for a current one. A
    // position without a verified player id is never published.
    void PublishLootWorldState(DWORD now, bool cursorVisible, bool hasPlayer)
    {
        if (cursorVisible == g_lootMenuLastUi && now - g_lootMenuLastPublishTick < 100)
            return;
        g_lootMenuLastPublishTick = now;
        g_lootMenuLastUi = cursorVisible;
        CapturedPlayerPosition position{};
        const bool havePosition = hasPlayer && TryGetPlayerPosition(position);
        LootMenu::LocalSample sample;
        sample.playerId = position.playerId;
        sample.sampleTick = position.lastUpdateTick;
        sample.pos[0] = position.x;
        sample.pos[1] = position.y;
        sample.pos[2] = position.z;
        LootMenu::PublishWorld(now, cursorVisible, havePosition, havePosition && position.playerId != 0 ? &sample : nullptr);
    }

    bool TrySubmitVulkanMinimap(void* queue, const VkPresentInfoKHR& info, uintptr_t firstSwapchain, std::uint32_t imageIndex, VkPresentInfoKHR& adjustedInfo, const void** adjustedWaitSemaphore)
    {
        if (g_minimapPresentDisabled.load())
        {
            PumpLootMenu(GetTickCount(), true, false);   // nothing can draw: keep the menu closed
            CountMapFrame(kMapStopped);
            return false;
        }
        if (queue == nullptr || firstSwapchain == 0 || info.waitSemaphoreCount > 8)
        {
            CountMapFrame(kMapNotReady);
            return false;
        }

        TryRefreshPlayerPositionFromCachedCamera();
        if (!HasFreshPlayerPosition() && g_renderCameraFallbackEnabled.load())
            TryCapturePlayerCameraFromRenderRoots();

        // Loot menu (docs/loot-menu.md 4.1, 4.4): key edges are consumed here, once per frame
        // (single consumer), and the world state goes to loot_mod at <= 10 Hz. While the menu
        // is closed this is a few loads and short locks and no allocation; with the world map
        // open it adds only the 10 Hz publish, which tells loot_mod to stay idle.
        const DWORD menuNow = GetTickCount();
        bool cursorVisible = false;
        {
            CURSORINFO cursorInfo{};
            cursorInfo.cbSize = sizeof(cursorInfo);
            cursorVisible = GetCursorInfo(&cursorInfo) && (cursorInfo.flags & CURSOR_SHOWING) != 0;
        }
        const bool hasPlayer = HasFreshPlayerPosition();
        PublishLootWorldState(menuNow, cursorVisible, hasPlayer);
        PumpLootMenu(menuNow, cursorVisible, hasPlayer && HasSupportedOutput(firstSwapchain));
        // Same decision as ShouldDrawMinimapInWorld, from the cursor and player state read above.
        const bool drawMap = g_minimapVisible.load() && !cursorVisible && (hasPlayer || g_debugForceFrame.load());
        const bool drawMenu = LootMenu::IsOpen() && !cursorVisible && hasPlayer;
        if (!drawMap)
            CountMapFrame(!g_minimapVisible.load() ? kMapHidden : cursorVisible ? kMapCursor : kMapNoPlayer);
        if (!drawMap && !drawMenu)
            return false;
        // A frame that wants the minimap counts exactly once, with the result of its last step.
        const auto countIfMap = [drawMap](MapFrameResult result) { if (drawMap) CountMapFrame(result); };

        if (info.waitSemaphoreCount != 0 && info.pWaitSemaphores == nullptr)
        {
            countIfMap(kMapNotReady);
            return false;
        }

        SwapchainRuntimeInfo snapshot{};
        if (!TryGetSwapchainSnapshot(firstSwapchain, snapshot))
        {
            snapshot.handle = firstSwapchain;
            snapshot.device = g_lastVulkanDevice.load();
        }

        if (snapshot.device == 0)
        {
            countIfMap(kMapNotReady);
            return false;
        }

        // The fog is read by the worker and Update. This thread only asks for it, and steps in
        // when both have been silent for kReadOverdueMs. It never takes g_rendererMutex.
        if (drawMap)
        {
            const DWORD fogNow = GetTickCount();
            MinimapFog::RequestRefresh(fogNow);
            ScopedTiming timing(kTimingFogPresent);
            if (!MinimapFog::TickIfOverdue(fogNow))
                timing.Cancel();
        }

        // Marked point (10 Hz) and altar zones (1 Hz): targeted reads of the UI state the marker
        // capture resolved. Only here, behind ShouldDrawMinimapInWorld, so nothing runs while the
        // world map or another cursor UI is open. Neither takes g_rendererMutex.
        if (drawMap)
        {
            ScopedTiming timing(kTimingMarks);
            CapturedPlayerPosition position{};
            const bool havePosition = TryGetPlayerPosition(position);
            const DWORD now = GetTickCount();
            try
            {
                MinimapWaypoint::Tick(now, FixedToWorld(position.x), FixedToWorld(position.z), havePosition);
                MinimapAltars::Tick(now);
            }
            catch (...)
            {
                // Both modules guard every game read; this only covers allocation failures.
                // The feeds keep their last state and expire on their own.
            }
        }

        std::lock_guard<std::mutex> lock(g_rendererMutex);
        try
        {
            if (!BuildVulkanMinimapRendererLocked(snapshot))
            {
                countIfMap(kMapNotReady);
                return false;
            }

            const bool submitted = SubmitVulkanMinimapFrameLocked(queue, info, imageIndex, adjustedInfo, adjustedWaitSemaphore, drawMap, drawMenu);
            countIfMap(submitted ? kMapDrawn : g_renderer.submissionFailed ? kMapStopped :
                imageIndex >= g_renderer.framebuffers.size() ? kMapNotReady : kMapBusy);
            return submitted;
        }
        catch (...)
        {
            // Nothing was submitted (submit is the last step and cannot throw), and the
            // frame's fence is reset only right before it, so the slot stays usable.
            HandleMinimapFrameExceptionLocked();
            countIfMap(kMapError);
            return false;
        }
    }

    // One poll's +/- presses. While the cave view is shown they change its own zoom step (5..9,
    // docs/cave-map.md 3.5).
    void ApplyMinimapZoomKeys(bool plus, bool minus)
    {
        const bool cave = g_caveViewShown.load();
        int step = cave ? g_caveZoomStep.load() : g_minimapZoomStep.load();
        const int minZoom = cave ? MinimapCaveMap::kMinZoom : MINIMAP_MIN_ZOOM;
        const int maxZoom = cave ? MinimapCaveMap::kMaxZoom : MINIMAP_MAX_ZOOM;
        bool changed = false;
        if (plus)
        {
            step = ClampValue(step + 1, minZoom, maxZoom);
            changed = true;
        }

        if (minus)
        {
            step = ClampValue(step - 1, minZoom, maxZoom);
            changed = true;
        }

        if (changed)
        {
            (cave ? g_caveZoomStep : g_minimapZoomStep).store(step);
            std::ostringstream oss;
            oss << (cave ? "[Minimap] cave zoom step=" : "[Minimap] zoom step=") << step;
            Log(oss.str());
        }
    }

    void UpdateMinimapZoomHotkeys()
    {
        const bool plus = (GetAsyncKeyState(VK_ADD) & 0x0001) != 0 ||
            (GetAsyncKeyState(VK_OEM_PLUS) & 0x0001) != 0;
        const bool minus = (GetAsyncKeyState(VK_SUBTRACT) & 0x0001) != 0 ||
            (GetAsyncKeyState(VK_OEM_MINUS) & 0x0001) != 0;
        ApplyMinimapZoomKeys(plus, minus);
    }

    // cave_view_key (docs/cave-map.md 1.1): Auto -> Surface -> Cave -> Auto. The module ignores
    // it while the loot menu is open and says once why when the cave map is off or classic.
    void OnCaveViewKeyPressed()
    {
        MinimapCaveMap::OnViewKey(LootMenu::IsOpen(), &CaveMapLogSink);
        g_caveViewShown.store(MinimapCaveMap::IsViewShown() && g_caveRendererState.load() == 1);
    }

    void UpdateCaveViewHotkey()
    {
        const UINT key = g_caveViewKey.load();
        if (key != 0 && (GetAsyncKeyState(static_cast<int>(key)) & 0x0001) != 0)
            OnCaveViewKeyPressed();
        else
            g_caveViewShown.store(MinimapCaveMap::IsViewShown() && g_caveRendererState.load() == 1);
    }

    void UpdateMinimapVisibilityHotkey()
    {
        const int toggleKey = g_minimapToggleKey.load();
        const bool configuredPressed = toggleKey != 0 && (GetAsyncKeyState(toggleKey) & 0x0001) != 0;
        const bool legacyPressed = toggleKey != VK_MULTIPLY && (GetAsyncKeyState(VK_MULTIPLY) & 0x0001) != 0;
        if (!configuredPressed && !legacyPressed)
            return;

        const bool visible = !g_minimapVisible.load();
        g_minimapVisible.store(visible);

        std::ostringstream oss;
        oss << "[Minimap] visibility=" << (visible ? "on" : "off")
            << " | key=" << (configuredPressed ? MinimapToggleKeyName(toggleKey) : "Numpad *");
        Log(oss.str());
    }

    // Update thread only: the present thread loads the published values.
    void PollMinimapConfig(ModContext* modContext)
    {
        const DWORD now = GetTickCount();
        if (now - g_lastConfigPollTick < MINIMAP_CONFIG_POLL_MS)
            return;
        g_lastConfigPollTick = now;
        ScopedTiming timing(kTimingConfig);
        RefreshMinimapConfig(modContext);
    }

    // Present and Update threads; Update alone (every updateDelay ms) would miss short key presses.
    void UpdateMinimapHotkeys()
    {
        UpdateMinimapVisibilityHotkey();
        UpdateCaveViewHotkey();
        UpdateMinimapZoomHotkeys();
    }

    void LogVulkanPresentInfo(void* queue, const void* presentInfo)
    {
        if (!g_debugLoggingEnabled.load())
            return;

        const DWORD now = GetTickCount();
        if (now - g_lastVulkanPresentInfoTick < 5000)
            return;

        g_lastVulkanPresentInfoTick = now;

        VkPresentInfoKHR info{};
        const bool hasPresentInfo = presentInfo != nullptr &&
            SafeReadValue(reinterpret_cast<uintptr_t>(presentInfo), info);

        uintptr_t firstSwapchain = 0;
        std::uint32_t imageIndex = 0;
        bool hasImageIndex = false;
        if (hasPresentInfo && info.swapchainCount != 0 && info.swapchainCount <= 8)
        {
            SafeReadValue(reinterpret_cast<uintptr_t>(info.pSwapchains), firstSwapchain);
            if (info.pImageIndices != nullptr)
                hasImageIndex = SafeReadValue(reinterpret_cast<uintptr_t>(info.pImageIndices), imageIndex);
        }

        SwapchainRuntimeInfo swapchain{};
        const bool knownSwapchain = firstSwapchain != 0 && TryGetSwapchainSnapshot(firstSwapchain, swapchain);

        std::ostringstream oss;
        oss << "[Minimap] vkQueuePresentKHR hook"
            << " | queue=" << Hex(reinterpret_cast<uintptr_t>(queue))
            << " | present_info=" << Hex(reinterpret_cast<uintptr_t>(presentInfo))
            << " | render_context=" << Hex(g_lastRenderContext.load())
            << " | device=" << Hex(g_lastVulkanDevice.load())
            << " | graphics_context=" << Hex(g_lastGraphicsContext.load())
            << " | swapchain_state=" << Hex(g_lastSwapchainState.load());

        if (hasPresentInfo)
        {
            oss << " | wait_semaphores=" << info.waitSemaphoreCount
                << " | swapchain_count=" << info.swapchainCount
                << " | first_swapchain=" << Hex(firstSwapchain);
            if (hasImageIndex)
                oss << " | image_index=" << imageIndex;
        }
        else
        {
            oss << " | present_info_read=failed";
        }

        if (knownSwapchain)
        {
            oss << " | swapchain_format=" << swapchain.format
                << " | extent=" << swapchain.width << "x" << swapchain.height
                << " | images=" << swapchain.imageCount
                << " | cached_images=" << swapchain.images.size();
        }

        Log(oss.str());
    }

    void LogVulkanSwapchainCreate(void* device, const VkSwapchainCreateInfoKHR* createInfo, void* swapchain, std::int32_t result)
    {
        if (!g_debugLoggingEnabled.load())
            return;

        const DWORD now = GetTickCount();
        if (now - g_lastVulkanSwapchainHookTick < 5000)
            return;

        g_lastVulkanSwapchainHookTick = now;

        VkSwapchainCreateInfoKHR info{};
        const bool hasCreateInfo = TryCopySwapchainCreateInfo(createInfo, info);

        std::ostringstream oss;
        oss << "[Minimap] vkCreateSwapchainKHR"
            << " | result=" << result
            << " | device=" << Hex(reinterpret_cast<uintptr_t>(device))
            << " | swapchain=" << Hex(reinterpret_cast<uintptr_t>(swapchain));
        if (hasCreateInfo)
        {
            oss << " | format=" << info.imageFormat
                << " | color_space=" << info.imageColorSpace
                << " | extent=" << info.imageExtent.width << "x" << info.imageExtent.height
                << " | min_images=" << info.minImageCount
                << " | present_mode=" << info.presentMode
                << " | sharing_mode=" << info.imageSharingMode
                << " | queue_family_count=" << info.queueFamilyIndexCount;
        }
        Log(oss.str());
    }

    std::int32_t __fastcall HookCreateSwapchain(void* device, const VkSwapchainCreateInfoKHR* createInfo, const void* allocator, void** swapchain)
    {
        if (device != nullptr)
            g_lastVulkanDevice.store(reinterpret_cast<uintptr_t>(device));

        const uintptr_t original = g_originalCreateSwapchain.load();
        auto* originalFn = reinterpret_cast<CreateSwapchainFn>(original);
        const std::int32_t result = originalFn != nullptr ? originalFn(device, createInfo, allocator, swapchain) : -1;
        void* swapchainHandle = swapchain != nullptr ? *swapchain : nullptr;
        RememberSwapchainCreate(device, createInfo, swapchainHandle, result);
        LogVulkanSwapchainCreate(device, createInfo, swapchainHandle, result);
        return result;
    }

    std::int32_t __fastcall HookGetSwapchainImages(void* device, void* swapchain, std::uint32_t* count, void* images)
    {
        if (device != nullptr)
            g_lastVulkanDevice.store(reinterpret_cast<uintptr_t>(device));

        const uintptr_t original = g_originalGetSwapchainImages.load();
        auto* originalFn = reinterpret_cast<GetSwapchainImagesFn>(original);
        const std::int32_t result = originalFn != nullptr ? originalFn(device, swapchain, count, images) : -1;
        RememberSwapchainImages(device, swapchain, count, images, result);

        const DWORD now = GetTickCount();
        if (now - g_lastVulkanSwapchainImagesHookTick >= 5000)
        {
            g_lastVulkanSwapchainImagesHookTick = now;
            std::uint32_t imageCount = 0;
            if (count != nullptr)
                SafeReadValue(reinterpret_cast<uintptr_t>(count), imageCount);

            std::ostringstream oss;
            oss << "[Minimap] vkGetSwapchainImagesKHR"
                << " | result=" << result
                << " | device=" << Hex(reinterpret_cast<uintptr_t>(device))
                << " | swapchain=" << Hex(reinterpret_cast<uintptr_t>(swapchain))
                << " | count=" << imageCount
                << " | images_ptr=" << Hex(reinterpret_cast<uintptr_t>(images));
            Log(oss.str());
        }

        return result;
    }

    std::int32_t PresentWithMinimap(void* queue, const void* presentInfo, QueuePresentFn originalFn)
    {
        if (originalFn == nullptr)
            return -1;

        VkPresentInfoKHR info{};
        uintptr_t firstSwapchain = 0;
        std::uint32_t imageIndex = 0;
        VkPresentInfoKHR adjustedInfo{};
        const void* adjustedWaitSemaphore[1] = {};

        // Nothing may unwind into the Vulkan layer, loader or game. canDraw is only set by
        // the last call, after our submit consumed the game's semaphores.
        bool canDraw = false;
        try
        {
            NotePresentFrame();
            // Everything the mod adds before the game's own vkQueuePresentKHR.
            ScopedTiming presentTiming(kTimingPresent);
            UpdateMinimapHotkeys();
            TryScanVulkanDeviceFunctions();
            LogVulkanPresentInfo(queue, presentInfo);

            canDraw = presentInfo != nullptr &&
                SafeReadValue(reinterpret_cast<uintptr_t>(presentInfo), info) &&
                TryReadPresentTargets(info, firstSwapchain, imageIndex) &&
                TrySubmitVulkanMinimap(queue, info, firstSwapchain, imageIndex, adjustedInfo, adjustedWaitSemaphore);
        }
        catch (...)
        {
            LogPresentExceptionOnce("present hook");
        }

        return originalFn(queue, canDraw ? &adjustedInfo : presentInfo);
    }

    std::int32_t __fastcall HookQueuePresent(void* queue, const void* presentInfo)
    {
        return PresentWithMinimap(queue, presentInfo, reinterpret_cast<QueuePresentFn>(g_originalQueuePresent.load()));
    }

    bool HookVulkanTableFunction(uintptr_t table, std::size_t offset, void* hook, std::atomic<uintptr_t>& original, const char* label)
    {
        const uintptr_t slot = table + offset;
        uintptr_t current = 0;
        if (!SafeReadValue(slot, current) || current == 0)
            return false;

        const uintptr_t hookAddress = reinterpret_cast<uintptr_t>(hook);
        if (current == hookAddress)
            return original.load() != 0;

        uintptr_t expectedZero = 0;
        original.compare_exchange_strong(expectedZero, current);

        if (!WritePointer(slot, hookAddress))
        {
            std::ostringstream oss;
            oss << "[Minimap] failed to hook Vulkan table " << label
                << " at " << Hex(slot);
            Log(oss.str());
            return false;
        }

        return true;
    }

    bool TryInstallVulkanTableHooks(uintptr_t table)
    {
        if (table == 0)
            return false;

        std::lock_guard<std::mutex> lock(g_vulkanHookMutex);
        if (g_patchedVulkanDeviceTable.load() == table &&
            g_originalQueuePresent.load() != 0 &&
            g_originalCreateSwapchain.load() != 0 &&
            g_originalGetSwapchainImages.load() != 0)
        {
            return true;
        }

        const bool createOk = HookVulkanTableFunction(
            table,
            VULKAN_TABLE_CREATE_SWAPCHAIN_OFFSET,
            reinterpret_cast<void*>(&HookCreateSwapchain),
            g_originalCreateSwapchain,
            "vkCreateSwapchainKHR"
        );
        const bool imagesOk = HookVulkanTableFunction(
            table,
            VULKAN_TABLE_GET_SWAPCHAIN_IMAGES_OFFSET,
            reinterpret_cast<void*>(&HookGetSwapchainImages),
            g_originalGetSwapchainImages,
            "vkGetSwapchainImagesKHR"
        );
        const bool presentOk = HookVulkanTableFunction(
            table,
            VULKAN_TABLE_QUEUE_PRESENT_OFFSET,
            reinterpret_cast<void*>(&HookQueuePresent),
            g_originalQueuePresent,
            "vkQueuePresentKHR"
        );

        if (createOk || imagesOk || presentOk)
            g_patchedVulkanDeviceTable.store(table);

        const DWORD now = GetTickCount();
        if (now - g_lastVulkanHookSummaryTick >= 5000)
        {
            g_lastVulkanHookSummaryTick = now;
            std::ostringstream oss;
            oss << "[Minimap] Vulkan table hooks"
                << " | table=" << Hex(table)
                << " | create_swapchain=" << (createOk ? "hooked" : "missing")
                << " | get_swapchain_images=" << (imagesOk ? "hooked" : "missing")
                << " | queue_present=" << (presentOk ? "hooked" : "missing")
                << " | no_external_overlay=true";
            Log(oss.str());
        }

        return createOk && imagesOk && presentOk;
    }

    void RestoreVulkanTableFunction(uintptr_t table, std::size_t offset, void* hook, std::atomic<uintptr_t>& original)
    {
        const uintptr_t originalValue = original.load();
        if (table == 0 || originalValue == 0)
            return;

        const uintptr_t slot = table + offset;
        uintptr_t current = 0;
        if (!SafeReadValue(slot, current))
            return;

        if (current == reinterpret_cast<uintptr_t>(hook))
            WritePointer(slot, originalValue);

        original.store(0);
    }

    void RestoreVulkanTableHooks()
    {
        std::lock_guard<std::mutex> lock(g_vulkanHookMutex);
        const uintptr_t table = g_patchedVulkanDeviceTable.load();
        RestoreVulkanTableFunction(table, VULKAN_TABLE_CREATE_SWAPCHAIN_OFFSET, reinterpret_cast<void*>(&HookCreateSwapchain), g_originalCreateSwapchain);
        RestoreVulkanTableFunction(table, VULKAN_TABLE_GET_SWAPCHAIN_IMAGES_OFFSET, reinterpret_cast<void*>(&HookGetSwapchainImages), g_originalGetSwapchainImages);
        RestoreVulkanTableFunction(table, VULKAN_TABLE_QUEUE_PRESENT_OFFSET, reinterpret_cast<void*>(&HookQueuePresent), g_originalQueuePresent);
        g_patchedVulkanDeviceTable.store(0);
    }

    bool LooksLikeVulkanDeviceTable(uintptr_t candidate, uintptr_t vulkanModule, uintptr_t vkGetInstanceProcAddr)
    {
        uintptr_t module = 0;
        uintptr_t getInstanceProcAddr = 0;
        uintptr_t createInstance = 0;
        uintptr_t getDeviceProcAddr = 0;
        uintptr_t createSwapchain = 0;
        uintptr_t queuePresent = 0;

        if (!SafeReadValue(candidate + 0x10, module) ||
            !SafeReadValue(candidate + 0x18, getInstanceProcAddr) ||
            !SafeReadValue(candidate + 0x20, createInstance) ||
            !SafeReadValue(candidate + 0x78, getDeviceProcAddr) ||
            !SafeReadValue(candidate + VULKAN_TABLE_CREATE_SWAPCHAIN_OFFSET, createSwapchain) ||
            !SafeReadValue(candidate + VULKAN_TABLE_QUEUE_PRESENT_OFFSET, queuePresent))
        {
            return false;
        }

        return module == vulkanModule &&
            getInstanceProcAddr == vkGetInstanceProcAddr &&
            createInstance != 0 &&
            getDeviceProcAddr != 0 &&
            createSwapchain != 0 &&
            queuePresent != 0;
    }

    bool TryFindExistingVulkanDeviceTable()
    {
        if (g_vulkanDeviceTable.load() != 0)
            return true;

        HMODULE vulkanModule = GetModuleHandleA("vulkan-1.dll");
        if (vulkanModule == nullptr)
            return false;

        FARPROC getInstanceProcAddr = GetProcAddress(vulkanModule, "vkGetInstanceProcAddr");
        if (getInstanceProcAddr == nullptr)
            return false;

        SYSTEM_INFO systemInfo{};
        GetSystemInfo(&systemInfo);

        uintptr_t cursor = reinterpret_cast<uintptr_t>(systemInfo.lpMinimumApplicationAddress);
        const uintptr_t maximum = reinterpret_cast<uintptr_t>(systemInfo.lpMaximumApplicationAddress);
        constexpr std::size_t TABLE_MIN_SIZE = VULKAN_TABLE_QUEUE_PRESENT_OFFSET + sizeof(uintptr_t);

        MEMORY_BASIC_INFORMATION info{};
        while (cursor < maximum && VirtualQuery(reinterpret_cast<const void*>(cursor), &info, sizeof(info)) == sizeof(info))
        {
            const uintptr_t regionBase = reinterpret_cast<uintptr_t>(info.BaseAddress);
            const uintptr_t next = regionBase + info.RegionSize;

            if (info.State == MEM_COMMIT &&
                info.Type == MEM_PRIVATE &&
                info.RegionSize >= TABLE_MIN_SIZE &&
                IsReadablePage(info.Protect))
            {
                const uintptr_t first = (regionBase + 7) & ~uintptr_t(7);
                const uintptr_t last = next > TABLE_MIN_SIZE ? next - TABLE_MIN_SIZE : first;
                for (uintptr_t candidate = first; candidate <= last; candidate += sizeof(uintptr_t))
                {
                    if (LooksLikeVulkanDeviceTable(
                        candidate,
                        reinterpret_cast<uintptr_t>(vulkanModule),
                        reinterpret_cast<uintptr_t>(getInstanceProcAddr)))
                    {
                        g_vulkanDeviceTable.store(candidate);
                        std::ostringstream oss;
                        oss << "[Minimap] found existing Vulkan device table at " << Hex(candidate);
                        Log(oss.str());
                        return true;
                    }
                }
            }

            if (next <= cursor)
                break;
            cursor = next;
        }

        return false;
    }

    void ProbeVulkanTable()
    {
        if (g_vulkanDeviceTable.load() == 0)
        {
            const DWORD now = GetTickCount();
            if (g_vulkanScanAttempts < 3 && now - g_lastVulkanScanTick >= 10000)
            {
                g_lastVulkanScanTick = now;
                ++g_vulkanScanAttempts;
                TryFindExistingVulkanDeviceTable();
            }
        }

        const uintptr_t table = g_vulkanDeviceTable.load();
        if (table == 0)
            return;

        TryInstallVulkanTableHooks(table);

        uintptr_t queueSubmit = 0;
        uintptr_t createSwapchain = 0;
        uintptr_t getSwapchainImages = 0;
        uintptr_t acquireNextImage = 0;
        uintptr_t queuePresent = 0;

        if (!ReadVulkanTableFunction(table, VULKAN_TABLE_QUEUE_SUBMIT_OFFSET, queueSubmit) ||
            !ReadVulkanTableFunction(table, VULKAN_TABLE_CREATE_SWAPCHAIN_OFFSET, createSwapchain) ||
            !ReadVulkanTableFunction(table, VULKAN_TABLE_GET_SWAPCHAIN_IMAGES_OFFSET, getSwapchainImages) ||
            !ReadVulkanTableFunction(table, VULKAN_TABLE_ACQUIRE_NEXT_IMAGE_OFFSET, acquireNextImage) ||
            !ReadVulkanTableFunction(table, VULKAN_TABLE_QUEUE_PRESENT_OFFSET, queuePresent))
        {
            return;
        }

        if (!g_debugLoggingEnabled.load())
            return;

        const DWORD now = GetTickCount();
        if (now - g_lastVulkanSummaryTick < 5000)
            return;

        g_lastVulkanSummaryTick = now;

        std::ostringstream oss;
        oss << "[Minimap] Vulkan table"
            << " | table=" << Hex(table)
            << " | queueSubmit=" << Hex(queueSubmit)
            << " | createSwapchain=" << Hex(createSwapchain)
            << " | getSwapchainImages=" << Hex(getSwapchainImages)
            << " | acquireNextImage=" << Hex(acquireNextImage)
            << " | queuePresent=" << Hex(queuePresent);
        Log(oss.str());
    }

    void __fastcall CaptureVulkanDeviceTableInitHook(void* table, void*, void*, void*)
    {
        if (table == nullptr)
            return;

        const uintptr_t previous = g_vulkanDeviceTable.exchange(reinterpret_cast<uintptr_t>(table));
        TryInstallVulkanTableHooks(reinterpret_cast<uintptr_t>(table));
        if (previous != reinterpret_cast<uintptr_t>(table))
        {
            std::ostringstream oss;
            oss << "[Minimap] captured Vulkan device table candidate at "
                << Hex(reinterpret_cast<uintptr_t>(table));
            Log(oss.str());
        }
    }

    // Host thread. A worker that does not stop in time is left to finish: the module stays
    // pinned, and with the capture off its ticks read nothing.
    void StopFogWorker()
    {
        if (!MinimapFog::StopWorker())
            Log("[Minimap] fog worker did not stop within 5 s; left to finish");
    }

    // Loader thread (Load, Activate). Labels and the window subclass are set up once; the
    // present path does nothing for the menu until this ran.
    void InitializeLootMenu()
    {
        if (g_lootMenuInitialized)
            return;
        try
        {
            LootMenu::Initialize(&ReworkLogSink, g_lootMenuKey.load());
            g_lootMenuInitialized = true;
        }
        catch (...)
        {
            // GDI baking or the subclass threw (allocation): the minimap runs without the menu.
            Log("[Minimap] loot menu | initialization failed; menu off");
        }
    }

    // Loader thread (Deactivate, Unload): closes the menu, restores the window procedure if it
    // is still ours and closes the shared block.
    void ShutdownLootMenu()
    {
        if (!g_lootMenuInitialized)
            return;
        g_lootMenuInitialized = false;
        LootMenu::Shutdown();
    }

    class MinimapMod : public Mod
    {
    public:
        void Load(ModContext* modContext) override
        {
            if (!modContext->game.isClient)
            {
                modContext->Log("[Minimap] client-only mod; skipping load on server");
                return;
            }

            g_modContext = modContext;
            g_shroudtopiaConfigPath = ResolveShroudtopiaConfigPath(modContext);
            RefreshMinimapConfig(modContext, true);
            g_exeBase = reinterpret_cast<uintptr_t>(GetModuleHandle(nullptr));
            g_exeImageSize = GetImageSize(g_exeBase);
            const MinimapImage::ImageView image = MinimapImage::CurrentProcessImage();

            modContext->Log("[Minimap] ui_render_setup/player_waypoints_ui/map_marker_visibility hooks disabled on this build (layouts not verified)");

            // Both iterator functions are called directly from the hooks, so they come only from
            // the whole call sequence of the camera system (camera_iterators.h).
            g_iterInit = nullptr;
            g_iterNext = nullptr;
            {
                const uintptr_t cameraRva = FindNamedSystemFunctionRva("player_camera_transform");
                const bool prologueOk = TryAdoptCameraTransformPrologue(cameraRva);
                CameraIterators::Targets iterators;
                const bool itersOk = CameraIterators::Decode(image, cameraRva, iterators) &&
                    MinimapImage::IsFunctionStartInProcess(iterators.init) && MinimapImage::IsFunctionStartInProcess(iterators.next);
                LocalPlayerLayout::Layout localLayout;
                g_cameraEntityList = LocalPlayerLayout::Decode(image, cameraRva, localLayout) ? localLayout.entityList : 0;
                if (prologueOk && itersOk)
                {
                    g_iterInit = reinterpret_cast<IterInitFn>(g_exeBase + iterators.init);
                    g_iterNext = reinterpret_cast<IterNextFn>(g_exeBase + iterators.next);
                    g_playerCameraTransformHook = InstallEntryHook(cameraRva,
                        g_playerCameraTransformExpected, reinterpret_cast<void*>(&CapturePlayerCameraTransformHook),
                        "player_camera_transform (named ECS registry, resolved by name)");
                }
                g_directCameraTrackingSupported = g_playerCameraTransformHook != nullptr;

                std::ostringstream oss;
                oss << "[Minimap] named camera lookup | function=" << Hex(cameraRva)
                    << " | prologue=" << (prologueOk ? "ok" : "unknown")
                    << " | iter_init=" << Hex(iterators.init) << " | iter_next=" << Hex(iterators.next)
                    << " | local_player_filter=" << (g_cameraEntityList != 0 ? Hex(g_cameraEntityList) : std::string("unknown"))
                    << " | tracking=" << (g_directCameraTrackingSupported ? "enabled" : "disabled");
                modContext->Log(oss.str().c_str());
                if (!itersOk)
                    modContext->Log("[Minimap] iterator calls of player_camera_transform not verified; camera hook not installed");
            }

            modContext->Log("[Minimap] live marker layout unavailable for this client");

            // World-map markers: every offset decoded from code bytes. A failed gate turns off only
            // its own list; without the UI state there are no markers, waypoint or altar zones (the
            // static catalog is never a silent fallback).
            g_worldMapLayoutSupported = false;
            g_deathMarkerLayoutSupported = false;
            std::string markerLists;
            // live_hooks=false (A/B switch for the world-map stutter, needs a restart): the layouts
            // are still decoded and logged, but neither the clear nor the fog-reveal hook exists.
            g_liveHooksLoaded = g_liveHooks.load();
            g_liveHooksDecided = true;
            if (!g_liveHooksLoaded)
                Log("[Minimap] live hooks disabled by config (live_hooks=false): no fog reveal, no world-map marker capture");
            {
                MinimapMarkers::Layout markerLayout{};
                std::string markerNotes;
                if (MinimapMarkers::DecodeLayout(image, markerLayout, markerNotes))
                {
                    std::string message = "[Minimap] world-map marker layout | " + MinimapMarkers::DescribeLayout(markerLayout);
                    if (!markerNotes.empty())
                        message += " | notes=" + markerNotes;
                    Log(message);

                    MinimapMarkers::Initialize(ReworkLogSink, markerLayout, g_exeBase);
                    if (g_liveHooksLoaded && MinimapMarkers::GetStatus().initialized)
                    {
                        std::array<std::uint8_t, MinimapMarkers::kPrologueSize> clearPrologue{};
                        std::memcpy(clearPrologue.data(), markerLayout.clearPrologue, clearPrologue.size());
                        g_clearMapMarkersHook = InstallEntryHook(static_cast<uintptr_t>(markerLayout.clearRva), clearPrologue,
                            reinterpret_cast<void*>(&TimedClearEntry), "clear_map_markers_for_ui (named, decoded layout)");
                    }
                    g_worldMapLayoutSupported = g_clearMapMarkersHook != nullptr && MinimapMarkers::HasLists(markerLayout);
                    g_deathMarkerLayoutSupported = g_clearMapMarkersHook != nullptr && markerLayout.deathHeader != 0;
                    for (std::uint32_t i = 0; i < MinimapMarkers::kCategoryCount; ++i)
                    {
                        const auto category = static_cast<MinimapMarkers::Category>(i);
                        if (MinimapMarkers::ListOffset(markerLayout, category) != 0)
                            markerLists += (markerLists.empty() ? "" : ",") + std::string(MinimapMarkers::CategoryName(category));
                    }

                    // Marked point and altar zones read the UI state this capture resolves. Pure
                    // image scans, once here; neither module installs a hook.
                    MinimapWaypoint::Layout waypointLayout{};
                    std::string waypointFailure;
                    if (MinimapWaypoint::DecodeLayout(image, markerLayout.iterInitRva, waypointLayout, waypointFailure))
                    {
                        MinimapWaypoint::Initialize(ReworkLogSink, waypointLayout, g_exeBase, g_exeImageSize);
                        Log("[Minimap] waypoint feed layout | " + MinimapWaypoint::DescribeLayout(waypointLayout));
                    }
                    else
                        Log("[Minimap] waypoint feed unavailable: " + waypointFailure);

                    MinimapAltars::Layout altarLayout{};
                    std::string altarFailure;
                    if (markerLayout.mainHeader == 0)                 // it has the altars' positions
                        Log("[Minimap] altar zones unavailable: main marker list missing");
                    else if (MinimapAltars::DecodeLayout(image, altarLayout, altarFailure))
                    {
                        MinimapAltars::Initialize(ReworkLogSink, altarLayout);
                        Log("[Minimap] altar zone layout | " + MinimapAltars::DescribeLayout(altarLayout));
                    }
                    else
                        Log("[Minimap] altar zones unavailable: " + altarFailure);
                }
                else
                {
                    Log("[Minimap] world-map marker layout unavailable: " + markerNotes);
                    Log("[Minimap] waypoint feed unavailable: world-map marker layout missing");
                    Log("[Minimap] altar zones unavailable: world-map marker layout missing");
                }
            }

            // Fog of war: hook the reveal function the named fog_of_war system calls.
            MinimapFog::Initialize(ReworkLogSink);
            {
                MinimapFog::HookPlan fogPlan{};
                std::string fogFailure;
                if (MinimapFog::ResolveHookPlan(image, fogPlan, fogFailure))
                {
                    std::ostringstream oss;
                    oss << "[Minimap] fog-of-war hook plan | system=" << Hex(static_cast<uintptr_t>(fogPlan.systemRva))
                        << " | call=" << Hex(static_cast<uintptr_t>(fogPlan.callRva))
                        << " | reveal=" << Hex(static_cast<uintptr_t>(fogPlan.revealRva));
                    // Decoded only, never read: the cave log infers the flag from the reveal going silent.
                    std::string gateFailure;
                    if (MinimapFog::DecodeRevealGate(image, fogPlan, g_fogGate, gateFailure))
                    {
                        unsigned bit = 0;
                        while (bit < 31 && (g_fogGate.mask >> bit) != 1u)
                            ++bit;
                        oss << " | dungeon_gate=" << Hex(static_cast<uintptr_t>(g_fogGate.rva)) << " (+0x" << std::hex
                            << static_cast<unsigned>(g_fogGate.flagOffset) << std::dec << " bit " << bit << ")";
                    }
                    else
                        oss << " | dungeon_gate=missing (" << gateFailure << ")";
                    Log(oss.str());
                    if (g_liveHooksLoaded)
                    {
                        g_fogRevealHook = InstallEntryHookSaveXmm(static_cast<uintptr_t>(fogPlan.revealRva), fogPlan.prologue,
                            MinimapFog::kPrologueSize, reinterpret_cast<void*>(&TimedFogRevealEntry), "fog_of_war reveal (named)");
                        if (g_fogRevealHook == nullptr)
                            Log("[Minimap] fog-of-war hook unavailable: install refused; showing unexplored");
                    }
                }
                else
                    Log("[Minimap] fog-of-war hook unavailable: " + fogFailure);
            }

            // The Vulkan layer bridge replaces the game-internal render hooks. Their old patterns
            // match several functions of current builds, so no target can be verified.
            modContext->Log(g_legacyRenderHooks.load()
                ? "[Minimap] legacy render hooks refused: targets not verified on this build (layer bridge path)"
                : "[Minimap] legacy render hooks disabled (layer bridge path)");

            std::ostringstream oss;
            oss << "[Minimap] load complete | mode=internal_data_bridge"
                << " | external_overlay=disabled"
                << " | camera_hook=" << (g_playerCameraTransformHook != nullptr ? "ready" : "missing")
                << " | fog_hook=" << (g_fogRevealHook != nullptr ? "ready" : g_liveHooksLoaded ? "missing" : "disabled")
                << " | marker_hook=" << (g_clearMapMarkersHook != nullptr ? "ready" : g_liveHooksLoaded ? "missing" : "disabled")
                << " | marker_lists=" << (markerLists.empty() ? "none" : markerLists)
                << " | live_hooks=" << (g_liveHooksLoaded ? "on" : "off")
                << " | waypoint_feed=" << (MinimapWaypoint::GetStatus().initialized ? "ready" : "missing")
                << " | altar_zones=" << (MinimapAltars::GetStatus().initialized ? "ready" : "missing")
                << " | ui_hook=disabled"
                << " | waypoint_hook=disabled"
                << " | marker_visibility_hook=disabled"
                << " | render_hook=disabled"
                << " | vulkan_probe=disabled";
            modContext->Log(oss.str().c_str());

            // Loot menu (docs/loot-menu.md 4): first label bake and the window subclass, on the
            // loader thread. It talks to loot_mod.dll only through the shared block; without
            // loot_mod the menu shows "Beute-Mod nicht geladen".
            InitializeLootMenu();
            loaded = true;
        }

        void Unload(ModContext* modContext) override
        {
            ShutdownLootMenu();
            StopFogWorker();
            // Section 4: stop the capture, remove the hooks, reset, then the renderer.
            MinimapFog::SetCaptureEnabled(false);
            MinimapMarkers::SetCaptureEnabled(false);
            MinimapWaypoint::SetEnabled(false);
            MinimapAltars::SetEnabled(false);
            // Cave map: save a dirty trail, then stop its I/O worker (not from DllMain) and free its memory.
            MinimapCaveMap::ResetSession(2000, &CaveMapLogSink);
            if (!MinimapCaveMap::Shutdown(5000))
                Log("[Minimap] cave map I/O worker still busy at unload (a trail save is still being written)");
            // Cave layout: the Update thread has stopped (StopFogWorker); the file is freed after its loader ended.
            MinimapCaveMap::SetUnderlay(nullptr);
            if (g_caveLayout != nullptr)
            {
                if (g_caveLayout->Shutdown(5000))
                {
                    delete g_caveLayout;
                    g_caveLayout = nullptr;
                }
                else
                    Log("[Minimap] cave layout loader still busy at unload (its memory is kept)");
            }
            MinimapCave::SetMapEnabled(false);
            MinimapCave::SetEnabled(false);
            MinimapCave::ResetSession();
            if (g_clearMapMarkersHook != nullptr)
            {
                g_clearMapMarkersHook->deactivate();
                delete g_clearMapMarkersHook;
                g_clearMapMarkersHook = nullptr;
            }
            if (g_fogRevealHook != nullptr)
            {
                g_fogRevealHook->deactivate();
                delete g_fogRevealHook;
                g_fogRevealHook = nullptr;
            }
            g_worldMapLayoutSupported = false;
            g_deathMarkerLayoutSupported = false;
            MinimapFog::ResetSession();
            MinimapMarkers::ResetSession();
            MinimapWaypoint::ResetSession();
            MinimapAltars::ResetSession();
            {
                std::lock_guard<std::mutex> lock(g_rendererMutex);
                DestroyVulkanMinimapRendererLocked();
            }
            RestoreVulkanTableHooks();

            if (g_playerCameraTransformHook != nullptr)
            {
                g_playerCameraTransformHook->deactivate();
                delete g_playerCameraTransformHook;
                g_playerCameraTransformHook = nullptr;
            }

            if (g_localPlayerUiRenderSetupHook != nullptr)
            {
                g_localPlayerUiRenderSetupHook->deactivate();
                delete g_localPlayerUiRenderSetupHook;
                g_localPlayerUiRenderSetupHook = nullptr;
            }

            if (g_mapMarkerVisibilityHook != nullptr)
            {
                g_mapMarkerVisibilityHook->deactivate();
                delete g_mapMarkerVisibilityHook;
                g_mapMarkerVisibilityHook = nullptr;
            }

            {
                std::lock_guard<std::mutex> lock(g_waypointMutex);
                g_waypoints.clear();
            }
            {
                std::lock_guard<std::mutex> lock(g_nearbyMarkerMutex);
                g_nearbyMarkers.clear();
            }
            {
                std::lock_guard<std::mutex> lock(g_visibleMapMarkerMutex);
                g_visibleMapMarkers.clear();
            }
            {
                std::lock_guard<std::mutex> lock(g_playerPositionMutex);
                g_playerPosition = {};
            }
            // g_swapchains stays: the layer reports each creation only once, also while the mod
            // is not loaded, and without its create info a swapchain is not drawn to.

            g_worldSessionReady.store(false);
            g_gameSessionOnline.store(false);
            g_lastWorldDataTick.store(0);
            g_playerCameraAddress.store(0);
            g_lastPlayerCameraScanTick = 0;
            g_lastRenderCameraScanTick = 0;
            g_gameLogPath.clear();
            g_shroudtopiaConfigPath.clear();
            g_lastConfigPollTick = 0;
            g_lastSessionLogPollTick = 0;
            g_vulkanDeviceTable.store(0);
            g_lastRenderContext.store(0);
            g_lastVulkanDevice.store(0);
            g_lastGraphicsContext.store(0);
            g_lastSwapchainState.store(0);
            g_lastVulkanQueueFamilyIndex.store(0);
            g_vulkanScanAttempts = 0;
            g_lastVulkanScanTick = 0;
            g_lastVulkanFunctionScanTick = 0;
            g_vulkanFunctionOffsetsLogged = false;
            g_iterInit = nullptr;
            g_iterNext = nullptr;
            g_directCameraTrackingSupported = false;
            g_liveMarkerLayoutSupported = false;
            g_getEcsWorld = nullptr;
            g_lookupComponent = nullptr;
            g_liveHooksDecided = false;
            ClearLiveMarkers();
            g_modContext = nullptr;
            active = false;
            loaded = false;
            modContext->Log("[Minimap] unloaded");
        }

        void Activate(ModContext* modContext) override
        {
            RefreshMinimapConfig(modContext, true);
            ActivateHook(g_playerCameraTransformHook);
            // Captures only run behind an active hook; both default to off in the modules.
            MinimapMarkers::SetCaptureEnabled(ActivateHook(g_clearMapMarkersHook) && g_clearMapMarkersHook->active);
            const bool fogCapture = ActivateHook(g_fogRevealHook) && g_fogRevealHook->active;
            MinimapFog::SetCaptureEnabled(fogCapture);
            const bool fogWorker = fogCapture && MinimapFog::StartWorker(&TimedFogTick);
            if (loaded)
                InitializeLootMenu();               // no-op unless a Deactivate shut it down

            std::string forceFrame = "false";
            std::string forceFrameSource = "default";
            TryReadMinimapConfigString(ReadMinimapConfigFile(modContext), "debug_force_frame", forceFrame, forceFrameSource);
            g_debugForceFrame.store(forceFrame == "true" || forceFrame == "1");
            // The Vulkan layer bridge draws even when every game hook failed.
            g_modActivated.store(true);
            active = true;

            const char* markerState = g_clearMapMarkersHook == nullptr ? "missing" :
                (g_clearMapMarkersHook->active ? "active" : "failed");
            std::ostringstream oss;
            oss << "[Minimap] activate internal bridge"
                << " | camera_hook=" << HookActivationState(g_playerCameraTransformHook)
                << " | fog_hook=" << HookActivationState(g_fogRevealHook)
                << " | fog_worker=" << (fogWorker ? "running" : fogCapture ? "missing" : "off")
                << " | marker_hook=" << markerState
                << " | remote_player_hook=missing"
                << " | waypoint_hook=disabled"
                << " | render_hook=disabled"
                << " | vulkan_probe=disabled"
                << " | external_overlay=disabled"
                << " | debug_force_frame=" << (g_debugForceFrame.load() ? "on" : "off");
            modContext->Log(oss.str().c_str());
        }

        void Deactivate(ModContext* modContext) override
        {
            g_modActivated.store(false);
            // The present path stops with the mod, so nothing would close the menu or consume
            // its keys: shut it down (window procedure restored); Activate starts it again.
            ShutdownLootMenu();
            StopFogWorker();
            // Section 4: stop the capture, remove the hooks, reset, then the renderer.
            MinimapFog::SetCaptureEnabled(false);
            MinimapMarkers::SetCaptureEnabled(false);
            MinimapWaypoint::SetEnabled(false);
            MinimapAltars::SetEnabled(false);
            // Cave map: save a dirty trail and clear the session (the next config poll after
            // Activate switches the detector's sample ring on again).
            MinimapCaveMap::ResetSession(2000, &CaveMapLogSink);
            MinimapCave::SetMapEnabled(false);
            MinimapCave::SetEnabled(false);
            MinimapCave::ResetSession();
            if (g_clearMapMarkersHook != nullptr)
                g_clearMapMarkersHook->deactivate();
            if (g_fogRevealHook != nullptr)
                g_fogRevealHook->deactivate();
            MinimapFog::ResetSession();
            MinimapMarkers::ResetSession();
            MinimapWaypoint::ResetSession();
            MinimapAltars::ResetSession();
            {
                std::lock_guard<std::mutex> lock(g_rendererMutex);
                DestroyVulkanMinimapRendererLocked();
            }

            if (g_playerCameraTransformHook != nullptr)
                g_playerCameraTransformHook->deactivate();
            if (g_localPlayerUiRenderSetupHook != nullptr)
                g_localPlayerUiRenderSetupHook->deactivate();

            if (g_mapMarkerVisibilityHook != nullptr)
                g_mapMarkerVisibilityHook->deactivate();

            g_worldSessionReady.store(false);
            g_gameSessionOnline.store(false);
            g_lastWorldDataTick.store(0);
            g_playerCameraAddress.store(0);
            g_lastPlayerCameraScanTick = 0;
            g_lastRenderCameraScanTick = 0;
            g_lastConfigPollTick = 0;
            {
                std::lock_guard<std::mutex> lock(g_visibleMapMarkerMutex);
                g_visibleMapMarkers.clear();
            }
            {
                std::lock_guard<std::mutex> lock(g_playerPositionMutex);
                g_playerPosition = {};
            }
            active = false;
            ClearLiveMarkers();
            modContext->Log("[Minimap] deactivated");
        }

        void Update(ModContext* modContext) override
        {
            if (active)
            {
                PollMinimapConfig(modContext);
                UpdateMinimapHotkeys();
                PollGameSessionLog();
                ServiceCaveDetect(GetTickCount());
                TimedFogTick(GetTickCount());
                LogHookTimingIfDue(GetTickCount());
                if (g_lootMenuInitialized)
                {
                    LootMenu::SetOpenKey(g_lootMenuKey.load());   // no-op unless loot_menu_key changed
                    LootMenu::OnUpdate(GetTickCount());
                }
            }
        }

        ModMetaData GetMetaData() override
        {
            return g_metaData;
        }
    };
}

extern "C" __declspec(dllexport) Mod* CreateModInstance()
{
    return new MinimapMod();
}

// Entry points for minimap_layer.dll, the implicit Vulkan layer that replaces the
// game-internal render hooks with the loader's own device/swapchain/present calls.
extern "C" __declspec(dllexport) std::int32_t EmbervaleMinimap_OnPresent(
    void* queue, std::uint32_t queueFamily, void* device, const void* presentInfo, void* nextPresent)
{
    auto* next = reinterpret_cast<QueuePresentFn>(nextPresent);
    if (!g_modActivated.load())
        return next(queue, presentInfo);

    if (device != nullptr)
        g_lastVulkanDevice.store(reinterpret_cast<uintptr_t>(device));
    g_lastVulkanQueueFamilyIndex.store(queueFamily);
    if (!g_layerBridgeLogged.exchange(true))
    {
        try
        {
            std::ostringstream oss;
            oss << "[Minimap] Vulkan layer bridge active | device=" << Hex(reinterpret_cast<uintptr_t>(device))
                << " | queue=" << Hex(reinterpret_cast<uintptr_t>(queue)) << " | queue_family=" << queueFamily;
            Log(oss.str());
        }
        catch (...) {}
    }
    return PresentWithMinimap(queue, presentInfo, next);
}

extern "C" __declspec(dllexport) void EmbervaleMinimap_OnSwapchain(void* device, const void* createInfo, void* swapchain)
{
    if (device != nullptr)
        g_lastVulkanDevice.store(reinterpret_cast<uintptr_t>(device));
    const auto* info = reinterpret_cast<const VkSwapchainCreateInfoKHR*>(createInfo);
    try
    {
        RememberSwapchainCreate(device, info, swapchain, 0);
        LogVulkanSwapchainCreate(device, info, swapchain, 0);
    }
    catch (...) {}
}

extern "C" __declspec(dllexport) void EmbervaleMinimap_OnSwapchainImages(
    void* device, void* swapchain, std::uint32_t* count, void* images, std::int32_t result)
{
    try { RememberSwapchainImages(device, swapchain, count, images, result); }
    catch (...) {}
}

// Optional (newer minimap_layer.dll): the physical device's memory properties, queried by
// the layer through its own instance chain, so the Pergament renderer can pick DEVICE_LOCAL
// images and HOST_VISIBLE staging. size must be sizeof(VkPhysicalDeviceMemoryProperties).
extern "C" __declspec(dllexport) void EmbervaleMinimap_OnDevice(void* device, const void* memoryProperties, std::uint32_t size)
{
    if (device == nullptr || memoryProperties == nullptr || size != sizeof(MinimapVk::VkPhysicalDeviceMemoryProperties))
        return;

    MinimapVk::VkPhysicalDeviceMemoryProperties properties{};
    std::memcpy(&properties, memoryProperties, sizeof(properties));
    bool valid = properties.memoryTypeCount != 0 && properties.memoryTypeCount <= 32 &&
        properties.memoryHeapCount != 0 && properties.memoryHeapCount <= 16;
    for (std::uint32_t i = 0; valid && i < properties.memoryTypeCount; ++i)
        valid = properties.memoryTypes[i].heapIndex < properties.memoryHeapCount;

    try
    {
        {
            std::lock_guard<std::mutex> lock(g_layerMemoryMutex);
            g_layerMemoryDevice = valid ? reinterpret_cast<uintptr_t>(device) : 0;
            g_layerMemoryProperties = properties;
        }
        std::ostringstream oss;
        oss << "[Minimap] device memory properties from layer | device=" << Hex(reinterpret_cast<uintptr_t>(device))
            << " | types=" << properties.memoryTypeCount << " | heaps=" << properties.memoryHeapCount
            << " | valid=" << (valid ? "yes" : "no");
        Log(oss.str());
    }
    catch (...) {}
}

BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID)
{
    // Shroudtopia loads mods before the game creates its Vulkan instance, so the
    // layer manifest next to this DLL can be added for this process only.
    if (reason == DLL_PROCESS_ATTACH)
    {
        wchar_t path[MAX_PATH] = {};
        if (GetModuleFileNameW(module, path, MAX_PATH) != 0)
        {
            if (wchar_t* slash = wcsrchr(path, L'\\'))
                *slash = L'\0';

            wchar_t existing[4096] = {};
            const DWORD length = GetEnvironmentVariableW(L"VK_ADD_IMPLICIT_LAYER_PATH", existing, 4096);
            std::wstring value = path;
            if (length != 0 && length < 4096)
                value = std::wstring(existing) + L";" + path;
            SetEnvironmentVariableW(L"VK_ADD_IMPLICIT_LAYER_PATH", value.c_str());
        }
    }
    return TRUE;
}
