#include "pch.h"
#include "live_map_markers.h"
#include "map_coords.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <mutex>

namespace MinimapMarkers
{
    namespace
    {
        using MinimapImage::ImageView;
        using IterInitFn = void(__fastcall*)(void* ctx, void* record, std::uint32_t size);

        constexpr std::uint32_t kIterRecordSize = 0x10;          // clear passes r8d = 10h
        constexpr std::size_t kIterRecordSlack = 32;             // u64 slots; iterInit sizes the record itself
        constexpr std::size_t kCameraScanBytes = 0x60;
        constexpr std::size_t kReplicateScanBytes = 0xA00;
        constexpr std::size_t kAllocatorScanBytes = 0x100;
        constexpr std::size_t kCustomScanBytes = 0x200;
        constexpr std::size_t kMaxScanMatches = 256;
        constexpr std::uint32_t kMinStateOffset = 0x1000;
        constexpr std::uint32_t kMaxStateOffset = 0x1000000;
        constexpr std::uint32_t kMinStride = 0x40;
        constexpr std::uint32_t kMaxStride = 0x200;
        constexpr std::uint32_t kMinUsefulStride = 0x38;         // visibility byte at +0x34 must fit
        constexpr float kMinMapCoord = 0.0f;
        constexpr float kMaxMapCoord = MinimapCoords::kWorldSize + 64.0f;
        constexpr float kMaxAbsHeight = 4096.0f;
        constexpr std::uint32_t kDebugLogIntervalMs = 15000;

        std::string Hex(std::uint64_t value)
        {
            char text[24];
            std::snprintf(text, sizeof(text), "0x%llX", static_cast<unsigned long long>(value));
            return text;
        }

        bool Fail(std::string& failure, const std::string& reason)
        {
            failure = reason;
            return false;
        }

        // Matches of pattern in [startRva, +length) that belong to function `root`
        // (fragments of a hot/cold split system share the root). SIZE_MAX = too many.
        std::size_t FindInFunction(const ImageView& image, std::uint64_t root, std::uint64_t startRva, std::size_t length,
            const char* pattern, std::uint64_t* results, std::size_t maxResults)
        {
            std::uint64_t raw[kMaxScanMatches];
            const std::size_t total = MinimapImage::FindPatternRvas(image, startRva, length, pattern, raw, kMaxScanMatches);
            if (total > kMaxScanMatches)
                return SIZE_MAX;
            std::size_t count = 0;
            for (std::size_t i = 0; i < total; ++i)
            {
                if (MinimapImage::FunctionRootRva(image, raw[i]) != root)
                    continue;
                if (results != nullptr && count < maxResults)
                    results[count] = raw[i];
                ++count;
            }
            return count;
        }

        bool ReadImageU32(const ImageView& image, std::uint64_t rva, std::uint32_t& value)
        {
            return image.ReadRva(rva, value);
        }

        bool IsPlausibleStateOffset(std::uint64_t offset)
        {
            return offset >= kMinStateOffset && offset <= kMaxStateOffset && (offset % 8) == 0;
        }

        // `lea reg,[rax+rax*4]` followed within 8 bytes by `shl reg,imm8` -> 5 << imm8.
        bool DecodeFiveShiftStride(const ImageView& image, std::uint64_t startRva, std::size_t length,
            const char* leaPattern, const char* shlPattern, std::uint32_t& stride)
        {
            stride = 0;
            std::uint64_t leas[16];
            const std::size_t leaCount = MinimapImage::FindPatternRvas(image, startRva, length, leaPattern, leas, 16);
            for (std::size_t i = 0; i < leaCount && i < 16; ++i)
            {
                std::uint64_t shl = 0;
                if (MinimapImage::FindPatternRvas(image, leas[i] + 4, 8 + 3, shlPattern, &shl, 1) == 0)
                    continue;
                std::uint8_t shift = 0;
                if (!image.ReadRva(shl + 3, shift) || shift > 12)
                    continue;
                const std::uint32_t found = 5u << shift;
                if (stride != 0 && stride != found)
                    return false;                                // two different strides: do not guess
                stride = found;
            }
            return stride != 0;
        }

        // ---- runtime state ----

