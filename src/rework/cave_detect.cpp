#include "pch.h"
#include "cave_detect.h"

#include "map_coords.h"
#include "map_layers.h"

#include <atomic>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <limits>

namespace MinimapCave
{
    namespace
    {
        constexpr double kFixedOne = 4294967296.0;
        constexpr std::uint32_t kLayerSize = 1280;
        constexpr float kLayerWorld = 10240.0f;
        constexpr std::size_t kBoxCount = sizeof(CaveHalls::kBoxes) / sizeof(CaveHalls::kBoxes[0]);
        static_assert(kBoxCount <= 32, "one mask bit per box");
        constexpr std::uint8_t kBigDungeon = 1;

        constexpr std::size_t kRingSize = 16;
        constexpr std::uint32_t kStateLinesPerWindow = 6;
        constexpr std::uint32_t kStateLineWindowMs = 10000;
        constexpr std::uint32_t kJumpLineMs = 5000;
        constexpr std::uint32_t kFlagLineMs = 5000;
        constexpr std::uint32_t kLostLineMs = 5000;
        constexpr std::uint32_t kFlagFreshPosMs = 500;
        constexpr std::uint32_t kFlagSilentMs = 1000;
        constexpr std::uint32_t kFlagRunningMs = 500;

        const float kNaN = std::numeric_limits<float>::quiet_NaN();

        // Wrap-safe; a tick a few ms newer than now (another thread) is age 0.
        std::uint32_t AgeMs(std::uint32_t now, std::uint32_t tick)
        {
            const auto age = static_cast<std::int32_t>(now - tick);
            return age > 0 ? static_cast<std::uint32_t>(age) : 0u;
        }

        float Distance(float ax, float ay, float az, float bx, float by, float bz)
        {
            const double dx = static_cast<double>(ax) - bx, dy = static_cast<double>(ay) - by, dz = static_cast<double>(az) - bz;
            return static_cast<float>(std::sqrt(dx * dx + dy * dy + dz * dz));
        }

        float LayerMetres(const HeightView& view, std::uint32_t column, std::uint32_t row)
        {
            return static_cast<float>(view.values[static_cast<std::size_t>(row) * view.size + column]) / 16.0f;
        }

        // ---- formatting ----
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

        void AddDepth(Line& line, float depth, bool corner)
        {
            if (std::isfinite(depth))
                line.Add(corner ? "%.1fm (corner terrain)" : "%.1fm", depth);
            else
                line.Add("n/a");
        }

        // The hidden corner of the shroud layer (zone=outside), where the Hollow Halls are: the height
        // layer there is the corner's terrain, unrelated to the hall's floors.
        bool InCorner(float x, float z)
        {
            return std::strcmp(ZoneAt(x, z), "outside") == 0;
        }

        void AddTerrain(Line& line, const Terrain& terrain)
        {
            if (terrain.valid)
                line.Add(" | terrain_y=%.1f (cell %.1f)", terrain.min3, terrain.cell);
            else
                line.Add(" | terrain_y=n/a");
        }

        void AddPlace(Line& line, float x, float y, float z, const Terrain& terrain)
        {
            line.Add(" | player=%.1f/%.1f/%.1f", x, y, z);
            if (terrain.valid)
                line.Add(" | cell=%u/%u", terrain.column, terrain.row);
            else
                line.Add(" | cell=-");
            line.Add(" | zone=%s", ZoneAt(x, z));
        }

        // The event's own sample: its channel (named like the newest sample when they match), its age at
        // nowMs and its id.
        void AddEventPos(Line& line, const Event& event, std::uint32_t nowMs, const Context& ctx)
        {
            if (ctx.channelName != nullptr && event.channel == ctx.channel)
                line.Add(" | pos=%s", ctx.channelName);
            else if (event.channel == 30)
                line.Add(" | pos=camera");
            else
                line.Add(" | pos=ch%u", event.channel);
            line.Add(" age=%ums id=%s", AgeMs(nowMs, event.tick), event.verified ? "verified" : "fallback");
        }

        void AddPos(Line& line, const Context& ctx)
        {
            if (!ctx.posValid)
            {
                line.Add(" | pos=none");
                return;
            }
            if (ctx.channelName != nullptr)
                line.Add(" | pos=%s", ctx.channelName);
            else
                line.Add(" | pos=ch%u", ctx.channel);
            line.Add(" age=%ums id=%s", ctx.posAgeMs, ctx.posVerified ? "verified" : "fallback");
        }

        void AddBoxes(Line& line, std::uint32_t mask)
        {
            if (mask == 0)
            {
                line.Add("-");
                return;
            }
            bool first = true;
            for (std::uint32_t i = 0; i < kBoxCount; ++i)
            {
                if ((mask >> i) & 1u)
                {
                    line.Add(first ? "%u" : ",%u", i);
                    first = false;
                }
            }
        }

        void AddHall(Line& line, std::uint32_t marker)
        {
            if (marker == 0)
            {
                line.Add("none");
                return;
            }
            const CaveHalls::Hall* hall = FindHall(marker);
            if (hall != nullptr)
                line.Add("%s / %s 0x%08X", hall->nameEn, hall->nameDe, marker);
            else
                line.Add("unknown 0x%08X", marker);
        }

