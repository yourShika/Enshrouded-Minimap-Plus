#include "pch.h"
#include "live_waypoint.h"
#include "live_map_markers.h"
#include "map_coords.h"

#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <mutex>

namespace MinimapWaypoint
{
    namespace
    {
        using MinimapImage::ImageView;

        constexpr std::size_t kMaxScanMatches = 64;
        constexpr std::uint32_t kMinStateOffset = 0x1000;
        constexpr std::uint32_t kMaxStateOffset = 0x1000000;
        constexpr std::uint32_t kMinStride = 0x80;
        constexpr std::uint32_t kMaxStride = 0x2000;
        constexpr std::uint8_t kExpectedStateMinusRecord = 0x10;   // state = record[1], as in the marker capture
        constexpr float kMinPlayerCoord = -64.0f;
        constexpr float kMaxPlayerCoord = MinimapCoords::kWorldSize + 64.0f;
        constexpr float kMaxWaypointCoord = MinimapCoords::kWorldSize;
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

        // Matches of pattern in [startRva, +length) that belong to function `root`. SIZE_MAX = too many.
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

        std::string CountText(std::size_t count)
        {
            return count == SIZE_MAX ? std::string("overflow") : std::to_string(count);
        }

        bool LayoutUsable(const Layout& layout)
        {
            return layout.arrayOffset != 0 && layout.stride != 0 && layout.stride <= kMaxStride && layout.flagOffset < layout.stride &&
                layout.positionOffset + 24 <= layout.flagOffset && layout.playerPosOffset + 12 <= layout.flagOffset + 1 &&
                layout.entityOffset + 4 <= layout.flagOffset + 1;
        }

        bool InRange(float value, float low, float high)
        {
            return std::isfinite(value) && value >= low && value <= high;
        }

        enum class ReadResult { Ok, Empty, Failed };

        ReadResult ReadPlayersImpl(ReadFn read, void* user, std::uint64_t state, const Layout& layout, std::uint64_t exeBase,
            std::uint64_t exeSize, std::vector<PlayerEntry>& out, std::string& reason)
        {
            out.clear();
            if (read == nullptr || !LayoutUsable(layout))
            {
                reason = "waypoint layout unusable";
                return ReadResult::Failed;
            }
            if (!MinimapImage::IsPlausibleUserPointer(state))
            {
                reason = "ui state implausible " + Hex(state);
                return ReadResult::Failed;
            }
            const std::uint64_t headerAddress = state + layout.arrayOffset;
            ArrayHeader header{};
            if (!read(headerAddress, &header, sizeof(header), user))
            {
                reason = "player array header unreadable";
                return ReadResult::Failed;
            }
            if (header.capacity > kMaxCapacity || header.count > header.capacity)
            {
                reason = "player array count " + std::to_string(header.count) + " / capacity " +
                    std::to_string(header.capacity) + " implausible";
                return ReadResult::Failed;
            }
            if (exeSize == 0 || header.grow < exeBase || header.grow - exeBase >= exeSize)
            {
                reason = "player array grow function " + Hex(header.grow) + " outside the exe";
                return ReadResult::Failed;
            }
            if (header.count == 0)
            {
                reason = "no player entries";
                return ReadResult::Empty;                          // loading screens; never counts as a failure
            }
            if (header.count > kMaxPlayers)
            {
                reason = "player array count " + std::to_string(header.count) + " > 16";
                return ReadResult::Failed;
            }
            if (!MinimapImage::IsPlausibleUserPointer(header.data))
            {
                reason = "player array data " + Hex(header.data) + " implausible";
                return ReadResult::Failed;
            }

            std::uint8_t bytes[kMaxStride];
            const std::size_t length = static_cast<std::size_t>(layout.flagOffset) + 1;
            for (std::uint64_t i = 0; i < header.count; ++i)
            {
                if (!read(header.data + i * layout.stride, bytes, length, user))
                {
                    reason = "player entry " + std::to_string(i) + " unreadable";
                    return ReadResult::Failed;
                }
                PlayerEntry entry;
                if (!ParsePlayerEntry(bytes, layout, entry))
                {
                    reason = "player entry " + std::to_string(i) + " implausible";
                    return ReadResult::Failed;
                }
                out.push_back(entry);
            }

            ArrayHeader again{};
            if (!read(headerAddress, &again, sizeof(again), user) || again.data != header.data || again.count != header.count)
            {
                reason = "player array changed during the read";
                out.clear();
                return ReadResult::Failed;
            }
            return ReadResult::Ok;
        }

