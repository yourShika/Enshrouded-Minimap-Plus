#include "pch.h"
#include "live_altars.h"
#include "live_map_markers.h"
#include "map_coords.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <mutex>

namespace MinimapAltars
{
    namespace
    {
        using MinimapImage::ImageView;

        constexpr std::size_t kMaxScanMatches = 64;
        constexpr std::uint32_t kMinStateOffset = 0x1000;
        constexpr std::uint32_t kMaxStateOffset = 0x1000000;
        constexpr std::uint32_t kMinBaseStride = 0x100;
        constexpr std::uint32_t kMaxBaseStride = 0x4000;
        constexpr std::uint32_t kMaxElementStride = 0x100;
        constexpr float kMaxMapCoord = MinimapCoords::kWorldSize;
        constexpr float kMaxAbsHeight = 4096.0f;
        constexpr float kMaxFallbackEdge = 400.0f;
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

        std::string CountText(std::size_t count)
        {
            return count == SIZE_MAX ? std::string("overflow") : std::to_string(count);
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

        // "<prefix> <value as 4 little-endian bytes>"
        std::string PatternWithU32(const char* prefix, std::uint32_t value)
        {
            char text[64];
            std::snprintf(text, sizeof(text), "%s %02X %02X %02X %02X", prefix, value & 0xFF, (value >> 8) & 0xFF,
                (value >> 16) & 0xFF, (value >> 24) & 0xFF);
            return text;
        }

        bool LayoutUsable(const Layout& layout)
        {
            return layout.listOffset != 0 && layout.baseStride >= kMinBaseStride && layout.baseStride <= kMaxBaseStride &&
                layout.subData + sizeof(ListHeader) <= layout.baseStride && layout.subCount == layout.subData + 8 &&
                layout.subCap == layout.subData + 0x10 && layout.elementStride != 0 && layout.elementStride <= kMaxElementStride &&
                layout.idOffset + 4 <= layout.elementStride && layout.levelOffset + 4 <= layout.elementStride &&
                layout.positionOffset + 24 <= layout.elementStride;
        }

        bool InRange(float value, float low, float high)
        {
            return std::isfinite(value) && value >= low && value <= high;
        }

        float DistanceSquared(float ax, float az, float bx, float bz)
        {
            const float dx = ax - bx;
            const float dz = az - bz;
            return dx * dx + dz * dz;
        }

        bool HasZoneNear(const std::vector<Zone>& zones, float x, float z)
        {
            for (const Zone& zone : zones)
            {
                if (DistanceSquared(zone.x, zone.z, x, z) <= kJoinDistance * kJoinDistance)
                    return true;
            }
            return false;
        }

        enum class ZoneOrigin : std::uint8_t { Element, Carried, Fallback };

        // One zone per altar marker: nearest element within kJoinDistance; otherwise a carried zone
        // (previous good result for the same altar, runtime only); otherwise the fallback edge.
        void BuildZonesWith(const std::vector<BaseElement>& elements, const MarkerPos* altars, std::uint32_t n, float fallbackEdge,
            const std::vector<Zone>* carry, std::vector<Zone>& out, std::vector<ZoneOrigin>* origins)
        {
            out.clear();
            if (origins != nullptr)
                origins->clear();
            if (altars == nullptr)
                return;
            const float limit = kJoinDistance * kJoinDistance;
            for (std::uint32_t i = 0; i < n && out.size() < kMaxZones; ++i)
            {
                const MarkerPos& altar = altars[i];
                if (!std::isfinite(altar.x) || !std::isfinite(altar.z))
                    continue;
                const BaseElement* best = nullptr;
                float bestDistance = limit;
                for (const BaseElement& element : elements)
                {
                    const float distance = DistanceSquared(element.x, element.z, altar.x, altar.z);
                    if (distance <= bestDistance && EdgeForLevel(element.level) > 0.0f)
                    {
                        bestDistance = distance;
                        best = &element;
                    }
                }

                Zone zone;
                ZoneOrigin origin = ZoneOrigin::Element;
                if (best != nullptr)
                {
                    zone.x = best->x;
                    zone.y = best->y;
                    zone.z = best->z;
                    zone.half = EdgeForLevel(best->level) * 0.5f;
                    zone.level = best->level;
                    zone.id = best->id;
                }
                else
                {
                    const Zone* carried = nullptr;
                    if (carry != nullptr)
                    {
                        float carriedDistance = limit;
                        for (const Zone& candidate : *carry)
                        {
                            const float distance = DistanceSquared(candidate.x, candidate.z, altar.x, altar.z);
                            if (!candidate.fallback && distance <= carriedDistance)
                            {
                                carriedDistance = distance;
                                carried = &candidate;
                            }
                        }
                    }
                    if (carried != nullptr)
                    {
                        zone = *carried;
                        origin = ZoneOrigin::Carried;
                    }
                    else if (fallbackEdge > 0.0f)
                    {
                        zone.x = altar.x;
                        zone.z = altar.z;
                        zone.half = fallbackEdge * 0.5f;
                        zone.level = 0;
                        zone.id = 0;
                        zone.fallback = true;
                        origin = ZoneOrigin::Fallback;
                    }
                    else
                        continue;
                }
                if (HasZoneNear(out, zone.x, zone.z))
                    continue;                                     // duplicate marker for the same altar
                out.push_back(zone);
                if (origins != nullptr)
                    origins->push_back(origin);
            }
        }

        // ---- runtime state ----

        MinimapImage::LogSink s_log = nullptr;
        Layout s_layout{};
        std::atomic<bool> s_initialized{ false };
        std::atomic<bool> s_enabled{ false };
        std::atomic<bool> s_disabled{ false };
        std::atomic<bool> s_debugLogging{ false };
        std::atomic<float> s_fallbackEdge{ 0.0f };
        std::atomic<std::uint32_t> s_lastTick{ 0 };
        std::atomic_flag s_tickBusy = ATOMIC_FLAG_INIT;
        std::atomic<std::uint32_t> s_epoch{ 0 };
        std::atomic<std::uint32_t> s_reads{ 0 };
        std::atomic<std::uint32_t> s_failures{ 0 };
        std::atomic<bool> s_disableLogged{ false };
        std::atomic<bool> s_resetPending{ false };

        // Tick-only state (s_tickBusy held).
        MinimapMarkers::Snapshot s_markers;
        std::vector<MarkerPos> s_altars;
        std::vector<BaseElement> s_elements;
        std::vector<Zone> s_building;
        std::vector<ZoneOrigin> s_origins;
        std::vector<Zone> s_tracked;                              // last built zones (non-fallback carry source)
        std::vector<std::uint32_t> s_trackedSeen;                 // tick each tracked zone was last read
        std::vector<Zone> s_carry;
        std::uint32_t s_consecutiveFailures = 0;
        std::uint32_t s_lastDebugTick = 0;
        std::atomic<std::uint32_t> s_lastBases{ 0 };            // diagnostics (GetStatus, debug line)
        std::atomic<std::uint32_t> s_lastElements{ 0 };
        std::atomic<std::uint32_t> s_lastAltars{ 0 };

        std::mutex s_zoneMutex;                                   // guards s_snapshot
        Snapshot s_snapshot;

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

        void ClearPublished()
        {
            std::lock_guard<std::mutex> lock(s_zoneMutex);
            s_snapshot.zones.clear();
            s_snapshot.tick = 0;
            s_snapshot.valid = false;
        }

        void ResetTickState()
        {
            s_tracked.clear();
            s_trackedSeen.clear();
            s_consecutiveFailures = 0;
            s_lastBases.store(0);
            s_lastElements.store(0);
            s_lastAltars.store(0);
        }

        void LogDebugSummary(std::uint32_t now)
        {
            if (!s_debugLogging.load() || now - s_lastDebugTick < kDebugLogIntervalMs)
                return;
            s_lastDebugTick = now;
            std::string levels;
            std::uint32_t zones = 0, fallback = 0;
            {
                std::lock_guard<std::mutex> lock(s_zoneMutex);
                for (const Zone& zone : s_snapshot.zones)
                {
                    if (zone.fallback)
                        ++fallback;
                    if (levels.size() < 96)
                        levels += (levels.empty() ? "" : ",") + std::to_string(zone.level);
                }
                zones = static_cast<std::uint32_t>(s_snapshot.zones.size());
            }
            char text[320];
            std::snprintf(text, sizeof(text),
                "[Minimap] altar zones | bases=%u | elements=%u | altars=%u | zones=%u | levels=%s | fallback=%u"
                " | reads=%u | failures=%u",
                s_lastBases.load(), s_lastElements.load(), s_lastAltars.load(), zones, levels.empty() ? "-" : levels.c_str(), fallback,
                s_reads.load(), s_failures.load());
            Emit(text);
        }

        void TickNow(std::uint32_t now)
        {
            if (s_resetPending.exchange(false))
                ResetTickState();
            const std::uint32_t epoch = s_epoch.load();

            // Markers module first; s_zoneMutex is never held while calling it.
            std::uint64_t state = 0;
            std::uint32_t generation = 0;
            if (!MinimapMarkers::GetUiState(state, generation, now) || !MinimapMarkers::CopySnapshot(s_markers, now))
            {
                LogDebugSummary(now);                             // keep the last good zones (CopySnapshot ages them out)
                return;
            }
            s_altars.clear();
            for (const MinimapMarkers::MapMarker& marker : s_markers.markers)
            {
                if (marker.category == MinimapMarkers::Category::Main && marker.key == kFlameAltarKey)
                    s_altars.push_back(MarkerPos{ marker.x, marker.z });
            }
            s_lastAltars.store(static_cast<std::uint32_t>(s_altars.size()));

            std::string reason;
            std::uint32_t bases = 0;
            const bool ok = ReadBaseElements(InProcessRead, nullptr, state, s_layout, s_elements, reason, &bases);
            s_reads.fetch_add(1);
            if (!ok)
            {
                s_failures.fetch_add(1);
                if (++s_consecutiveFailures >= kDisableAfterFailures)
                {
                    s_disabled.store(true);
                    ClearPublished();
                    if (!s_disableLogged.exchange(true))
                        Emit("[Minimap] altar zones disabled: " + reason);
                    return;
                }
                LogDebugSummary(now);
                return;
            }
            s_consecutiveFailures = 0;
            s_lastBases.store(bases);
            s_lastElements.store(static_cast<std::uint32_t>(s_elements.size()));

            // Altars whose element is missing in this read keep their last level for kKeepLastGoodMs.
            s_carry.clear();
            for (std::size_t i = 0; i < s_tracked.size(); ++i)
            {
                if (static_cast<std::int32_t>(now - s_trackedSeen[i]) <= static_cast<std::int32_t>(kKeepLastGoodMs))
                    s_carry.push_back(s_tracked[i]);
            }
            BuildZonesWith(s_elements, s_altars.data(), static_cast<std::uint32_t>(s_altars.size()), s_fallbackEdge.load(),
                &s_carry, s_building, &s_origins);

            std::vector<std::uint32_t> seen;
            seen.reserve(s_building.size());
            std::vector<Zone> tracked;
            tracked.reserve(s_building.size());
            for (std::size_t i = 0; i < s_building.size(); ++i)
            {
                if (s_origins[i] == ZoneOrigin::Fallback)
                    continue;
                std::uint32_t tick = now;
                if (s_origins[i] == ZoneOrigin::Carried)
                {
                    for (std::size_t j = 0; j < s_tracked.size(); ++j)
                    {
                        if (s_tracked[j].x == s_building[i].x && s_tracked[j].z == s_building[i].z)
                            tick = s_trackedSeen[j];
                    }
                }
                tracked.push_back(s_building[i]);
                seen.push_back(tick);
            }
            s_tracked.swap(tracked);
            s_trackedSeen.swap(seen);

            {
                std::lock_guard<std::mutex> lock(s_zoneMutex);
                if (epoch == s_epoch.load())
                {
                    s_snapshot.zones.assign(s_building.begin(), s_building.end());
                    s_snapshot.tick = now;
                    s_snapshot.valid = true;
                }
            }
            LogDebugSummary(now);
        }
    }