        void AddAge(Line& line, std::uint32_t ageMs)
        {
            if (ageMs == kNever)
                line.Add("never");
            else
                line.Add("%ums", ageMs);
        }

        void AddMarkers(Line& line, const Context& ctx)
        {
            static const char* const kNames[] = { "off", "disabled", "ok", "stale" };
            const int index = ctx.markers >= 0 && ctx.markers <= 3 ? ctx.markers : 0;
            line.Add(" | markers=%s", kNames[index]);
            if (index == 0)
                return;
            line.Add(" (valid ");
            AddAge(line, ctx.markerValidAgeMs);
            line.Add(", hook ");
            AddAge(line, ctx.markerHookAgeMs);
            line.Add(")");
        }

        // game_flag=<value>[ (reveal <age>ms)]
        void AddFlag(Line& line, const Context& ctx)
        {
            const GameFlag flag = InferGameFlag(ctx);
            line.Add(" | game_flag=%s", GameFlagName(flag));
            if (flag != GameFlag::NotAvailable)
                line.Add(" (reveal %ums)", ctx.revealAgeMs);
        }

        unsigned BitIndex(std::uint32_t mask)
        {
            unsigned index = 0;
            while (index < 32 && ((mask >> index) & 1u) == 0)
                ++index;
            return index;
        }

        // ---- runtime state ----
        std::atomic<bool> s_enabled{ false };
        std::atomic<bool> s_mapEnabled{ false };
        std::atomic<std::uint32_t> s_logEpoch{ 0 };     // bumped when the log goes on while the map steps
        std::atomic<const std::uint16_t*> s_heightValues{ nullptr };
        std::atomic<std::uint32_t> s_heightSize{ 0 };
        std::atomic<float> s_heightWorld{ 0.0f };
        std::atomic<const std::uint8_t*> s_shroudLevel{ nullptr };
        std::atomic<std::uint32_t> s_shroudSize{ 0 };
        std::atomic<std::uint32_t> s_lastStepTick{ 0 };
        std::atomic<bool> s_stepped{ false };
        std::atomic<std::uint32_t> s_generation{ 0 };

        // Guarded by s_lock. The game thread only ever tries to take it.
        SRWLOCK s_lock = SRWLOCK_INIT;
        Detector s_detector;
        Event s_ring[kRingSize] = {};
        std::size_t s_ringStart = 0, s_ringCount = 0;
        std::uint32_t s_dropped = 0;
        Sample s_samples[kSampleRingSize] = {};
        std::size_t s_sampleStart = 0, s_sampleCount = 0;
        std::uint32_t s_samplesDropped = 0;

        // Update thread only (Service).
        struct ServiceState
        {
            std::uint32_t generation = 0, logEpoch = 0;
            bool readyLogged = false;
            std::uint32_t lineTicks[kStateLinesPerWindow] = {};
            std::uint32_t lineCount = 0, lineNext = 0;
            bool jumpLogged = false, flagLogged = false;
            std::uint32_t lastJumpLine = 0, lastFlagLine = 0;
            std::uint32_t pendingSuppressed = 0, periodSuppressed = 0, dropped = 0;
            bool lost = false, lostWritten = false;             // lost: in a gap; lostWritten: its lost line was written
            bool lostLogged = false;                            // any lost line written (lastLostLine valid)
            std::uint32_t lastLostLine = 0;
            std::uint32_t lostTick = 0, lostGapCount = 0;
            float lostX = 0.0f, lostY = 0.0f, lostZ = 0.0f;
            GameFlag lastFlag = GameFlag::NotAvailable, definiteFlag = GameFlag::NotAvailable;
            bool haveServiceTick = false;
            std::uint32_t lastServiceTick = 0, flag1Ms = 0;
            bool summaryActive = false;
            State summaryState = State::Unknown;                // underground or hall: the period's state
            std::uint32_t summaryTick = 0;
        };
        ServiceState s_service;

        HeightView CurrentHeight()
        {
            HeightView view;
            view.values = s_heightValues.load(std::memory_order_acquire);
            if (view.values != nullptr)
            {
                view.size = s_heightSize.load(std::memory_order_relaxed);
                view.worldSize = s_heightWorld.load(std::memory_order_relaxed);
            }
            return view;
        }

        bool StateLineAllowed(std::uint32_t tick)
        {
            ServiceState& st = s_service;
            if (st.lineCount < kStateLinesPerWindow)
                return true;
            return AgeMs(tick, st.lineTicks[st.lineNext]) >= kStateLineWindowMs;   // the oldest of the last 6
        }

        void NoteStateLine(std::uint32_t tick)
        {
            ServiceState& st = s_service;
            st.lineTicks[st.lineNext] = tick;
            st.lineNext = (st.lineNext + 1) % kStateLinesPerWindow;
            if (st.lineCount < kStateLinesPerWindow)
                ++st.lineCount;
        }

        // pendingSuppressed: state lines, reported by the next state line; periodSuppressed: every
        // kind (state, jump, game_flag, lost with its back line), reported by the next summary.
        void Suppress(bool stateLine)
        {
            if (stateLine)
                ++s_service.pendingSuppressed;
            ++s_service.periodSuppressed;
        }
    }

