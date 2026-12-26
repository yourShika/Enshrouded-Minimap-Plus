#include "pch.h"
#include "cave_map.h"

#include "cave_levels.h"
#include "cave_trace.h"
#include "map_layers.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <exception>
#include <limits>
#include <memory>
#include <new>
#include <string_view>

namespace MinimapCaveMap
{
    namespace
    {
        constexpr float kBreakDistance = 15.0f;            // 2.2 step 4
        constexpr float kMinMove = 1.0f;                   // 2.2 step 5
        constexpr float kStepLength = 0.5f;                // 2.2 step 6
        // The auto view (1.2): what counts as evidence and how much of it switches.
        constexpr float kSkyDepth = 1.0f;                  // at most this far under the lowest terrain around: maybe open sky
        constexpr float kDeepDepth = 8.0f;                 // more than this: underground
        constexpr float kJumpDepth = 20.0f;                // a jump that lands this deep shows the cave at once
        constexpr float kViewJump = 15.0f;                 // moved this far between two samples: judged like a jump
        constexpr std::uint32_t kViewMaxStepMs = 250;      // one sample counts at most this long (pauses count nothing)
        constexpr std::uint32_t kSkyMs = 1300;             // + 100 ms sample + 500 ms Update period: at most 1.9 s
        constexpr std::uint32_t kSkyNearRockMs = 4000;     // maybe a lit gap in a cave
        constexpr std::uint32_t kUnderRoofMs = 10000;     // at terrain height on the plan: a hall of a tower, or an arch
        constexpr std::uint32_t kRestlessMs = 5000, kRestlessWindowMs = 30000;   // the same after two view changes in the last 30 s
        constexpr std::uint32_t kBandMs = 10000;           // neither sky nor rock (a gorge floor): only after a walk
        constexpr float kBandTravel = 15.0f;
        constexpr std::uint32_t kDeepMs = 6000;            // deep, but not in the plan (a dug cellar)
        constexpr std::uint32_t kBandFade = 5;             // band samples take a fifth of their time off the other evidence
        constexpr std::uint32_t kMappedWeight = 4;         // deep on a mapped cave floor counts fourfold: 1.5 s
        constexpr float kFloorDeadBand = 3.0f;             // 2.4
        constexpr float kFloorJump = 8.0f;
        constexpr std::uint32_t kFloorHoldMs = 1000;
        constexpr float kFloorHalf = 3.5f;
        constexpr float kAirborneSpeed = 6.0f;             // m/s up or down between two recorded samples: falling, jumping
        constexpr std::uint32_t kAirborneMaxDtMs = 1000;   // a larger gap tells nothing about the speed
        constexpr float kForcedRecordDepth = 2.0f;         // forced Cave records a surface sample this far under the terrain
        constexpr std::uint32_t kStairWindowMs = 6000;
        constexpr float kStairRise = 4.0f;
        constexpr float kStairSlack = 1.0f;
        constexpr float kStairMergeXZ = 5.0f;
        constexpr float kStairMergeY = 2.0f;
        constexpr float kExitMerge = 10.0f;
        constexpr float kMouthDepth = 2.0f;
        constexpr std::uint32_t kMouthSearchMs = 25000;
        constexpr std::size_t kStairWindowSize = 64;
        constexpr int kChunkLimit = 700;                   // 2.6: cx, cz in [-700, 700]
        constexpr int kBandLimit = 2000;

        // Wrap-safe; a tick a little newer than now (another thread) is age 0.
        std::uint32_t AgeMs(std::uint32_t now, std::uint32_t tick)
        {
            const auto age = static_cast<std::int32_t>(now - tick);
            return age > 0 ? static_cast<std::uint32_t>(age) : 0u;
        }

        bool Finite(float v) { return std::isfinite(v); }

        float Horizontal(float ax, float az, float bx, float bz)
        {
            const double dx = static_cast<double>(ax) - bx, dz = static_cast<double>(az) - bz;
            return static_cast<float>(std::sqrt(dx * dx + dz * dz));
        }

        float Distance3(float ax, float ay, float az, float bx, float by, float bz)
        {
            const double dx = static_cast<double>(ax) - bx, dy = static_cast<double>(ay) - by, dz = static_cast<double>(az) - bz;
            return static_cast<float>(std::sqrt(dx * dx + dy * dy + dz * dz));
        }

        class Line
        {
        public:
            Line(char* out, std::size_t size) : m_out(out), m_size(size)
            {
                if (m_size != 0)
                    m_out[0] = '\0';
            }
            void Add(const char* format, ...)
            {
                if (m_size == 0 || m_length + 1 >= m_size)
                    return;
                va_list args;
                va_start(args, format);
                const int written = std::vsnprintf(m_out + m_length, m_size - m_length, format, args);
                va_end(args);
                if (written > 0)
                {
                    const std::size_t end = m_length + static_cast<std::size_t>(written);
                    m_length = end < m_size ? end : m_size - 1;
                }
            }
            std::size_t Length() const { return m_length; }

        private:
            char* m_out;
            std::size_t m_size;
            std::size_t m_length = 0;
        };

        int Popcount64(std::uint64_t v)
        {
            int n = 0;
            while (v != 0)
            {
                v &= v - 1;
                ++n;
            }
            return n;
        }

        // Little-endian stores into a sized buffer (Serialize resizes once, no push_back per byte).
        std::uint8_t* PutU16(std::uint8_t* p, std::uint16_t v) { p[0] = static_cast<std::uint8_t>(v); p[1] = static_cast<std::uint8_t>(v >> 8); return p + 2; }
        std::uint8_t* PutU32(std::uint8_t* p, std::uint32_t v) { for (int i = 0; i < 4; ++i) p[i] = static_cast<std::uint8_t>(v >> (8 * i)); return p + 4; }
        std::uint8_t* PutU64(std::uint8_t* p, std::uint64_t v) { for (int i = 0; i < 8; ++i) p[i] = static_cast<std::uint8_t>(v >> (8 * i)); return p + 8; }
        std::uint8_t* PutF32(std::uint8_t* p, float f) { std::uint32_t v; std::memcpy(&v, &f, 4); return PutU32(p, v); }
        std::uint16_t GetU16(const std::uint8_t* p) { return static_cast<std::uint16_t>(p[0] | (p[1] << 8)); }
        std::uint32_t GetU32(const std::uint8_t* p) { return static_cast<std::uint32_t>(p[0]) | (static_cast<std::uint32_t>(p[1]) << 8) | (static_cast<std::uint32_t>(p[2]) << 16) | (static_cast<std::uint32_t>(p[3]) << 24); }
        std::uint64_t GetU64(const std::uint8_t* p) { return static_cast<std::uint64_t>(GetU32(p)) | (static_cast<std::uint64_t>(GetU32(p + 4)) << 32); }
        float GetF32(const std::uint8_t* p) { const std::uint32_t v = GetU32(p); float f; std::memcpy(&f, &v, 4); return f; }

        std::string Hex32(std::uint32_t v)
        {
            char text[16];
            std::snprintf(text, sizeof(text), "0x%08X", v);
            return text;
        }

        std::wstring Widen(const std::string& s) { return std::wstring(s.begin(), s.end()); }

        CaveUnderlay* s_underlay = nullptr;                 // guarded by s_runtimeLock (SetUnderlay, Update)
    }

    // ================================================================== view

    const char* ViewModeName(ViewMode mode)
    {
        switch (mode)
        {
        case ViewMode::Surface: return "surface";
        case ViewMode::Cave: return "cave";
        default: return "auto";
        }
    }

    ViewMode NextViewMode(ViewMode mode)
    {
        switch (mode)
        {
        case ViewMode::Auto: return ViewMode::Surface;
        case ViewMode::Surface: return ViewMode::Cave;
        default: return ViewMode::Auto;
        }
    }

    void ViewController::Evidence::Add(std::uint32_t dt, std::uint32_t tick)
    {
        if (ms == 0)
            since = tick;
        ms += dt;
    }

    void ViewController::ClearEvidence()
    {
        m_sky = m_rock = m_band = Evidence{};
        m_bandTravel = 0.0f;
    }

    void ViewController::Reset()
    {
        *this = ViewController{};
    }

    bool ViewController::Switch(const char* reason, std::uint32_t since, std::uint32_t tick, ViewChange& change)
    {
        m_cave = !m_cave;
        ClearEvidence();
        m_changeTicks[1] = m_changeTicks[0];
        m_changeTicks[0] = tick;
        m_changes = (std::min)(m_changes + 1, 2u);
        change.cave = m_cave;
        change.heldMs = AgeMs(tick, since);
        std::snprintf(change.reason, sizeof(change.reason), "%s %.1fs", reason, change.heldMs / 1000.0);
        return true;
    }

    bool ViewController::Feed(const Sample& s, const PlanEvidence& plan, ViewChange& change)
    {
        change = ViewChange{};
        if (!Finite(s.x) || !Finite(s.y) || !Finite(s.z))
            return false;
        const float moved = m_have ? Distance3(m_x, m_y, m_z, s.x, s.y, s.z) : 0.0f;
        const std::uint32_t dt = m_have ? (std::min)(AgeMs(s.tick, m_lastTick), kViewMaxStepMs) : 0u;
        const bool jump = (s.flags & MinimapCave::SampleJump) != 0 || moved > kViewJump;
        m_have = true;
        m_lastTick = s.tick;
        m_x = s.x; m_y = s.y; m_z = s.z;

        const bool hall = s.state == State::Hall;
        if (!hall && !Finite(s.depth))
            return false;                                   // no terrain: no evidence
        const bool mapped = plan.known && plan.mapped;
        // A cellar in a slope is as high as the terrain around it: there the plan knows better.
        const bool inside = mapped && plan.inside;
        const bool onGround = !inside && Finite(s.ground) && s.y >= s.ground - 1.0f;
        const bool nearRock = !onGround && (!plan.known || plan.nearRock);
        const bool sky = !hall && s.depth <= kSkyDepth && (!mapped || onGround);
        const bool deep = hall || inside || s.depth > kDeepDepth;
        const bool rock = mapped && !onGround;

        if (hall && !m_cave)
            return Switch(jump ? "jump" : "hall", s.tick, s.tick, change);
        if (jump)
        {
            ClearEvidence();
            const bool under = hall || inside || s.depth > kJumpDepth || (rock && s.depth > kSkyDepth);
            // Out of a cave everything counts as the surface that is not deep and not at a mapped cave.
            if (m_cave ? sky || !(deep || rock || nearRock) : under)
                return Switch("jump", s.tick, s.tick, change);
        }
        if (!m_cave)
        {
            if (deep)
                m_rock.Add(mapped ? dt * kMappedWeight : dt, s.tick);
            else if (sky)
                m_rock.Sub(2 * dt);
            else if (!mapped)
                m_rock.Sub(dt / kBandFade);
            return m_rock.ms >= kDeepMs && Switch(mapped ? "mapped" : "deep", m_rock.since, s.tick, change);
        }
        if (sky)
            m_sky.Add(dt, s.tick);
        else if (rock || deep)
        {
            m_sky.Sub(2 * dt);
            m_band = Evidence{};
            m_bandTravel = 0.0f;
        }
        else
        {
            m_sky.Sub(dt / kBandFade);
            m_band.Add(dt, s.tick);
            m_bandTravel += moved;
        }
        // Near rock the sky proves less, and even less when the view flipped back a moment ago. On the plan at
        // the height of the terrain there is a roof: the hall of a tower, or an arch.
        const bool restless = m_changes == 2 && AgeMs(s.tick, m_changeTicks[1]) < kRestlessWindowMs;
        const bool underRoof = mapped && onGround;
        const std::uint32_t need = underRoof ? kUnderRoofMs : !nearRock ? kSkyMs : restless ? kRestlessMs : kSkyNearRockMs;
        if (sky && m_sky.ms >= need)   // not on the way out of the light, where less is needed
            return Switch(underRoof ? "sky under roof" : nearRock ? "sky near rock" : "sky", m_sky.since, s.tick, change);
        return m_band.ms >= kBandMs && m_bandTravel >= kBandTravel && Switch("walked out", m_band.since, s.tick, change);
    }

    std::uint32_t ResolveViewKey(std::uint32_t parsedVk, std::uint32_t toggleVk, bool* fellBack)
    {
        constexpr std::uint32_t kF1 = 0x70, kF6 = 0x75, kF7 = 0x76, kF12 = 0x7B, kMultiply = 0x6A;
        const bool rejected = parsedVk == 0 || parsedVk == kF1 || parsedVk == kF12 || parsedVk == kMultiply ||
            parsedVk == toggleVk;
        if (fellBack != nullptr)
            *fellBack = rejected;
        if (!rejected)
            return parsedVk;
        return toggleVk == kF7 ? kF6 : kF7;
    }

    const char* KeyName(std::uint32_t vk)
    {
        static const char* const kF[24] = { "F1", "F2", "F3", "F4", "F5", "F6", "F7", "F8", "F9", "F10", "F11", "F12",
            "F13", "F14", "F15", "F16", "F17", "F18", "F19", "F20", "F21", "F22", "F23", "F24" };
        if (vk >= 0x70 && vk < 0x70 + 24)
            return kF[vk - 0x70];
        switch (vk)
        {
        case 0x6A: return "Numpad *";
        case 0x2D: return "Insert";
        case 0x2E: return "Delete";
        case 0x24: return "Home";
        case 0x23: return "End";
        case 0x21: return "PageUp";
        case 0x22: return "PageDown";
        case 0x08: return "Backspace";
        default: return "?";
        }
    }

    // ================================================================== store

    std::uint64_t ChunkKey(int cx, int cz, int band)
    {
        return static_cast<std::uint64_t>(static_cast<std::uint16_t>(cx)) |
            (static_cast<std::uint64_t>(static_cast<std::uint16_t>(cz)) << 16) |
            (static_cast<std::uint64_t>(static_cast<std::uint16_t>(band)) << 32);
    }

    int FloorDiv(int value, int divisor)
    {
        const int q = value / divisor;
        return (value % divisor != 0 && ((value < 0) != (divisor < 0))) ? q - 1 : q;
    }

    int BandOf(float y)
    {
        return static_cast<int>(std::floor(y / 2.0f));
    }

    float BandCentre(int band)
    {
        return (static_cast<float>(band) + 0.5f) * 2.0f;
    }

    TrailStore::TrailStore()
    {
        Clear();
    }

    void TrailStore::Clear()
    {
        m_chunks.clear();
        std::fill(m_index.begin(), m_index.end(), 0u);
        m_stairs.clear();
        m_exits.clear();
        m_touch = 0;
        ++m_version;
        m_evictions = 0;
        m_dirty = false;
    }

    std::size_t TrailStore::MemoryBytes() const
    {
        // chunk array + hash nodes (key, value, next pointer, allocator overhead ~16) + buckets + lists
        return sizeof(TrailStore) + m_chunks.capacity() * sizeof(Chunk) + m_index.capacity() * sizeof(std::uint32_t) +
            m_stairs.capacity() * sizeof(Stair) + m_exits.capacity() * sizeof(Exit);
    }

    namespace
    {
        constexpr std::size_t kIndexSlots = kMaxChunks * 2;
        static_assert((kIndexSlots & (kIndexSlots - 1)) == 0, "the chunk index needs a power of two");

        std::size_t IndexHash(std::uint64_t key)
        {
            key ^= key >> 29;
            key *= 0x9E3779B97F4A7C15ull;
            return static_cast<std::size_t>(key >> 40) & (kIndexSlots - 1);
        }