    // ---- pure ----

    std::string DescribeLayout(const Layout& layout)
    {
        char text[240];
        std::snprintf(text, sizeof(text),
            "ui_base_name=0x%llX | update=0x%llX | list=0x%X | stride=0x%X | sub=0x%X/0x%X/0x%X | element=0x%X | level=0x%X | pos=0x%X",
            static_cast<unsigned long long>(layout.uiBaseNameRva), static_cast<unsigned long long>(layout.updateRva),
            layout.listOffset, layout.baseStride, layout.subData, layout.subCount, layout.subCap, layout.elementStride,
            layout.levelOffset, layout.positionOffset);
        return text;
    }

    bool DecodeLayout(const ImageView& image, Layout& layout, std::string& failure)
    {
        layout = Layout{};
        failure.clear();
        if (!image.Valid())
            return Fail(failure, "image unavailable");

        // A1
        const std::uint64_t rva = MinimapImage::FindNamedSystemFunctionRva(image, "ui_base_name");
        if (rva == 0)
            return Fail(failure, "ui_base_name not found");
        if (!MinimapImage::IsFunctionStartRva(image, rva))
            return Fail(failure, "ui_base_name " + Hex(rva) + " is not a function start");

        // A2: bounds check, list load and entry stride.
        std::uint64_t match[kMaxScanMatches];
        std::size_t count = FindInFunction(image, rva, rva, kBaseNameScanBytes,
            "4D 3B BD ?? ?? ?? ?? 0F 83 ?? ?? ?? ?? 4D 8B B5 ?? ?? ?? ?? 48 69 F0 ?? ?? ?? ??", match, kMaxScanMatches);
        if (count != 1)
            return Fail(failure, "base list access count " + CountText(count));
        std::uint32_t countOffset = 0, listOffset = 0, baseStride = 0;
        if (!image.ReadRva(match[0] + 3, countOffset) || !image.ReadRva(match[0] + 16, listOffset) ||
            !image.ReadRva(match[0] + 23, baseStride))
            return Fail(failure, "base list access unreadable");
        if (countOffset != listOffset + 8 || (listOffset % 8) != 0 || listOffset < kMinStateOffset || listOffset > kMaxStateOffset)
            return Fail(failure, "base list offsets " + Hex(listOffset) + "/" + Hex(countOffset) + " implausible");
        if (baseStride < kMinBaseStride || baseStride > kMaxBaseStride)
            return Fail(failure, "base entry stride " + Hex(baseStride) + " implausible");

        // A3: element sub-list {data, count, cap, grow} and element stride 9 * 8.
        count = FindInFunction(image, rva, rva, kElementScanBytes, "49 8B 54 36 ?? 49 8D 3C 36 48 FF C2 4C 8D 47 ??", match, kMaxScanMatches);
        std::uint8_t subCount = 0, subCap = 0;
        if (count != 1 || !image.ReadRva(match[0] + 4, subCount) || !image.ReadRva(match[0] + 15, subCap))
            return Fail(failure, "element sub-list grow check count " + CountText(count));
        count = FindInFunction(image, rva, rva, kElementScanBytes, "48 8B 47 ?? 48 8D 0C C0 48 8B 47 ?? 48 8D 1C C8", match, kMaxScanMatches);
        std::uint8_t subData = 0, indexCount = 0;
        if (count != 1 || !image.ReadRva(match[0] + 11, subData) || !image.ReadRva(match[0] + 3, indexCount))
            return Fail(failure, "element address count " + CountText(count));
        if (subCount + 8 != subCap || subData + 8 != subCount || indexCount != subCount)
            return Fail(failure, "element sub-list offsets " + Hex(subData) + "/" + Hex(subCount) + "/" + Hex(subCap) + " inconsistent");

        // A4: id store then level (u16 widened).
        count = FindInFunction(image, rva, rva, kElementScanBytes, "8B 08 89 0B 48 8B 45 ?? 0F B7 08 89 4B ??", match, kMaxScanMatches);
        std::uint8_t levelOffset = 0;
        if (count != 1 || !image.ReadRva(match[0] + 13, levelOffset))
            return Fail(failure, "element level store count " + CountText(count));

        // A5: position copy.
        count = FindInFunction(image, rva, rva, kElementScanBytes, "0F 10 00 0F 11 43 ?? F2 0F 10 48 10 F2 0F 11 4B ??", match, kMaxScanMatches);
        std::uint8_t positionOffset = 0, positionZ = 0;
        if (count != 1 || !image.ReadRva(match[0] + 6, positionOffset) || !image.ReadRva(match[0] + 16, positionZ))
            return Fail(failure, "element position store count " + CountText(count));
        if (positionZ != positionOffset + 0x10)
            return Fail(failure, "element position offsets inconsistent");

        // A6: update_ui_bases_info resizes the same list with the same stride.
        const std::uint64_t update = MinimapImage::FindNamedSystemFunctionRva(image, "update_ui_bases_info");
        if (update == 0)
            return Fail(failure, "update_ui_bases_info not found");
        if (!MinimapImage::IsFunctionStartRva(image, update))
            return Fail(failure, "update_ui_bases_info " + Hex(update) + " is not a function start");
        const std::string listPattern = PatternWithU32("8D ??", listOffset);
        const std::string stridePattern = PatternWithU32("69 ?? ??", baseStride);
        const std::size_t listRefs = FindInFunction(image, update, update, kUpdateScanBytes, listPattern.c_str(), nullptr, 0);
        const std::size_t strideRefs = FindInFunction(image, update, update, kUpdateScanBytes, stridePattern.c_str(), nullptr, 0);
        if (listRefs == 0 || listRefs == SIZE_MAX || strideRefs == 0 || strideRefs == SIZE_MAX)
            return Fail(failure, "update_ui_bases_info list refs " + CountText(listRefs) + ", stride refs " + CountText(strideRefs));

        layout.uiBaseNameRva = rva;
        layout.updateRva = update;
        layout.listOffset = listOffset;
        layout.baseStride = baseStride;
        layout.subData = subData;
        layout.subCount = subCount;
        layout.subCap = subCap;
        layout.elementStride = 9 * 8;
        layout.idOffset = 0;
        layout.levelOffset = levelOffset;
        layout.positionOffset = positionOffset;
        if (!LayoutUsable(layout))
        {
            layout = Layout{};
            return Fail(failure, "base element layout inconsistent");
        }
        return true;
    }