        MinimapImage::LogSink s_log = nullptr;
        Layout s_layout{};
        IterInitFn s_iterInit = nullptr;
        std::atomic<bool> s_initialized{ false };
        std::atomic<bool> s_captureEnabled{ false };
        std::atomic<bool> s_disabled{ false };
        std::atomic<bool> s_debugLogging{ false };
        std::atomic<std::uint32_t> s_lastCaptureTick{ 0 };
        std::atomic_flag s_captureBusy = ATOMIC_FLAG_INIT;
        std::atomic<std::uint32_t> s_captures{ 0 };
        std::atomic<std::uint32_t> s_failures{ 0 };
        std::atomic<std::uint32_t> s_consecutiveFailures{ 0 };
        std::atomic<std::uint32_t> s_generation{ 0 };             // ResetSession bumps; stale captures are dropped
        std::atomic<std::uint32_t> s_loggedListFailures{ 0 };     // bit per Category, once per session
        std::atomic<bool> s_disableLogged{ false };
        // Last state whose main list validated, with its capture tick. Guarded by s_uiStateMutex, which
        // ResetSession also holds while it bumps s_generation: a capture that passed its generation check
        // can then never republish an old-session pointer after the reset (check and store are atomic).
        std::mutex s_uiStateMutex;
        std::uint64_t s_uiState = 0;
        std::uint32_t s_uiStateTick = 0;

        std::mutex s_snapshotMutex;
        Snapshot s_snapshot;                                      // guarded by s_snapshotMutex

        // Capture scratch: only touched while s_captureBusy is held, so it is reused without locking.
        std::vector<std::uint8_t> s_entryBytes;
        std::vector<MapMarker> s_building;
        std::uint32_t s_lastDebugTick = 0;

        void Emit(const char* message)
        {
            const MinimapImage::LogSink log = s_log;
            if (log != nullptr)
                log(message);
        }

        void Emit(const std::string& message)
        {
            Emit(message.c_str());
        }