        // ---- runtime state ----

        MinimapImage::LogSink s_log = nullptr;
        Layout s_layout{};
        std::uint64_t s_exeBase = 0;
        std::uint64_t s_exeSize = 0;
        std::atomic<bool> s_initialized{ false };
        std::atomic<bool> s_enabled{ false };
        std::atomic<bool> s_disabled{ false };
        std::atomic<bool> s_debugLogging{ false };
        std::atomic<std::uint32_t> s_lastTick{ 0 };
        std::atomic_flag s_tickBusy = ATOMIC_FLAG_INIT;
        std::atomic<std::uint32_t> s_epoch{ 0 };                  // ResetSession bumps; in-flight results are dropped
        std::atomic<std::uint32_t> s_reads{ 0 };
        std::atomic<std::uint32_t> s_bad{ 0 };
        std::atomic<std::uint32_t> s_failures{ 0 };
        std::atomic<bool> s_noStateLogged{ false };
        std::atomic<bool> s_disableLogged{ false };
        std::atomic<bool> s_ambiguousLogged{ false };

        // Tick-only state (s_tickBusy held). ResetSession raises s_resetPending instead of touching it.
        std::atomic<bool> s_resetPending{ false };
        std::vector<PlayerEntry> s_entries;
        std::uint32_t s_consecutiveFailures = 0;
        std::uint32_t s_consecutiveAmbiguous = 0;
        bool s_noState = false;
        std::uint32_t s_noStateSince = 0;
        bool s_haveGeneration = false;
        std::uint32_t s_generation = 0;
        std::uint32_t s_lastDebugTick = 0;

        std::mutex s_mutex;                                       // guards s_filter and s_last*
        Filter s_filter;
        std::uint32_t s_lastEntries = 0;
        int s_lastLocal = -1;
        bool s_lastSet = false;
        float s_lastX = 0.0f, s_lastZ = 0.0f;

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

        bool PublishedValid(const Filter& filter, std::uint32_t now)
        {
            const std::int32_t age = static_cast<std::int32_t>(now - filter.publishTick);
            return filter.active && age <= static_cast<std::int32_t>(kWaypointMaxAgeMs);
        }

        void ResetTickState()
        {
            s_consecutiveFailures = 0;
            s_consecutiveAmbiguous = 0;
            s_noState = false;
            s_noStateSince = 0;
            s_haveGeneration = false;
        }

        void Step(std::uint32_t epoch, bool readOk, const PlayerEntry* entry, std::uint32_t entries, int local, std::uint32_t now)
        {
            std::lock_guard<std::mutex> lock(s_mutex);
            if (epoch != s_epoch.load())
                return;                                           // session reset during the read
            if (readOk && entry != nullptr)
                FilterStep(s_filter, true, entry->set, entry->x, entry->y, entry->z, now);
            else
                FilterStep(s_filter, false, false, 0.0f, 0.0f, 0.0f, now);
            s_lastEntries = entries;
            s_lastLocal = local;
            s_lastSet = entry != nullptr && entry->set;
            if (entry != nullptr && entry->set)
            {
                s_lastX = entry->x;
                s_lastZ = entry->z;
            }
        }

        void ClearFilter()
        {
            std::lock_guard<std::mutex> lock(s_mutex);
            s_filter = Filter{};
            s_lastEntries = 0;
            s_lastLocal = -1;
            s_lastSet = false;
        }

        void LogDebugSummary(std::uint32_t now)
        {
            if (!s_debugLogging.load() || now - s_lastDebugTick < kDebugLogIntervalMs)
                return;
            s_lastDebugTick = now;
            bool valid = false, set = false;
            std::uint32_t entries = 0;
            int local = -1;
            float x = 0.0f, z = 0.0f;
            {
                std::lock_guard<std::mutex> lock(s_mutex);
                valid = PublishedValid(s_filter, now);
                set = s_lastSet;
                entries = s_lastEntries;
                local = s_lastLocal;
                x = valid ? s_filter.x : s_lastX;
                z = valid ? s_filter.z : s_lastZ;
            }
            char text[256];
            std::snprintf(text, sizeof(text),
                "[Minimap] waypoint | valid=%d | entries=%u | local=%d | set=%d | pos=(%.1f, %.1f) | reads=%u | bad=%u",
                valid ? 1 : 0, entries, local, set ? 1 : 0, x, z, s_reads.load(), s_bad.load());
            Emit(text);
        }

