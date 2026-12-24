#pragma once

// Pergament GPU renderer. Self-contained: the host
// passes every Vulkan object through the structs below and records the returned commands
// into its own command buffer and render pass. No internal locking: every call runs under
// the host's renderer mutex. Any failure returns false without recording partial commands,
// so the host can fall back to the classic clear-rect widget in the same render pass.

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>
#include "exe_image.h"   // LogSink only
#include "output_color.h"
#include "vk_min.h"

namespace MinimapGpu
{
    using GetDeviceProcAddrFn = void* (__fastcall*)(void* device, const char* name); // same as dllmain

    struct DeviceApi              // all device-level; resolved by name through vkGetDeviceProcAddr
    {
        MinimapVk::PFN_CreateBuffer createBuffer = nullptr;
        MinimapVk::PFN_DestroyBuffer destroyBuffer = nullptr;
        MinimapVk::PFN_CreateImage createImage = nullptr;
        MinimapVk::PFN_DestroyImage destroyImage = nullptr;
        MinimapVk::PFN_CreateImageView createImageView = nullptr;
        MinimapVk::PFN_DestroyImageView destroyImageView = nullptr;
        MinimapVk::PFN_CreateSampler createSampler = nullptr;
        MinimapVk::PFN_DestroySampler destroySampler = nullptr;
        MinimapVk::PFN_CreateShaderModule createShaderModule = nullptr;
        MinimapVk::PFN_DestroyShaderModule destroyShaderModule = nullptr;
        MinimapVk::PFN_CreateDescriptorSetLayout createDescriptorSetLayout = nullptr;
        MinimapVk::PFN_DestroyDescriptorSetLayout destroyDescriptorSetLayout = nullptr;
        MinimapVk::PFN_CreateDescriptorPool createDescriptorPool = nullptr;
        MinimapVk::PFN_DestroyDescriptorPool destroyDescriptorPool = nullptr;
        MinimapVk::PFN_CreatePipelineLayout createPipelineLayout = nullptr;
        MinimapVk::PFN_DestroyPipelineLayout destroyPipelineLayout = nullptr;
        MinimapVk::PFN_CreateGraphicsPipelines createGraphicsPipelines = nullptr;
        MinimapVk::PFN_DestroyPipeline destroyPipeline = nullptr;
        MinimapVk::PFN_GetBufferMemoryRequirements getBufferMemoryRequirements = nullptr;
        MinimapVk::PFN_GetImageMemoryRequirements getImageMemoryRequirements = nullptr;
        MinimapVk::PFN_AllocateMemory allocateMemory = nullptr;
        MinimapVk::PFN_FreeMemory freeMemory = nullptr;
        MinimapVk::PFN_BindBufferMemory bindBufferMemory = nullptr;
        MinimapVk::PFN_BindImageMemory bindImageMemory = nullptr;
        MinimapVk::PFN_MapMemory mapMemory = nullptr;
        MinimapVk::PFN_UnmapMemory unmapMemory = nullptr;
        MinimapVk::PFN_FlushMappedMemoryRanges flushMappedMemoryRanges = nullptr;
        MinimapVk::PFN_AllocateDescriptorSets allocateDescriptorSets = nullptr;
        MinimapVk::PFN_UpdateDescriptorSets updateDescriptorSets = nullptr;
        MinimapVk::PFN_CmdPipelineBarrier cmdPipelineBarrier = nullptr;
        MinimapVk::PFN_CmdCopyBufferToImage cmdCopyBufferToImage = nullptr;
        MinimapVk::PFN_CmdBindPipeline cmdBindPipeline = nullptr;
        MinimapVk::PFN_CmdBindDescriptorSets cmdBindDescriptorSets = nullptr;
        MinimapVk::PFN_CmdPushConstants cmdPushConstants = nullptr;
        MinimapVk::PFN_CmdDraw cmdDraw = nullptr;
        MinimapVk::PFN_CmdSetViewport cmdSetViewport = nullptr;
        MinimapVk::PFN_CmdSetScissor cmdSetScissor = nullptr;

        bool Ready() const;       // every member non-null
    };
    bool LoadDeviceApi(DeviceApi& api, void* device, GetDeviceProcAddrFn getDeviceProcAddr);