    bool ParseBaseElement(const std::uint8_t* bytes, const Layout& layout, BaseElement& out)
    {
        if (bytes == nullptr || !LayoutUsable(layout))
            return false;
        BaseElement element;
        std::memcpy(&element.id, bytes + layout.idOffset, sizeof(element.id));
        std::memcpy(&element.level, bytes + layout.levelOffset, sizeof(element.level));
        if (element.id == 0 || element.level < 1 || element.level > 5)
            return false;
        std::int64_t fixed[3] = {};
        std::memcpy(fixed, bytes + layout.positionOffset, sizeof(fixed));
        element.x = MinimapCoords::FixedToWorld(fixed[0]);
        element.y = MinimapCoords::FixedToWorld(fixed[1]);
        element.z = MinimapCoords::FixedToWorld(fixed[2]);
        if (!InRange(element.x, 0.0f, kMaxMapCoord) || !InRange(element.z, 0.0f, kMaxMapCoord) ||
            !InRange(element.y, -kMaxAbsHeight, kMaxAbsHeight))
            return false;
        out = element;
        return true;
    }

    bool ReadBaseElements(ReadFn read, void* user, std::uint64_t state, const Layout& layout, std::vector<BaseElement>& out,
        std::string& reason, std::uint32_t* bases, std::uint32_t* invalid)
    {
        out.clear();
        if (bases != nullptr)
            *bases = 0;
        if (invalid != nullptr)
            *invalid = 0;
        if (read == nullptr || !LayoutUsable(layout))
            return Fail(reason, "altar layout unusable");
        if (!MinimapImage::IsPlausibleUserPointer(state))
            return Fail(reason, "ui state implausible " + Hex(state));

        const std::uint64_t headerAddress = state + layout.listOffset;
        ListHeader header{};
        if (!read(headerAddress, &header, sizeof(header), user))
            return Fail(reason, "base list header unreadable");
        if (header.count > kMaxBases || header.count > header.capacity || header.capacity > kMaxBaseCapacity)
            return Fail(reason, "base list count " + std::to_string(header.count) + " / capacity " +
                std::to_string(header.capacity) + " implausible");
        if (header.count > 0 && !MinimapImage::IsPlausibleUserPointer(header.data))
            return Fail(reason, "base list data " + Hex(header.data) + " implausible");

        std::vector<std::uint8_t> bytes;
        std::uint32_t rejected = 0, total = 0;
        for (std::uint64_t i = 0; i < header.count; ++i)
        {
            const std::uint64_t entry = header.data + i * layout.baseStride;
            ListHeader sub{};
            if (!read(entry + layout.subData, &sub, sizeof(sub), user))
                return Fail(reason, "base " + std::to_string(i) + " element header unreadable");
            if (sub.count > sub.capacity || sub.capacity > kMaxElements)
                return Fail(reason, "base " + std::to_string(i) + " element count " + std::to_string(sub.count) + " / capacity " +
                    std::to_string(sub.capacity) + " implausible");
            if (sub.count == 0)
                continue;
            if (sub.data != entry + kInlineElementsOffset && !MinimapImage::IsPlausibleUserPointer(sub.data))
                return Fail(reason, "base " + std::to_string(i) + " element data " + Hex(sub.data) + " implausible");
            const std::size_t length = static_cast<std::size_t>(sub.count) * layout.elementStride;
            bytes.resize(length);
            if (!read(sub.data, bytes.data(), length, user))
                return Fail(reason, "base " + std::to_string(i) + " elements unreadable");
            for (std::uint64_t e = 0; e < sub.count; ++e)
            {
                ++total;
                BaseElement element;
                if (!ParseBaseElement(bytes.data() + e * layout.elementStride, layout, element))
                {
                    ++rejected;
                    continue;
                }
                element.baseIndex = static_cast<std::uint32_t>(i);
                out.push_back(element);
            }
        }

        ListHeader again{};
        if (!read(headerAddress, &again, sizeof(again), user) || again.data != header.data || again.count != header.count ||
            again.capacity != header.capacity)
        {
            out.clear();
            return Fail(reason, "base list changed during the read");
        }
        if (total > 0 && rejected == total)
        {
            out.clear();
            return Fail(reason, "all " + std::to_string(total) + " base elements implausible");
        }
        if (bases != nullptr)
            *bases = static_cast<std::uint32_t>(header.count);
        if (invalid != nullptr)
            *invalid = rejected;
        return true;
    }