        void TickNow(std::uint32_t now, float camX, float camZ, bool camValid)
        {
            if (s_resetPending.exchange(false))
                ResetTickState();
            const std::uint32_t epoch = s_epoch.load();

            std::uint64_t state = 0;
            std::uint32_t generation = 0;
            if (!MinimapMarkers::GetUiState(state, generation, now))
            {
                // No validated capture: nothing new to read. CopyWaypoint expires on its own after 2 s.
                if (!s_noState)
                {
                    s_noState = true;
                    s_noStateSince = now;
                }
                else if (now - s_noStateSince > kNoStateLogAfterMs && !s_noStateLogged.exchange(true))
                    Emit("[Minimap] waypoint feed disabled: no ui state (marker capture inactive)");
                LogDebugSummary(now);
                return;
            }
            s_noState = false;
            if (!s_haveGeneration || generation != s_generation)
            {
                s_haveGeneration = true;
                s_generation = generation;
                ClearFilter();
            }

            std::string reason;
            const ReadResult result = ReadPlayersImpl(InProcessRead, nullptr, state, s_layout, s_exeBase, s_exeSize, s_entries, reason);
            s_reads.fetch_add(1);
            if (result != ReadResult::Ok)
            {
                if (result == ReadResult::Failed)
                {
                    s_bad.fetch_add(1);
                    s_failures.fetch_add(1);
                    if (++s_consecutiveFailures >= kDisableAfterFailures)
                    {
                        s_disabled.store(true);
                        ClearFilter();
                        if (!s_disableLogged.exchange(true))
                            Emit("[Minimap] waypoint feed disabled: " + reason);
                        return;
                    }
                }
                Step(epoch, false, nullptr, 0, -1, now);
                LogDebugSummary(now);
                return;
            }
            s_consecutiveFailures = 0;

            const std::uint32_t count = static_cast<std::uint32_t>(s_entries.size());
            const int local = SelectLocalEntry(s_entries.data(), count, camX, camZ, camValid);
            if (local < 0)
            {
                s_bad.fetch_add(1);
                if (++s_consecutiveAmbiguous >= kAmbiguousLogAfterReads && !s_ambiguousLogged.exchange(true))
                {
                    char text[160];
                    std::snprintf(text, sizeof(text),
                        "[Minimap] waypoint feed ambiguous: %u player entries, none at the camera; not drawn", count);
                    Emit(text);
                }
                Step(epoch, false, nullptr, count, -1, now);
            }
            else
            {
                s_consecutiveAmbiguous = 0;
                Step(epoch, true, &s_entries[static_cast<std::size_t>(local)], count, local, now);
            }
            LogDebugSummary(now);
        }
    }

    // ---- pure ----

    std::string DescribeLayout(const Layout& layout)
    {
        char text[200];
        std::snprintf(text, sizeof(text), "system=0x%llX | array=0x%X | stride=0x%X | pos=0x%X | flag=0x%X",
            static_cast<unsigned long long>(layout.systemRva), layout.arrayOffset, layout.stride, layout.positionOffset,
            layout.flagOffset);
        return text;
    }