    struct TargetInfo
    {
        void* device = nullptr;
        std::uint32_t queueFamilyIndex = 0;
        void* renderPass = nullptr;           // integration's pass: 1 colour attachment, LOAD/STORE, PRESENT_SRC
        std::uint32_t colorFormat = 37;       // swapchain format (37 R8G8B8A8_UNORM in SDR, 64 A2B10G10R10 in HDR)
        bool hdr10 = false;                   // BT.2020 PQ swapchain; needs a 10-bit colorFormat
        std::uint32_t width = 0, height = 0;  // framebuffer extent
        std::uint32_t imageCount = 0;         // host frame slots (command buffer + fence), one dynamic staging slot each
        // Optional memory properties: copied as given (game path, forwarded by minimap_layer.dll),
        // else queried through the function (offscreen test). Without either, types are tried in order.
        const MinimapVk::VkPhysicalDeviceMemoryProperties* memoryProperties = nullptr;
        void* physicalDevice = nullptr;
        void (__fastcall* getPhysicalDeviceMemoryProperties)(void* physicalDevice, void* properties) = nullptr;
    };

    struct IconInput { std::uint32_t key = 0, width = 0, height = 0; const std::uint8_t* rgba = nullptr; }; // straight RGBA8

    struct StaticData
    {
        const std::uint8_t* mapRgba = nullptr;  std::uint32_t mapSize = 0;   // realmap 1280, straight RGBA8, north-up
        const std::uint16_t* height = nullptr;  std::uint32_t heightSize = 0; std::uint16_t heightMin = 0, heightMax = 0; // optional
        const std::uint8_t* shroudLevel = nullptr; std::uint32_t shroudSize = 0;                                          // optional (plane 0)
        const IconInput* icons = nullptr;       std::uint32_t iconCount = 0;
        bool removeIconBackplates = false;      // true for raw EMICO001 data (offscreen test); idempotent
        const std::uint8_t* arrowRgba = nullptr; std::uint32_t arrowSize = 0; // 512, straight RGBA8
    };

    enum class MarkerKind : std::uint8_t { MapMarker = 0, CustomPin = 1, Death = 2, BigDungeon = 3, RemotePlayer = 4, Ping = 5, Waypoint = 6 };

    // All off by default: markers without flags draw exactly as before.
    enum MarkerFlags : std::uint8_t
    {
        MarkerPulse = 1u << 0,                  // Waypoint: breathing diamond, halo ring and glow
        MarkerRimClamp = 1u << 1,               // Waypoint: pinned to the rim with a chevron; CustomPin: rim tick when outside
        MarkerNoCap = 1u << 2,                  // never dropped by the nearest-maxMarkers cut
    };

    struct MarkerInput
    {
        float x = 0.0f, z = 0.0f;              // world
        std::uint32_t key = 0;                  // icon key (0 = none)
        std::uint8_t visibility = 2;            // 1 hint, 2 visible, 3 completed
        MarkerKind kind = MarkerKind::MapMarker;
        float heading = 0.0f;                   // RemotePlayer only (same convention as player heading)
        std::uint8_t markerFlags = 0;           // MarkerFlags
    };

    // Flame-altar build area: an axis-aligned square in world x/z.
    struct AltarZoneInput { float x = 0, z = 0; float halfExtent = 0; std::uint8_t level = 0; };  // world units

    // Cave view (docs/cave-map.md 3.3): an RGBA8 raster at 1 m around the player, drawn by a pipeline of
    // its own instead of the map quad. Current floor only: 256x256, R current floor, G other floors, B
    // underlay. All levels: 256x512, two layers with heights (cave_levels.h), another pipeline.
    constexpr std::uint32_t kCaveRasterSize = 256;
    constexpr std::uint32_t kMaxCaveSprites = 48;
    struct CaveSprite { float x = 0, z = 0; std::uint8_t kind = 0; float alpha = 1.0f; };   // 0 up, 1 down, 2 exit, 3 hall portal
    struct CaveFrame
    {
        float westX = 0, northZ = 0, texelMetres = 1.0f; std::uint32_t size = 0;   // must match the texture (256)
        bool tail = false; float tailX = 0, tailZ = 0;                            // last trail point -> player
        bool underlay = false;                                                    // current floor only
        bool levels = false; float height = 0.0f;                                 // the levels raster; player height - its reference (m)
        const CaveSprite* sprites = nullptr; std::uint32_t spriteCount = 0;       // <= kMaxCaveSprites (48)
    };