        // No C++ objects in this frame so __try is allowed. iterInit only reads ctx[0]
        // and writes the record, so a copy of the context is enough and the game's stays untouched.
        bool CallIterInitGuarded(IterInitFn iterInit, void* ctx, std::uint64_t* record)
        {
            __try
            {
                iterInit(ctx, record, kIterRecordSize);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        bool ResolveUiState(void* ctx, std::uint64_t& state, std::string& reason)
        {
            state = 0;
            std::uint64_t ctxCopy[2] = {};
            // The record is oversized on purpose: iterInit derives its length from the system, not r8.
            std::uint64_t record[kIterRecordSlack] = {};
            if (s_iterInit == nullptr || !MinimapImage::SafeRead(reinterpret_cast<std::uintptr_t>(ctx), ctxCopy, sizeof(ctxCopy)))
                return Fail(reason, "system context unreadable");
            if (!MinimapImage::IsPlausibleUserPointer(ctxCopy[0]))
                return Fail(reason, "system context implausible");
            if (!CallIterInitGuarded(s_iterInit, ctxCopy, record))
                return Fail(reason, "iterator init faulted");
            state = record[1];
            if (!MinimapImage::IsPlausibleUserPointer(state))
                return Fail(reason, "ui state pointer implausible " + Hex(state));
            return true;
        }

        bool ReadList(std::uint64_t state, Category category, std::vector<MapMarker>& out, std::string& reason)
        {
            const std::uint32_t offset = ListOffset(s_layout, category);
            if (offset == 0)
                return Fail(reason, "list not available");
            const std::uint64_t headerAddress = state + offset;
            ListHeader header{};
            if (!MinimapImage::SafeReadValue(static_cast<std::uintptr_t>(headerAddress), header))
                return Fail(reason, "list header unreadable");
            if (!ValidateListHeader(header, headerAddress, reason))
                return false;
            if (header.count == 0)
                return true;                                      // a valid empty list removes old markers

            const std::size_t stride = s_layout.stride;
            const std::size_t bytes = static_cast<std::size_t>(header.count) * stride;
            if (s_entryBytes.size() < bytes)
                s_entryBytes.resize(bytes);
            if (!MinimapImage::SafeRead(static_cast<std::uintptr_t>(header.data), s_entryBytes.data(), bytes))
                return Fail(reason, "list entries unreadable");

            std::size_t rejected = 0;
            for (std::size_t i = 0; i < header.count; ++i)
            {
                MapMarker marker{};
                if (ParseEntry(s_entryBytes.data() + i * stride, s_layout, category, marker))
                    out.push_back(marker);
                else
                    ++rejected;
            }
            // Real lists have no off-map entries and never vis 0; mostly garbage means a wrong layout.
            if (header.count >= 8 && rejected * 2 > header.count)
            {
                return Fail(reason, "most entries implausible (" + std::to_string(rejected) + "/" +
                    std::to_string(header.count) + ")");
            }
            return true;
        }

        void PublishInvalid(std::uint32_t generation, std::uint32_t now)
        {
            std::lock_guard<std::mutex> lock(s_snapshotMutex);
            if (generation != s_generation.load())
                return;
            s_snapshot.markers.clear();
            std::memset(s_snapshot.counts, 0, sizeof(s_snapshot.counts));
            s_snapshot.captureTick = now;
            s_snapshot.valid = false;
            ++s_snapshot.sequence;
        }

        void PublishValid(std::uint32_t generation, std::uint32_t now, const std::uint32_t (&counts)[kCategoryCount])
        {
            std::lock_guard<std::mutex> lock(s_snapshotMutex);
            if (generation != s_generation.load())
                return;                                           // session was reset during the capture
            s_snapshot.markers.swap(s_building);
            std::memcpy(s_snapshot.counts, counts, sizeof(s_snapshot.counts));
            s_snapshot.captureTick = now;
            s_snapshot.valid = true;
            ++s_snapshot.sequence;
        }

        void LogDebugSummary(std::uint32_t now)
        {
            if (!s_debugLogging.load() || now - s_lastDebugTick < kDebugLogIntervalMs)
                return;
            s_lastDebugTick = now;
            Snapshot copy;
            {
                std::lock_guard<std::mutex> lock(s_snapshotMutex);
                copy = s_snapshot;
            }
            std::uint32_t visibility[4] = {};
            std::vector<std::uint32_t> keys;
            for (const MapMarker& marker : copy.markers)
            {
                ++visibility[marker.visibility & 3];
                if (std::find(keys.begin(), keys.end(), marker.key) == keys.end())
                    keys.push_back(marker.key);
            }
            char text[320];
            std::snprintf(text, sizeof(text),
                "[Minimap] world-map markers | valid=%d | seq=%llu | main=%u | custom=%u | death=%u | extra=%u"
                " | hint=%u | visible=%u | completed=%u | keys=%zu | captures=%u | failures=%u",
                copy.valid ? 1 : 0, static_cast<unsigned long long>(copy.sequence), copy.counts[0], copy.counts[1],
                copy.counts[2], copy.counts[3], visibility[Hint], visibility[Visible], visibility[Completed], keys.size(),
                s_captures.load(), s_failures.load());
            Emit(text);
        }

        // Body of the handler. Runs with s_captureBusy held; may allocate (vectors keep their capacity).
        void CaptureNow(void* ctx, std::uint32_t now)
        {
            const std::uint32_t generation = s_generation.load();
            s_captures.fetch_add(1);
            s_building.clear();

            std::string reason;
            std::uint64_t state = 0;
            const bool mainOk = ResolveUiState(ctx, state, reason) && ReadList(state, Category::Main, s_building, reason);
            if (!mainOk)
            {
                s_failures.fetch_add(1);
                PublishInvalid(generation, now);
                if (s_consecutiveFailures.fetch_add(1) + 1 >= kDisableAfterFailures)
                {
                    s_disabled.store(true);
                    if (!s_disableLogged.exchange(true))
                        Emit("[Minimap] world-map marker capture disabled: " + reason);
                }
                return;
            }
            s_consecutiveFailures.store(0);
            {
                std::lock_guard<std::mutex> lock(s_uiStateMutex);
                if (generation == s_generation.load())
                {
                    s_uiState = state;
                    s_uiStateTick = now;
                }
            }

            std::uint32_t counts[kCategoryCount] = {};
            counts[static_cast<int>(Category::Main)] = static_cast<std::uint32_t>(s_building.size());
            const Category secondary[] = { Category::Custom, Category::Death, Category::Extra };
            for (const Category category : secondary)
            {
                if (category == Category::Custom && !s_layout.customAvailable)
                    continue;
                const std::size_t before = s_building.size();
                std::string listReason;
                if (!ReadList(state, category, s_building, listReason))
                {
                    // A broken secondary list never hides the main markers.
                    s_building.resize(before);
                    const std::uint32_t bit = 1u << static_cast<int>(category);
                    if ((s_loggedListFailures.fetch_or(bit) & bit) == 0)
                    {
                        Emit(std::string("[Minimap] world-map ") + CategoryName(category) + " list skipped: " + listReason);
                    }
                    continue;
                }
                counts[static_cast<int>(category)] = static_cast<std::uint32_t>(s_building.size() - before);
            }
            PublishValid(generation, now, counts);
            LogDebugSummary(now);
        }

        void CaptureGuarded(void* ctx, std::uint32_t now)
        {
            // An exception (bad_alloc) must never unwind into game code.
            try
            {
                CaptureNow(ctx, now);
            }
            catch (...)
            {
                s_failures.fetch_add(1);
                s_building.clear();
            }
        }
    }

    // ---- pure ----

    std::uint32_t ListOffset(const Layout& layout, Category category)
    {
        switch (category)
        {
        case Category::Main: return layout.mainHeader;
        case Category::Custom: return layout.customAvailable ? layout.customHeader : 0;
        case Category::Death: return layout.deathHeader;
        case Category::Extra: return layout.extraHeader;
        }
        return 0;
    }

    const char* CategoryName(Category category)
    {
        switch (category)
        {
        case Category::Main: return "main";
        case Category::Custom: return "custom";
        case Category::Death: return "death";
        case Category::Extra: return "extra";
        }
        return "?";
    }

    std::string DescribeLayout(const Layout& layout)
    {
        char text[400];
        std::snprintf(text, sizeof(text),
            "clear=0x%llX | replicate=0x%llX | custom=0x%llX | iter_init=0x%llX | allocator=0x%llX"
            " | main=0x%X | custom_list=0x%X | death=0x%X | extra=0x%X | stride=0x%X | custom_available=%d",
            static_cast<unsigned long long>(layout.clearRva), static_cast<unsigned long long>(layout.replicateRva),
            static_cast<unsigned long long>(layout.customRva), static_cast<unsigned long long>(layout.iterInitRva),
            static_cast<unsigned long long>(layout.allocatorRva), layout.mainHeader, layout.customHeader,
            layout.deathHeader, layout.extraHeader, layout.stride, layout.customAvailable ? 1 : 0);
        return text;
    }

    bool DecodeLayout(const ImageView& image, Layout& layout, std::string& failure)
    {
        layout = Layout{};
        failure.clear();
        if (!image.Valid())
            return Fail(failure, "image unavailable");

        // 1. clear_map_markers_for_ui: iterInit(ctx, rec, 10h), three count stores into the UI state.
        const std::uint64_t clear = MinimapImage::FindNamedSystemFunctionRva(image, "clear_map_markers_for_ui");
        if (clear == 0)
            return Fail(failure, "clear_map_markers_for_ui not found");
        if (!MinimapImage::IsFunctionStartRva(image, clear))
            return Fail(failure, "clear_map_markers_for_ui " + Hex(clear) + " is not a function start");
        MinimapImage::BytePattern clearPattern;
        if (!MinimapImage::ParsePattern("48 83 EC 38 41 B8 10 00 00 00 48 8D 54 24 20 E8 ?? ?? ?? ?? 48 8B 44 24 28 33 C9 "
            "48 89 88 ?? ?? ?? ?? 48 89 88 ?? ?? ?? ?? 48 89 88 ?? ?? ?? ??", clearPattern) ||
            !MinimapImage::MatchPatternAt(image, clear, clearPattern))
            return Fail(failure, "clear_map_markers_for_ui code changed");
        const std::uint8_t* prologue = image.At(clear, kPrologueSize);
        if (prologue == nullptr)
            return Fail(failure, "clear prologue unreadable");
        std::memcpy(layout.clearPrologue, prologue, kPrologueSize);
        layout.clearRva = clear;

        // 2. iterInit must be the same function player_camera_transform initialises its iterator with.
        std::uint64_t iterInit = 0;
        if (!MinimapImage::DecodeRel32Call(image, clear + 0x0F, iterInit) || !MinimapImage::IsFunctionStartRva(image, iterInit))
            return Fail(failure, "clear iterator init call invalid");
        const std::uint64_t camera = MinimapImage::FindNamedSystemFunctionRva(image, "player_camera_transform");
        if (camera == 0)
            return Fail(failure, "player_camera_transform not found");
        std::uint64_t cameraCalls[8];
        const std::size_t cameraCallCount = MinimapImage::FindPatternRvas(image, camera, kCameraScanBytes, "E8 ?? ?? ?? ??", cameraCalls, 8);
        std::uint64_t cameraInit = 0;
        for (std::size_t i = 0; i < cameraCallCount && i < 8 && cameraInit == 0; ++i)
        {
            std::uint64_t target = 0;
            if (MinimapImage::DecodeRel32Call(image, cameraCalls[i], target) && MinimapImage::IsFunctionStartRva(image, target))
                cameraInit = target;
        }
        if (cameraInit == 0 || cameraInit != iterInit)
            return Fail(failure, "iterator init mismatch (clear " + Hex(iterInit) + ", camera " + Hex(cameraInit) + ")");
        layout.iterInitRva = iterInit;

        // 3. The stores zero the count field (+8), so header = disp - 8.
        std::uint32_t clearHeaders[3] = {};
        const std::uint64_t dispRvas[3] = { clear + 0x1E, clear + 0x25, clear + 0x2C };
        for (int i = 0; i < 3; ++i)
        {
            std::uint32_t disp = 0;
            if (!ReadImageU32(image, dispRvas[i], disp) || disp < 8 || !IsPlausibleStateOffset(disp - 8ull))
                return Fail(failure, "clear count displacement " + Hex(disp) + " implausible");
            clearHeaders[i] = disp - 8;
        }
        if (clearHeaders[0] == clearHeaders[1] || clearHeaders[0] == clearHeaders[2] || clearHeaders[1] == clearHeaders[2])
            return Fail(failure, "clear count displacements not distinct");

        // 4. replicate_map_markers_for_ui: entry writes and the list selection immediates.
        const std::uint64_t replicate = MinimapImage::FindNamedSystemFunctionRva(image, "replicate_map_markers_for_ui");
        if (replicate == 0)
            return Fail(failure, "replicate_map_markers_for_ui not found");
        if (!MinimapImage::IsFunctionStartRva(image, replicate))
            return Fail(failure, "replicate_map_markers_for_ui " + Hex(replicate) + " is not a function start");
        layout.replicateRva = replicate;

        std::uint64_t match[kMaxScanMatches];
        std::size_t count = FindInFunction(image, replicate, replicate, kReplicateScanBytes,
            "0F 10 07 0F 11 46 ?? F2 0F 10 4F 10 F2 0F 11 4E ??", match, kMaxScanMatches);
        if (count != 1)
            return Fail(failure, "replicate position write count " + std::to_string(count));
        std::uint8_t positionXY = 0, positionZ = 0;
        if (!image.ReadRva(match[0] + 6, positionXY) || !image.ReadRva(match[0] + 16, positionZ) || positionZ != positionXY + 0x10)
            return Fail(failure, "replicate position offsets inconsistent");
        layout.positionOffset = positionXY;

        count = FindInFunction(image, replicate, replicate, kReplicateScanBytes, "89 46 30", match, kMaxScanMatches);
        if (count != 1)
            return Fail(failure, "replicate key write count " + std::to_string(count));
        layout.keyOffset = 0x30;

        count = FindInFunction(image, replicate, replicate, kReplicateScanBytes, "88 4E 34", match, kMaxScanMatches);
        if (count != 1)
            return Fail(failure, "replicate visibility write count " + std::to_string(count));
        layout.visibilityOffset = 0x34;

        // `mov ecx,imm32` (no REX.B) selects death (followed by jmp) or main.
        count = FindInFunction(image, replicate, replicate, kReplicateScanBytes, "B9 ?? ?? ?? ??", match, kMaxScanMatches);
        if (count == SIZE_MAX)
            return Fail(failure, "replicate list select scan overflow");
        std::uint32_t mainHeader = 0, deathHeader = 0;
        std::size_t selectCount = 0;
        for (std::size_t i = 0; i < count && i < kMaxScanMatches; ++i)
        {
            std::uint8_t before = 0, after = 0;
            if (!image.ReadRva(match[i] - 1, before) || before == 0x41)
                continue;
            ++selectCount;
            std::uint32_t imm = 0;
            if (!ReadImageU32(image, match[i] + 1, imm) || !image.ReadRva(match[i] + 5, after))
                return Fail(failure, "replicate list select unreadable");
            if (after == 0xEB)
            {
                if (deathHeader != 0)
                    return Fail(failure, "replicate has two death list selects");
                deathHeader = imm;
            }
            else
            {
                if (mainHeader != 0)
                    return Fail(failure, "replicate has two main list selects");
                mainHeader = imm;
            }
        }
        if (selectCount != 2 || mainHeader == 0 || deathHeader == 0)
            return Fail(failure, "replicate list select count " + std::to_string(selectCount));

        count = FindInFunction(image, replicate, replicate, kReplicateScanBytes, "41 B9 ?? ?? ?? ??", match, kMaxScanMatches);
        if (count == 0 || count == SIZE_MAX)
            return Fail(failure, "replicate extra list select count " + std::to_string(count == SIZE_MAX ? 0 : count));
        std::uint32_t extraHeader = 0;
        for (std::size_t i = 0; i < count && i < kMaxScanMatches; ++i)
        {
            std::uint32_t imm = 0;
            if (!ReadImageU32(image, match[i] + 2, imm) || (extraHeader != 0 && imm != extraHeader))
                return Fail(failure, "replicate extra list selects disagree");
            extraHeader = imm;
        }

        count = FindInFunction(image, replicate, replicate, kReplicateScanBytes, "48 03 4D ?? E8", match, kMaxScanMatches);
        if (count != 1)
            return Fail(failure, "replicate allocator call count " + std::to_string(count));
        std::uint64_t allocator = 0;
        if (!MinimapImage::DecodeRel32Call(image, match[0] + 4, allocator) || !MinimapImage::IsFunctionStartRva(image, allocator))
            return Fail(failure, "replicate allocator call invalid");
        layout.allocatorRva = allocator;

        // 5. The lists replicate fills must be exactly the lists clear empties.
        const std::uint32_t replicateHeaders[3] = { mainHeader, deathHeader, extraHeader };
        for (const std::uint32_t header : replicateHeaders)
        {
            if (!IsPlausibleStateOffset(header))
                return Fail(failure, "replicate list offset " + Hex(header) + " implausible");
            if (std::find(std::begin(clearHeaders), std::end(clearHeaders), header) == std::end(clearHeaders))
                return Fail(failure, "replicate list " + Hex(header) + " is not cleared by clear_map_markers_for_ui");
        }
        if (mainHeader == deathHeader || mainHeader == extraHeader || deathHeader == extraHeader)
            return Fail(failure, "replicate list offsets not distinct");
        layout.mainHeader = mainHeader;
        layout.deathHeader = deathHeader;
        layout.extraHeader = extraHeader;

        // 6. Allocator: grow-if-full prologue, then entry = data + count * (5 << n).
        MinimapImage::BytePattern allocatorPattern;
        if (!MinimapImage::ParsePattern("40 53 48 83 EC 20 48 8B 51 08 48 8B D9 48 FF C2 48 3B 51 10", allocatorPattern) ||
            !MinimapImage::MatchPatternAt(image, allocator, allocatorPattern))
            return Fail(failure, "marker allocator code changed");
        std::uint32_t stride = 0;
        if (!DecodeFiveShiftStride(image, allocator, kAllocatorScanBytes, "48 8D 0C 80", "48 C1 E1", stride))
            return Fail(failure, "marker entry stride not found");
        if (stride < kMinStride || stride > kMaxStride || stride < kMinUsefulStride)
            return Fail(failure, "marker entry stride " + Hex(stride) + " implausible");
        layout.stride = stride;
        if (layout.positionOffset + 24 > stride || layout.keyOffset + 4 > stride || layout.visibilityOffset + 1 > stride ||
            layout.extentOffset + 8 > stride)
            return Fail(failure, "marker entry fields exceed stride");

        // 7. custom_map_markers_ui (optional): its own list, rebuilt on a version change.
        std::string notes;
        const std::uint64_t custom = MinimapImage::FindNamedSystemFunctionRva(image, "custom_map_markers_ui");
        std::string customFailure;
        if (custom == 0)
            customFailure = "custom_map_markers_ui not found";
        else
        {
            MinimapImage::BytePattern recordPattern;
            std::uint32_t customHeader = 0, customStride = 0;
            if (!MinimapImage::IsFunctionStartRva(image, custom))
                customFailure = "custom_map_markers_ui is not a function start";
            else if (!MinimapImage::ParsePattern("41 B8 18 00 00 00", recordPattern) || !MinimapImage::MatchPatternAt(image, custom + 8, recordPattern))
                customFailure = "custom_map_markers_ui record size changed";
            else if ((count = MinimapImage::FindPatternRvas(image, custom, kCustomScanBytes, "48 8D B7 ?? ?? ?? ??", match, kMaxScanMatches)) != 1)
                customFailure = "custom list lea count " + std::to_string(count);
            else if (!ReadImageU32(image, match[0] + 3, customHeader) || !IsPlausibleStateOffset(customHeader) ||
                customHeader == mainHeader || customHeader == deathHeader || customHeader == extraHeader)
                customFailure = "custom list offset " + Hex(customHeader) + " implausible";
            else if (!DecodeFiveShiftStride(image, custom, kCustomScanBytes, "4C 8D 04 80", "49 C1 E0", customStride) || customStride != stride)
                customFailure = "custom list stride " + Hex(customStride) + " differs";
            else
            {
                layout.customRva = custom;
                layout.customHeader = customHeader;
                layout.customAvailable = true;
            }
        }
        if (!layout.customAvailable)
            notes = "custom list unavailable: " + customFailure;

        // 8. Info: the lists are laid out back to back (header + 1024 inline entries).
        std::vector<std::uint32_t> headers = { mainHeader, deathHeader, extraHeader };
        if (layout.customAvailable)
            headers.push_back(layout.customHeader);
        std::sort(headers.begin(), headers.end());
        const std::uint64_t spacing = kInlineDataOffset + static_cast<std::uint64_t>(kInlineEntries) * stride;
        for (std::size_t i = 1; i < headers.size(); ++i)
        {
            if (headers[i] - headers[i - 1] != spacing)
            {
                notes += (notes.empty() ? "" : "; ") + std::string("list header spacing ") + Hex(headers[i] - headers[i - 1]) +
                    " != " + Hex(spacing);
                break;
            }
        }
        failure = notes;
        return true;
    }

    bool ValidateListHeader(const ListHeader& header, std::uint64_t headerAddress, std::string& failure)
    {
        if (header.capacity < 1 || header.capacity > kMaxEntriesPerList)
            return Fail(failure, "list capacity " + std::to_string(header.capacity) + " implausible");
        if (header.count > header.capacity)
            return Fail(failure, "list count " + std::to_string(header.count) + " exceeds capacity " + std::to_string(header.capacity));
        if (header.count > 0)
        {
            if (!MinimapImage::IsPlausibleUserPointer(header.data))
                return Fail(failure, "list data pointer implausible " + Hex(header.data));
            // Small lists live in the inline buffer; only a grown list may point elsewhere.
            if (header.data != headerAddress + kInlineDataOffset && header.capacity <= kInlineEntries)
                return Fail(failure, "list data " + Hex(header.data) + " is neither inline nor grown");
        }
        return true;
    }

    bool ParseEntry(const std::uint8_t* entry, const Layout& layout, Category category, MapMarker& out)
    {
        if (entry == nullptr || layout.stride == 0 || layout.positionOffset + 24 > layout.stride ||
            layout.keyOffset + 4 > layout.stride || layout.visibilityOffset + 1 > layout.stride ||
            layout.extentOffset + 8 > layout.stride || layout.markerIdOffset + 4 > layout.stride ||
            layout.entityOffset + 4 > layout.stride)
            return false;

        std::int64_t fixed[3] = {};
        std::memcpy(fixed, entry + layout.positionOffset, sizeof(fixed));
        const float x = MinimapCoords::FixedToWorld(fixed[0]);
        const float y = MinimapCoords::FixedToWorld(fixed[1]);
        const float z = MinimapCoords::FixedToWorld(fixed[2]);
        if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z) || x < kMinMapCoord || x > kMaxMapCoord ||
            z < kMinMapCoord || z > kMaxMapCoord || std::fabs(y) > kMaxAbsHeight)
            return false;