    float EdgeForLevel(std::uint32_t level)
    {
        return level < sizeof(kEdgeByLevel) / sizeof(kEdgeByLevel[0]) ? kEdgeByLevel[level] : 0.0f;
    }

    void BuildZones(const std::vector<BaseElement>& elements, const MarkerPos* altars, std::uint32_t n, float fallbackEdge,
        std::vector<Zone>& out)
    {
        const float edge = std::isfinite(fallbackEdge) && fallbackEdge > 0.0f ? fallbackEdge : 0.0f;
        BuildZonesWith(elements, altars, n, edge, nullptr, out, nullptr);
    }

    // ---- runtime ----

    void Initialize(MinimapImage::LogSink log, const Layout& layout)
    {
        s_initialized.store(false);
        s_log = log;
        if (!LayoutUsable(layout))
        {
            Emit("[Minimap] altar zones not initialised: layout incomplete");
            return;
        }
        s_layout = layout;
        s_disabled.store(false);
        s_resetPending.store(true);
        s_initialized.store(true, std::memory_order_release);
    }

    void SetEnabled(bool enabled)
    {
        s_enabled.store(enabled);
    }

    void SetFallbackEdge(float edge)
    {
        const float clamped = std::isfinite(edge) && edge > 0.0f ? (std::min)(edge, kMaxFallbackEdge) : 0.0f;
        s_fallbackEdge.store(clamped);
    }