    // ---- pure ------------------------------------------------------------------------

    const char* StateName(State state)
    {
        switch (state)
        {
        case State::Surface: return "surface";
        case State::Underground: return "underground";
        case State::Hall: return "hall";
        default: return "unknown";
        }
    }

    bool WorldToFixed(double metres, std::int64_t& out)
    {
        if (!std::isfinite(metres) || std::fabs(metres) >= 2147483647.0)
            return false;
        out = std::llround(metres * kFixedOne);
        return true;
    }

    float FixedToMetres(std::int64_t value)
    {
        return static_cast<float>(static_cast<double>(value) / kFixedOne);
    }

    bool SampleTerrain(const HeightView& view, float worldX, float worldZ, Terrain& out)
    {
        out = Terrain{};
        if (view.values == nullptr || view.size != kLayerSize || view.worldSize != kLayerWorld)
            return false;
        std::uint32_t column = 0, row = 0;
        if (!std::isfinite(worldX) || !std::isfinite(worldZ) || !MinimapCoords::WorldToTexel(worldX, worldZ, kLayerSize, column, row))
            return false;
        float lowest = (std::numeric_limits<float>::max)();
        for (int dr = -1; dr <= 1; ++dr)
        {
            for (int dc = -1; dc <= 1; ++dc)
            {
                int c = static_cast<int>(column) + dc, r = static_cast<int>(row) + dr;
                c = c < 0 ? 0 : (c > static_cast<int>(kLayerSize) - 1 ? static_cast<int>(kLayerSize) - 1 : c);
                r = r < 0 ? 0 : (r > static_cast<int>(kLayerSize) - 1 ? static_cast<int>(kLayerSize) - 1 : r);
                const float value = LayerMetres(view, static_cast<std::uint32_t>(c), static_cast<std::uint32_t>(r));
                lowest = value < lowest ? value : lowest;
            }
        }
        out.valid = true;
        out.column = column;
        out.row = row;
        out.min3 = lowest;
        out.cell = LayerMetres(view, column, row);
        return true;
    }

    BoxHit TestBoxes(std::int64_t x, std::int64_t y, std::int64_t z)
    {
        BoxHit hit;
        const std::int64_t p[3] = { x, y, z };
        for (std::size_t i = 0; i < kBoxCount; ++i)
        {
            const CaveHalls::Box& box = CaveHalls::kBoxes[i];
            bool inside = true;
            for (int axis = 0; axis < 3 && inside; ++axis)
                inside = box.min[axis] <= p[axis] && p[axis] < box.max[axis];
            if (!inside)
                continue;
            hit.mask |= 1u << i;
            if (hit.gameMarker == 0 && (box.flags & kBigDungeon) != 0 && box.marker != 0)
                hit.gameMarker = box.marker;
        }
        return hit;
    }

    const CaveHalls::Hall* FindHall(std::uint32_t marker)
    {
        for (const CaveHalls::Hall& hall : CaveHalls::kHalls)
        {
            if (hall.marker == marker)
                return &hall;
        }
        return nullptr;
    }

    std::uint32_t HallBoxMask(std::uint32_t marker)
    {
        std::uint32_t mask = 0;
        for (std::size_t i = 0; i < kBoxCount; ++i)
        {
            if (marker != 0 && CaveHalls::kBoxes[i].marker == marker)
                mask |= 1u << i;
        }
        return mask;
    }

    Detector::Detector(const Params& params) : m_params(params)
    {
        Reset();
    }

    void Detector::Reset()
    {
        m_snapshot = Snapshot{};
        m_have = false;
        m_lastTick = 0;
        m_lastX = m_lastY = m_lastZ = 0.0f;
        m_depthState = State::Unknown;
        m_depthTimer = false;
        m_depthTimerStart = 0;
        m_inHall = false;
        m_hallMarker = 0;
        m_hallTimer = false;
        m_hallTimerStart = 0;
        m_published = State::Unknown;
    }