    bool DecodeLayout(const ImageView& image, std::uint64_t expectedIterInitRva, Layout& layout, std::string& failure)
    {
        layout = Layout{};
        failure.clear();
        if (!image.Valid())
            return Fail(failure, "image unavailable");
        if (expectedIterInitRva == 0)
            return Fail(failure, "marker iterator init unknown");

        // W1: the named system, a primary function start.
        const std::uint64_t sys = MinimapImage::FindNamedSystemFunctionRva(image, "player_waypoints_ui");
        if (sys == 0)
            return Fail(failure, "player_waypoints_ui not found");
        if (!MinimapImage::IsFunctionStartRva(image, sys))
            return Fail(failure, "player_waypoints_ui " + Hex(sys) + " is not a function start");

        // W2: iterInit(ctx, rec, size) is the marker capture's iterator init, and state = record[1].
        MinimapImage::BytePattern entryPattern;
        if (!MinimapImage::ParsePattern("41 B8 ?? 00 00 00 48 8D 54 24 ?? 4C 8B F1 E8 ?? ?? ?? ?? 4C 8B 6C 24 ??", entryPattern) ||
            !MinimapImage::MatchPatternAt(image, sys + 0x16, entryPattern))
            return Fail(failure, "player_waypoints_ui entry code changed");
        std::uint64_t iterInit = 0;
        if (!MinimapImage::DecodeRel32Call(image, sys + 0x24, iterInit) || iterInit != expectedIterInitRva)
            return Fail(failure, "player_waypoints_ui iterator init " + Hex(iterInit) + " != " + Hex(expectedIterInitRva));
        std::uint8_t recordDisp = 0, stateDisp = 0;
        if (!image.ReadRva(sys + 0x20, recordDisp) || !image.ReadRva(sys + 0x2D, stateDisp) ||
            static_cast<std::uint8_t>(stateDisp - recordDisp) != kExpectedStateMinusRecord)
            return Fail(failure, "player_waypoints_ui state slot " + Hex(stateDisp) + " - record " + Hex(recordDisp) + " != 0x10");

        // W3: array header offset from the loop's load and both count compares.
        std::uint64_t match[kMaxScanMatches];
        std::size_t count = FindInFunction(image, sys, sys, kSystemScanBytes, "49 8B 9D ?? ?? ?? ??", match, kMaxScanMatches);
        if (count != 1)
            return Fail(failure, "player array load count " + CountText(count));
        std::uint32_t arrayOffset = 0;
        if (!image.ReadRva(match[0] + 3, arrayOffset) || (arrayOffset % 8) != 0 || arrayOffset < kMinStateOffset ||
            arrayOffset > kMaxStateOffset)
            return Fail(failure, "player array offset " + Hex(arrayOffset) + " implausible");
        const char* comparePatterns[2] = { "49 39 AD ?? ?? ?? ??", "49 3B AD ?? ?? ?? ??" };
        for (const char* pattern : comparePatterns)
        {
            count = FindInFunction(image, sys, sys, kSystemScanBytes, pattern, match, kMaxScanMatches);
            std::uint32_t disp = 0;
            if (count != 1 || !image.ReadRva(match[0] + 3, disp) || disp != arrayOffset + 8)
                return Fail(failure, std::string("player array count compare (") + pattern + ") count " + CountText(count) +
                    " disp " + Hex(disp));
        }

        // W4: entry stride from the loop increment.
        count = FindInFunction(image, sys, sys, kSystemScanBytes, "48 81 C6 ?? ?? ?? ??", match, kMaxScanMatches);
        std::uint32_t stride = 0;
        if (count != 1 || !image.ReadRva(match[0] + 3, stride))
            return Fail(failure, "player entry stride count " + CountText(count));
        if (stride < kMinStride || stride > kMaxStride || (stride % 8) != 0)
            return Fail(failure, "player entry stride " + Hex(stride) + " implausible");

        // W5: set flag tests, the waypoint copy and the flag store.
        count = FindInFunction(image, sys, sys, kSystemScanBytes, "80 7C 31 ?? 00", match, kMaxScanMatches);
        if (count != 2)
            return Fail(failure, "waypoint flag test count " + CountText(count));
        std::uint8_t flagA = 0, flagB = 0;
        if (!image.ReadRva(match[0] + 3, flagA) || !image.ReadRva(match[1] + 3, flagB) || flagA != flagB)
            return Fail(failure, "waypoint flag tests disagree");
        const std::uint64_t firstTest = match[0];
        MinimapImage::BytePattern copyPattern;
        if (!MinimapImage::ParsePattern("80 7C 31 ?? 00 74 ?? 0F 10 4A 08 F2 0F 10 42 18 0F 11 4C 31 ?? F2 0F 11 44 31 ??", copyPattern) ||
            !MinimapImage::MatchPatternAt(image, firstTest, copyPattern))
            return Fail(failure, "waypoint copy code changed");
        std::uint8_t positionOffset = 0, positionZ = 0;
        if (!image.ReadRva(firstTest + 20, positionOffset) || !image.ReadRva(firstTest + 26, positionZ) ||
            positionZ != positionOffset + 0x10)
            return Fail(failure, "waypoint position offsets inconsistent");
        count = FindInFunction(image, sys, sys, kSystemScanBytes, "C6 44 31 ?? 01", match, kMaxScanMatches);
        std::uint8_t flagStore = 0;
        if (count != 1 || !image.ReadRva(match[0] + 3, flagStore) || flagStore != flagA)
            return Fail(failure, "waypoint flag store count " + CountText(count));
        if (static_cast<std::uint32_t>(positionOffset) + 0x18 > flagA || flagA >= stride)
            return Fail(failure, "waypoint entry fields exceed stride");

        layout.systemRva = sys;
        layout.iterInitRva = iterInit;
        layout.arrayOffset = arrayOffset;
        layout.stride = stride;
        layout.positionOffset = positionOffset;
        layout.flagOffset = flagA;
        layout.entityOffset = 0;
        layout.playerPosOffset = 0x10;
        if (!LayoutUsable(layout))
        {
            layout = Layout{};
            return Fail(failure, "waypoint entry layout inconsistent");
        }
        return true;
    }