        std::uint64_t KeyOf(const Chunk& c) { return ChunkKey(c.cx, c.cz, c.band); }
    }

    std::size_t TrailStore::SlotOf(std::uint64_t key) const
    {
        if (m_index.empty())
            return kIndexSlots;
        for (std::size_t slot = IndexHash(key), n = 0; n < kIndexSlots; slot = (slot + 1) & (kIndexSlots - 1), ++n)
        {
            const std::uint32_t v = m_index[slot];
            if (v == 0)
                return kIndexSlots;
            if (KeyOf(m_chunks[v - 1]) == key)
                return slot;
        }
        return kIndexSlots;
    }

    void TrailStore::IndexInsert(std::uint64_t key, std::uint32_t chunk)
    {
        std::size_t slot = IndexHash(key);
        while (m_index[slot] != 0)
            slot = (slot + 1) & (kIndexSlots - 1);
        m_index[slot] = chunk + 1;
    }

    void TrailStore::IndexErase(std::uint64_t key)
    {
        std::size_t hole = SlotOf(key);
        if (hole == kIndexSlots)
            return;
        m_index[hole] = 0;
        // backward shift: move every later entry of the run whose home is not in (hole, slot]
        for (std::size_t slot = (hole + 1) & (kIndexSlots - 1); m_index[slot] != 0; slot = (slot + 1) & (kIndexSlots - 1))
        {
            const std::size_t home = IndexHash(KeyOf(m_chunks[m_index[slot] - 1]));
            const bool between = hole <= slot ? (home > hole && home <= slot) : (home > hole || home <= slot);
            if (between)
                continue;
            m_index[hole] = m_index[slot];
            m_index[slot] = 0;
            hole = slot;
        }
    }

    const Chunk* TrailStore::FindChunk(int cx, int cz, int band) const
    {
        const std::size_t slot = SlotOf(ChunkKey(cx, cz, band));
        return slot == kIndexSlots ? nullptr : &m_chunks[m_index[slot] - 1];
    }

    void TrailStore::BumpIfInWindow(float x, float z)
    {
        if (!m_window.valid)
            return;
        const float west = static_cast<float>(m_window.westX), north = static_cast<float>(m_window.northZ);
        if (x >= west - 4.0f && x < west + m_window.size + 4.0f && z >= north - m_window.size - 4.0f && z < north + 4.0f)
            ++m_version;
    }

    void TrailStore::BumpIfChunkInWindow(int cx, int cz)
    {
        if (!m_window.valid)
            return;
        const std::int64_t x0 = static_cast<std::int64_t>(cx) * 32, z0 = static_cast<std::int64_t>(cz) * 32;
        const std::int64_t wx0 = m_window.westX - 4, wx1 = static_cast<std::int64_t>(m_window.westX) + m_window.size + 4;
        const std::int64_t wz0 = static_cast<std::int64_t>(m_window.northZ) - m_window.size - 4, wz1 = static_cast<std::int64_t>(m_window.northZ) + 4;
        if (x0 + 32 > wx0 && x0 < wx1 && z0 + 32 > wz0 && z0 < wz1)
            ++m_version;
    }

    void TrailStore::EvictOldestChunk()
    {
        if (m_chunks.empty())
            return;
        std::size_t oldest = 0;
        for (std::size_t i = 1; i < m_chunks.size(); ++i)
            if (m_chunks[i].touch < m_chunks[oldest].touch)
                oldest = i;
        const Chunk victim = m_chunks[oldest];
        IndexErase(KeyOf(victim));
        const std::size_t last = m_chunks.size() - 1;
        if (oldest != last)
        {
            const std::size_t slot = SlotOf(KeyOf(m_chunks[last]));
            m_chunks[oldest] = m_chunks[last];
            if (slot != kIndexSlots)
                m_index[slot] = static_cast<std::uint32_t>(oldest) + 1;
        }
        m_chunks.pop_back();
        ++m_evictions;
        BumpIfChunkInWindow(victim.cx, victim.cz);
    }

    Chunk* TrailStore::GetOrCreate(int cx, int cz, int band, bool& created)
    {
        created = false;
        const std::uint64_t key = ChunkKey(cx, cz, band);
        const std::size_t found = SlotOf(key);
        if (found != kIndexSlots)
            return &m_chunks[m_index[found] - 1];
        if (m_chunks.capacity() == 0)
            m_chunks.reserve(kMaxChunks);
        if (m_index.empty())
            m_index.assign(kIndexSlots, 0u);
        if (m_chunks.size() >= kMaxChunks)
            EvictOldestChunk();
        Chunk chunk;
        chunk.cx = static_cast<std::int16_t>(cx);
        chunk.cz = static_cast<std::int16_t>(cz);
        chunk.band = static_cast<std::int16_t>(band);
        m_chunks.push_back(chunk);
        IndexInsert(key, static_cast<std::uint32_t>(m_chunks.size() - 1));
        created = true;
        return &m_chunks.back();
    }

    bool TrailStore::MarkCell(std::int32_t x, std::int32_t z, int band)
    {
        const int cx = FloorDiv(x, 32), cz = FloorDiv(z, 32);
        if (cx < -kChunkLimit || cx > kChunkLimit || cz < -kChunkLimit || cz > kChunkLimit || band < -kBandLimit || band > kBandLimit)
            return false;
        bool created = false;
        Chunk* chunk = GetOrCreate(cx, cz, band, created);
        const int i = (x - cx * 32) + (z - cz * 32) * 32;
        const std::uint64_t bit = 1ull << (i & 63);
        std::uint64_t& word = chunk->bits[i >> 6];
        chunk->touch = ++m_touch;
        if ((word & bit) != 0)
            return false;
        word |= bit;
        m_dirty = true;
        BumpIfInWindow(static_cast<float>(x), static_cast<float>(z));
        return true;
    }

    bool TrailStore::TestCell(std::int32_t x, std::int32_t z, int band) const
    {
        const int cx = FloorDiv(x, 32), cz = FloorDiv(z, 32);
        const Chunk* chunk = FindChunk(cx, cz, band);
        if (chunk == nullptr)
            return false;
        const int i = (x - cx * 32) + (z - cz * 32) * 32;
        return (chunk->bits[i >> 6] >> (i & 63)) & 1u;
    }

    bool TrailStore::AddStair(float x, float z, float yLow, float yHigh, bool* merged)
    {
        if (merged != nullptr)
            *merged = false;
        if (!Finite(x) || !Finite(z) || !Finite(yLow) || !Finite(yHigh))
            return false;
        if (yLow > yHigh)
            std::swap(yLow, yHigh);
        for (Stair& s : m_stairs)
        {
            if (Horizontal(s.x, s.z, x, z) <= kStairMergeXZ && yLow <= s.yHigh + kStairMergeY && yHigh >= s.yLow - kStairMergeY)
            {
                const bool grows = yLow < s.yLow || yHigh > s.yHigh;
                s.yLow = (std::min)(s.yLow, yLow);
                s.yHigh = (std::max)(s.yHigh, yHigh);
                s.touch = ++m_touch;
                if (merged != nullptr)
                    *merged = true;
                if (grows)
                {
                    m_dirty = true;
                    BumpIfInWindow(s.x, s.z);
                }
                return grows;
            }
        }
        if (m_stairs.capacity() == 0)
            m_stairs.reserve(kMaxStairs);
        if (m_stairs.size() >= kMaxStairs)
        {
            std::size_t oldest = 0;
            for (std::size_t i = 1; i < m_stairs.size(); ++i)
                if (m_stairs[i].touch < m_stairs[oldest].touch)
                    oldest = i;
            BumpIfInWindow(m_stairs[oldest].x, m_stairs[oldest].z);
            m_stairs.erase(m_stairs.begin() + static_cast<std::ptrdiff_t>(oldest));
        }
        Stair s;
        s.x = x; s.z = z; s.yLow = yLow; s.yHigh = yHigh; s.touch = ++m_touch;
        m_stairs.push_back(s);
        m_dirty = true;
        BumpIfInWindow(x, z);
        return true;
    }

    bool TrailStore::AddExit(float x, float y, float z, std::uint8_t kind)
    {
        if (!Finite(x) || !Finite(y) || !Finite(z) || kind > ExitPortal)
            return false;
        for (Exit& e : m_exits)
        {
            if (Distance3(e.x, e.y, e.z, x, y, z) <= kExitMerge)
            {
                e.touch = ++m_touch;
                return false;                               // keep the first
            }
        }
        if (m_exits.capacity() == 0)
            m_exits.reserve(kMaxExits);
        if (m_exits.size() >= kMaxExits)
        {
            std::size_t oldest = 0;
            for (std::size_t i = 1; i < m_exits.size(); ++i)
                if (m_exits[i].touch < m_exits[oldest].touch)
                    oldest = i;
            BumpIfInWindow(m_exits[oldest].x, m_exits[oldest].z);
            m_exits.erase(m_exits.begin() + static_cast<std::ptrdiff_t>(oldest));
        }
        Exit e;
        e.x = x; e.y = y; e.z = z; e.kind = kind; e.touch = ++m_touch;
        m_exits.push_back(e);
        m_dirty = true;
        BumpIfInWindow(x, z);
        return true;
    }

    void TrailStore::AddLoadedChunk(const Chunk& chunk)
    {
        bool created = false;
        Chunk* target = GetOrCreate(chunk.cx, chunk.cz, chunk.band, created);
        for (int i = 0; i < 16; ++i)
            target->bits[i] |= chunk.bits[i];
        target->flags = static_cast<std::uint16_t>(target->flags | chunk.flags);
        target->touch = ++m_touch;
        BumpIfChunkInWindow(chunk.cx, chunk.cz);
    }

    void TrailStore::AddLoadedStair(const Stair& stair)
    {
        AddStair(stair.x, stair.z, stair.yLow, stair.yHigh);
    }

    void TrailStore::AddLoadedExit(const Exit& exit)
    {
        AddExit(exit.x, exit.y, exit.z, exit.kind);
    }

    void TrailStore::Merge(const TrailStore& other)
    {
        // Oldest first, so the touch order of the other store is kept.
        std::vector<std::uint32_t> order(other.m_chunks.size());
        for (std::size_t i = 0; i < order.size(); ++i)
            order[i] = static_cast<std::uint32_t>(i);
        std::sort(order.begin(), order.end(), [&](std::uint32_t a, std::uint32_t b) { return other.m_chunks[a].touch < other.m_chunks[b].touch; });
        for (const std::uint32_t i : order)
            AddLoadedChunk(other.m_chunks[i]);
        for (const Stair& s : other.m_stairs)
            AddLoadedStair(s);
        for (const Exit& e : other.m_exits)
            AddLoadedExit(e);
        ++m_version;
    }

    // ================================================================== core

    Core::Core()
    {
        Reset();
    }

    void Core::Reset()
    {
        m_store.Clear();
        ResetView();
        m_historyStart = m_historyCount = 0;
        m_haveFloor = false;
        m_floorY = 0.0f;
        m_levelY = 0.0f;
        m_floorTimer = false;
        ++m_floorSerial;
        m_lastEvictions = 0;
        m_stats = CoreStats{};
        m_haveLast = false;
        m_last = Sample{};
    }

    void Core::ResetView()
    {
        m_view.Reset();
        m_line = Polyline{};
        m_lastRecorded = false;
        m_prevEligible = false;
        m_havePrev = false;
        m_prevState = State::Unknown;
        m_stairCount = 0;
        m_floorTimer = false;
        m_haveRecorded = false;
        m_mouthPending = false;
        m_pendingCount = 0;
        m_shown = m_mode == ViewMode::Cave;
    }

    void Core::AddNote(Note* notes, int maxNotes, int& count, const Note& note)
    {
        if (notes != nullptr && count < maxNotes && count < kMaxNotes)
            notes[count++] = note;
    }

    void Core::ApplyShown(float y)
    {
        m_floorY = y;
        m_haveFloor = Finite(y);
        m_floorTimer = false;
        ++m_floorSerial;
    }

    void Core::Refresh()
    {
        const bool shown = m_mode == ViewMode::Cave || (m_mode == ViewMode::Auto && m_view.Cave());
        if (shown && !m_shown && m_haveLast)
            ApplyShown(m_last.y);
        m_shown = shown;
    }

    void Core::MarkSegment(float ax, float ay, float az, float bx, float by, float bz)
    {
        const float len = Horizontal(ax, az, bx, bz);
        int n = static_cast<int>(std::ceil(len / kStepLength));
        n = n < 1 ? 1 : (n > 200 ? 200 : n);               // a segment is <= 15 m: <= 30 steps
        for (int i = 1; i <= n; ++i)
        {
            const float t = static_cast<float>(i) / static_cast<float>(n);
            const float x = ax + (bx - ax) * t, y = ay + (by - ay) * t, z = az + (bz - az) * t;
            if (m_store.MarkCell(static_cast<std::int32_t>(std::floor(x)), static_cast<std::int32_t>(std::floor(z)), BandOf(y)))
                ++m_stats.cells;
        }
    }

    int Core::TrailStep(Polyline& line, const Sample& s, bool forceBreak, bool& broke)
    {
        broke = false;
        if (!Finite(s.x) || !Finite(s.y) || !Finite(s.z) || std::fabs(s.x) > kWorldLimit || std::fabs(s.z) > kWorldLimit)
            return -1;
        const float moved = line.active ? Distance3(line.x, line.y, line.z, s.x, s.y, s.z) : 0.0f;
        const bool fresh = (s.flags & MinimapCave::SampleFresh) != 0;
        const bool brk = forceBreak || !line.active || (s.flags & MinimapCave::SampleJump) != 0 || (fresh && moved > kBreakDistance) ||
            Horizontal(line.x, line.z, s.x, s.z) > kBreakDistance || std::fabs(s.y - line.y) > kBreakDistance || s.hallMarker != line.hall;
        if (brk)
        {
            if (m_store.MarkCell(static_cast<std::int32_t>(std::floor(s.x)), static_cast<std::int32_t>(std::floor(s.z)), BandOf(s.y)))
                ++m_stats.cells;
            line.active = true;
            line.x = s.x; line.y = s.y; line.z = s.z;
            line.hall = s.hallMarker;
            broke = true;
            return 1;
        }
        if (moved < kMinMove)
            return 0;
        MarkSegment(line.x, line.y, line.z, s.x, s.y, s.z);
        line.x = s.x; line.y = s.y; line.z = s.z;
        return 1;
    }

    void Core::UpdateFloor(const Sample& s, bool airborne, Note* notes, int maxNotes, int& count)
    {
        if (!m_haveFloor)
        {
            m_floorY = s.y;
            m_haveFloor = true;
            ++m_floorSerial;
            return;
        }
        const float d = std::fabs(s.y - m_floorY);
        bool change = false;
        if (d > kFloorJump)
            change = true;
        else if (d > kFloorDeadBand)
        {
            if (!m_floorTimer)
            {
                m_floorTimer = true;
                m_floorTimerStart = s.tick;
            }
            change = AgeMs(s.tick, m_floorTimerStart) >= kFloorHoldMs;
        }
        else
            m_floorTimer = false;
        // Mid-fall (or mid-jump) the height is no floor: every 8 m of a long drop would move the
        // band through the air and rebuild the raster. The change waits for the first sample after
        // the landing (the dead-band timer keeps running).
        if (!change || airborne)
            return;
        Note note;
        note.kind = NoteKind::Floor;
        note.from = m_floorY;
        note.to = s.y;
        note.x = s.x; note.y = s.y; note.z = s.z;
        m_floorY = s.y;
        m_floorTimer = false;
        ++m_floorSerial;
        AddNote(notes, maxNotes, count, note);
    }