    int Detector::Step(std::uint32_t tick, std::int64_t fx, std::int64_t fy, std::int64_t fz,
        const HeightView& height, Event (&out)[2])
    {
        if (m_have && static_cast<std::int32_t>(tick - m_lastTick) < static_cast<std::int32_t>(m_params.sampleIntervalMs))
            return 0;                                       // too close to the last sample (or older)
        const float x = FixedToMetres(fx), y = FixedToMetres(fy), z = FixedToMetres(fz);
        if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z))
            return 0;

        int count = 0;
        bool fresh = !m_have;                               // immediate classification allowed
        const std::uint32_t gap = m_have ? tick - m_lastTick : 0;
        const float moved = m_have ? Distance(x, y, z, m_lastX, m_lastY, m_lastZ) : 0.0f;
        Stats& stats = m_snapshot.stats;
        if (m_have && gap > m_params.maxGapMs)
        {
            ++stats.gaps;
            stats.maxGapMs = gap > stats.maxGapMs ? gap : stats.maxGapMs;
            ++m_snapshot.gapCount;
            m_snapshot.lastGapMs = gap;
            m_snapshot.lastGapMoved = moved;
            fresh = true;
        }
        int jumpIndex = -1;
        if (m_have && static_cast<double>(moved) > m_params.jumpBaseM + m_params.jumpSpeedMps * (gap / 1000.0))
        {
            Event& jump = out[count];
            jump = Event{};
            jump.kind = EventKind::Jump;
            jump.from = m_published;
            jump.tick = tick;
            jump.dtMs = gap;
            jump.x = x; jump.y = y; jump.z = z;
            jump.fromX = m_lastX; jump.fromY = m_lastY; jump.fromZ = m_lastZ;
            jump.distance = moved;
            jump.fromHallMarker = m_hallMarker;
            ++stats.jumps;
            fresh = true;
            jumpIndex = count++;
        }
        if (fresh)
        {
            m_depthTimer = false;
            m_hallTimer = false;
        }

        // Hollow Halls: the game's boxes.
        const BoxHit hit = TestBoxes(fx, fy, fz);
        const bool inBox = hit.gameMarker != 0;
        const bool wasInHall = m_inHall;
        const std::uint32_t previousMarker = m_hallMarker;
        std::uint32_t hallHeld = 0;
        if (!m_inHall)
        {
            if (inBox)
            {
                if (fresh)
                    m_inHall = true;
                else
                {
                    if (!m_hallTimer)
                    {
                        m_hallTimer = true;
                        m_hallTimerStart = tick;
                    }
                    const std::uint32_t held = tick - m_hallTimerStart;
                    if (held >= m_params.hallEnterMs)
                    {
                        m_inHall = true;
                        hallHeld = held;
                    }
                }
                if (m_inHall)
                {
                    m_hallTimer = false;
                    m_hallMarker = hit.gameMarker;          // array order, like the game
                }
            }
            else
                m_hallTimer = false;
        }
        else if (!inBox)
        {
            if (fresh)
                m_inHall = false;
            else
            {
                if (!m_hallTimer)
                {
                    m_hallTimer = true;
                    m_hallTimerStart = tick;
                }
                const std::uint32_t held = tick - m_hallTimerStart;
                if (held >= m_params.hallLeaveMs)
                {
                    m_inHall = false;
                    hallHeld = held;
                }
            }
            if (!m_inHall)
            {
                m_hallTimer = false;
                m_hallMarker = 0;
            }
        }
        else
        {
            m_hallTimer = false;
            // Sticky: keep the hall while one of its boxes still holds the player.
            if ((hit.mask & HallBoxMask(m_hallMarker)) == 0)
                m_hallMarker = hit.gameMarker;
        }

        // Underground: depth below the lowest terrain around the player. Runs inside halls too.
        Terrain terrain;
        float depth = kNaN;
        std::uint32_t depthHeld = 0;
        if (SampleTerrain(height, x, z, terrain))
        {
            depth = terrain.min3 - y;
            bool decided = false;
            if (fresh || m_depthState == State::Unknown)
            {
                if (depth < m_params.leaveDepth)
                {
                    m_depthState = State::Surface;
                    decided = true;
                }
                else if (depth > m_params.immediateDepth)
                {
                    m_depthState = State::Underground;
                    decided = true;
                }
            }
            if (decided)
                m_depthTimer = false;
            else
            {
                const bool underground = m_depthState == State::Underground;
                const bool condition = underground ? depth < m_params.leaveDepth : depth > m_params.enterDepth;
                if (condition)
                {
                    if (!m_depthTimer)
                    {
                        m_depthTimer = true;
                        m_depthTimerStart = tick;
                    }
                    const std::uint32_t held = tick - m_depthTimerStart;
                    if (held >= (underground ? m_params.leaveMs : m_params.enterMs))
                    {
                        m_depthState = underground ? State::Surface : State::Underground;
                        m_depthTimer = false;
                        depthHeld = held;
                    }
                }
                else
                    m_depthTimer = false;                   // "continuously": one miss restarts it
            }
            if (!stats.haveDepth)
            {
                stats.haveDepth = true;
                stats.depthMin = stats.depthMax = depth;
            }
            else
            {
                stats.depthMin = depth < stats.depthMin ? depth : stats.depthMin;
                stats.depthMax = depth > stats.depthMax ? depth : stats.depthMax;
            }
        }
        else
            m_depthTimer = false;                           // no terrain: keep the state

        const State published = m_inHall ? State::Hall : m_depthState;
        const bool hallRenamed = m_inHall && wasInHall && m_hallMarker != previousMarker;
        if (published != m_published || hallRenamed)
        {
            Event& change = out[count++];
            change = Event{};
            change.kind = EventKind::StateChange;
            change.from = m_published;
            change.to = published;
            change.tick = tick;
            change.heldMs = m_inHall != wasInHall ? hallHeld : (hallRenamed ? 0 : depthHeld);
            change.dtMs = gap;
            change.x = x; change.y = y; change.z = z;
            change.fromX = m_have ? m_lastX : x; change.fromY = m_have ? m_lastY : y; change.fromZ = m_have ? m_lastZ : z;
            change.depth = depth;
            change.terrain = terrain;
            change.boxes = hit;
            change.hallMarker = m_hallMarker;
            change.fromHallMarker = previousMarker;
            m_published = published;
            m_snapshot.stateSinceTick = tick;
        }
        if (jumpIndex >= 0)
        {
            out[jumpIndex].to = published;
            out[jumpIndex].depth = depth;
            out[jumpIndex].terrain = terrain;
            out[jumpIndex].boxes = hit;
            out[jumpIndex].hallMarker = m_hallMarker;
        }

        if (!stats.haveY)
        {
            stats.haveY = true;
            stats.yMin = stats.yMax = y;
        }
        else
        {
            stats.yMin = y < stats.yMin ? y : stats.yMin;
            stats.yMax = y > stats.yMax ? y : stats.yMax;
        }
        ++stats.samples;
        m_have = true;
        m_lastTick = tick;
        m_lastX = x; m_lastY = y; m_lastZ = z;
        m_snapshot.have = true;
        m_snapshot.tick = tick;
        m_snapshot.state = published;
        m_snapshot.hallMarker = m_hallMarker;
        m_snapshot.x = x; m_snapshot.y = y; m_snapshot.z = z;
        m_snapshot.depth = depth;
        m_snapshot.terrain = terrain;
        m_snapshot.boxes = hit;
        ++m_snapshot.acceptedSerial;
        m_snapshot.lastFresh = fresh;
        m_snapshot.lastJump = jumpIndex >= 0;
        return count;
    }

    GameFlag InferGameFlag(const Context& ctx)
    {
        if (ctx.fogGate != 1 || !ctx.revealKnown)
            return GameFlag::NotAvailable;
        if (ctx.posValid && ctx.posAgeMs <= kFlagFreshPosMs && ctx.revealAgeMs >= kFlagSilentMs)
            return GameFlag::On;
        if (ctx.revealAgeMs <= kFlagRunningMs)
            return GameFlag::Off;
        return GameFlag::Unknown;
    }

    const char* GameFlagName(GameFlag flag)
    {
        switch (flag)
        {
        case GameFlag::Off: return "0";
        case GameFlag::On: return "1";
        case GameFlag::Unknown: return "?";
        default: return "n/a";
        }
    }

    const char* ZoneAt(float worldX, float worldZ)
    {
        const std::uint8_t* level = s_shroudLevel.load(std::memory_order_acquire);
        if (level == nullptr)
            return "n/a";
        const std::uint32_t size = s_shroudSize.load(std::memory_order_relaxed);
        std::uint32_t column = 0, row = 0;
        if (!std::isfinite(worldX) || !std::isfinite(worldZ) || !MinimapCoords::WorldToTexel(worldX, worldZ, size, column, row))
            return "off_map";
        return level[static_cast<std::size_t>(row) * size + column] == MinimapLayers::kLevelOutside ? "outside" : "world";
    }

    std::size_t FormatStateLine(char* out, std::size_t size, const Event& event, std::uint32_t nowMs, const Context& ctx,
        std::uint32_t suppressed)
    {
        Line line(out, size);
        line.Add("[Minimap] cave state=%s (was %s) | held=%.1fs", StateName(event.to), StateName(event.from), event.heldMs / 1000.0);
        if (event.to == State::Hall)
        {
            line.Add(" | hall=");
            AddHall(line, event.hallMarker);
        }
        line.Add(" | depth=");
        AddDepth(line, event.depth, event.to == State::Hall || InCorner(event.x, event.z));
        AddTerrain(line, event.terrain);
        AddPlace(line, event.x, event.y, event.z, event.terrain);
        AddEventPos(line, event, nowMs, ctx);
        if (event.to != State::Hall)
            line.Add(" | hall=none");
        line.Add(" | boxes=");
        AddBoxes(line, event.boxes.mask);
        AddFlag(line, ctx);
        AddMarkers(line, ctx);
        if (suppressed != 0)
            line.Add(" | suppressed=%u", suppressed);
        return line.Length();
    }

    std::size_t FormatJumpLine(char* out, std::size_t size, const Event& event)
    {
        Line line(out, size);
        line.Add("[Minimap] cave jump | dist=%.1fm in %ums | from=%.1f/%.1f/%.1f to=%.1f/%.1f/%.1f | state=%s | boxes=",
            event.distance, event.dtMs, event.fromX, event.fromY, event.fromZ, event.x, event.y, event.z, StateName(event.from));
        AddBoxes(line, event.boxes.mask);
        return line.Length();
    }

    std::size_t FormatSummaryLine(char* out, std::size_t size, const Snapshot& snap, std::uint32_t nowMs, const Context& ctx,
        std::uint32_t flag1Ms, std::uint32_t suppressed, std::uint32_t dropped)
    {
        Line line(out, size);
        line.Add("[Minimap] cave summary | state=%s for %us | depth=", StateName(snap.state), AgeMs(nowMs, snap.stateSinceTick) / 1000);
        const bool corner = snap.state == State::Hall || InCorner(snap.x, snap.z);
        if (snap.stats.haveDepth && std::isfinite(snap.depth))
            line.Add("%.1fm (min %.1f, max %.1f%s)", snap.depth, snap.stats.depthMin, snap.stats.depthMax, corner ? ", corner terrain" : "");
        else
        {
            AddDepth(line, snap.depth, corner);
            if (snap.stats.haveDepth)
                line.Add(" (min %.1f, max %.1f)", snap.stats.depthMin, snap.stats.depthMax);
        }
        AddTerrain(line, snap.terrain);
        AddPlace(line, snap.x, snap.y, snap.z, snap.terrain);
        if (snap.stats.haveY)
            line.Add(" | y_range=%.1f..%.1f", snap.stats.yMin, snap.stats.yMax);
        AddPos(line, ctx);
        line.Add(" | samples=%u gaps=%u max_gap=%ums jumps=%u | hall=", snap.stats.samples, snap.stats.gaps,
            snap.stats.maxGapMs, snap.stats.jumps);
        AddHall(line, snap.state == State::Hall ? snap.hallMarker : 0);
        line.Add(" boxes=");
        AddBoxes(line, snap.boxes.mask);
        const GameFlag flag = InferGameFlag(ctx);
        line.Add(" | game_flag=%s (", GameFlagName(flag));
        if (flag != GameFlag::NotAvailable)
            line.Add("reveal %ums, ", ctx.revealAgeMs);
        line.Add("flag=1 for %.1fs)", flag1Ms / 1000.0);
        AddMarkers(line, ctx);
        line.Add(" | suppressed=%u dropped=%u", suppressed, dropped);
        return line.Length();
    }

    std::size_t FormatLostLine(char* out, std::size_t size, const Snapshot& snap, std::uint32_t ageMs, const Context& ctx)
    {
        Line line(out, size);
        line.Add("[Minimap] cave position lost | age=%ums | last=%.1f/%.1f/%.1f | state=%s (kept)", ageMs, snap.x, snap.y, snap.z,
            StateName(snap.state));
        AddMarkers(line, ctx);
        line.Add(" | game_flag=%s", GameFlagName(InferGameFlag(ctx)));
        return line.Length();
    }

    std::size_t FormatBackLine(char* out, std::size_t size, std::uint32_t gapMs, float movedM, State state)
    {
        Line line(out, size);
        line.Add("[Minimap] cave position back | gap=%.1fs | moved=%.1fm | state=%s", gapMs / 1000.0, movedM, StateName(state));
        return line.Length();
    }

    std::size_t FormatFlagLine(char* out, std::size_t size, GameFlag from, GameFlag to, const Context& ctx, State state,
        const BoxHit& boxes)
    {
        Line line(out, size);
        line.Add("[Minimap] cave game_flag %s->%s | reveal_age=%ums | pos age=", GameFlagName(from), GameFlagName(to), ctx.revealAgeMs);
        if (ctx.posValid)
            line.Add("%ums", ctx.posAgeMs);
        else
            line.Add("none");
        line.Add(" | state=%s | boxes=", StateName(state));
        AddBoxes(line, boxes.mask);
        return line.Length();
    }

    std::size_t FormatReadyLine(char* out, std::size_t size, const Context& ctx)
    {
        Line line(out, size);
        line.Add("[Minimap] cave detector ready | height=");
        const HeightView view = CurrentHeight();
        if (view.values != nullptr && view.size == kLayerSize && view.worldSize == kLayerWorld)
            line.Add("ok %u", view.size);
        else
            line.Add("missing (%s)", ctx.heightStatus != nullptr ? ctx.heightStatus : "not loaded");
        std::uint32_t hollow = 0, other = 0;
        for (const CaveHalls::Hall& hall : CaveHalls::kHalls)
            (hall.hollowHall ? hollow : other) += 1;
        line.Add(" | halls=%u (+%u other) ids, %u boxes, table %u | dungeon_gate=", hollow, other,
            static_cast<unsigned>(kBoxCount), CaveHalls::kDataVersion);
        if (ctx.gateRva != 0)
            line.Add("ok 0x%llx +0x%x bit %u", static_cast<unsigned long long>(ctx.gateRva), ctx.gateOffset, BitIndex(ctx.gateMask));
        else
            line.Add("missing");
        if (ctx.fogGate < 0)
            line.Add(" (fog hook off)");
        line.Add(" | log=on");
        return line.Length();
    }

    // ---- runtime ---------------------------------------------------------------------

    void SetEnabled(bool enabled)
    {
        if (enabled && !s_enabled.load())
        {
            if (!s_mapEnabled.load())
                ResetSession();                             // nothing stale from before it was off
            else
            {
                // The map keeps its detector; Service starts afresh without events from before.
                AcquireSRWLockExclusive(&s_lock);
                s_ringStart = 0;
                s_ringCount = 0;
                s_dropped = 0;
                s_logEpoch.fetch_add(1);
                ReleaseSRWLockExclusive(&s_lock);
            }
        }
        s_enabled.store(enabled);
    }

    bool IsEnabled()
    {
        return s_enabled.load();
    }

    void SetMapEnabled(bool enabled)
    {
        if (enabled && !s_mapEnabled.load() && !s_enabled.load())
            ResetSession();                                 // the detector was not stepping
        s_mapEnabled.store(enabled);
    }

    bool IsMapEnabled()
    {
        return s_mapEnabled.load();
    }

    void SetHeightLayer(const std::uint16_t* values, std::uint32_t size, float worldSize)
    {
        s_heightSize.store(size, std::memory_order_relaxed);
        s_heightWorld.store(worldSize, std::memory_order_relaxed);
        s_heightValues.store(values, std::memory_order_release);
    }

    bool HasHeightLayer()
    {
        const HeightView view = CurrentHeight();
        return view.values != nullptr && view.size == kLayerSize && view.worldSize == kLayerWorld;
    }

    void SetShroudLevels(const std::uint8_t* level, std::uint32_t size)
    {
        s_shroudSize.store(size, std::memory_order_relaxed);
        s_shroudLevel.store(level, std::memory_order_release);
    }

    void OnPosition(std::uint32_t tick, std::int64_t x, std::int64_t y, std::int64_t z, std::uint32_t channel,
        std::uint32_t playerId)
    {
        const bool log = s_enabled.load(std::memory_order_relaxed);
        const bool map = s_mapEnabled.load(std::memory_order_relaxed);
        if (!log && !map)
            return;
        if (s_stepped.load(std::memory_order_relaxed) &&
            static_cast<std::int32_t>(tick - s_lastStepTick.load(std::memory_order_relaxed)) <
                static_cast<std::int32_t>(s_detector.params().sampleIntervalMs))
            return;
        if (!TryAcquireSRWLockExclusive(&s_lock))
            return;                                         // Service or a reset holds it: next sample
        Event events[2];
        const std::uint32_t serial = s_detector.snapshot().acceptedSerial;
        const int count = s_detector.Step(tick, x, y, z, CurrentHeight(), events);
        const Snapshot& snap = s_detector.snapshot();
        if (map && snap.acceptedSerial != serial)
        {
            if (s_sampleCount == kSampleRingSize)
                ++s_samplesDropped;
            else
            {
                Sample& sample = s_samples[(s_sampleStart + s_sampleCount) % kSampleRingSize];
                sample.tick = snap.tick;
                sample.x = snap.x; sample.y = snap.y; sample.z = snap.z;
                sample.depth = snap.depth;
                sample.state = snap.state;
                sample.flags = static_cast<std::uint8_t>((snap.lastFresh ? SampleFresh : 0) | (snap.lastJump ? SampleJump : 0));
                sample.hallMarker = snap.hallMarker;
                sample.ground = snap.terrain.valid ? snap.terrain.cell : std::numeric_limits<float>::quiet_NaN();
                ++s_sampleCount;
            }
        }
        for (int i = 0; i < count && log; ++i)
        {
            events[i].channel = channel;
            events[i].verified = playerId != 0;             // as ServiceCaveDetect's posVerified
            if (s_ringCount == kRingSize)
            {
                ++s_dropped;
                continue;
            }
            s_ring[(s_ringStart + s_ringCount) % kRingSize] = events[i];
            ++s_ringCount;
        }
        s_lastStepTick.store(tick, std::memory_order_relaxed);
        s_stepped.store(true, std::memory_order_relaxed);
        ReleaseSRWLockExclusive(&s_lock);
    }

    void ResetSession()
    {
        AcquireSRWLockExclusive(&s_lock);
        s_detector.Reset();
        s_ringStart = 0;
        s_ringCount = 0;
        s_dropped = 0;
        s_sampleStart = 0;
        s_sampleCount = 0;
        s_samplesDropped = 0;
        s_stepped.store(false);
        s_generation.fetch_add(1);
        ReleaseSRWLockExclusive(&s_lock);
    }

    Snapshot CopySnapshot()
    {
        AcquireSRWLockShared(&s_lock);
        const Snapshot snap = s_detector.snapshot();
        ReleaseSRWLockShared(&s_lock);
        return snap;
    }

    std::size_t DrainSamples(Sample* out, std::size_t max, std::uint32_t& dropped)
    {
        AcquireSRWLockExclusive(&s_lock);
        std::size_t count = 0;
        for (; out != nullptr && count < s_sampleCount && count < max; ++count)
            out[count] = s_samples[(s_sampleStart + count) % kSampleRingSize];
        dropped = s_samplesDropped + static_cast<std::uint32_t>(s_sampleCount - count);   // a short buffer loses the rest
        s_sampleStart = 0;
        s_sampleCount = 0;
        s_samplesDropped = 0;
        ReleaseSRWLockExclusive(&s_lock);
        return count;
    }

    std::uint32_t SessionGeneration()
    {
        return s_generation.load();
    }

    void Service(std::uint32_t nowMs, const Context& ctx, void (*sink)(const char* line))
    {
        if (!s_enabled.load() || sink == nullptr)
            return;
        ServiceState& st = s_service;
        const std::uint32_t generation = s_generation.load();
        const std::uint32_t logEpoch = s_logEpoch.load();
        if (st.generation != generation || st.logEpoch != logEpoch)
        {
            st = ServiceState{};
            st.generation = generation;
            st.logEpoch = logEpoch;
        }

        Snapshot snap;
        Event events[kRingSize];
        std::size_t eventCount = 0;
        AcquireSRWLockExclusive(&s_lock);
        snap = s_detector.snapshot();
        for (; eventCount < s_ringCount; ++eventCount)
            events[eventCount] = s_ring[(s_ringStart + eventCount) % kRingSize];
        s_ringStart = 0;
        s_ringCount = 0;
        st.dropped += s_dropped;
        s_dropped = 0;
        ReleaseSRWLockExclusive(&s_lock);

        char text[kLineSize];
        const Params& params = s_detector.params();
        const GameFlag flag = InferGameFlag(ctx);
        if (st.haveServiceTick && st.lastFlag == GameFlag::On)
            st.flag1Ms += AgeMs(nowMs, st.lastServiceTick);
        st.lastFlag = flag;
        st.lastServiceTick = nowMs;
        st.haveServiceTick = true;
        if (!snap.have)
            return;

        if (!st.readyLogged)
        {
            FormatReadyLine(text, sizeof(text), ctx);
            sink(text);
            st.readyLogged = true;
        }

        if (st.lost && snap.tick != st.lostTick)
        {
            const bool gapSeen = snap.gapCount != st.lostGapCount;
            const std::uint32_t gap = gapSeen ? snap.lastGapMs : AgeMs(snap.tick, st.lostTick);
            const float moved = gapSeen ? snap.lastGapMoved : Distance(snap.x, snap.y, snap.z, st.lostX, st.lostY, st.lostZ);
            if (st.lostWritten)
            {
                FormatBackLine(text, sizeof(text), gap, moved, snap.state);
                sink(text);
            }
            else
                Suppress(false);                            // the lost line was rate-limited: no back line either
            st.lost = false;
            st.lostWritten = false;
        }

        for (std::size_t i = 0; i < eventCount; ++i)
        {
            const Event& event = events[i];
            if (event.kind == EventKind::Jump)
            {
                if (st.jumpLogged && AgeMs(event.tick, st.lastJumpLine) < kJumpLineMs)
                {
                    Suppress(false);
                    continue;
                }
                FormatJumpLine(text, sizeof(text), event);
                sink(text);
                st.jumpLogged = true;
                st.lastJumpLine = event.tick;
                continue;
            }
            if (!StateLineAllowed(event.tick))
            {
                Suppress(true);
                continue;
            }
            FormatStateLine(text, sizeof(text), event, nowMs, ctx, st.pendingSuppressed);
            sink(text);
            st.pendingSuppressed = 0;
            NoteStateLine(event.tick);
        }

        if (!(st.lost && st.lostWritten) && AgeMs(nowMs, snap.tick) >= params.lostAfterMs)
        {
            if (!st.lost)
            {
                st.lost = true;
                st.lostWritten = false;
                st.lostTick = snap.tick;
                st.lostGapCount = snap.gapCount;
                st.lostX = snap.x; st.lostY = snap.y; st.lostZ = snap.z;
            }
            // At most one lost line per 5 s: a feed with gaps of a little over 2 s would otherwise log a
            // lost/back pair per gap. A gap that outlasts the window still gets its line (with its age
            // then); one that ends first is dropped with its back line (counted at the back). The
            // summary's gaps and max_gap still count every gap.
            if (!st.lostLogged || AgeMs(nowMs, st.lastLostLine) >= kLostLineMs)
            {
                FormatLostLine(text, sizeof(text), snap, AgeMs(nowMs, snap.tick), ctx);
                sink(text);
                st.lostWritten = true;
                st.lostLogged = true;
                st.lastLostLine = nowMs;
            }
        }

        if (flag == GameFlag::Off || flag == GameFlag::On)
        {
            if ((st.definiteFlag == GameFlag::Off || st.definiteFlag == GameFlag::On) && flag != st.definiteFlag)
            {
                if (st.flagLogged && AgeMs(nowMs, st.lastFlagLine) < kFlagLineMs)
                    Suppress(false);
                else
                {
                    FormatFlagLine(text, sizeof(text), st.definiteFlag, flag, ctx, snap.state, snap.boxes);
                    sink(text);
                    st.flagLogged = true;
                    st.lastFlagLine = nowMs;
                }
            }
            st.definiteFlag = flag;
        }

        if (snap.state == State::Underground || snap.state == State::Hall)
        {
            // A switch between underground and hall starts a new period, so one summary never mixes
            // world depths and y with hall ones (a hall's depth is corner terrain).
            if (!st.summaryActive || snap.state != st.summaryState)
            {
                st.summaryActive = true;
                st.summaryState = snap.state;
                st.summaryTick = nowMs;
                st.flag1Ms = 0;
                st.periodSuppressed = 0;
                st.dropped = 0;
                AcquireSRWLockExclusive(&s_lock);
                s_detector.ResetStats();
                ReleaseSRWLockExclusive(&s_lock);
            }
            else if (AgeMs(nowMs, st.summaryTick) >= params.summaryMs)
            {
                FormatSummaryLine(text, sizeof(text), snap, nowMs, ctx, st.flag1Ms, st.periodSuppressed, st.dropped);
                sink(text);
                st.summaryTick = nowMs;
                st.flag1Ms = 0;
                st.periodSuppressed = 0;
                st.dropped = 0;
                AcquireSRWLockExclusive(&s_lock);
                s_detector.ResetStats();
                ReleaseSRWLockExclusive(&s_lock);
            }
        }
        else
            st.summaryActive = false;
    }
}