    void SetDebugLogging(bool enabled)
    {
        s_debugLogging.store(enabled);
    }

    void ResetSession()
    {
        s_epoch.fetch_add(1);
        ClearPublished();
        s_resetPending.store(true);
        s_disableLogged.store(false);
        s_disabled.store(false);
    }

    void Tick(std::uint32_t nowMs)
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
            TickNow(nowMs);
        }
        catch (...)
        {
            s_failures.fetch_add(1);                              // bad_alloc must not reach the present hook
        }
        s_tickBusy.clear(std::memory_order_release);
    }

    bool CopySnapshot(Snapshot& out, std::uint32_t nowMs, std::uint32_t maxAgeMs)
    {
        out.zones.clear();
        out.tick = 0;
        out.valid = false;
        if (!IsReady())
            return false;
        std::lock_guard<std::mutex> lock(s_zoneMutex);
        const std::int32_t age = static_cast<std::int32_t>(nowMs - s_snapshot.tick);
        out.tick = s_snapshot.tick;
        if (!s_snapshot.valid || age > static_cast<std::int32_t>(maxAgeMs))
            return false;
        out.zones.assign(s_snapshot.zones.begin(), s_snapshot.zones.end());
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
        status.failures = s_failures.load();
        status.bases = s_lastBases.load();
        status.elements = s_lastElements.load();
        status.altars = s_lastAltars.load();
        std::lock_guard<std::mutex> lock(s_zoneMutex);
        status.zones = static_cast<std::uint32_t>(s_snapshot.zones.size());
        for (const Zone& zone : s_snapshot.zones)
            status.fallback += zone.fallback ? 1u : 0u;
        return status;
    }

    void PublishForTest(const Snapshot* snapshot)
    {
        ClearPublished();
        if (snapshot != nullptr)
        {
            std::lock_guard<std::mutex> lock(s_zoneMutex);
            s_snapshot = *snapshot;
        }
        s_initialized.store(snapshot != nullptr);
        s_enabled.store(snapshot != nullptr);
    }
}