    void Core::UpdateStairs(const Sample& s, bool broke, Note* notes, int maxNotes, int& count)
    {
        if (broke)
            m_stairCount = 0;
        // drop points older than the window
        std::size_t keep = 0;
        for (std::size_t i = 0; i < m_stairCount; ++i)
            if (AgeMs(s.tick, m_stairWindow[i].tick) <= kStairWindowMs)
                m_stairWindow[keep++] = m_stairWindow[i];
        m_stairCount = keep;
        for (std::size_t i = 0; i < m_stairCount; ++i)          // oldest first
        {
            const Point& q = m_stairWindow[i];
            const float dy = std::fabs(s.y - q.y);
            if (dy < kStairRise || Horizontal(s.x, s.z, q.x, q.z) > dy + kStairSlack)
                continue;
            bool merged = false;
            const float mx = (s.x + q.x) * 0.5f, mz = (s.z + q.z) * 0.5f;
            const bool changed = m_store.AddStair(mx, mz, (std::min)(s.y, q.y), (std::max)(s.y, q.y), &merged);
            if (changed)
            {
                Note note;
                note.kind = NoteKind::Stair;
                note.x = mx; note.z = mz; note.y = s.y;
                note.from = q.y; note.to = s.y;
                note.count = static_cast<std::uint32_t>(m_store.stairs().size());
                AddNote(notes, maxNotes, count, note);
            }
            m_stairCount = 0;
            break;
        }
        if (m_stairCount == kStairWindowSize)
        {
            std::memmove(m_stairWindow, m_stairWindow + 1, (kStairWindowSize - 1) * sizeof(Point));
            --m_stairCount;
        }
        m_stairWindow[m_stairCount++] = { s.x, s.y, s.z, s.tick };
    }

    void Core::AddExitNote(float x, float y, float z, std::uint8_t kind, Note* notes, int maxNotes, int& count)
    {
        if (!m_store.AddExit(x, y, z, kind))
            return;
        Note note;
        note.kind = NoteKind::Exit;
        note.x = x; note.y = y; note.z = z;
        note.exitKind = kind;
        note.count = static_cast<std::uint32_t>(m_store.exits().size());
        AddNote(notes, maxNotes, count, note);
    }

    // The newest sample before s with a depth < 2 m, within 25 s: the mouth candidate. s is already
    // in the history.
    bool Core::FindMouth(const Sample& s)
    {
        m_mouthPending = false;
        m_pendingCount = 0;
        for (std::size_t back = 1; back < m_historyCount; ++back)
        {
            const std::size_t found = m_historyCount - 1 - back;
            const Sample& h = m_history[(m_historyStart + found) % kHistorySize];
            if (AgeMs(s.tick, h.tick) > kMouthSearchMs)
                return false;
            if (!Finite(h.depth) || h.depth >= kMouthDepth || !Finite(h.x) || !Finite(h.y) || !Finite(h.z))
                continue;
            // keep the history from the mouth to this sample (<= kHistorySize < kPendingSize)
            m_mouthPending = true;
            m_mouth = h;
            for (std::size_t index = found; index < m_historyCount && m_pendingCount < kPendingSize; ++index)
                m_pending[m_pendingCount++] = m_history[(m_historyStart + index) % kHistorySize];
            return true;
        }
        return false;
    }

    void Core::CommitMouth(Note* notes, int maxNotes, int& count)
    {
        m_mouthPending = false;
        AddExitNote(m_mouth.x, m_mouth.y, m_mouth.z, ExitMouth, notes, maxNotes, count);
        // Back-fill from the mouth to the player: the samples kept since the candidate was found.
        Polyline fill;
        for (std::size_t index = 0; index < m_pendingCount; ++index)
        {
            bool broke = false;
            TrailStep(fill, m_pending[index], false, broke);
        }
        m_pendingCount = 0;
    }

    int Core::Feed(const Sample& s, Note* notes, int maxNotes, const PlanEvidence& plan)
    {
        int count = 0;
        ++m_stats.samples;

        // 0. a forced mode (the view key) ends at a jump: fast travel, a portal into or out of a
        //    Hollow Hall, a respawn. The auto view decides from this sample on.
        int modeNote = -1;
        if ((s.flags & MinimapCave::SampleJump) != 0 && m_mode != ViewMode::Auto)
        {
            Note note;
            note.kind = NoteKind::Mode;
            note.exitKind = static_cast<std::uint8_t>(m_mode);
            std::snprintf(note.view.reason, sizeof(note.view.reason), "jump");
            note.x = s.x; note.y = s.y; note.z = s.z;
            m_mode = ViewMode::Auto;
            modeNote = count;
            AddNote(notes, maxNotes, count, note);
            if (modeNote == count)
                modeNote = -1;                              // dropped (no room)
        }

        // 1. view controller
        ViewChange change;
        bool entered = false;
        int viewNote = -1;
        if (m_view.Feed(s, plan, change))
        {
            entered = change.cave;
            Note note;
            note.kind = NoteKind::View;
            note.view = change;
            note.x = s.x; note.y = s.y; note.z = s.z;
            viewNote = count;
            AddNote(notes, maxNotes, count, note);
            if (viewNote == count)
                viewNote = -1;
        }
        const bool shown = m_mode == ViewMode::Cave || (m_mode == ViewMode::Auto && m_view.Cave());
        if (shown && !m_shown)
            ApplyShown(s.y);
        m_shown = shown;
        if (viewNote >= 0)
        {
            notes[viewNote].from = m_haveFloor ? m_floorY : 0.0f; // the floor the new view starts with
            notes[viewNote].count = static_cast<std::uint32_t>(m_store.chunks().size());
        }
        if (modeNote >= 0)
            notes[modeNote].view.cave = shown;

        // 2. history
        if (m_historyCount == kHistorySize)
        {
            m_historyStart = (m_historyStart + 1) % kHistorySize;
            --m_historyCount;
        }
        m_history[(m_historyStart + m_historyCount) % kHistorySize] = s;
        ++m_historyCount;

        const bool valid = Finite(s.x) && Finite(s.y) && Finite(s.z) && std::fabs(s.x) <= kWorldLimit && std::fabs(s.z) <= kWorldLimit;
        const bool jump = (s.flags & MinimapCave::SampleJump) != 0;
        const std::size_t evictionsBefore = m_store.Evictions();

        // entrances (2.4): surface -> underground on foot. The mouth is only a candidate until the auto
        // view enters the cave: a false alarm (the view never switches) or a surface spell inside a
        // cave (the view is already on) adds no exit. On a mapped cave floor the view enters before
        // the detector's own timer says underground; the mouth is looked for at that moment then.
        const bool onSurface = m_havePrev && m_prevState == State::Surface;
        const bool wentUnder = s.state == State::Underground && !m_view.Cave();
        const bool enteredFirst = entered && s.state != State::Hall && !m_mouthPending;
        const bool candidate = valid && onSurface && !jump && (wentUnder || enteredFirst) && FindMouth(s);
        if (m_mouthPending)
        {
            if (jump || (s.state == State::Surface && !m_view.Cave()))
            {
                m_mouthPending = false;                    // a teleport, or the underground spell ended first
                m_pendingCount = 0;
            }
            else
            {
                // every sample while pending (bounded: when full, the newest are left out; they are
                // underground and recorded by the trail itself)
                if (!candidate && m_pendingCount < kPendingSize)
                    m_pending[m_pendingCount++] = s;
                if (entered)
                    CommitMouth(notes, maxNotes, count);
            }
        }
        if (valid && jump && s.state == State::Hall)
            AddExitNote(s.x, s.y, s.z, ExitPortal, notes, maxNotes, count);
        else if (valid && jump && s.state == State::Underground)
            AddExitNote(s.x, s.y, s.z, ExitMouth, notes, maxNotes, count);

        // 3-7. record. Forced Cave records what the detector does not call surface: unknown (no
        // terrain), or a surface sample at least 2 m under the lowest terrain around (a cave the
        // detector misses: shallow, under an overhang). A sample on open ground (a house, a
        // yard) is never recorded only because the cave view was forced there.
        const bool forcedRecord = m_mode == ViewMode::Cave &&
            (s.state != State::Surface || (Finite(s.depth) && s.depth >= kForcedRecordDepth));
        const float levelBefore = m_levelY;
        if (valid)
            m_levelY = s.y;
        const bool eligible = valid && (s.state == State::Underground || s.state == State::Hall || m_view.Cave() || forcedRecord);
        if (eligible)
        {
            bool broke = false;
            const int step = TrailStep(m_line, s, !m_prevEligible, broke);
            if (step == 1)
            {
                ++m_stats.recorded;
                UpdateStairs(s, broke, notes, maxNotes, count);
            }
            // vertical speed against the previous recorded sample (a gap or a jump tells nothing)
            const std::uint32_t dt = m_haveRecorded ? AgeMs(s.tick, m_recordedTick) : 0u;
            const bool airborne = m_prevEligible && !jump && dt > 0 && dt <= kAirborneMaxDtMs &&
                std::fabs(s.y - m_recordedY) > kAirborneSpeed * (static_cast<float>(dt) / 1000.0f);
            UpdateFloor(s, airborne, notes, maxNotes, count);
            if (airborne)
                m_levelY = levelBefore;
            m_haveRecorded = true;
            m_recordedY = s.y;
            m_recordedTick = s.tick;
            m_lastRecorded = true;
        }
        else
        {
            m_lastRecorded = false;
            if (!valid)
                m_line.active = false;
        }
        m_prevEligible = eligible;
        m_prevState = s.state;
        m_havePrev = true;
        m_haveLast = true;
        m_last = s;

        if (m_store.Evictions() != evictionsBefore && m_lastEvictions == 0)
        {
            Note note;
            note.kind = NoteKind::Full;
            AddNote(notes, maxNotes, count, note);
        }
        m_lastEvictions = m_store.Evictions();
        return count;
    }

    // ================================================================== raster

    int Rasterize(const TrailStore& store, const RasterWindow& window, CaveUnderlay* underlay, std::uint8_t* rgba, std::uint8_t* scratch)
    {
        const std::uint32_t size = window.size;
        if (rgba == nullptr || scratch == nullptr || size < 8 || size > 1024)
            return 0;
        const std::size_t plane = static_cast<std::size_t>(size) * size;
        std::uint8_t* masks[2] = { scratch, scratch + plane };
        std::memset(scratch, 0, plane * 2);
        std::memset(rgba, 0, plane * 4);

        // 1. cells -> masks (R current floor, G other floors)
        const std::int64_t west = window.westX, north = window.northZ;
        for (const Chunk& chunk : store.chunks())
        {
            const std::int64_t x0 = static_cast<std::int64_t>(chunk.cx) * 32, z0 = static_cast<std::int64_t>(chunk.cz) * 32;
            if (x0 + 32 <= west || x0 >= west + size || z0 + 32 <= north - static_cast<std::int64_t>(size) || z0 >= north)
                continue;
            const bool current = std::fabs(BandCentre(chunk.band) - window.floorY) <= window.floorHalf;
            std::uint8_t* mask = masks[current ? 0 : 1];
            for (int word = 0; word < 16; ++word)
            {
                std::uint64_t bits = chunk.bits[word];
                while (bits != 0)
                {
                    unsigned long bit = 0;
#if defined(_MSC_VER)
                    _BitScanForward64(&bit, bits);
#else
                    bit = static_cast<unsigned long>(__builtin_ctzll(bits));
#endif
                    bits &= bits - 1;
                    const int i = word * 64 + static_cast<int>(bit);
                    const std::int64_t col = x0 + (i & 31) - west;
                    const std::int64_t row = north - 1 - (z0 + (i >> 5));
                    if (col >= 0 && col < size && row >= 0 && row < size)
                        mask[static_cast<std::size_t>(row) * size + static_cast<std::size_t>(col)] = 255;
                }
            }
        }

        // 2. separable max-dilation, k = {90, 217, 255, 217, 90} / 255, rounded per pass:
        //    value = max over d of (a * k(d) + 127) / 255, first along x (in place), then along z
        //    (row by row into the RGBA channel). Rows without a cell stay 0.
        struct Tables
        {
            std::uint8_t k90[256], k217[256];
            Tables()
            {
                for (int a = 0; a < 256; ++a)
                {
                    k90[a] = static_cast<std::uint8_t>((a * 90 + 127) / 255);
                    k217[a] = static_cast<std::uint8_t>((a * 217 + 127) / 255);
                }
            }
        };
        static const Tables kTables;
        const std::uint8_t* k90 = kTables.k90;
        const std::uint8_t* k217 = kTables.k217;
        const auto max8 = [](std::uint8_t a, std::uint8_t b) { return a > b ? a : b; };
        static const std::uint8_t kNoRow[1024] = {};        // above and below the window
        std::uint8_t padded[1024 + 4];
        for (int m = 0; m < 2; ++m)
        {
            std::uint8_t* mask = masks[m];
            bool filled[1024 + 4] = {};                     // filled[y + 2]: row y has a cell
            for (std::uint32_t y = 0; y < size; ++y)
            {
                std::uint8_t* line = mask + static_cast<std::size_t>(y) * size;
                std::uint64_t any = 0;
                for (std::uint32_t x = 0; x < size; x += 8)
                {
                    std::uint64_t v = 0;
                    std::memcpy(&v, line + x, size - x >= 8 ? 8 : size - x);
                    any |= v;
                }
                if (any == 0)
                    continue;
                filled[y + 2] = true;
                padded[0] = padded[1] = padded[size + 2] = padded[size + 3] = 0;
                std::memcpy(padded + 2, line, size);
                for (std::uint32_t x = 0; x < size; ++x)
                {
                    const std::uint8_t* p = padded + x;   // p[2] is texel x
                    line[x] = max8(max8(k90[max8(p[0], p[4])], k217[max8(p[1], p[3])]), p[2]);
                }
            }
            for (std::uint32_t y = 0; y < size; ++y)
            {
                if (std::none_of(filled + y, filled + y + 5, [](bool f) { return f; }))
                    continue;
                const std::uint8_t* rows[5];
                for (int d = -2; d <= 2; ++d)
                {
                    const int yy = static_cast<int>(y) + d;
                    rows[d + 2] = (yy < 0 || yy >= static_cast<int>(size)) ? kNoRow : mask + static_cast<std::size_t>(yy) * size;
                }
                std::uint8_t* out = rgba + static_cast<std::size_t>(y) * size * 4 + m;
                for (std::uint32_t x = 0; x < size; ++x)
                {
                    const std::uint8_t outer = max8(rows[0][x], rows[4][x]), inner = max8(rows[1][x], rows[3][x]);
                    out[static_cast<std::size_t>(x) * 4] = max8(max8(k90[outer], k217[inner]), rows[2][x]);
                }
            }
        }

        // 3. underlay into B (plane 0 of the scratch is free now), A reserved
        int result = 0;
        if (underlay != nullptr)
        {
            std::memset(masks[0], 0, plane);
            try { result = underlay->FillWithTrail(window, rgba, masks[0]) ? 1 : 0; }
            catch (...) { result = -1; }
            if (result != 1)
                std::memset(masks[0], 0, plane);
            for (std::size_t i = 0; i < plane; ++i)
                rgba[i * 4 + 2] = masks[0][i];
        }

        // 4. zero 2 texels at the border (clamp-to-edge sampler)
        const std::size_t rowBytes = static_cast<std::size_t>(size) * 4;
        std::memset(rgba, 0, rowBytes * 2);
        std::memset(rgba + rowBytes * (size - 2), 0, rowBytes * 2);
        for (std::uint32_t y = 2; y + 2 < size; ++y)
        {
            std::uint8_t* line = rgba + rowBytes * y;
            std::memset(line, 0, 8);
            std::memset(line + rowBytes - 8, 0, 8);
        }
        return result;
    }