    bool ParsePlayerEntry(const std::uint8_t* bytes, const Layout& layout, PlayerEntry& out)
    {
        if (bytes == nullptr || !LayoutUsable(layout))
            return false;
        PlayerEntry entry;
        std::memcpy(&entry.entityId, bytes + layout.entityOffset, sizeof(entry.entityId));
        if (entry.entityId == 0)
            return false;
        float player[3] = {};
        std::memcpy(player, bytes + layout.playerPosOffset, sizeof(player));
        if (!InRange(player[0], kMinPlayerCoord, kMaxPlayerCoord) || !InRange(player[1], -kMaxAbsHeight, kMaxAbsHeight) ||
            !InRange(player[2], kMinPlayerCoord, kMaxPlayerCoord))
            return false;
        entry.playerX = player[0];
        entry.playerY = player[1];
        entry.playerZ = player[2];

        const std::uint8_t flag = bytes[layout.flagOffset];
        if (flag > 1)
            return false;
        entry.set = flag == 1;
        if (entry.set)
        {
            std::int64_t fixed[3] = {};
            std::memcpy(fixed, bytes + layout.positionOffset, sizeof(fixed));
            const float x = MinimapCoords::FixedToWorld(fixed[0]);
            const float y = MinimapCoords::FixedToWorld(fixed[1]);
            const float z = MinimapCoords::FixedToWorld(fixed[2]);
            if (!InRange(x, 0.0f, kMaxWaypointCoord) || !InRange(z, 0.0f, kMaxWaypointCoord) ||
                !InRange(y, -kMaxAbsHeight, kMaxAbsHeight) || (x < 1.0f && z < 1.0f))
                return false;
            entry.x = x;
            entry.y = y;
            entry.z = z;
        }
        out = entry;
        return true;
    }

    bool ReadPlayers(ReadFn read, void* user, std::uint64_t state, const Layout& layout, std::uint64_t exeBase,
        std::uint64_t exeSize, std::vector<PlayerEntry>& out, std::string& reason)
    {
        return ReadPlayersImpl(read, user, state, layout, exeBase, exeSize, out, reason) == ReadResult::Ok;
    }

    int SelectLocalEntry(const PlayerEntry* entries, std::uint32_t n, float camX, float camZ, bool camValid)
    {
        if (entries == nullptr || n == 0)
            return -1;
        if (n == 1)
            return 0;
        if (!camValid || !std::isfinite(camX) || !std::isfinite(camZ))
            return -1;
        int found = -1;
        for (std::uint32_t i = 0; i < n; ++i)
        {
            const float dx = entries[i].playerX - camX;
            const float dz = entries[i].playerZ - camZ;
            if (dx * dx + dz * dz > kLocalMatchDistance * kLocalMatchDistance)
                continue;
            if (found >= 0)
                return -1;                                        // two players at the camera
            found = static_cast<int>(i);
        }
        return found;
    }