    enum FrameFlags : std::uint32_t
    {
        FrameAnimate = 1u << 0,                 // slow drift of smoke/cloud detail (animate_fog)
        FrameRevealAll = 1u << 1,               // debug_reveal_map: explored = 1 everywhere
        FrameIgnoreFogForShroud = 1u << 2,      // offscreen test only (deadly demo)
        FrameShowHintMarkers = 1u << 3,         // draw vis=1 at 55 %
    };

    struct FrameParams
    {
        float centerX = 0, centerY = 0, radiusPx = 125;   // framebuffer px; uiScale = radiusPx / 125
        float playerX = 0, playerZ = 0, headingRad = 0, unitsPerPixel = 3.25f;
        float timeSeconds = 0;
        std::uint32_t flags = FrameAnimate | FrameShowHintMarkers;
        std::uint32_t maxMarkers = 64;                     // nearest first
        const MarkerInput* markers = nullptr; std::uint32_t markerCount = 0;
        const AltarZoneInput* altarZones = nullptr; std::uint32_t altarZoneCount = 0;
        std::uint32_t maxRimTicks = 3;                     // custom-pin rim ticks (0 = none)
        const CaveFrame* cave = nullptr;                   // nullptr = the surface frame exactly as before
        // The cave view key's forced mode (docs/cave-map.md 1.1): 0 Auto (nothing drawn, the frame
        // exactly as before), 1 Surface, 2 Cave: a small badge on the rim opposite the N badge.
        std::uint8_t forcedView = 0;
    };

    // Pin highlight and altar outline geometry.
    constexpr float kPinPulsePeriodS = 1.8f;
    constexpr float kPinRimInset = 10.0f;                  // design px, x uiScale
    constexpr float kAltarDashTargetPx = 8.0f;             // design px, x uiScale
    constexpr std::uint32_t kMaxAltarZones = 64;
    constexpr float kMaxAltarHalfExtent = 200.0f;          // world units
    // 0..1 breathing: 0.5 - 0.5*cos(2*pi*phase), phase = frac(t / kPinPulsePeriodS); 0 at t = 0.
    float PinBreath(float timeSeconds);
    // Dash period along an altar edge: a whole number (>= 2) of periods per edge, close to 8 design px.
    float AltarDashPeriodPx(float edgePx, float uiScale);

    // Resolved Pergament layer sizes and atlas geometry (section 8.3).
    constexpr std::uint32_t kFogSize = 1280;
    constexpr std::uint32_t kAtlasCell = 64;
    constexpr std::uint32_t kAtlasColumns = 16;
    constexpr std::uint32_t kMaxIconSide = 56;           // icon + 2*4 px shadow padding must fit a cell
    constexpr std::uint32_t kArrowCellSize = 46;
    constexpr std::uint32_t kArrowShadowCellSize = 58;
    constexpr float kContourStep = 520.0f;

    class Renderer
    {
    public:
        Renderer() = default;
        ~Renderer() = default;                             // Destroy() must be called explicitly (needs the device)
        Renderer(const Renderer&) = delete;
        Renderer& operator=(const Renderer&) = delete;

        bool Create(const DeviceApi& api, const TargetInfo& target, const StaticData& data, MinimapImage::LogSink log);
        void Destroy();                                    // caller guarantees the device is idle
        bool Ready() const;

        // Copies when version changed. mask is the whole mask; only rows [firstRow, endRow) may
        // differ from the one passed before (the first call always takes every row).
        void SetFogMask(const std::uint8_t* mask, std::uint32_t size, std::uint64_t version,
            std::uint32_t firstRow = 0, std::uint32_t endRow = kFogSize);
        void SetFlameLevel(int flameLevel);               // rebuilds shroud density on change
        void SetHdrWhite(float nits) { m_hdrWhite = MinimapColor::ClampHdrWhite(nits); }   // hdr10 targets only; next RecordDraw
        // Outside a render pass, before vkCmdBeginRenderPass. imageIndex < imageCount: the frame
        // slot, whose previous submission must have completed.
        bool RecordUploads(void* commandBuffer, std::uint32_t imageIndex);
        // Inside the render pass (subpass 0) begun on target.renderPass with a framebuffer of target.width x height.
        bool RecordDraw(void* commandBuffer, std::uint32_t imageIndex, const FrameParams& frame);