    // ================================================================== sprites

    int ClassifyStair(const Stair& stair, float floorY)
    {
        if (std::fabs(stair.yLow - floorY) <= kFloorHalf && stair.yHigh > floorY + kFloorHalf)
            return SpriteUp;
        if (std::fabs(stair.yHigh - floorY) <= kFloorHalf && stair.yLow < floorY - kFloorHalf)
            return SpriteDown;
        return -1;
    }

    std::uint32_t BuildSprites(const TrailStore& store, const RasterWindow& window, float px, float pz, Sprite* out, std::uint32_t max)
    {
        struct Candidate { float d; Sprite s; };
        Candidate candidates[kMaxStairs + kMaxExits];
        std::size_t n = 0;
        const float west = static_cast<float>(window.westX), north = static_cast<float>(window.northZ), size = static_cast<float>(window.size);
        const auto inside = [&](float x, float z) { return x >= west && x < west + size && z > north - size && z <= north; };
        for (const Stair& s : store.stairs())
        {
            const int kind = ClassifyStair(s, window.floorY);
            if (kind < 0 || !inside(s.x, s.z) || n >= kMaxStairs + kMaxExits)
                continue;
            candidates[n++] = { Horizontal(px, pz, s.x, s.z), { s.x, s.z, static_cast<std::uint8_t>(kind), s.yLow, s.yHigh } };
        }
        for (const Exit& e : store.exits())
        {
            if (!inside(e.x, e.z) || n >= kMaxStairs + kMaxExits)
                continue;
            candidates[n++] = { Horizontal(px, pz, e.x, e.z), { e.x, e.z, static_cast<std::uint8_t>(e.kind == ExitPortal ? SpritePortal : SpriteExit), e.y, e.y } };
        }
        if (n > max)
        {
            std::nth_element(candidates, candidates + max, candidates + n, [](const Candidate& a, const Candidate& b) { return a.d < b.d; });
            n = max;
        }
        for (std::size_t i = 0; i < n; ++i)
            out[i] = candidates[i].s;
        return static_cast<std::uint32_t>(n);
    }

    // ================================================================== file format

    std::size_t FileSize(std::size_t chunks, std::size_t stairs, std::size_t exits)
    {
        return kHeaderSize + chunks * kChunkRecord + stairs * kStairRecord + exits * kExitRecord;
    }

    void Serialize(const TrailStore& store, const std::string& key, std::vector<std::uint8_t>& out)
    {
        // Allocates (out, the sort order); the runtime calls it on the I/O worker.
        out.resize(FileSize(store.chunks().size(), store.stairs().size(), store.exits().size()));
        std::uint8_t* p = out.data();
        const char magic[8] = { 'E', 'M', 'C', 'A', 'V', 'E', '0', '1' };
        std::memcpy(p, magic, 8);
        p += 8;
        p = PutU32(p, store.chunks().size() > kMaxChunksV1 ? 2 : 1);
        p = PutU32(p, kHeaderSize);
        for (std::size_t i = 0; i < 32; ++i)
            *p++ = i < key.size() ? static_cast<std::uint8_t>(key[i]) : 0;
        p = PutU32(p, static_cast<std::uint32_t>(store.chunks().size()));
        p = PutU32(p, static_cast<std::uint32_t>(store.stairs().size()));
        p = PutU16(p, static_cast<std::uint16_t>(store.exits().size()));
        p = PutU16(p, 0);
        p = PutU32(p, 0);                                   // CRC, below
        // Oldest first, so a load (touch = load order) keeps the eviction order.
        std::vector<const Chunk*> chunks;
        chunks.reserve(store.chunks().size());
        for (const Chunk& c : store.chunks())
            chunks.push_back(&c);
        std::sort(chunks.begin(), chunks.end(), [](const Chunk* a, const Chunk* b) { return a->touch < b->touch; });
        for (const Chunk* c : chunks)
        {
            p = PutU16(p, static_cast<std::uint16_t>(c->cx));
            p = PutU16(p, static_cast<std::uint16_t>(c->cz));
            p = PutU16(p, static_cast<std::uint16_t>(c->band));
            p = PutU16(p, c->flags);
            for (int i = 0; i < 16; ++i)
                p = PutU64(p, c->bits[i]);
        }
        for (const Stair& s : store.stairs())
        {
            p = PutF32(p, s.x); p = PutF32(p, s.z); p = PutF32(p, s.yLow); p = PutF32(p, s.yHigh);
        }
        for (const Exit& e : store.exits())
        {
            p = PutF32(p, e.x); p = PutF32(p, e.y); p = PutF32(p, e.z);
            *p++ = e.kind; *p++ = 0; *p++ = 0; *p++ = 0;
        }
        std::uint32_t crc = MinimapLayers::Crc32(out.data(), 60);
        crc = MinimapLayers::Crc32(out.data() + kHeaderSize, out.size() - kHeaderSize, crc);
        for (int i = 0; i < 4; ++i)
            out[60 + static_cast<std::size_t>(i)] = static_cast<std::uint8_t>(crc >> (8 * i));
    }

    ParseStatus Parse(const std::uint8_t* data, std::size_t size, const std::string& key, TrailStore& out, std::string& error)
    {
        out.Clear();
        char text[160];
        if (data == nullptr || size < kHeaderSize)
        {
            std::snprintf(text, sizeof(text), "size %zu (want at least %u)", size, kHeaderSize);
            error = text;
            return ParseStatus::Invalid;
        }
        if (std::memcmp(data, "EMCAVE01", 8) != 0)
        {
            error = "bad magic";
            return ParseStatus::Invalid;
        }
        const std::uint32_t version = GetU32(data + 8);
        if (version > kFileVersion)
        {
            std::snprintf(text, sizeof(text), "version %u (newer mod)", version);
            error = text;
            return ParseStatus::Newer;
        }
        if (version == 0)
        {
            std::snprintf(text, sizeof(text), "version %u", version);
            error = text;
            return ParseStatus::Invalid;
        }
        if (GetU32(data + 12) != kHeaderSize)
        {
            std::snprintf(text, sizeof(text), "header size %u (want %u)", GetU32(data + 12), kHeaderSize);
            error = text;
            return ParseStatus::Invalid;
        }
        char stored[33] = {};
        std::memcpy(stored, data + 16, 32);
        bool padded = true;
        for (std::size_t i = std::strlen(stored); i < 32; ++i)
            padded = padded && data[16 + i] == 0;
        if (!padded || key.size() > 32 || key != stored)
        {
            error = "world key mismatch";
            return ParseStatus::Invalid;
        }
        const std::uint32_t chunks = GetU32(data + 48), stairs = GetU32(data + 52);
        const std::uint32_t exits = GetU16(data + 56);
        if (chunks > (version == 1 ? kMaxChunksV1 : kMaxChunks) || stairs > kMaxStairs || exits > kMaxExits || GetU16(data + 58) != 0)
        {
            std::snprintf(text, sizeof(text), "counts %u/%u/%u over the limits", chunks, stairs, exits);
            error = text;
            return ParseStatus::Invalid;
        }
        const std::size_t want = FileSize(chunks, stairs, exits);
        if (size != want)
        {
            std::snprintf(text, sizeof(text), "size %zu (want %zu)", size, want);
            error = text;
            return ParseStatus::Invalid;
        }
        const std::uint32_t storedCrc = GetU32(data + 60);
        std::uint32_t crc = MinimapLayers::Crc32(data, 60);
        crc = MinimapLayers::Crc32(data + kHeaderSize, size - kHeaderSize, crc);
        if (crc != storedCrc)
        {
            error = "crc mismatch (stored " + Hex32(storedCrc) + ", computed " + Hex32(crc) + ")";
            return ParseStatus::Invalid;
        }
        const std::uint8_t* p = data + kHeaderSize;
        for (std::uint32_t i = 0; i < chunks; ++i, p += kChunkRecord)
        {
            Chunk c;
            c.cx = static_cast<std::int16_t>(GetU16(p));
            c.cz = static_cast<std::int16_t>(GetU16(p + 2));
            c.band = static_cast<std::int16_t>(GetU16(p + 4));
            c.flags = GetU16(p + 6);
            if (c.cx < -kChunkLimit || c.cx > kChunkLimit || c.cz < -kChunkLimit || c.cz > kChunkLimit || c.band < -kBandLimit || c.band > kBandLimit)
            {
                std::snprintf(text, sizeof(text), "chunk %u out of range (%d/%d/%d)", i, c.cx, c.cz, c.band);
                error = text;
                out.Clear();
                return ParseStatus::Invalid;
            }
            for (int w = 0; w < 16; ++w)
                c.bits[w] = GetU64(p + 8 + 8 * w);
            out.AddLoadedChunk(c);
        }
        for (std::uint32_t i = 0; i < stairs; ++i, p += kStairRecord)
        {
            Stair s;
            s.x = GetF32(p); s.z = GetF32(p + 4); s.yLow = GetF32(p + 8); s.yHigh = GetF32(p + 12);
            if (!Finite(s.x) || !Finite(s.z) || !Finite(s.yLow) || !Finite(s.yHigh) || s.yLow > s.yHigh)
            {
                std::snprintf(text, sizeof(text), "stair %u invalid", i);
                error = text;
                out.Clear();
                return ParseStatus::Invalid;
            }
            out.AddLoadedStair(s);
        }
        for (std::uint32_t i = 0; i < exits; ++i, p += kExitRecord)
        {
            Exit e;
            e.x = GetF32(p); e.y = GetF32(p + 4); e.z = GetF32(p + 8); e.kind = p[12];
            if (!Finite(e.x) || !Finite(e.y) || !Finite(e.z) || e.kind > ExitPortal)
            {
                std::snprintf(text, sizeof(text), "exit %u invalid", i);
                error = text;
                out.Clear();
                return ParseStatus::Invalid;
            }
            out.AddLoadedExit(e);
        }
        out.SetDirty(false);
        error.clear();
        return ParseStatus::Ok;
    }

    namespace
    {
        bool ReadAll(const std::wstring& path, std::vector<std::uint8_t>& bytes, bool& missing, std::string& error)
        {
            missing = false;
            bytes.clear();
            const HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (file == INVALID_HANDLE_VALUE)
            {
                const DWORD code = GetLastError();
                missing = code == ERROR_FILE_NOT_FOUND || code == ERROR_PATH_NOT_FOUND;
                error = "open error " + std::to_string(code);
                return false;
            }
            LARGE_INTEGER size{};
            bool ok = GetFileSizeEx(file, &size) != 0;
            if (ok && static_cast<std::uint64_t>(size.QuadPart) > kMaxFileBytes)
            {
                error = "size " + std::to_string(size.QuadPart) + " (over 4 MB)";
                ok = false;
            }
            else if (ok)
            {
                bytes.resize(static_cast<std::size_t>(size.QuadPart));
                DWORD read = 0;
                ok = bytes.empty() || (ReadFile(file, bytes.data(), static_cast<DWORD>(bytes.size()), &read, nullptr) != 0 && read == bytes.size());
                if (!ok)
                    error = "read error " + std::to_string(GetLastError());
            }
            CloseHandle(file);
            return ok;
        }
    }

    void LoadWorld(const std::wstring& dir, const std::string& key, LoadOutcome& out)
    {
        out.kind = LoadOutcome::Kind::Missing;
        out.reason.clear();
        out.keptBad = out.usedBak = false;
        out.bakReason.clear();
        out.bytes = 0;
        out.store.Clear();
        const std::wstring base = dir + L"\\" + Widen(key);
        std::vector<std::uint8_t> bytes;
        bool missing = false;
        std::string error;
        if (!ReadAll(base + L".bin", bytes, missing, error))
        {
            if (missing)
                return;                                     // a new world (a .bak alone is not used)
            if (error.compare(0, 5, "size ") != 0)
            {
                out.kind = LoadOutcome::Kind::ReadError;
                out.reason = error;
                return;
            }
            out.kind = LoadOutcome::Kind::Corrupt;          // too large: invalid like any bad file
            out.reason = error;
        }
        else
        {
            const ParseStatus status = Parse(bytes.data(), bytes.size(), key, out.store, error);
            if (status == ParseStatus::Ok)
            {
                out.kind = LoadOutcome::Kind::Loaded;
                out.bytes = bytes.size();
                return;
            }
            if (status == ParseStatus::Newer)
            {
                out.kind = LoadOutcome::Kind::Newer;        // never renamed, never overwritten
                out.reason = error;
                out.store.Clear();
                return;
            }
            out.kind = LoadOutcome::Kind::Corrupt;
            out.reason = error;
        }
        out.store.Clear();
        out.keptBad = MoveFileExW((base + L".bin").c_str(), (base + L".bad").c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
        if (ReadAll(base + L".bak", bytes, missing, error))
        {
            const ParseStatus status = Parse(bytes.data(), bytes.size(), key, out.store, error);
            if (status == ParseStatus::Ok)
            {
                out.usedBak = true;
                out.bytes = bytes.size();
                out.store.SetDirty(true);                   // the .bin is gone: write it again
                return;
            }
            out.store.Clear();
            out.bakReason = error;
        }
        else if (!missing)
            out.bakReason = error;
    }

    namespace
    {
        std::atomic<ReplaceHook> s_replaceHook{ nullptr };
    }

    void SetReplaceHookForTest(ReplaceHook hook)
    {
        s_replaceHook.store(hook);
    }

    namespace
    {
        constexpr std::size_t kVersionAt = 8;

        std::uint32_t FileVersion(const std::wstring& path) // 0: no trail file
        {
            const HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (file == INVALID_HANDLE_VALUE)
                return 0;
            std::uint8_t header[kVersionAt + 4] = {};
            DWORD read = 0;
            const bool ok = ReadFile(file, header, sizeof(header), &read, nullptr) != 0 && read == sizeof(header) && std::memcmp(header, "EMCAVE01", 8) == 0;
            CloseHandle(file);
            return ok ? GetU32(header + kVersionAt) : 0;
        }

        // v1\<key>.bin: the world's last version 1 file, for a way back to 1.0.0. It is the .bak when a
        // damaged .bin was put aside.
        bool KeepVersion1(const std::wstring& dir, const std::wstring& name, std::string& error)
        {
            const std::wstring folder = dir + L"\\v1", kept = folder + L"\\" + name + L".bin", tmp = kept + L".tmp";
            if (GetFileAttributesW(kept.c_str()) != INVALID_FILE_ATTRIBUTES)
                return true;
            std::wstring source = dir + L"\\" + name + L".bin";
            if (FileVersion(source) != 1)
                source = dir + L"\\" + name + L".bak";
            if (FileVersion(source) != 1)
                return true;
            if ((CreateDirectoryW(folder.c_str(), nullptr) || GetLastError() == ERROR_ALREADY_EXISTS) &&
                CopyFileW(source.c_str(), tmp.c_str(), FALSE) && MoveFileExW(tmp.c_str(), kept.c_str(), MOVEFILE_WRITE_THROUGH))
                return true;
            error = "keeping the version 1 file: error " + std::to_string(GetLastError());
            return false;
        }
    }

    bool SaveWorld(const std::wstring& dir, const std::string& key, const std::vector<std::uint8_t>& bytes, std::string& error)
    {
        if (!CreateDirectoryW(dir.c_str(), nullptr) && GetLastError() != ERROR_ALREADY_EXISTS)
        {
            error = "CreateDirectoryW error " + std::to_string(GetLastError());
            return false;
        }
        const std::wstring base = dir + L"\\" + Widen(key);
        if (bytes.size() >= kHeaderSize && GetU32(bytes.data() + kVersionAt) > 1 && !KeepVersion1(dir, Widen(key), error))
            return false;
        const std::wstring bin = base + L".bin", tmp = base + L".bin.tmp", bak = base + L".bak";
        const HANDLE file = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file == INVALID_HANDLE_VALUE)
        {
            error = "CreateFileW error " + std::to_string(GetLastError());
            return false;
        }
        DWORD written = 0;
        bool ok = WriteFile(file, bytes.data(), static_cast<DWORD>(bytes.size()), &written, nullptr) != 0 && written == bytes.size();
        if (!ok)
            error = "WriteFile error " + std::to_string(GetLastError());
        if (ok && !FlushFileBuffers(file))
        {
            error = "FlushFileBuffers error " + std::to_string(GetLastError());
            ok = false;
        }
        CloseHandle(file);
        if (ok)
        {
            if (GetFileAttributesW(bin.c_str()) != INVALID_FILE_ATTRIBUTES)
            {
                const ReplaceHook hook = s_replaceHook.load();
                ok = (hook != nullptr ? hook(bin.c_str(), tmp.c_str(), bak.c_str())
                                      : ReplaceFileW(bin.c_str(), tmp.c_str(), bak.c_str(), REPLACEFILE_IGNORE_MERGE_ERRORS, nullptr, nullptr)) != 0;
                if (!ok)
                {
                    error = "ReplaceFileW error " + std::to_string(GetLastError());
                    // ERROR_UNABLE_TO_MOVE_REPLACEMENT_2 (1177; antivirus or a sync tool holding the .tmp):
                    // the old file is already <key>.bak and the new one still <key>.bin.tmp. Never leave the
                    // world without a <key>.bin (a missing .bin starts the world empty): move the new one
                    // in, else the old one back.
                    if (GetFileAttributesW(bin.c_str()) == INVALID_FILE_ATTRIBUTES)
                    {
                        if (MoveFileExW(tmp.c_str(), bin.c_str(), MOVEFILE_WRITE_THROUGH) != 0)
                        {
                            ok = true;
                            error.clear();
                        }
                        else if (MoveFileExW(bak.c_str(), bin.c_str(), MOVEFILE_WRITE_THROUGH) != 0)
                            error += " (previous file restored)";
                    }
                }
            }
            else
            {
                ok = MoveFileExW(tmp.c_str(), bin.c_str(), MOVEFILE_WRITE_THROUGH) != 0;
                if (!ok)
                    error = "MoveFileExW error " + std::to_string(GetLastError());
            }
        }
        if (!ok)
            DeleteFileW(tmp.c_str());
        return ok;
    }