        const std::uint8_t visibility = entry[layout.visibilityOffset];
        if (visibility < Hint || visibility > Completed)
            return false;                                         // Hidden is never drawn

        MapMarker marker{};
        marker.x = x;
        marker.y = y;
        marker.z = z;
        marker.visibility = visibility;
        marker.category = category;
        std::memcpy(&marker.key, entry + layout.keyOffset, sizeof(marker.key));
        std::memcpy(&marker.entityId, entry + layout.entityOffset, sizeof(marker.entityId));
        std::memcpy(&marker.markerIdHash, entry + layout.markerIdOffset, sizeof(marker.markerIdHash));
        std::memcpy(&marker.extentA, entry + layout.extentOffset, sizeof(marker.extentA));
        std::memcpy(&marker.extentB, entry + layout.extentOffset + 4, sizeof(marker.extentB));
        // Extents are not validated by the game layout gates; keep NaN/garbage out of the renderer.
        if (!std::isfinite(marker.extentA) || marker.extentA < 0.0f || marker.extentA > MinimapCoords::kWorldSize)
            marker.extentA = 0.0f;
        if (!std::isfinite(marker.extentB) || marker.extentB < 0.0f || marker.extentB > MinimapCoords::kWorldSize)
            marker.extentB = 0.0f;
        out = marker;
        return true;
    }