        // Diagnostics (offscreen test, debug logging).
        std::uint32_t AtlasIconCount() const { return static_cast<std::uint32_t>(m_cells.size()); }
        std::uint32_t LastSpriteCount() const { return m_lastSpriteCount; }
        std::uint32_t LastAltarCount() const { return m_lastAltarCount; }   // altar outlines drawn in the last frame
        bool HasShroud() const { return m_hasShroud; }
        bool HasContours() const { return m_hasHeight; }

        // Cave view (docs/cave-map.md 3.3). Optional: a failure leaves HasCave() false and never
        // fails the renderer; the surface frame is drawn exactly as before.
        bool HasCave() const { return m_hasCave; }
        // The pipeline for all levels, optional on top of HasCave().
        bool HasCaveLevels() const { return m_hasCave && m_caveLevelsPipeline != nullptr; }
        // Copies when version changed; size must be kCaveRasterSize, levels: two layers of it. Uploaded by
        // the next RecordUploads.
        void SetCaveRaster(const std::uint8_t* rgba, std::uint32_t size, bool levels, std::uint64_t version);
        bool LastCaveDrawn() const { return m_lastCaveDrawn; }   // the last RecordDraw drew the cave view
        // Tests only (gpu_offscreen_test --cave-fail*): the next Create fails only the cave resources.
        // 0 = off, kCaveFailEarly before any cave object, kCaveFailLate at vkCreateGraphicsPipelines
        // (every other cave object exists and is destroyed again), kCaveFailHelper as if the staging
        // buffer helper failed (its detail goes into the unavailable line, not a renderer line),
        // kCaveFailLevels at the pipeline for all levels (the cave view with the current floor stays).
        enum CaveFailStage : int { kCaveFailOff = 0, kCaveFailEarly = 1, kCaveFailLate = 2, kCaveFailHelper = 3, kCaveFailLevels = 4 };
        static void SetCaveFailForTest(int stage);

    private:
        struct Texture
        {
            void* image = nullptr;
            void* memory = nullptr;
            void* view = nullptr;
            std::uint32_t width = 0, height = 0, format = 0, texelBytes = 0;
            bool initialized = false;                     // layout is SHADER_READ_ONLY (after its first upload)
        };
        struct HostBuffer
        {
            void* buffer = nullptr;
            void* memory = nullptr;
            void* mapped = nullptr;
            std::uint64_t size = 0;
        };
        struct AtlasCell { float u0 = 0, v0 = 0, u1 = 0, v1 = 0; std::uint32_t width = 0, height = 0; };
        struct IconCells { AtlasCell icon, shadow; };
        struct StaticCopy { Texture* texture = nullptr; std::uint64_t offset = 0; std::uint32_t firstRow = 0, rows = 0; }; // rows 0 = all

        bool CreateUnguarded(const DeviceApi& api, const TargetInfo& target, const StaticData& data, MinimapImage::LogSink log);
        // Logs "[Minimap] Pergament renderer: <reason>", or only keeps the first reason in
        // *m_failDetail while CreateCaveResources runs (a cave failure writes one unavailable line).
        void Fail(const std::string& reason);
        bool AllocateMemory(const MinimapVk::VkMemoryRequirements& requirements, bool hostVisible, void** memory, void** mapped);
        bool CreateTexture(Texture& texture, std::uint32_t width, std::uint32_t height, std::uint32_t format, std::uint32_t texelBytes, const char* label);
        void DestroyTexture(Texture& texture);
        bool CreateHostBuffer(HostBuffer& buffer, std::uint64_t size, const char* label);
        void DestroyHostBuffer(HostBuffer& buffer);
        bool FlushHostBuffer(const HostBuffer& buffer);
        bool CreatePipelines();
        bool CreateDescriptors();
        bool BuildAtlas(const StaticData& data, std::vector<std::uint8_t>& atlasRgba, std::uint32_t& atlasHeight);
        void RecordTextureCopies(void* commandBuffer, const HostBuffer& source, const StaticCopy* copies, std::uint32_t count);
        bool CreateCaveResources(std::string& reason);
        bool CreateCaveLevels(std::string& reason);         // after CreateCaveResources
        // The cave view's fixed-function state with this fragment module; the VkResult.
        std::int32_t CreateCavePipeline(void* fragment, void** pipeline);
        void DestroyCaveLevels();
        void DestroyCaveResources();
        void CaveUnavailable(const std::string& reason);