    // ================================================================== world key

    const char* KeySourceName(KeySource source)
    {
        switch (source)
        {
        case KeySource::Config: return "config";
        case KeySource::Log: return "log";
        case KeySource::Online: return "online";
        case KeySource::Default: return "default";
        default: return "none";
        }
    }

    std::string SanitizeWorldKey(const std::string& value)
    {
        std::string out;
        for (const char raw : value)
        {
            if (out.size() >= 32)
                break;
            char ch = raw;
            if (ch >= 'A' && ch <= 'Z')
                ch = static_cast<char>(ch - 'A' + 'a');
            const bool ok = (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '_' || ch == '-';
            out.push_back(ok ? ch : '_');
        }
        return out == "auto" ? std::string() : out;
    }

    namespace
    {
        std::size_t LatestOf(const char* text, std::size_t size, const char* const* patterns, std::size_t count, std::size_t* which = nullptr)
        {
            const std::string_view view(text, size);
            std::size_t latest = std::string::npos;
            for (std::size_t i = 0; i < count; ++i)
            {
                const std::size_t found = view.rfind(patterns[i]);
                if (found != std::string::npos && (latest == std::string::npos || found > latest))
                {
                    latest = found;
                    if (which != nullptr)
                        *which = i;
                }
            }
            return latest;
        }
    }

    KeySource WorldKeyFromLog(const char* text, std::size_t size, std::string& key)
    {
        key.clear();
        if (text == nullptr || size == 0)
            return KeySource::None;
        static const char* const kLeft[] = {
            "[SessionPlayer] finished transition from 'Local_InSession' to 'Local'",
            "[Session] finished transition from 'Client_Online' to 'Lobby'",
            "[play] start destruction step Session" };
        static const char* const kJoin[] = {
            "[SessionPlayer] finished transition from 'Local' to 'Local_InSession'",
            "[Session] finished transition from 'Lobby' to 'Client_Online'",
            "[play] start creation step LoadingScreenDone" };
        static const char kSlot[] = "[play] Load local save Slot: '";
        const std::size_t left = LatestOf(text, size, kLeft, 3);
        const std::size_t slot = std::string_view(text, size).rfind(kSlot);
        if (slot != std::string::npos && (left == std::string::npos || slot > left))
        {
            std::size_t p = slot + sizeof(kSlot) - 1;
            std::string digits;
            while (p < size && digits.size() < 6 && text[p] >= '0' && text[p] <= '9')
                digits.push_back(text[p++]);
            if (!digits.empty())
            {
                key = "local-" + digits;
                return KeySource::Log;
            }
        }
        std::size_t which = 0;
        const std::size_t join = LatestOf(text, size, kJoin, 3, &which);
        if (join != std::string::npos && which == 1 && (left == std::string::npos || join > left))
        {
            key = "online";
            return KeySource::Online;
        }
        return KeySource::None;
    }

    KeySource ResolveWorldKey(const char* tail, std::size_t size, std::uint32_t now, WorldKeyWait& wait, FullLogReader readFull, void* ctx,
        std::string& key)
    {
        KeySource source = WorldKeyFromLog(tail, size, key);
        if (source != KeySource::None)
            return source;
        if (wait.onlineSince == 0)
            wait.onlineSince = now == 0 ? 1 : now;
        // signed: tick 0 is stored as 1, so "now" can be one behind the start
        if (wait.fullRead || static_cast<std::int32_t>(now - wait.onlineSince) < 60000)
            return KeySource::None;
        wait.fullRead = true;
        std::string full;
        if (readFull != nullptr && readFull(ctx, full))
            source = WorldKeyFromLog(full.data(), full.size(), key);
        if (source == KeySource::None)
        {
            key = "default";
            source = KeySource::Default;
        }
        return source;
    }

    // ================================================================== log lines

    std::size_t FormatReadyLine(char* out, std::size_t size, const char* world, KeySource source, const char* file, const char* key,
        int zoom, ViewMode mode, const char* renderer, const char* layout)
    {
        Line line(out, size);
        line.Add("[Minimap] cave map ready | world=%s (%s) | file=%s | key=%s | zoom=%d | view=%s | renderer=%s | layout=%s", world,
            KeySourceName(source), file, key, zoom, ViewModeName(mode), renderer, layout != nullptr ? layout : "none");
        return line.Length();
    }

    std::size_t FormatWorldLine(char* out, std::size_t size, const char* world, KeySource source)
    {
        Line line(out, size);
        line.Add("[Minimap] cave map world | key=%s | source=%s", world, KeySourceName(source));
        return line.Length();
    }

    std::size_t FormatViewLine(char* out, std::size_t size, const ViewChange& change, ViewMode mode, bool haveFloor, float floorY,
        float x, float y, float z, std::size_t chunks)
    {
        Line line(out, size);
        line.Add("[Minimap] cave view=%s (was %s) | reason=%s | mode=%s", change.cave ? "cave" : "surface", change.cave ? "surface" : "cave",
            change.reason, ViewModeName(mode));
        if (change.cave && haveFloor)
            line.Add(" | floor_y=%.1f", floorY);
        line.Add(" | player=%.1f/%.1f/%.1f | chunks=%zu", x, y, z, chunks);
        return line.Length();
    }

    std::size_t FormatModeLine(char* out, std::size_t size, ViewMode mode, const char* key)
    {
        Line line(out, size);
        line.Add("[Minimap] cave view mode=%s | key=%s", ViewModeName(mode), key);
        return line.Length();
    }

    std::size_t FormatModeAutoLine(char* out, std::size_t size, ViewMode was, const char* reason, bool caveShown)
    {
        Line line(out, size);
        line.Add("[Minimap] cave view mode=auto (was %s) | reason=%s | view=%s", ViewModeName(was), reason, caveShown ? "cave" : "surface");
        return line.Length();
    }

    std::string DescribeLoaded(const LoadOutcome& outcome)
    {
        char text[160];
        switch (outcome.kind)
        {
        case LoadOutcome::Kind::Loaded:
            std::snprintf(text, sizeof(text), "loaded %zu chunks, %zu stairs, %zu exits (%.1f KB)", outcome.store.chunks().size(),
                outcome.store.stairs().size(), outcome.store.exits().size(), outcome.bytes / 1024.0);
            return text;
        case LoadOutcome::Kind::Missing:
            return "new";
        case LoadOutcome::Kind::Newer:
            return "newer (saving off)";
        case LoadOutcome::Kind::ReadError:
            return "read error (memory only)";
        default:
            if (outcome.usedBak)
            {
                std::snprintf(text, sizeof(text), "from .bak %zu chunks, %zu stairs, %zu exits (%.1f KB)", outcome.store.chunks().size(),
                    outcome.store.stairs().size(), outcome.store.exits().size(), outcome.bytes / 1024.0);
                return text;
            }
            return "corrupt (starting empty)";
        }
    }

    std::size_t FormatFileLine(char* out, std::size_t size, const char* world, const LoadOutcome& outcome)
    {
        Line line(out, size);
        line.Add("[Minimap] cave map file | world=%s | result=", world);
        switch (outcome.kind)
        {
        case LoadOutcome::Kind::Newer:
            line.Add("newer (%s) | file kept | saving off for this world", outcome.reason.c_str());
            break;
        case LoadOutcome::Kind::ReadError:
            line.Add("read error (%s) | keeping the trail in memory", outcome.reason.c_str());
            break;
        default:
            line.Add("corrupt (%s) | %s", outcome.reason.c_str(), outcome.keptBad ? "kept as .bad" : "not renamed");
            if (outcome.usedBak)
                line.Add(" | using .bak (%zu chunks)", outcome.store.chunks().size());
            else if (!outcome.bakReason.empty())
                line.Add(" | .bak unusable (%s) | starting empty", outcome.bakReason.c_str());
            else
                line.Add(" | no .bak | starting empty");
            break;
        }
        return line.Length();
    }

    std::size_t FormatSavedLine(char* out, std::size_t size, const char* world, std::size_t chunks, std::size_t stairs, std::size_t exits,
        std::uint64_t bytes, bool first)
    {
        Line line(out, size);
        line.Add("[Minimap] cave map saved | world=%s | %zu chunks, %zu stairs, %zu exits | %.1f KB", world, chunks, stairs, exits, bytes / 1024.0);
        if (first)
            line.Add(" | first save this session");
        return line.Length();
    }

    std::size_t FormatSaveFailedLine(char* out, std::size_t size, const char* world, const char* reason)
    {
        Line line(out, size);
        line.Add("[Minimap] cave map save failed | world=%s | reason=%s | keeping the trail in memory", world, reason);
        return line.Length();
    }

    std::size_t FormatSaveSkippedLine(char* out, std::size_t size, const char* world, const char* reason)
    {
        Line line(out, size);
        line.Add("[Minimap] cave map save skipped at session end | world=%s | reason=%s | the trail since the last save is lost", world, reason);
        return line.Length();
    }

    std::size_t FormatSaveUnconfirmedLine(char* out, std::size_t size, const char* world, std::uint32_t waitedMs)
    {
        Line line(out, size);
        line.Add("[Minimap] cave map save not confirmed at session end | world=%s | waited %u ms | the worker is still writing", world, waitedMs);
        return line.Length();
    }

    std::size_t FormatReadRetryLine(char* out, std::size_t size, const char* world, const char* reason, std::uint32_t attempt,
        std::uint32_t attempts, std::uint32_t delayMs)
    {
        Line line(out, size);
        line.Add("[Minimap] cave map file | world=%s | result=read error (%s) | retry %u of %u in %.0f s | not saving until it is read", world,
            reason, attempt, attempts, delayMs / 1000.0);
        return line.Length();
    }

    std::size_t FormatSavingOnLine(char* out, std::size_t size, const char* world, const char* file)
    {
        Line line(out, size);
        line.Add("[Minimap] cave map saving on | world=%s | file=%s", world, file);
        return line.Length();
    }

    std::size_t FormatFullLine(char* out, std::size_t size, const char* world)
    {
        Line line(out, size);
        line.Add("[Minimap] cave map full | world=%s | limit %zu chunks | oldest evicted", world, kMaxChunks);
        return line.Length();
    }

    std::size_t FormatOffLine(char* out, std::size_t size, const char* reason)
    {
        Line line(out, size);
        line.Add("[Minimap] cave map off | reason=%s", reason);
        return line.Length();
    }

    std::size_t FormatKeyLine(char* out, std::size_t size, const char* raw, std::uint32_t fallbackVk)
    {
        Line line(out, size);
        line.Add("[Minimap] cave view key | cave_view_key \"%s\" rejected (F1, F12, Numpad *, the toggle key or unknown); using %s",
            raw, KeyName(fallbackVk));
        return line.Length();
    }

    std::size_t FormatFloorLine(char* out, std::size_t size, float floorY, float wasY, float x, float y, float z)
    {
        Line line(out, size);
        line.Add("[Minimap] cave floor | floor_y=%.1f (was %.1f) | player=%.1f/%.1f/%.1f", floorY, wasY, x, y, z);
        return line.Length();
    }

    std::size_t FormatStairLine(char* out, std::size_t size, float x, float z, float yFrom, float yTo, std::uint32_t stairs)
    {
        Line line(out, size);
        line.Add("[Minimap] cave stair | dir=%s | at=%.1f/%.1f | y=%.1f..%.1f | stairs=%u", yTo > yFrom ? "up" : "down", x, z, yFrom, yTo, stairs);
        return line.Length();
    }

    std::size_t FormatExitLine(char* out, std::size_t size, std::uint8_t kind, float x, float y, float z, std::uint32_t exits)
    {
        Line line(out, size);
        line.Add("[Minimap] cave exit | kind=%s | at=%.1f/%.1f/%.1f | exits=%u", kind == ExitPortal ? "portal" : "mouth", x, y, z, exits);
        return line.Length();
    }

    std::size_t FormatSummaryLine(char* out, std::size_t size, const Summary& s)
    {
        Line line(out, size);
        line.Add("[Minimap] cave map summary | view=cave for %us | samples=%u recorded=%u cells=+%u chunks=%u | raster builds=%u max=%.2fms | "
            "update max=%.2fms mean=%.2fms | uploads=%u | dropped=%u", s.viewSeconds, s.samples, s.recorded, s.cells, s.chunks, s.rasterBuilds,
            s.rasterMaxMs, s.updateMaxMs, s.updateMeanMs, s.uploads, s.dropped);
        return line.Length();
    }

    // ================================================================== runtime

    namespace
    {
        // Scoped SRW locks (docs/cave-map.md 4). Every lock of the runtime is released on every path,
        // an exception (bad_alloc) included, and nothing allocates while the publish or the I/O lock
        // is held: the failure path (SetBroken, ResetSession, Shutdown) can always take them again.
        struct Adopt {};
        class Exclusive
        {
        public:
            explicit Exclusive(SRWLOCK& lock) : m_lock(lock) { AcquireSRWLockExclusive(&m_lock); }
            ~Exclusive() { Unlock(); }
            void Unlock()
            {
                if (m_held)
                {
                    m_held = false;
                    ReleaseSRWLockExclusive(&m_lock);
                }
            }
            void Lock()
            {
                if (!m_held)
                {
                    AcquireSRWLockExclusive(&m_lock);
                    m_held = true;
                }
            }
            Exclusive(const Exclusive&) = delete;
            Exclusive& operator=(const Exclusive&) = delete;

        private:
            SRWLOCK& m_lock;
            bool m_held = true;
        };
        class Shared
        {
        public:
            explicit Shared(SRWLOCK& lock) : m_lock(lock) { AcquireSRWLockShared(&m_lock); }
            Shared(SRWLOCK& lock, Adopt) : m_lock(lock) {}  // already acquired (TryAcquireSRWLockShared)
            ~Shared() { ReleaseSRWLockShared(&m_lock); }
            Shared(const Shared&) = delete;
            Shared& operator=(const Shared&) = delete;

        private:
            SRWLOCK& m_lock;
        };

        constexpr std::uint32_t kLoadAttempts = 4;         // a read error is tried again 3 times (2, 4, 8 s later)
        constexpr std::uint32_t kLeftSaveMinMs = 10000;    // the save on leaving the cave view: at most every 10 s
        constexpr std::int32_t kWindowMove = 12;           // the raster window moves when the player is > 12 m off centre

        // Config and the present-visible flags.
        SRWLOCK s_configLock = SRWLOCK_INIT;
        Config s_config;                                    // guarded by s_configLock
        std::atomic<bool> s_enabled{ true };
        std::atomic<bool> s_pergament{ true };
        std::atomic<bool> s_broken{ false };
        std::atomic<int> s_mode{ static_cast<int>(ViewMode::Auto) };
        std::atomic<bool> s_autoCave{ false };
        std::atomic<std::uint32_t> s_viewKey{ 0x76 };
        std::atomic<std::uint32_t> s_uploads{ 0 };
        std::atomic<bool> s_keyOffLogged{ false }, s_keyClassicLogged{ false };

        // Update thread and ResetSession.
        SRWLOCK s_runtimeLock = SRWLOCK_INIT;
        struct Runtime
        {
            Core core;
            std::uint32_t generation = 0;
            bool generationSet = false;
            std::string noteKey;                            // from the game log (NoteWorldKey)
            KeySource noteSource = KeySource::None;
            std::string mergeInto;                          // the key noteKey goes into (MergeIntoWorld)
            std::string key;                                // the world of this session
            KeySource keySource = KeySource::None;
            enum class Load : std::uint8_t { None, Pending, Done } load = Load::None;
            std::uint32_t loadSession = 0;
            bool loadSkipped = false;                       // Done without reading: cave_map_save was false
            bool lateLoad = false;                          // the load after cave_map_save was switched on
            std::uint32_t loadAttempts = 0;                 // read errors of this world so far
            bool loadWait = false;                          // a read error: the next try at loadRetryTick + loadRetryDelay
            std::uint32_t loadRetryTick = 0, loadRetryDelay = 0;
            bool saveOff = false;                           // a newer or unreadable file: never overwritten
            bool readyLogged = false;
            std::string fileText;
            bool firstSave = true, saveFailLogged = false, saveRequested = false;
            bool haveLastSave = false;
            std::uint32_t lastSaveTick = 0;
            TrailStore saveCopy;                            // copied for a save, swapped with s_saveStore
            bool prevShown = false;
            std::vector<std::uint8_t> back, scratch;
            std::vector<std::uint16_t> planes;              // RasterizeLevels
            bool built = false;
            bool builtLevels = false;                       // the last raster has all levels
            RasterWindow window;
            std::uint64_t builtVersion = 0;
            std::uint32_t builtFloorSerial = 0;
            bool builtShown = false;
            bool underlayOff = false, underlayOn = false;
            Sprite sprites[kMaxSprites];
            std::uint32_t spriteCount = 0;
            bool floorLogged = false, stairLogged = false, exitLogged = false;
            std::uint32_t lastFloorLine = 0, lastStairLine = 0, lastExitLine = 0;
            bool fullLogged = false;
            bool summaryActive = false;
            std::uint32_t shownSince = 0, summaryTick = 0;
            std::uint32_t rasterBuilds = 0, dropped = 0;
            double rasterMaxMs = 0.0, updateMaxMs = 0.0, updateSumMs = 0.0;
            std::uint32_t updateCount = 0;
            std::vector<Sample> injected;
            ViewTrace trace;
        };
        Runtime* s_rt = nullptr;                            // created on the first Update or NoteWorldKey, freed by Shutdown
        std::uint32_t s_session = 1;                        // guarded by s_runtimeLock; bumps on ResetSession

        // Publish (present thread reads with TryAcquire shared). s_front is written only by the Update
        // thread (and Shutdown under the runtime lock), always under the exclusive publish lock.
        SRWLOCK s_publishLock = SRWLOCK_INIT;
        std::vector<std::uint8_t> s_front;
        bool s_haveRaster = false;
        std::uint64_t s_rasterVersion = 0;
        std::uint64_t s_firstVersion = 1;                   // the first raster version of the current session
        PresentFrame s_published;
        bool s_frontLevels = false;                         // of s_front: PublishedRaster
        float s_frontFloorY = 0.0f;

        // I/O worker.
        SRWLOCK s_ioLock = SRWLOCK_INIT;
        CONDITION_VARIABLE s_ioWake = CONDITION_VARIABLE_INIT;
        CONDITION_VARIABLE s_ioDone = CONDITION_VARIABLE_INIT;
        HANDLE s_ioThread = nullptr;
        bool s_ioStop = false, s_ioBusy = false;
        bool s_loadPending = false;
        std::wstring s_loadDir;
        std::string s_loadKey;
        std::uint32_t s_loadJobSession = 0;
        std::unique_ptr<LoadOutcome> s_loadResult;
        std::uint32_t s_loadResultSession = 0;
        bool s_savePending = false, s_saveDone = false, s_saveOk = false;
        std::wstring s_saveDir;
        std::string s_saveKey, s_saveError;
        TrailStore s_saveStore;                             // swapped in by the Update thread only while no save is pending
        std::size_t s_saveSize = 0;                         // bytes of the finished save's file
        std::wstring s_storageDir;
        bool s_storageResolved = false;

        DWORD WINAPI IoWorker(void*)
        {
            SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_IDLE);
            // Under the lock only swaps, flags and moves (no allocation); the file work runs inside a
            // try. An exception escaping this thread would end the game process.
            Exclusive lock(s_ioLock);
            for (;;)
            {
                while (!s_ioStop && !s_loadPending && !s_savePending)
                    SleepConditionVariableSRW(&s_ioWake, &s_ioLock, INFINITE, 0);
                if (s_loadPending)
                {
                    std::wstring dir;
                    std::string key;
                    dir.swap(s_loadDir);
                    key.swap(s_loadKey);
                    const std::uint32_t session = s_loadJobSession;
                    s_loadPending = false;
                    s_ioBusy = true;
                    lock.Unlock();
                    std::unique_ptr<LoadOutcome> outcome;
                    try
                    {
                        outcome = std::make_unique<LoadOutcome>();
                        LoadWorld(dir, key, *outcome);
                    }
                    catch (...)
                    {
                        outcome.reset();
                    }
                    lock.Lock();
                    s_loadResult = std::move(outcome);
                    s_loadResultSession = s_loadResult ? session : (session | 0x80000000u);   // failed: memory only
                    s_ioBusy = false;
                    WakeAllConditionVariable(&s_ioDone);
                    continue;
                }
                if (s_savePending)
                {
                    std::wstring dir;
                    std::string key;
                    dir.swap(s_saveDir);
                    key.swap(s_saveKey);
                    s_ioBusy = true;
                    lock.Unlock();
                    std::string error;
                    std::vector<std::uint8_t> bytes;
                    bool ok = false;
                    try
                    {
                        Serialize(s_saveStore, key, bytes);
                        ok = SaveWorld(dir, key, bytes, error);
                    }
                    catch (...)
                    {
                        ok = false;
                        error.clear();                      // reported as "exception"
                    }
                    lock.Lock();
                    s_savePending = false;
                    s_saveDone = true;
                    s_saveOk = ok;
                    s_saveSize = bytes.size();
                    s_saveError.swap(error);
                    s_ioBusy = false;
                    WakeAllConditionVariable(&s_ioDone);
                    continue;
                }
                if (s_ioStop)
                    break;
            }
            return 0;
        }

        // s_ioLock held.
        bool EnsureWorkerLocked()
        {
            if (s_ioThread != nullptr)
                return true;
            s_ioStop = false;
            s_ioThread = CreateThread(nullptr, 0, &IoWorker, nullptr, 0, nullptr);
            return s_ioThread != nullptr;
        }

        std::wstring ResolveStorage()
        {
            if (s_storageResolved)
                return s_storageDir;
            s_storageResolved = true;
            HMODULE module = nullptr;
            if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                reinterpret_cast<LPCWSTR>(&ResolveStorage), &module))
                return s_storageDir;
            wchar_t path[MAX_PATH] = {};
            const DWORD length = GetModuleFileNameW(module, path, MAX_PATH);
            if (length == 0 || length >= MAX_PATH)
                return s_storageDir;
            std::wstring folder(path, length);
            const std::size_t slash = folder.find_last_of(L"\\/");
            if (slash == std::wstring::npos)
                return s_storageDir;
            s_storageDir = folder.substr(0, slash) + L"\\cave_trails";
            return s_storageDir;
        }

        Config ReadConfig()
        {
            Shared lock(s_configLock);
            return s_config;
        }

        void Emit(LogSink sink, const char* text)
        {
            if (sink != nullptr && text != nullptr && text[0] != '\0')
                sink(text);
        }

        const char* WorldName(const Runtime& rt)
        {
            return rt.key.empty() ? "pending" : rt.key.c_str();
        }

        // Publishes the session reset to the present thread.
        void ClearPublished()
        {
            Exclusive publish(s_publishLock);
            s_haveRaster = false;
            ++s_rasterVersion;
            s_firstVersion = s_rasterVersion + 1;
            s_published = PresentFrame{};
        }

        // s_runtimeLock held. Hands a copy of the trail to the worker when it has no save; the worker
        // serialises it.
        bool QueueSaveLocked(Runtime& rt, std::uint32_t now)
        {
            const Config config = ReadConfig();
            if (!config.save || rt.saveOff || rt.key.empty() || rt.load != Runtime::Load::Done)
                return false;
            {
                Exclusive io(s_ioLock);
                if (s_savePending || s_ioBusy)
                    return false;
            }
            std::wstring dir = ResolveStorage();
            if (dir.empty())
                return false;
            // Everything that allocates happens here, before the I/O lock. Only this thread (under the
            // runtime lock) queues saves, so the worker cannot take a new job in between.
            std::string key = rt.key;
            rt.saveCopy = rt.core.store();
            Exclusive io(s_ioLock);
            if (s_savePending || s_ioBusy || !EnsureWorkerLocked())
                return false;
            std::swap(s_saveStore, rt.saveCopy);
            s_saveDir.swap(dir);
            s_saveKey.swap(key);
            s_saveDone = false;
            s_savePending = true;
            WakeAllConditionVariable(&s_ioWake);
            io.Unlock();
            rt.core.store().SetDirty(false);
            rt.saveRequested = true;
            rt.haveLastSave = true;
            rt.lastSaveTick = now;
            return true;
        }

        // s_runtimeLock held: a finished save's line.
        void PollSaveLocked(Runtime& rt, const Config& config, LogSink sink)
        {
            if (!rt.saveRequested)
                return;
            bool done = false, ok = false;
            std::string error;
            std::size_t bytes = 0, chunks = 0, stairs = 0, exits = 0;
            {
                Exclusive io(s_ioLock);
                done = s_saveDone;
                ok = s_saveOk;
                if (done)
                {
                    error.swap(s_saveError);
                    s_saveDone = false;
                }
                bytes = s_saveSize;
                chunks = s_saveStore.chunks().size();
                stairs = s_saveStore.stairs().size();
                exits = s_saveStore.exits().size();
            }
            if (!done)
                return;
            rt.saveRequested = false;
            char text[kLineSize];
            if (ok)
            {
                if (rt.firstSave || config.debug)
                {
                    FormatSavedLine(text, sizeof(text), WorldName(rt), chunks, stairs, exits, bytes, rt.firstSave);
                    Emit(sink, text);
                }
                rt.firstSave = false;
                rt.saveFailLogged = false;
            }
            else
            {
                rt.core.store().SetDirty(true);             // keep it, retry at the next 30 s tick
                if (!rt.saveFailLogged)
                {
                    FormatSaveFailedLine(text, sizeof(text), WorldName(rt), error.empty() ? "exception" : error.c_str());
                    Emit(sink, text);
                    rt.saveFailLogged = true;
                }
            }
        }

        // s_runtimeLock held: synchronous save (session end), at most timeoutMs in all. A dirty trail
        // that is not saved, or a save whose result does not arrive in time, writes one line.
        void SaveNowLocked(Runtime& rt, std::uint32_t timeoutMs, LogSink sink)
        {
            const Config config = ReadConfig();
            if (!rt.core.store().Dirty() || !config.save || rt.saveOff)
                return;
            char text[kLineSize];
            if (rt.key.empty() || rt.load != Runtime::Load::Done)
            {
                // No world yet, or its file not read yet (a save now would replace its earlier trail).
                FormatSaveSkippedLine(text, sizeof(text), WorldName(rt), rt.key.empty() ? "world key unknown" : "the world's file was not read yet");
                Emit(sink, text);
                return;
            }
            const ULONGLONG start = GetTickCount64();
            const auto remaining = [&]() -> DWORD {
                const ULONGLONG spent = GetTickCount64() - start;
                return spent >= timeoutMs ? 0 : static_cast<DWORD>(timeoutMs - spent);
            };
            // a running save first
            {
                Exclusive io(s_ioLock);
                while ((s_savePending || s_ioBusy) && remaining() > 0)
                    SleepConditionVariableSRW(&s_ioDone, &s_ioLock, remaining(), 0);
            }
            PollSaveLocked(rt, config, sink);
            if (!QueueSaveLocked(rt, GetTickCount()))
            {
                if (rt.core.store().Dirty())
                {
                    bool busy = false;
                    {
                        Exclusive io(s_ioLock);
                        busy = s_savePending || s_ioBusy;
                    }
                    FormatSaveSkippedLine(text, sizeof(text), WorldName(rt), busy ? "the previous save is still running" : "no I/O worker or folder");
                    Emit(sink, text);
                }
                return;
            }
            bool done = false;
            {
                Exclusive io(s_ioLock);
                while (!s_saveDone && remaining() > 0)
                    SleepConditionVariableSRW(&s_ioDone, &s_ioLock, remaining(), 0);
                done = s_saveDone;
            }
            PollSaveLocked(rt, config, sink);
            if (!done)
            {
                FormatSaveUnconfirmedLine(text, sizeof(text), WorldName(rt), static_cast<std::uint32_t>(GetTickCount64() - start));
                Emit(sink, text);
            }
        }

        // A forced mode back to Auto at a session end (the world changed, the session ended, the
        // detector restarted): one line when it was forced. The Update thread's jump case is in
        // Core::Feed (a Mode note) and Update.
        void ClearForcedModeLocked(Runtime* rt, const char* reason, LogSink sink)
        {
            const ViewMode was = static_cast<ViewMode>(s_mode.exchange(static_cast<int>(ViewMode::Auto)));
            if (rt != nullptr)
            {
                rt->core.SetMode(ViewMode::Auto);
                rt->core.Refresh();
            }
            if (was == ViewMode::Auto)
                return;
            char text[kLineSize];
            FormatModeAutoLine(text, sizeof(text), was, reason, rt != nullptr && rt->core.Shown());
            Emit(sink, text);
        }

        void ResetRuntimeLocked(Runtime& rt, const char* reason, LogSink sink)
        {
            rt.core.Reset();
            ClearForcedModeLocked(&rt, reason, sink);
            rt.key.clear();
            rt.keySource = KeySource::None;
            rt.noteKey.clear();
            rt.noteSource = KeySource::None;
            rt.mergeInto.clear();
            rt.load = Runtime::Load::None;
            rt.loadSkipped = false;
            rt.lateLoad = false;
            rt.loadAttempts = 0;
            rt.loadWait = false;
            rt.saveOff = false;
            rt.readyLogged = false;
            rt.fileText.clear();
            rt.firstSave = true;
            rt.saveFailLogged = false;
            rt.saveRequested = false;
            rt.haveLastSave = false;
            rt.prevShown = false;
            rt.built = false;
            rt.spriteCount = 0;
            rt.fullLogged = false;
            rt.summaryActive = false;
            rt.underlayOff = false;
            rt.injected.clear();
            rt.trace.Stop();
            s_autoCave.store(false);
            ++s_session;
            ClearPublished();
        }

        void BeginSummary(Runtime& rt, std::uint32_t now)
        {
            rt.summaryTick = now;
            rt.rasterBuilds = 0;
            rt.rasterMaxMs = 0.0;
            rt.updateMaxMs = 0.0;
            rt.updateSumMs = 0.0;
            rt.updateCount = 0;
            rt.dropped = 0;
            rt.core.stats() = CoreStats{};
            s_uploads.store(0);
        }

        double QpcMs(const LARGE_INTEGER& a, const LARGE_INTEGER& b)
        {
            static LARGE_INTEGER frequency{};
            if (frequency.QuadPart == 0)
                QueryPerformanceFrequency(&frequency);
            return frequency.QuadPart > 0 ? static_cast<double>(b.QuadPart - a.QuadPart) * 1000.0 / static_cast<double>(frequency.QuadPart) : 0.0;
        }

        void ProcessNotes(Runtime& rt, const Note* notes, int count, const Config& config, std::uint32_t now, LogSink sink)
        {
            char text[kLineSize];
            for (int i = 0; i < count; ++i)
            {
                const Note& n = notes[i];
                switch (n.kind)
                {
                case NoteKind::View:
                    FormatViewLine(text, sizeof(text), n.view, rt.core.Mode(), rt.core.HaveFloor(), n.from, n.x, n.y, n.z, n.count);
                    Emit(sink, text);
                    break;
                case NoteKind::Floor:
                    if (config.log && (!rt.floorLogged || AgeMs(now, rt.lastFloorLine) >= 5000))
                    {
                        FormatFloorLine(text, sizeof(text), n.to, n.from, n.x, n.y, n.z);
                        Emit(sink, text);
                        rt.floorLogged = true;
                        rt.lastFloorLine = now;
                    }
                    break;
                case NoteKind::Stair:
                    if (config.log && (!rt.stairLogged || AgeMs(now, rt.lastStairLine) >= 5000))
                    {
                        FormatStairLine(text, sizeof(text), n.x, n.z, n.from, n.to, n.count);
                        Emit(sink, text);
                        rt.stairLogged = true;
                        rt.lastStairLine = now;
                    }
                    break;
                case NoteKind::Exit:
                    if (config.log && (!rt.exitLogged || AgeMs(now, rt.lastExitLine) >= 5000))
                    {
                        FormatExitLine(text, sizeof(text), n.exitKind, n.x, n.y, n.z, n.count);
                        Emit(sink, text);
                        rt.exitLogged = true;
                        rt.lastExitLine = now;
                    }
                    break;
                case NoteKind::Full:
                    if (!rt.fullLogged)
                    {
                        FormatFullLine(text, sizeof(text), WorldName(rt));
                        Emit(sink, text);
                        rt.fullLogged = true;
                    }
                    break;
                case NoteKind::Mode:
                    FormatModeAutoLine(text, sizeof(text), static_cast<ViewMode>(n.exitKind), n.view.reason, n.view.cave);
                    Emit(sink, text);
                    break;
                }
            }
        }

        // s_runtimeLock held: the world key, the load (retried after a read error) and its merge, the
        // ready line.
        void ServiceWorldLocked(Runtime& rt, const Config& config, const UpdateContext& context, std::uint32_t now, LogSink sink)
        {
            char text[kLineSize];
            std::string want = config.world;
            KeySource source = KeySource::Config;
            if (want.empty())
            {
                want = rt.noteKey;
                source = rt.noteSource;
            }
            // A merge waits until the trail of the old key is in memory.
            const bool merge = !rt.mergeInto.empty() && config.world.empty() && rt.key == rt.noteKey && rt.load == Runtime::Load::Done;
            if (merge)
            {
                rt.noteKey.swap(rt.mergeInto);
                rt.mergeInto.clear();
                want = rt.noteKey;
            }
            if (!want.empty() && want != rt.key)
            {
                if (merge)
                {
                    // The trail stays in memory; the file of the new key is read and merged below.
                    rt.load = Runtime::Load::None;
                    rt.loadSkipped = false;
                    rt.loadAttempts = 0;
                    rt.saveOff = false;
                    rt.core.store().SetDirty(true);
                }
                else if (!rt.key.empty())
                {
                    // Another world without a session end in the log: save the old one, start afresh.
                    SaveNowLocked(rt, 2000, sink);
                    const std::string keepNote = rt.noteKey;
                    const KeySource keepSource = rt.noteSource;
                    ResetRuntimeLocked(rt, "world change", sink);
                    rt.noteKey = keepNote;
                    rt.noteSource = keepSource;
                }
                rt.key = want;
                rt.keySource = source;
                FormatWorldLine(text, sizeof(text), rt.key.c_str(), source);
                Emit(sink, text);
            }
            if (rt.key.empty())
                return;
            // cave_map_save switched on after the world started without reading its file: read and merge
            // it first (a save before would replace the world's earlier trail, and the next one its .bak).
            if (rt.load == Runtime::Load::Done && rt.loadSkipped && config.save)
            {
                rt.load = Runtime::Load::None;
                rt.loadSkipped = false;
                rt.lateLoad = true;
            }
            if (rt.load == Runtime::Load::None && rt.loadWait)
            {
                if (AgeMs(now, rt.loadRetryTick) < rt.loadRetryDelay)
                    return;
                rt.loadWait = false;
            }
            if (rt.load == Runtime::Load::None)
            {
                std::wstring dir = config.save ? ResolveStorage() : std::wstring();
                bool queued = false;
                if (!dir.empty())
                {
                    std::string key = rt.key;               // copied before the I/O lock
                    Exclusive io(s_ioLock);
                    if (EnsureWorkerLocked())
                    {
                        s_loadDir.swap(dir);
                        s_loadKey.swap(key);
                        s_loadJobSession = s_session;
                        s_loadPending = true;
                        queued = true;
                        WakeAllConditionVariable(&s_ioWake);
                    }
                }
                if (queued)
                    rt.load = Runtime::Load::Pending;
                else
                {
                    rt.load = Runtime::Load::Done;
                    rt.fileText = config.save ? "unavailable (memory only)" : "off (cave_map_save=false)";
                    if (config.save)
                        rt.saveOff = true;
                    else
                        rt.loadSkipped = true;
                    rt.lateLoad = false;
                }
            }
            if (rt.load == Runtime::Load::Pending)
            {
                std::unique_ptr<LoadOutcome> outcome;
                bool finished = false;
                {
                    Exclusive io(s_ioLock);
                    if ((s_loadResultSession & 0x7FFFFFFFu) == s_session && !s_loadPending && !s_ioBusy)
                    {
                        finished = true;
                        outcome = std::move(s_loadResult);
                        s_loadResultSession = 0;
                    }
                }
                if (!finished)
                    return;
                rt.load = Runtime::Load::Done;
                if (!outcome)
                {
                    rt.saveOff = true;
                    rt.fileText = "load failed (memory only)";
                }
                else if (outcome->kind == LoadOutcome::Kind::ReadError && rt.loadAttempts + 1 < kLoadAttempts)
                {
                    // A sharing violation (antivirus, backup, cloud sync) or another passing error: try
                    // again later. Until the file is read nothing is saved; the trail stays in memory and
                    // is merged with the file when it loads.
                    ++rt.loadAttempts;
                    rt.load = Runtime::Load::None;
                    rt.loadWait = true;
                    rt.loadRetryTick = now;
                    rt.loadRetryDelay = 2000u << (rt.loadAttempts - 1);
                    if (rt.loadAttempts == 1)
                    {
                        FormatReadRetryLine(text, sizeof(text), rt.key.c_str(), outcome->reason.c_str(), rt.loadAttempts, kLoadAttempts - 1,
                            rt.loadRetryDelay);
                        Emit(sink, text);
                    }
                    return;
                }
                else
                {
                    if (outcome->kind == LoadOutcome::Kind::Corrupt || outcome->kind == LoadOutcome::Kind::Newer ||
                        outcome->kind == LoadOutcome::Kind::ReadError)
                    {
                        FormatFileLine(text, sizeof(text), rt.key.c_str(), *outcome);
                        Emit(sink, text);
                    }
                    if (outcome->kind == LoadOutcome::Kind::Newer || outcome->kind == LoadOutcome::Kind::ReadError)
                        rt.saveOff = true;
                    rt.fileText = DescribeLoaded(*outcome);
                    const bool hadTrail = rt.core.store().Dirty();
                    if (!outcome->store.chunks().empty() || !outcome->store.stairs().empty() || !outcome->store.exits().empty())
                    {
                        rt.core.store().Merge(outcome->store);
                        rt.core.store().SetDirty(hadTrail || outcome->usedBak);
                    }
                }
                if (rt.lateLoad && rt.readyLogged)
                {
                    FormatSavingOnLine(text, sizeof(text), rt.key.c_str(), rt.fileText.c_str());
                    Emit(sink, text);
                }
                rt.lateLoad = false;
            }
            if (rt.load == Runtime::Load::Done && !rt.readyLogged)
            {
                FormatReadyLine(text, sizeof(text), rt.key.c_str(), rt.keySource, rt.fileText.c_str(), KeyName(config.viewKey),
                    context.zoomStep, static_cast<ViewMode>(s_mode.load()), context.renderer != nullptr ? context.renderer : "pending",
                    s_underlay != nullptr ? s_underlay->Status() : "none");
                Emit(sink, text);
                rt.readyLogged = true;
            }
        }

        // s_runtimeLock held: raster and sprites when needed, then publish.
        void ServiceRasterLocked(Runtime& rt, bool levels, LogSink sink)
        {
            const bool shown = rt.core.Shown();
            const Sample& last = rt.core.LastSample();
            const bool underground = rt.core.HaveSample() && last.state != State::Surface && last.state != State::Unknown;
            if (!rt.core.HaveSample() || (!shown && !underground))
            {
                rt.builtShown = shown;
                return;                                     // no cost on the surface
            }
            const float px = last.x, pz = last.z;
            if (!Finite(px) || !Finite(pz) || std::fabs(px) > kWorldLimit || std::fabs(pz) > kWorldLimit)
                return;
            const std::int32_t cx = static_cast<std::int32_t>(std::lround(px)), cz = static_cast<std::int32_t>(std::lround(pz));
            // All levels: the raster is built around a reference height near the player and stays while he is
            // close to it. Current floor only: around floor_y, which has its own dead band.
            const float levelY = rt.core.LevelY();
            const float floorY = levels ? LevelReference(levelY) : rt.core.HaveFloor() ? rt.core.FloorY() : last.y;
            const bool newHeight = levels ? std::fabs(levelY - rt.window.floorY) > kLevelRebuild : rt.builtFloorSerial != rt.core.FloorSerial();
            bool underlayChanged = false;
            if (s_underlay != nullptr && !rt.underlayOff)
            {
                try { underlayChanged = s_underlay->Changed(); }
                catch (...) { underlayChanged = true; }
            }
            // 12 m keeps the window (128 m half size, 2 texels border) ahead of the zoom-5 disc
            // (radius about 101 m) while running between two Updates.
            const std::int32_t half = static_cast<std::int32_t>(kRasterSize / 2);
            const bool moved = !rt.built || rt.builtLevels != levels || std::abs(cx - (rt.window.westX + half)) > kWindowMove ||
                std::abs(cz - (rt.window.northZ - half)) > kWindowMove;
            const bool rebuild = moved || newHeight || rt.builtVersion != rt.core.store().Version() ||
                (shown && !rt.builtShown) || underlayChanged;
            rt.builtShown = shown;
            if (!rebuild)
                return;
            const std::size_t texels = static_cast<std::size_t>(kRasterSize) * kRasterSize;
            const std::size_t rasterBytes = texels * 4u * (levels ? kLevelLayers : 1u);
            if (rt.back.size() != rasterBytes)
                rt.back.assign(rasterBytes, 0);
            if (levels && rt.planes.size() != texels * kLevelPlanes)
                rt.planes.assign(texels * kLevelPlanes, 0);
            if (!levels && rt.scratch.size() != texels * 2u)
                rt.scratch.assign(texels * 2u, 0);
            // The front buffer is sized here, before the publish lock (only this thread writes it). Its size
            // only changes with cave_levels; until the swap below the present thread finds no raster in it.
            if (s_front.size() != rasterBytes)
            {
                std::vector<std::uint8_t> fresh(rasterBytes, 0);
                Exclusive publish(s_publishLock);
                s_front.swap(fresh);
                s_haveRaster = false;
            }
            RasterWindow window;
            if (moved)
            {
                window.westX = cx - half;
                window.northZ = cz + half;
            }
            else
            {
                window.westX = rt.window.westX;
                window.northZ = rt.window.northZ;
            }
            window.size = kRasterSize;
            window.floorY = floorY;
            window.floorHalf = kFloorHalf;
            WindowRect rect;
            rect.valid = true;
            rect.westX = window.westX;
            rect.northZ = window.northZ;
            rect.size = window.size;
            rt.core.store().SetWindow(rect);

            LARGE_INTEGER t0{}, t1{};
            QueryPerformanceCounter(&t0);
            CaveUnderlay* const plan = rt.underlayOff ? nullptr : s_underlay;
            const int underlay = levels ? RasterizeLevels(rt.core.store(), window, plan, rt.back.data(), rt.planes.data())
                : Rasterize(rt.core.store(), window, plan, rt.back.data(), rt.scratch.data());
            QueryPerformanceCounter(&t1);
            const double ms = QpcMs(t0, t1);
            rt.rasterMaxMs = ms > rt.rasterMaxMs ? ms : rt.rasterMaxMs;
            ++rt.rasterBuilds;
            if (underlay < 0)
            {
                rt.underlayOff = true;
                char text[kLineSize];
                std::snprintf(text, sizeof(text), "[Minimap] cave map underlay off | name=%s | reason=exception", s_underlay != nullptr ? s_underlay->Name() : "?");
                Emit(sink, text);
            }
            rt.underlayOn = underlay == 1;
            rt.window = window;
            rt.built = true;
            rt.builtLevels = levels;
            rt.builtVersion = rt.core.store().Version();
            rt.builtFloorSerial = rt.core.FloorSerial();
            rt.spriteCount = levels ? BuildLevelSprites(rt.core.store(), window, px, floorY, pz, rt.sprites, kMaxSprites)
                : BuildSprites(rt.core.store(), window, px, pz, rt.sprites, kMaxSprites);

            Exclusive publish(s_publishLock);              // swaps and copies only
            s_front.swap(rt.back);
            s_haveRaster = true;
            ++s_rasterVersion;
            s_published.rasterVersion = s_rasterVersion;
            s_published.westX = window.westX;
            s_published.northZ = window.northZ;
            s_published.size = window.size;
            s_frontLevels = levels;
            s_frontFloorY = floorY;
            s_published.underlay = rt.underlayOn;
            s_published.spriteCount = rt.spriteCount;
            std::copy(rt.sprites, rt.sprites + rt.spriteCount, s_published.sprites);
        }

        void PublishTailLocked(Runtime& rt)
        {
            Exclusive publish(s_publishLock);
            s_published.tail = rt.core.TailActive();
            s_published.tailX = rt.core.TailX();
            s_published.tailZ = rt.core.TailZ();
        }
    }

    void SetConfig(const Config& config)
    {
        Config copy = config;                               // allocates before the lock; the move does not
        {
            Exclusive lock(s_configLock);
            s_config = std::move(copy);
        }
        s_enabled.store(config.enabled);
        s_pergament.store(config.pergament);
        s_viewKey.store(config.viewKey);
        MinimapCave::SetMapEnabled(config.enabled && config.pergament && !s_broken.load());
    }

    void SetUnderlay(CaveUnderlay* underlay)
    {
        // Under the runtime lock: an Update that is rasterizing finishes with the old underlay first,
        // so the caller may free it after this returns (never call it from inside Update).
        Exclusive lock(s_runtimeLock);
        s_underlay = underlay;
    }

    bool IsActive()
    {
        return s_enabled.load() && s_pergament.load() && !s_broken.load();
    }

    void OnViewKey(LogSink sink)
    {
        char text[kLineSize];
        if (s_broken.load() || !s_enabled.load())
        {
            if (!s_keyOffLogged.exchange(true))
            {
                std::snprintf(text, sizeof(text), "[Minimap] cave view key ignored | reason=%s", s_broken.load() ? "cave map off (error)" : "cave_map=false");
                Emit(sink, text);
            }
            return;
        }
        if (!s_pergament.load())
        {
            if (!s_keyClassicLogged.exchange(true))
                Emit(sink, "[Minimap] cave view key ignored | reason=map_style=classic (the cave view is Pergament only)");
            return;
        }
        const ViewMode next = NextViewMode(static_cast<ViewMode>(s_mode.load()));
        s_mode.store(static_cast<int>(next));
        FormatModeLine(text, sizeof(text), next, KeyName(s_viewKey.load()));
        Emit(sink, text);
    }

    ViewMode Mode()
    {
        return static_cast<ViewMode>(s_mode.load());
    }

    bool IsViewShown()
    {
        if (!IsActive())
            return false;
        const ViewMode mode = Mode();
        return mode == ViewMode::Cave || (mode == ViewMode::Auto && s_autoCave.load());
    }

    void NoteWorldKey(const std::string& key, KeySource source)
    {
        std::string copy = key;
        Exclusive runtime(s_runtimeLock);
        if (s_rt == nullptr)
            s_rt = new (std::nothrow) Runtime();
        if (s_rt != nullptr)
        {
            s_rt->noteKey.swap(copy);
            s_rt->noteSource = source;
            s_rt->mergeInto.clear();
        }
    }

    void MergeIntoWorld(const std::string& key)
    {
        std::string copy = key;
        Exclusive runtime(s_runtimeLock);
        if (s_rt != nullptr && !s_rt->noteKey.empty())
            s_rt->mergeInto.swap(copy);
    }

    bool HasWorldKey()
    {
        bool have = false;
        {
            Shared runtime(s_runtimeLock);
            have = s_rt != nullptr && (!s_rt->noteKey.empty() || !s_rt->key.empty());
        }
        return have || !ReadConfig().world.empty();
    }

    void Update(std::uint32_t nowMs, const UpdateContext& context, LogSink sink)
    {
        if (!IsActive())
            return;
        LARGE_INTEGER t0{}, t1{};
        QueryPerformanceCounter(&t0);
        const Config config = ReadConfig();
        Exclusive runtime(s_runtimeLock);
        if (s_rt == nullptr)
            s_rt = new Runtime();
        Runtime& rt = *s_rt;

        // detector session reset (world change, the detector switched on): the view starts on the surface
        const std::uint32_t generation = MinimapCave::SessionGeneration();
        if (!rt.generationSet || generation != rt.generation)
        {
            if (rt.generationSet)
            {
                ClearForcedModeLocked(&rt, "detector reset", sink);
                rt.core.ResetView();
            }
            rt.generation = generation;
            rt.generationSet = true;
        }
        const ViewMode modeBefore = Mode();
        rt.core.SetMode(modeBefore);
        rt.core.Refresh();

        // samples: the detector's ring, then injected ones (tests)
        MinimapCave::Sample samples[MinimapCave::kSampleRingSize];
        std::uint32_t dropped = 0;
        const std::size_t count = MinimapCave::DrainSamples(samples, MinimapCave::kSampleRingSize, dropped);
        rt.dropped += dropped;
        const std::wstring trails = config.trace ? ResolveStorage() : std::wstring();
        if (!config.trace)
            rt.trace.Stop();
        const auto feed = [&](const Sample& s) {
            const PlanEvidence plan = s_underlay != nullptr ? s_underlay->Probe(s.x, s.y, s.z) : PlanEvidence{};
            Note notes[kMaxNotes];
            ProcessNotes(rt, notes, rt.core.Feed(s, notes, kMaxNotes, plan), config, nowMs, sink);
            if (!trails.empty())
                Emit(sink, rt.trace.Add(std::filesystem::path(trails).parent_path(), s, plan, rt.core.Shown()));
        };
        for (std::size_t i = 0; i < count; ++i)
            feed(samples[i]);
        for (const Sample& s : rt.injected)
            feed(s);
        rt.injected.clear();
        // A jump ended a forced mode (Core::Feed): publish Auto unless the key was pressed in the
        // meantime (then that press wins and the next Update takes it).
        if (rt.core.Mode() != modeBefore)
        {
            int expected = static_cast<int>(modeBefore);
            s_mode.compare_exchange_strong(expected, static_cast<int>(rt.core.Mode()));
        }
        s_autoCave.store(rt.core.AutoCave());

        ServiceWorldLocked(rt, config, context, nowMs, sink);

        // view shown: summary period, save on leaving
        const bool shown = rt.core.Shown();
        if (shown && !rt.prevShown)
        {
            rt.shownSince = nowMs;
            rt.summaryActive = true;
            BeginSummary(rt, nowMs);
        }
        const bool left = rt.prevShown && !shown;
        rt.prevShown = shown;
        if (!shown)
            rt.summaryActive = false;

        ServiceRasterLocked(rt, config.allLevels && context.levels, sink);
        PublishTailLocked(rt);

        // Saves: 30 s after the last one while dirty, on leaving the cave view (at most every 10 s, so
        // cycling the view key does not write the file every press), the first one at once.
        PollSaveLocked(rt, config, sink);
        const std::uint32_t sinceSave = rt.haveLastSave ? AgeMs(nowMs, rt.lastSaveTick) : 0xFFFFFFFFu;
        if (rt.core.store().Dirty() && ((left && sinceSave >= kLeftSaveMinMs) || sinceSave >= 30000))
            QueueSaveLocked(rt, nowMs);

        QueryPerformanceCounter(&t1);
        const double ms = QpcMs(t0, t1);
        rt.updateMaxMs = ms > rt.updateMaxMs ? ms : rt.updateMaxMs;
        rt.updateSumMs += ms;
        ++rt.updateCount;
        if (rt.summaryActive && config.log && AgeMs(nowMs, rt.summaryTick) >= 60000)
        {
            Summary s;
            s.viewSeconds = AgeMs(nowMs, rt.shownSince) / 1000;
            s.samples = rt.core.stats().samples;
            s.recorded = rt.core.stats().recorded;
            s.cells = rt.core.stats().cells;
            s.chunks = static_cast<std::uint32_t>(rt.core.store().chunks().size());
            s.rasterBuilds = rt.rasterBuilds;
            s.rasterMaxMs = rt.rasterMaxMs;
            s.updateMaxMs = rt.updateMaxMs;
            s.updateMeanMs = rt.updateCount > 0 ? rt.updateSumMs / rt.updateCount : 0.0;
            s.uploads = s_uploads.load();
            s.dropped = rt.dropped;
            char text[kLineSize];
            FormatSummaryLine(text, sizeof(text), s);
            Emit(sink, text);
            BeginSummary(rt, nowMs);
        }
    }

    void SetBroken(const char* reason, LogSink sink)
    {
        if (s_broken.exchange(true))
            return;
        MinimapCave::SetMapEnabled(false);
        s_autoCave.store(false);
        char text[kLineSize];
        FormatOffLine(text, sizeof(text), reason != nullptr ? reason : "unknown");
        Emit(sink, text);
        ClearPublished();
    }

    bool IsBroken()
    {
        return s_broken.load();
    }

    void ResetSession(std::uint32_t timeoutMs, LogSink sink)
    {
        Exclusive runtime(s_runtimeLock);
        if (s_rt != nullptr)
        {
            try { SaveNowLocked(*s_rt, timeoutMs, sink); }
            catch (...)
            {
                // The save threw (out of memory): one line, formatted on the stack (no allocation).
                try
                {
                    char text[kLineSize];
                    FormatSaveSkippedLine(text, sizeof(text), WorldName(*s_rt), "exception");
                    Emit(sink, text);
                }
                catch (...) {}
            }
            ResetRuntimeLocked(*s_rt, "session end", sink);
        }
        else
        {
            ClearForcedModeLocked(nullptr, "session end", sink);
            ClearPublished();
        }
        s_keyOffLogged.store(false);
        s_keyClassicLogged.store(false);
    }

    bool Shutdown(std::uint32_t timeoutMs)
    {
        HANDLE thread = nullptr;
        {
            Exclusive io(s_ioLock);
            thread = s_ioThread;
            s_ioStop = true;
            WakeAllConditionVariable(&s_ioWake);
        }
        bool joined = true;
        TrailStore saveStore;
        if (thread != nullptr)
        {
            joined = WaitForSingleObject(thread, timeoutMs) == WAIT_OBJECT_0;
            if (joined)
            {
                CloseHandle(thread);
                std::unique_ptr<LoadOutcome> result;
                Exclusive io(s_ioLock);
                s_ioThread = nullptr;
                s_ioStop = false;
                s_loadPending = s_savePending = false;
                s_saveDone = false;
                result.swap(s_loadResult);                  // freed after the lock
                s_loadResultSession = 0;
                std::swap(saveStore, s_saveStore);
            }
            // else: still writing; the handle stays (never joined twice), its buffers too
        }
        // The runtime (store, raster buffers, history: about 1 MB) and the published raster. Nothing
        // else uses them now; the next Update or NoteWorldKey creates a new runtime.
        Runtime* rt = nullptr;
        std::vector<std::uint8_t> front;
        {
            Exclusive runtime(s_runtimeLock);
            rt = s_rt;
            s_rt = nullptr;
            Exclusive publish(s_publishLock);
            front.swap(s_front);
            s_haveRaster = false;
            ++s_rasterVersion;
            s_firstVersion = s_rasterVersion + 1;
            s_published = PresentFrame{};
        }
        delete rt;
        return joined;
    }

    bool CopyPresentFrame(PresentFrame& out)
    {
        if (!TryAcquireSRWLockShared(&s_publishLock))
        {
            out.viewShown = IsViewShown();
            out.mode = IsActive() ? Mode() : ViewMode::Auto;
            return false;
        }
        {
            Shared publish(s_publishLock, Adopt{});
            out = s_published;
            out.raster = s_haveRaster;
            out.firstVersion = s_firstVersion;
        }
        out.viewShown = IsViewShown();
        out.mode = IsActive() ? Mode() : ViewMode::Auto;
        return true;
    }

    bool CopyRasterIfNewer(std::uint64_t& version, RasterSink sink, void* ctx)
    {
        if (sink == nullptr || !TryAcquireSRWLockShared(&s_publishLock))
            return false;
        Shared publish(s_publishLock, Adopt{});
        bool copied = false;
        if (s_haveRaster && s_rasterVersion != version)
        {
            sink(ctx, { s_front.data(), s_published.size, s_frontLevels, s_rasterVersion, s_published.westX, s_published.northZ, s_frontFloorY });
            version = s_rasterVersion;
            copied = true;
        }
        return copied;
    }

    void NoteUpload()
    {
        s_uploads.fetch_add(1);
    }

    void SetStorageDirectory(const std::wstring& dir)
    {
        Exclusive runtime(s_runtimeLock);
        s_storageDir = dir;
        s_storageResolved = true;
    }

    std::wstring StorageDirectory()
    {
        Exclusive runtime(s_runtimeLock);
        return ResolveStorage();
    }

    void InjectForTest(const Sample* samples, std::size_t count)
    {
        Exclusive runtime(s_runtimeLock);
        if (s_rt == nullptr)
            s_rt = new Runtime();
        s_rt->injected.insert(s_rt->injected.end(), samples, samples + count);
    }

    void SetViewModeForTest(ViewMode mode)
    {
        s_mode.store(static_cast<int>(mode));
    }

    void ResetBrokenForTest()
    {
        s_broken.store(false);
        s_keyOffLogged.store(false);
        s_keyClassicLogged.store(false);
    }

    std::uint64_t PublishedRasterVersion()
    {
        Shared publish(s_publishLock);
        return s_haveRaster ? s_rasterVersion : 0;
    }

    void WaitIdleForTest(std::uint32_t timeoutMs)
    {
        const ULONGLONG start = GetTickCount64();
        Exclusive io(s_ioLock);
        while ((s_loadPending || s_savePending || s_ioBusy) && GetTickCount64() - start < timeoutMs)
            SleepConditionVariableSRW(&s_ioDone, &s_ioLock, 50, 0);
    }
}