    // ---- runtime ----

    void Initialize(MinimapImage::LogSink log, const Layout& layout, std::uint64_t exeBase)
    {
        s_initialized.store(false);
        s_log = log;
        if (exeBase == 0 || layout.iterInitRva == 0 || layout.stride == 0 || layout.mainHeader == 0)
        {
            Emit("[Minimap] world-map marker capture not initialised: layout incomplete");
            return;
        }
        // iterInit is called directly from the handler; it must be a real function start in process.
        if (!MinimapImage::IsFunctionStartInProcess(layout.iterInitRva))
        {
            Emit("[Minimap] world-map marker capture not initialised: iterator init " + Hex(layout.iterInitRva) +
                " is not a function start");
            return;
        }
        s_layout = layout;
        s_iterInit = reinterpret_cast<IterInitFn>(static_cast<std::uintptr_t>(exeBase + layout.iterInitRva));
        s_disabled.store(false);
        s_consecutiveFailures.store(0);
        s_initialized.store(true);
    }

    void SetCaptureEnabled(bool enabled)
    {
        s_captureEnabled.store(enabled);
    }

    void SetDebugLogging(bool enabled)
    {
        s_debugLogging.store(enabled);
    }

    void __fastcall ClearEntryHandler(void* ctx, void*, void*, void*)
    {
        if (!s_initialized.load(std::memory_order_acquire) || !s_captureEnabled.load(std::memory_order_relaxed) ||
            s_disabled.load(std::memory_order_relaxed) || ctx == nullptr)
            return;
        const std::uint32_t now = GetTickCount();
        std::uint32_t last = s_lastCaptureTick.load(std::memory_order_relaxed);
        // Unsigned subtraction is wrap-safe. Concurrent ECS workers lose the exchange and leave.
        if (now - last < kCaptureIntervalMs ||
            !s_lastCaptureTick.compare_exchange_strong(last, now, std::memory_order_relaxed))
            return;
        if (s_captureBusy.test_and_set(std::memory_order_acquire))
            return;                                               // a slow capture is still running
        CaptureGuarded(ctx, now);
        s_captureBusy.clear(std::memory_order_release);
    }