        DeviceApi m_api;
        TargetInfo m_target;
        MinimapImage::LogSink m_log = nullptr;
        std::string* m_failDetail = nullptr;
        bool m_ready = false;
        bool m_srgbTarget = false;
        float m_hdrWhite = static_cast<float>(MinimapColor::kHdrWhiteDefault);
        MinimapVk::VkPhysicalDeviceMemoryProperties m_memoryProperties{};
        bool m_haveMemoryProperties = false;

        void* m_sampler = nullptr;
        Texture m_map, m_fog, m_shroud, m_height, m_atlas;
        void* m_mapSetLayout = nullptr;
        void* m_spriteSetLayout = nullptr;
        void* m_mapPipelineLayout = nullptr;
        void* m_spritePipelineLayout = nullptr;
        void* m_descriptorPool = nullptr;
        void* m_mapSet = nullptr;
        void* m_spriteSet = nullptr;
        void* m_shaderModules[4] = {};
        void* m_mapPipeline = nullptr;
        void* m_spritePipeline = nullptr;

        HostBuffer m_staticStaging;                       // freed once the upload's frame slot comes round again
        std::vector<StaticCopy> m_staticCopies;
        bool m_staticRecorded = false;
        std::uint32_t m_staticImageIndex = 0;
        std::vector<HostBuffer> m_dynamicStaging;         // one per frame slot: fog + shroud

        std::vector<std::uint8_t> m_fogData;              // kFogSize^2
        std::uint64_t m_fogVersion = 0;
        bool m_fogVersionSet = false;
        std::uint32_t m_fogFirstRow = 0, m_fogEndRow = 0; // rows of m_fogData not uploaded yet

        bool m_hasShroud = false;
        bool m_shroudDynamic = false;
        std::vector<std::uint8_t> m_shroudLevel;          // plane 0, kept to rebuild on flame change
        std::vector<std::uint8_t> m_shroudRg;
        int m_flameLevel = 0;
        bool m_shroudPending = false;

        bool m_hasHeight = false;
        float m_heightMin = 0.0f, m_heightRange = 1.0f;

        std::unordered_map<std::uint32_t, IconCells> m_cells;
        AtlasCell m_arrowCell, m_arrowShadowCell;
        bool m_hasArrow = false;
        std::uint32_t m_lastSpriteCount = 0;
        std::uint32_t m_lastAltarCount = 0;
        bool m_drawFailureLogged = false;

        // Cave view: own texture, staging per frame slot, set layout, pool, pipeline layout and pipeline.
        bool m_hasCave = false;
        Texture m_cave;
        std::vector<HostBuffer> m_caveStaging;
        void* m_caveSetLayout = nullptr;
        void* m_cavePool = nullptr;
        void* m_caveSet = nullptr;
        void* m_cavePipelineLayout = nullptr;
        void* m_caveModules[2] = {};
        void* m_cavePipeline = nullptr;
        std::vector<std::uint8_t> m_caveData;              // kCaveRasterSize^2 * 4, all levels: twice that
        bool m_caveDataLevels = false;                     // m_caveData is a levels raster
        // All levels: texture, pool, set, fragment module and pipeline of their own; the rest is shared.
        Texture m_caveLevels;
        void* m_caveLevelsPool = nullptr;
        void* m_caveLevelsSet = nullptr;
        void* m_caveLevelsModule = nullptr;
        void* m_caveLevelsPipeline = nullptr;
        std::uint64_t m_caveVersion = 0;
        bool m_caveVersionSet = false;
        bool m_cavePending = false;
        bool m_lastCaveDrawn = false;
    };

    // Exposed for the offscreen test and tests/renderer checks.
    void RemoveDarkIconBackplate(std::uint8_t* rgba, std::uint32_t width, std::uint32_t height); // port of dllmain 5975
    void BuildShroudDensityRG8(const std::uint8_t* level, std::uint32_t size, int flameLevel, std::vector<std::uint8_t>& outRG);
    std::uint16_t FloatToHalf(float value);
}