    void FilterStep(Filter& filter, bool readOk, bool set, float x, float y, float z, std::uint32_t now)
    {
        const bool good = readOk && set && std::isfinite(x) && std::isfinite(y) && std::isfinite(z) && !(x < 1.0f && z < 1.0f);
        if (good)
        {
            filter.badReads = 0;
            filter.lastGoodTick = now;
            const float dx = x - filter.cx;
            const float dz = z - filter.cz;
            if (filter.hasCandidate && dx * dx + dz * dz <= kAgreeDistance * kAgreeDistance)
            {
                filter.active = true;                             // two consecutive reads agree
                filter.x = x;
                filter.y = y;
                filter.z = z;
                filter.publishTick = now;
            }
            filter.hasCandidate = true;
            filter.cx = x;
            filter.cy = y;
            filter.cz = z;
            return;
        }
        filter.hasCandidate = false;                              // agreement needs consecutive reads
        if (filter.badReads < 0xFFFFFFFFu)
            ++filter.badReads;
        const std::int32_t sinceGood = static_cast<std::int32_t>(now - filter.lastGoodTick);
        if (filter.active && filter.badReads >= kClearAfterBadReads && sinceGood >= static_cast<std::int32_t>(kClearAfterMs))
            filter.active = false;
    }

    // ---- runtime ----

    void Initialize(MinimapImage::LogSink log, const Layout& layout, std::uint64_t exeBase, std::uint64_t exeSize)
    {
        s_initialized.store(false);
        s_log = log;
        if (!LayoutUsable(layout) || exeBase == 0 || exeSize == 0)
        {
            Emit("[Minimap] waypoint feed not initialised: layout incomplete");
            return;
        }
        s_layout = layout;
        s_exeBase = exeBase;
        s_exeSize = exeSize;
        s_disabled.store(false);
        s_resetPending.store(true);
        s_initialized.store(true, std::memory_order_release);
    }

    void SetEnabled(bool enabled)
    {
        s_enabled.store(enabled);
    }

    void SetDebugLogging(bool enabled)
    {
        s_debugLogging.store(enabled);
    }

    void ResetSession()
    {
        s_epoch.fetch_add(1);
        ClearFilter();
        s_resetPending.store(true);
        s_noStateLogged.store(false);
        s_disableLogged.store(false);
        s_ambiguousLogged.store(false);
        s_disabled.store(false);
    }

    void Tick(std::uint32_t nowMs, float camX, float camZ, bool camValid)
    {
        if (!s_initialized.load(std::memory_order_acquire) || !s_enabled.load(std::memory_order_relaxed) ||
            s_disabled.load(std::memory_order_relaxed))
            return;
        std::uint32_t last = s_lastTick.load(std::memory_order_relaxed);
        if (nowMs - last < kTickIntervalMs || !s_lastTick.compare_exchange_strong(last, nowMs, std::memory_order_relaxed))
            return;
        if (s_tickBusy.test_and_set(std::memory_order_acquire))
            return;
        try
        {
            TickNow(nowMs, camX, camZ, camValid);
        }
        catch (...)
        {
            s_failures.fetch_add(1);                              // bad_alloc must not reach the present hook
        }
        s_tickBusy.clear(std::memory_order_release);
    }

    bool CopyWaypoint(Waypoint& out, std::uint32_t nowMs)
    {
        out = Waypoint{};
        if (!IsReady())
            return false;
        std::lock_guard<std::mutex> lock(s_mutex);
        if (!PublishedValid(s_filter, nowMs))
            return false;
        out.x = s_filter.x;
        out.y = s_filter.y;
        out.z = s_filter.z;
        out.valid = true;
        return true;
    }

    bool IsReady()
    {
        return s_initialized.load() && s_enabled.load() && !s_disabled.load();
    }

    Status GetStatus()
    {
        Status status;
        status.initialized = s_initialized.load();
        status.enabled = s_enabled.load();
        status.disabled = s_disabled.load();
        status.reads = s_reads.load();
        status.bad = s_bad.load();
        status.failures = s_failures.load();
        std::lock_guard<std::mutex> lock(s_mutex);
        status.active = s_filter.active;
        status.entries = s_lastEntries;
        status.local = s_lastLocal;
        status.set = s_lastSet;
        status.x = s_filter.x;
        status.z = s_filter.z;
        return status;
    }
}