    bool CopySnapshot(Snapshot& out, std::uint32_t nowMs, std::uint32_t maxAgeMs)
    {
        std::lock_guard<std::mutex> lock(s_snapshotMutex);
        // Signed age: a game thread may publish a tick slightly newer than the caller's nowMs.
        const std::int32_t age = static_cast<std::int32_t>(nowMs - s_snapshot.captureTick);
        if (!s_snapshot.valid || age > static_cast<std::int32_t>(maxAgeMs))
        {
            out.markers.clear();
            std::memset(out.counts, 0, sizeof(out.counts));
            out.captureTick = s_snapshot.captureTick;
            out.sequence = s_snapshot.sequence;
            out.valid = false;
            return false;
        }
        out.markers.assign(s_snapshot.markers.begin(), s_snapshot.markers.end());
        std::memcpy(out.counts, s_snapshot.counts, sizeof(out.counts));
        out.captureTick = s_snapshot.captureTick;
        out.sequence = s_snapshot.sequence;
        out.valid = true;
        return true;
    }

    bool IsAvailable()
    {
        return s_initialized.load() && s_captureEnabled.load() && !s_disabled.load();
    }

    void ResetSession()
    {
        {
            std::lock_guard<std::mutex> lock(s_uiStateMutex);
            s_uiState = 0;
            s_uiStateTick = 0;
            s_generation.fetch_add(1);
        }
        {
            std::lock_guard<std::mutex> lock(s_snapshotMutex);
            s_snapshot.markers.clear();
            std::memset(s_snapshot.counts, 0, sizeof(s_snapshot.counts));
            s_snapshot.captureTick = 0;
            s_snapshot.valid = false;
            ++s_snapshot.sequence;
        }
        // A new world gets a fresh failure budget and its own once-per-session log lines.
        s_consecutiveFailures.store(0);
        s_loggedListFailures.store(0);
        s_disableLogged.store(false);
        s_disabled.store(false);
    }

    bool GetUiState(std::uint64_t& state, std::uint32_t& generation, std::uint32_t nowMs, std::uint32_t maxAgeMs)
    {
        state = 0;
        std::uint64_t value = 0;
        std::uint32_t tick = 0;
        {
            // Generation and state are read as one pair, so a state is never paired with a later generation.
            std::lock_guard<std::mutex> lock(s_uiStateMutex);
            generation = s_generation.load();
            value = s_uiState;
            tick = s_uiStateTick;
        }
        if (s_disabled.load())
            return false;
        // Signed age, as in CopySnapshot: a game thread may publish a tick slightly newer than nowMs.
        const std::int32_t age = static_cast<std::int32_t>(nowMs - tick);
        if (value == 0 || age > static_cast<std::int32_t>(maxAgeMs))
            return false;
        state = value;
        return true;
    }

    Status GetStatus()
    {
        Status status{};
        status.enabled = s_captureEnabled.load();
        status.disabled = s_disabled.load();
        status.captures = s_captures.load();
        status.failures = s_failures.load();
        std::lock_guard<std::mutex> lock(s_snapshotMutex);
        status.sequence = s_snapshot.sequence;
        std::memcpy(status.counts, s_snapshot.counts, sizeof(status.counts));
        return status;
    }
}
