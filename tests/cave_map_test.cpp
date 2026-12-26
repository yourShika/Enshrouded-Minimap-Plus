// cave_map_test: MinimapCaveMap without the game or a GPU (docs/cave-map.md 6.1).
// Build (developer prompt, repo root):
//   cl /nologo /O2 /EHsc /W4 /std:c++17 /I src /I tools tests\cave_map_test.cpp src\rework\cave_map.cpp src\rework\cave_levels.cpp src\rework\cave_detect.cpp src\rework\map_layers.cpp /Fe:build\tests\cave_map_test.exe
// Usage: cave_map_test.exe <repo root> <empty temp folder for trail files> [folder with real trail files, only read]
// The temp folder must not be inside the game folder; the test writes and deletes files there.

#include "trail_parser_1_0_0.h"
#include "rework/cave_map.h"
#include "rework/map_layers.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <new>
#include <random>
#include <string>
#include <vector>

// Counts every global operator new of the process (test 11) and fails chosen allocations (the
// failure tests at the end: bad_alloc inside Update, in the I/O worker).
static std::atomic<std::size_t> g_newCalls{ 0 };
static std::atomic<std::size_t> g_failMin{ 0 };         // > 0: allocations of at least this many bytes throw
static std::atomic<unsigned long> g_failSkipThread{ 0 }; // != 0: ... except on this thread
static std::atomic<int> g_failRasterNth{ 0 };           // > 0: the Nth allocation of one raster (256 KB) throws
void* operator new(std::size_t size)
{
    ++g_newCalls;
    // MSVC's std::allocator adds up to 47 bytes of alignment room to blocks of 4 KB and more
    const bool raster = size >= 256u * 256u * 4u && size < 256u * 256u * 4u + 64u;
    if (raster && g_failRasterNth.load() > 0 && g_failRasterNth.fetch_sub(1) == 1)
        throw std::bad_alloc();
    const std::size_t failMin = g_failMin.load();
    if (failMin != 0 && size >= failMin && (g_failSkipThread.load() == 0 || GetCurrentThreadId() != g_failSkipThread.load()))
        throw std::bad_alloc();
    if (void* p = std::malloc(size != 0 ? size : 1))
        return p;
    throw std::bad_alloc();
}
void* operator new[](std::size_t size) { return operator new(size); }
void operator delete(void* p) noexcept { std::free(p); }
void operator delete[](void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }
void operator delete[](void* p, std::size_t) noexcept { std::free(p); }

namespace
{
    namespace CM = MinimapCaveMap;
    using MinimapCave::Sample;
    using MinimapCave::State;

    int g_checks = 0, g_failures = 0;

    void Check(bool condition, const std::string& what)
    {
        ++g_checks;
        if (!condition)
        {
            ++g_failures;
            std::printf("FAIL: %s\n", what.c_str());
        }
    }

    Sample S(std::uint32_t tick, float x, float y, float z, State state, std::uint8_t flags = 0, float depth = 30.0f, std::uint32_t hall = 0)
    {
        Sample s;
        s.tick = tick; s.x = x; s.y = y; s.z = z; s.state = state; s.flags = flags; s.depth = depth; s.hallMarker = hall;
        return s;
    }

    std::size_t CountCells(const CM::TrailStore& store)
    {
        std::size_t n = 0;
        for (const CM::Chunk& c : store.chunks())
            for (int i = 0; i < 16; ++i)
            {
                std::uint64_t v = c.bits[i];
                while (v != 0) { v &= v - 1; ++n; }
            }
        return n;
    }

    // ------------------------------------------------------------------ 1. view controller

    struct Switch { std::uint32_t tick; bool cave; std::string reason; };

    // One stretch of a 10 Hz trace: what the detector and the floor plan say about the place.
    struct Place { float depth; bool mapped, nearRock, onGround; float speed; bool inside = false; };
    constexpr Place kDeep{ 30, true, true, false, 5 };      // a mapped cave, 30 m down
    constexpr Place kOpen{ -3, false, false, true, 5 };     // open ground under the sky
    constexpr Place kMouth{ -1, true, true, false, 5 };     // the mapped mouth of a cave
    constexpr Place kLit{ -1, false, true, false, 5 };      // open to the sky, not in the plan, rock close by
    constexpr Place kCellar{ -8.5f, true, true, true, 2, true };   // a cellar in a slope, as high as the terrain (8896/741/1838)
    constexpr Place kArch{ -8.5f, true, true, true, 2 };    // the same place in the open, under an arch or a big tree
    constexpr Place kHallPlace{ 400, false, false, false, 5 }; // a Hollow Hall (the detector's hall state)

    struct Step10 { std::uint32_t tick; Place place; float moved; bool jump; };
    class Trace
    {
    public:
        Trace& Stay(double seconds, const Place& p)
        {
            for (int i = 0, n = static_cast<int>(std::lround(seconds * 10)); i < n; ++i, m_tick += 100)
            {
                m_steps.push_back({ m_tick, p, p.speed / 10.0f + m_extra, m_jump });
                m_extra = 0.0f;
                m_jump = false;
            }
            return *this;
        }
        Trace& Gap(double seconds) { m_tick += static_cast<std::uint32_t>(std::lround(seconds * 1000)); return *this; }
        Trace& Jump(float metres) { m_extra = metres; m_jump = true; return *this; }
        std::uint32_t Now() const { return m_tick; }
        const std::vector<Step10>& Steps() const { return m_steps; }

    private:
        std::vector<Step10> m_steps;
        std::uint32_t m_tick = 0xFFFF0000u;                 // the ticks wrap 65 s into every trace
        float m_extra = 0.0f;
        bool m_jump = false;
    };
    bool IsHall(const Place& p) { return p.depth == kHallPlace.depth; }

    // The rule of 1.0.0, kept here only for the "before" column: the detector's 2 s / 3 s depth timers
    // in series with a 6 s / 10 s hold in the view, both restarted by a pause of more than 1 s.
    std::vector<Switch> RunOld(const std::vector<Step10>& trace)
    {
        std::vector<Switch> out;
        enum { Sky, Under, Hall } det = Sky, was = Sky;
        bool cave = false, have = false, timer = false;
        std::uint32_t last = 0, timerStart = 0, since = 0;
        for (const Step10& s : trace)
        {
            const bool fresh = !have || s.tick - last > 1000 || s.jump;
            timer = timer && !fresh;
            if (IsHall(s.place))
                det = Hall;
            else if (det == Hall)
                det = Under;
            if (det != Hall && fresh && s.place.depth < 2)
                det = Sky;
            else if (det != Hall && fresh && s.place.depth > 20)
                det = Under;
            else if (det != Hall && (det == Under ? s.place.depth < 2 : s.place.depth > 8))
            {
                timerStart = timer ? timerStart : s.tick;
                timer = true;
                if (s.tick - timerStart >= (det == Under ? 3000u : 2000u))
                {
                    det = det == Under ? Sky : Under;
                    timer = false;
                }
            }
            else
                timer = false;
            if (det != was || fresh)
                since = s.tick;
            was = det;
            last = s.tick;
            have = true;
            const bool to = !cave && (det == Hall || (det == Under && (s.jump || s.tick - since >= 6000))) ? true
                : cave && det == Sky && (s.jump || s.tick - since >= 10000) ? false : cave;
            if (to != cave)
                out.push_back({ s.tick, cave = to, "" });
        }
        return out;
    }

    // The real controller on the same trace. plan false: the floor plan is not loaded.
    std::vector<Switch> RunNew(const std::vector<Step10>& trace, bool plan = true)
    {
        std::vector<Switch> out;
        CM::ViewController view;
        float x = 1000.0f;
        for (const Step10& s : trace)
        {
            Sample sample = S(s.tick, x += s.moved, 100.0f, 2000.0f, IsHall(s.place) ? State::Hall : State::Unknown,
                s.jump ? MinimapCave::SampleJump : 0, s.place.depth);
            sample.ground = s.place.onGround ? 100.0f : 100.0f + (std::max)(s.place.depth, 5.0f);
            CM::ViewChange change;
            if (view.Feed(sample, { plan, plan && s.place.mapped, plan && s.place.nearRock, plan && s.place.inside }, change))
                out.push_back({ s.tick, change.cave, change.reason });
        }
        return out;
    }

    // Seconds from `from` to the first switch to `cave`, -1 when there is none.
    double Delay(const std::vector<Switch>& switches, std::uint32_t from, bool cave)
    {
        for (const Switch& s : switches)
            if (static_cast<std::int32_t>(s.tick - from) >= 0 && s.cave == cave)
                return (s.tick - from) / 1000.0;
        return -1.0;
    }
    std::size_t CountAfter(const std::vector<Switch>& switches, std::uint32_t from)
    {
        std::size_t n = 0;
        for (const Switch& s : switches)
            n += static_cast<std::int32_t>(s.tick - from) >= 0 ? 1 : 0;
        return n;
    }

    struct ViewCase
    {
        const char* name;
        Trace trace;
        std::uint32_t from;                                 // the moment the player's place changes
        int want;                                           // 1 cave, 0 surface, -1 the view must not switch, -2 only shown
        double maxSeconds;                                  // the switch comes at most this long after `from`
        const char* reason;                                 // the reason starts with this
        std::size_t flips;                                  // switches after `from` in total
        bool plan;
    };

    // The 15 traces of the analysis (view_sim.py) and the places the contract names in addition.
    std::vector<ViewCase> ViewCases()
    {
        std::vector<ViewCase> cases;
        const auto add = [&](const char* name, Trace before, const auto& after, int want, double maxSeconds, const char* reason, std::size_t flips,
            bool plan = true) {
            const std::uint32_t from = before.Now();
            after(before);
            cases.push_back({ name, before, from, want, maxSeconds, reason, flips, plan });
        };
        const Trace cave = Trace().Stay(20, kDeep), open = Trace().Stay(10, kOpen);
        add("exit to open ground", cave, [](Trace& t) { t.Stay(30, kOpen); }, 0, 1.2, "sky 1.2s", 1);
        add("exit through a mapped mouth (3 s)", cave, [](Trace& t) { t.Stay(3, kMouth).Stay(30, kOpen); }, 0, 4.2, "sky 1.2s", 1);
        add("exit, 60 s pause after 1 s", cave, [](Trace& t) { t.Stay(1, kOpen).Gap(60).Stay(30, kOpen); }, 0, 61.1, "sky 61.1s", 1);
        add("exit, three 8 s pauses", cave, [](Trace& t) { t.Stay(1, kOpen).Gap(8).Stay(1, kOpen).Gap(8).Stay(1, kOpen).Gap(8).Stay(30, kOpen); },
            0, 9.1, "sky 9.1s", 1);
        add("enter a mapped cave", open, [](Trace& t) { t.Stay(30, kDeep); }, 1, 1.4, "mapped 1.4s", 1);
        add("enter an unmapped cellar, 10 m deep", open, [](Trace& t) { t.Stay(30, { 10, false, false, false, 1 }); }, 1, 5.9, "deep 5.9s", 1);
        add("teleport cave -> surface", cave, [](Trace& t) { t.Jump(500).Stay(20, kOpen); }, 0, 0.0, "jump", 1);
        // a target that is neither open sky nor deep: the surface, except next to mapped rock
        add("teleport cave -> dug base, 5 m deep", cave, [](Trace& t) { t.Jump(500).Stay(20, { 5, false, false, false, 0 }); }, 0, 0.0, "jump", 1);
        add("teleport cave -> 1.5 m down, own ground", cave, [](Trace& t) { t.Jump(500).Stay(20, { 1.5f, false, false, true, 0 }); }, 0, 0.0, "jump", 1);
        add("teleport cave -> ramp of a cave, 5 m deep", cave, [](Trace& t) { t.Jump(500).Stay(20, { 5, true, true, false, 0 }); }, -1, 0, "", 0);
        add("lit gap 3 s in a cave", cave, [](Trace& t) { t.Stay(3, kLit).Stay(20, kDeep); }, -1, 0, "", 0);
        // Accepted (minimap.md 1.4 a): a lit gap of more than 4 s is the same signal as an exit.
        add("lit gap 8 s in a cave", cave, [](Trace& t) { t.Stay(8, kLit).Stay(20, kDeep); }, 0, 3.9, "sky near rock 3.9s", 2);
        add("shallow real cave, -2 m, 60 s", cave, [](Trace& t) { t.Stay(60, { -2, true, true, false, 3 }); }, -1, 0, "", 0);
        add("bridge 3 s, surface view", open, [](Trace& t) { t.Stay(0.5, { 12, true, true, false, 5 }).Stay(3, { 12, false, true, false, 5 }).Stay(10, kOpen); },
            -1, 0, "", 0);
        add("gorge floor, 5 m deep, walking", cave, [](Trace& t) { t.Stay(60, { 5, false, false, false, 4 }); }, 0, 9.9, "walked out 9.9s", 1);
        add("cellar, 5 m deep, standing", cave, [](Trace& t) { t.Stay(60, { 5, false, false, false, 0 }); }, -1, 0, "", 0);
        // short spells minutes apart are no evidence together
        add("gorge, 0.4 s at 8.5 m every 20 s, 20 min", open, [](Trace& t) {
            for (int i = 0; i < 60; ++i) t.Stay(19.6, { 5, false, false, false, 4 }).Stay(0.4, { 8.5f, false, false, false, 4 }); }, -1, 0, "", 0);
        add("cellar, 0.2 s at 0.5 m every 30 s, 20 min", cave, [](Trace& t) {
            for (int i = 0; i < 40; ++i) t.Stay(29.8, { 5, false, false, false, 0 }).Stay(0.2, { 0.5f, false, false, false, 0 }); }, -1, 0, "", 0);
        add("zigzag at the mouth, 1 s / 1 s", cave, [](Trace& t) { for (int i = 0; i < 20; ++i) t.Stay(1, i % 2 ? kMouth : kDeep); }, -1, 0, "", 0);
        add("zigzag open / deep, 2 s / 2 s", cave, [](Trace& t) { for (int i = 0; i < 20; ++i) t.Stay(2, i % 2 ? kOpen : kDeep); }, -2, 0, "", 0);
        // slope: a hillside is far above the lowest terrain around it; the way out leads over a ramp that
        // first turns shallow (still rock), then a steep slope
        add("slope, surface, 60 s", open, [](Trace& t) { for (int i = 0; i < 20; ++i) t.Stay(3, { i % 2 ? -14.0f : 0.8f, false, false, true, 4 }); }, -1, 0, "", 0);
        add("exit over a ramp onto a steep slope", cave, [](Trace& t) { t.Stay(2, { 6, true, true, false, 4 }).Stay(20, { -12, false, true, true, 4 }); },
            0, 3.2, "sky 1.2s", 1);
        // ruin: a cellar without a plan under a ruin, 4 m down, seen from both views
        add("ruin cellar, 4 m, surface view", open, [](Trace& t) { t.Stay(40, { 4, false, false, false, 2 }).Stay(5, kOpen); }, -1, 0, "", 0);
        add("exit through a ruin cellar (4 s)", cave, [](Trace& t) { t.Stay(4, { 4, false, true, false, 3 }).Stay(20, kOpen); }, 0, 5.2, "sky 1.2s", 1);
        // cellar in a slope: only the plan's "inside" tells it from the open land under an arch
        add("cellar in a slope", open, [](Trace& t) { t.Stay(60, kCellar); }, 1, 1.4, "mapped 1.4s", 1);
        add("cellar in a slope, from a cave", cave, [](Trace& t) { t.Stay(60, kCellar); }, -1, 0, "", 0);
        add("cellar in a slope, by teleport", open, [](Trace& t) { t.Jump(500).Stay(60, kCellar); }, 1, 0.0, "jump", 1);
        add("out of the cellar", Trace().Stay(20, kCellar), [](Trace& t) { t.Stay(2, kArch).Stay(30, kOpen); }, 0, 2.0, "sky 2.0s", 1);
        add("through the hall of a tower, 8 s", Trace().Stay(20, kCellar), [](Trace& t) { t.Stay(8, kArch).Stay(30, kCellar); }, -1, 0, "", 0);
        add("out of a cave, standing under an arch", cave, [](Trace& t) { t.Stay(30, kArch); }, 0, 9.9, "sky under roof 9.9s", 1);
        add("under an arch, 60 s", open, [](Trace& t) { t.Stay(60, kArch); }, -1, 0, "", 0);
        add("no plan: cellar in a slope", open, [](Trace& t) { t.Stay(60, kCellar); }, -1, 0, "", 0, false);
        // tunnel: in at one side of a hill, out at the other
        add("tunnel, 1 s under the rock", open, [](Trace& t) { t.Stay(1, { 14, true, true, false, 6 }).Stay(20, kOpen); }, -1, 0, "", 0);
        add("tunnel, 12 s under the rock", open, [](Trace& t) { t.Stay(12, { 14, true, true, false, 6 }).Stay(30, kOpen); }, 1, 1.4, "mapped 1.4s", 2);
        // several floors: up and down inside one cave, some floors at the height of the terrain outside
        add("several floors, 35 .. -4 m", cave, [](Trace& t) {
            for (const float depth : { 35.0f, 22.0f, 9.0f, 3.0f, -4.0f, 0.5f, 6.0f, 18.0f, 35.0f }) t.Stay(6, { depth, true, true, false, 3 }); }, -1, 0, "", 0);
        // Hollow Hall: in by portal, a pause, out by portal to the surface or back into a cave
        add("Hollow Hall by portal", open, [](Trace& t) { t.Jump(8000).Stay(60, kHallPlace).Gap(30).Stay(20, kHallPlace); }, 1, 0.0, "jump", 1);
        add("Hollow Hall -> surface by portal", Trace().Stay(5, kOpen).Jump(8000).Stay(40, kHallPlace), [](Trace& t) { t.Jump(8000).Stay(30, kOpen); },
            0, 0.0, "jump", 1);
        add("Hollow Hall -> cave by portal", Trace().Stay(5, kOpen).Jump(8000).Stay(40, kHallPlace), [](Trace& t) { t.Jump(8000).Stay(30, kDeep); },
            -1, 0, "", 0);
        // re-entry: out and in again. An exit to open ground is proven and takes no longer the second time
        // (changed on purpose, it was held for 5 s); only next to mapped rock it is held longer then.
        add("re-entry after 20 s", Trace().Stay(20, kDeep).Stay(20, kOpen), [](Trace& t) { t.Stay(60, kDeep); }, 1, 1.4, "mapped 1.4s", 1);
        add("exit 5 s after a re-entry", Trace().Stay(40, kDeep).Stay(10, kOpen).Stay(5, kDeep), [](Trace& t) { t.Stay(30, kOpen); }, 0, 1.2, "sky 1.2s", 1);
        add("lit gap 5 s after a re-entry", Trace().Stay(40, kDeep).Stay(10, kOpen).Stay(5, kDeep), [](Trace& t) { t.Stay(30, kLit); },
            0, 4.9, "sky near rock 4.9s", 1);
        // without a floor plan nothing is known about rock: only the own ground proves the sky
        add("no plan: exit to open ground", Trace().Stay(20, kDeep), [](Trace& t) { t.Stay(30, kOpen); }, 0, 1.2, "sky 1.2s", 1, false);
        add("no plan: exit onto a roof", Trace().Stay(20, kDeep), [](Trace& t) { t.Stay(30, { -1, false, false, false, 1 }); }, 0, 3.9, "sky near rock 3.9s",
            1, false);
        add("no plan: enter a cave", Trace().Stay(10, kOpen), [](Trace& t) { t.Stay(30, kDeep); }, 1, 5.9, "deep 5.9s", 1, false);
        return cases;
    }

    std::string Cell(const std::vector<Switch>& switches, std::uint32_t from, int want)
    {
        char text[32];
        if (want >= 0)
        {
            const double d = Delay(switches, from, want == 1);
            std::snprintf(text, sizeof(text), d < 0 ? "never" : "%.1f s", d);
        }
        else
            std::snprintf(text, sizeof(text), CountAfter(switches, from) == 0 ? "stays" : "%zu flips", CountAfter(switches, from));
        return text;
    }

    void TestViewTraces()
    {
        std::printf("view, seconds after the player's place changed:\n  %-38s %9s %9s  %s\n", "case", "1.0.0", "2.0.0", "reason");
        for (const ViewCase& c : ViewCases())
        {
            const std::vector<Switch> before = RunOld(c.trace.Steps()), after = RunNew(c.trace.Steps(), c.plan);
            std::string reason;
            for (const Switch& s : after)
                if (reason.empty() && static_cast<std::int32_t>(s.tick - c.from) >= 0)
                    reason = s.reason;
            std::printf("  %-38s %9s %9s  %s\n", c.name, Cell(before, c.from, c.want).c_str(), Cell(after, c.from, c.want).c_str(), reason.c_str());
            if (c.want == -2)
                continue;
            const double d = Delay(after, c.from, c.want == 1);
            Check(CountAfter(after, c.from) == c.flips && (c.want == -1 || (d >= 0 && d <= c.maxSeconds + 0.001)) && reason.rfind(c.reason, 0) == 0,
                std::string("view: ") + c.name + " (" + std::to_string(d) + " s, " + std::to_string(CountAfter(after, c.from)) + " switches, " + reason + ")");
        }

        // A proven exit as the player sees it: the sky is reached at any moment between two samples and
        // the view changes with the next Update (every 500 ms), at any phase of both.
        // This holds for every exit of a player who goes in and out all the time.
        std::mt19937 random(3);
        Trace visits;
        std::vector<std::uint32_t> exits;
        for (int i = 0; i < 400; ++i)
        {
            visits.Stay(3 + random() % 25, kDeep);
            exits.push_back(visits.Now() - 99);             // just after the last sample underground
            visits.Stay(2 + random() % 25, kOpen);
        }
        const std::vector<Switch> switches = RunNew(visits.Steps());
        double worst = 0;
        std::size_t late = 0;
        for (const std::uint32_t left : exits)
        {
            const double evidence = Delay(switches, left, false);
            double drawn = 0;
            for (std::uint32_t phase = 0; phase < 500; phase += 10)
            {
                double update = phase / 1000.0;
                while (update < evidence)
                    update += 0.5;
                drawn = (std::max)(drawn, update);
            }
            worst = (std::max)(worst, drawn);
            late += evidence < 0 || drawn > 2.0 ? 1 : 0;
        }
        std::printf("view: a proven exit is drawn at most %.2f s after the last step in the cave (400 visits, sample and Update period included)\n", worst);
        Check(late == 0 && switches.size() == 800, "view: a proven exit takes at most 2.0 s with the sample and Update periods, also after many visits (" +
            std::to_string(late) + " later)");
    }

    std::vector<Switch> FeedView(CM::ViewController& view, const std::vector<Sample>& samples)
    {
        std::vector<Switch> out;
        for (const Sample& s : samples)
        {
            CM::ViewChange change;
            if (view.Feed(s, {}, change))
                out.push_back({ s.tick, change.cave, change.reason });
        }
        return out;
    }

    void TestViewController()
    {
        const auto fresh = MinimapCave::SampleFresh;
        const auto jump = static_cast<std::uint8_t>(MinimapCave::SampleFresh | MinimapCave::SampleJump);
        {
            CM::ViewController v;
            const auto sw = FeedView(v, { S(1000, 0, 0, 0, State::Surface, fresh, 0.0f), S(1100, 0, 0, 0, State::Hall) });
            Check(sw.size() == 1 && sw[0].cave && sw[0].reason == "hall 0.0s" && v.Cave(), "view: surface -> hall switches at once (reason hall)");
        }
        {
            CM::ViewController v;
            const auto sw = FeedView(v, { S(1000, 0, 0, 0, State::Surface, fresh, 0.0f), S(1100, 900, 0, 0, State::Underground, jump) });
            Check(sw.size() == 1 && sw[0].cave && sw[0].reason == "jump 0.0s", "view: a jump landing underground switches at once (reason jump)");
        }
        {
            CM::ViewController v;                           // the feed was silent and the player is somewhere else: no jump flag
            const auto sw = FeedView(v, { S(1000, 0, 0, 0, State::Surface, fresh, 0.0f), S(60000, 16, 0, 0, State::Underground, fresh) });
            Check(sw.size() == 1 && sw[0].cave && sw[0].reason == "jump 0.0s", "view: more than 15 m moved over a pause is judged at once");
        }
        {
            CM::ViewController v;
            FeedView(v, { S(0, 0, 0, 0, State::Hall) });
            const auto sw = FeedView(v, { S(100, 5000, 0, 0, State::Surface, jump, -5.0f) });
            Check(sw.size() == 1 && !sw[0].cave && sw[0].reason == "jump 0.0s", "view: a jump landing on the surface switches back at once");
        }
        {
            CM::ViewController v;
            std::vector<Sample> s;
            for (std::uint32_t t = 0; t <= 3000; t += 100) s.push_back(S(t, 0, 0, 0, State::Underground));
            for (std::uint32_t t = 3100; t <= 3500; t += 100) s.push_back(S(t, 0, 0, 0, State::Unknown, 0, std::nanf("")));
            for (std::uint32_t t = 3600; t <= 7000; t += 100) s.push_back(S(t, 0, 0, 0, State::Underground));
            const auto sw = FeedView(v, s);
            Check(sw.size() == 1 && sw[0].tick == 6500, "view: samples without terrain are no evidence and restart nothing");
        }
        {
            CM::Core core;
            core.SetMode(CM::ViewMode::Cave);
            core.Feed(S(100, 10, 10, 10, State::Surface, MinimapCave::SampleFresh, 0.0f), nullptr, 0);
            Check(core.Shown() && !core.AutoCave(), "view: mode cave shows the cave view on the surface");
            core.SetMode(CM::ViewMode::Surface);
            core.Feed(S(200, 10, 10, 10, State::Hall), nullptr, 0);
            Check(!core.Shown() && core.AutoCave(), "view: mode surface keeps the surface in a hall");
            core.SetMode(CM::ViewMode::Auto);
            core.Refresh();
            Check(core.Shown(), "view: mode auto follows the auto view");
            Check(CM::NextViewMode(CM::ViewMode::Auto) == CM::ViewMode::Surface && CM::NextViewMode(CM::ViewMode::Surface) == CM::ViewMode::Cave &&
                CM::NextViewMode(CM::ViewMode::Cave) == CM::ViewMode::Auto, "view: the key cycles auto -> surface -> cave -> auto");
        }

        // The log of 2026-12-05 (detector state lines, UTC). 1.0.0 gave exactly 14 switches for it, each
        // 6 s (in) or 10 s (out) after its line. The expectation changed on purpose with the evidence
        // rule: the view no longer waits for the detector's lines (they come 2 s / 3 s after the depth
        // changed, their held=), so the replay feeds the depth from the start of each spell, on mapped
        // rock and open ground. Every spell of the log is long enough to show now, also the ones of 4 to
        // 5 s that the old holds hid (documented in minimap.md 1.4 b).
        const auto T = [](int h, int m, double s) { return static_cast<std::uint32_t>(((h * 60 + m) * 60) * 1000 + std::lround(s * 1000.0)); };
        struct Change { std::uint32_t t; State s; };
        const Change changes[] = {
            { T(22, 11, 54), State::Surface }, { T(22, 17, 2), State::Underground }, { T(22, 17, 6), State::Surface },
            { T(22, 21, 41), State::Underground }, { T(22, 22, 1), State::Surface }, { T(22, 22, 6), State::Underground },
            { T(22, 22, 10), State::Surface }, { T(22, 22, 29), State::Underground }, { T(22, 23, 37), State::Surface },
            { T(22, 23, 50), State::Underground }, { T(22, 24, 1), State::Surface }, { T(22, 26, 47), State::Underground },
            { T(22, 39, 53), State::Surface }, { T(22, 42, 48), State::Underground }, { T(22, 42, 51), State::Surface },
            { T(22, 42, 55), State::Underground }, { T(22, 44, 7), State::Surface }, { T(22, 46, 48), State::Underground },
            { T(22, 47, 17), State::Surface }, { T(22, 49, 3), State::Underground }, { T(22, 50, 50), State::Surface },
            { T(22, 50, 58), State::Underground }, { T(22, 52, 4), State::Surface } };
        const std::uint32_t end = T(22, 59, 17);
        // Every "position lost" .. "position back" spell of the log (no samples in between).
        const std::uint32_t lost[6][2] = { { T(22, 17, 8.2), T(22, 17, 12) }, { T(22, 20, 11.9), T(22, 20, 14) }, { T(22, 22, 34), T(22, 22, 36.2) },
            { T(22, 27, 51.5), T(22, 28, 19) }, { T(22, 29, 21), T(22, 29, 48) }, { T(22, 41, 21.7), T(22, 41, 31) } };
        const auto began = [](const Change& c) { return c.t - (c.s == State::Underground ? 2000u : 3000u); };
        CM::ViewController replay;
        std::vector<Switch> got;
        std::size_t next = 1;
        for (std::uint32_t t = changes[0].t; t <= end; t += 100)
        {
            while (next < std::size(changes) && began(changes[next]) <= t)
                ++next;
            const bool under = changes[next - 1].s == State::Underground;
            bool isLost = false;
            for (const auto& l : lost)
                isLost = isLost || (t > l[0] && t < l[1]);
            if (isLost)
                continue;
            Sample s = S(t, 5900.0f, 760.0f, 1495.0f, under ? State::Underground : State::Surface, 0, under ? 30.0f : -3.0f);
            s.ground = under ? 790.0f : 760.0f;
            CM::ViewChange change;
            if (replay.Feed(s, { true, under, under }, change))
                got.push_back({ t, change.cave, change.reason });
        }
        std::printf("replay of 2026-12-05: %zu switches:", got.size());
        for (const Switch& s : got)
            std::printf(" %s %02u:%02u:%04.1f (%s)", s.cave ? "enter" : "leave", s.tick / 3600000, s.tick / 60000 % 60, (s.tick % 60000) / 1000.0, s.reason.c_str());
        std::printf("\n");
        // every state line has its switch, never later than the line itself, and nothing else switches
        bool same = true;
        std::size_t used = 0;
        for (std::size_t i = 1; i < std::size(changes) && same; ++i)
        {
            const bool under = changes[i].s == State::Underground;
            if (used < got.size() && got[used].cave == under && got[used].tick >= began(changes[i]) &&
                (i + 1 == std::size(changes) || got[used].tick < began(changes[i + 1])))
                ++used;
            else if (i + 1 < std::size(changes) && began(changes[i + 1]) - began(changes[i]) > 5000)
                same = false;                               // a longer spell must show
        }
        Check(same && used == got.size(), "view: the replay of the 2026-12-05 log switches with every spell of the log and nothing else");
    }

    // ------------------------------------------------------------------ 2. recorder

    void TestRecorder()
    {
        {
            CM::Core core;
            core.Feed(S(1000, 100.5f, 50.0f, 200.5f, State::Underground, MinimapCave::SampleFresh), nullptr, 0);
            for (int i = 1; i <= 9; ++i)
                core.Feed(S(1000 + i * 100, 100.5f + 0.3f * i, 50.0f, 200.5f, State::Underground), nullptr, 0);
            Check(core.stats().recorded == 3, "recorder: moves < 1 m are skipped (0.3 m steps: every 4th sample)");
        }
        {
            CM::Core core;
            for (int i = 0; i <= 10; ++i)
                core.Feed(S(1000 + i * 100, 100.5f + i, 50.0f, 200.5f, State::Underground, i == 0 ? MinimapCave::SampleFresh : 0), nullptr, 0);
            const std::size_t cells = CountCells(core.store());
            Check(cells >= 10 && cells <= 11, "recorder: a 10 m straight walk marks 10-11 cells (" + std::to_string(cells) + ")");
            Check(core.store().TestCell(105, 200, CM::BandOf(50.0f)), "recorder: the cells lie on the path in the player's band");
        }
        {
            CM::Core core;
            core.Feed(S(1000, 100.5f, 50.0f, 200.5f, State::Underground, MinimapCave::SampleFresh), nullptr, 0);
            core.Feed(S(1100, 110.5f, 50.0f, 200.5f, State::Underground, MinimapCave::SampleFresh | MinimapCave::SampleJump), nullptr, 0);
            Check(CountCells(core.store()) == 2 && !core.store().TestCell(105, 200, CM::BandOf(50.0f)), "recorder: a jump breaks the polyline");
            core.Feed(S(1200, 111.5f, 50.0f, 200.5f, State::Underground), nullptr, 0);
            core.Feed(S(3000, 131.5f, 50.0f, 200.5f, State::Underground, MinimapCave::SampleFresh), nullptr, 0);   // gap, moved 20 m
            Check(!core.store().TestCell(121, 200, CM::BandOf(50.0f)), "recorder: a gap with > 15 m moved breaks the polyline");
            core.Feed(S(4500, 141.5f, 50.0f, 200.5f, State::Underground, MinimapCave::SampleFresh), nullptr, 0);   // gap, moved 10 m
            Check(core.store().TestCell(136, 200, CM::BandOf(50.0f)), "recorder: a gap with 10 m moved keeps the polyline");
            core.Feed(S(4600, 145.5f, 50.0f, 200.5f, State::Hall, 0, 30.0f, 0x12F68CCF), nullptr, 0);
            Check(!core.store().TestCell(143, 200, CM::BandOf(50.0f)), "recorder: a hall marker change breaks the polyline");
            core.Feed(S(4700, 147.5f, 70.0f, 200.5f, State::Hall, 0, 30.0f, 0x12F68CCF), nullptr, 0);   // dy 20
            Check(!core.store().TestCell(146, 200, CM::BandOf(60.0f)), "recorder: |dy| > 15 m breaks the polyline");
            core.Feed(S(4800, 147.5f, 70.0f, 220.5f, State::Hall, 0, 30.0f, 0x12F68CCF), nullptr, 0);   // 20 m horizontal
            Check(!core.store().TestCell(147, 210, CM::BandOf(70.0f)), "recorder: > 15 m horizontal breaks the polyline");
        }
        {
            CM::Core core;
            core.Feed(S(1000, 25000.0f, 50.0f, 200.0f, State::Underground, MinimapCave::SampleFresh), nullptr, 0);
            core.Feed(S(1100, 100.0f, 50.0f, -20001.0f, State::Underground), nullptr, 0);
            core.Feed(S(1200, std::nanf(""), 50.0f, 200.0f, State::Underground), nullptr, 0);
            Check(core.store().chunks().empty(), "recorder: samples outside +-20000 m and NaN are rejected");
        }
        {
            CM::Core core;
            core.Feed(S(1000, 100.5f, 50.0f, 200.5f, State::Surface, MinimapCave::SampleFresh, 0.0f), nullptr, 0);
            core.Feed(S(1100, 101.5f, 50.0f, 200.5f, State::Surface, 0, 0.0f), nullptr, 0);
            Check(core.store().chunks().empty(), "recorder: nothing is recorded on the surface in the auto view");
        }
        // the detector's 64-entry ring
        std::vector<std::uint16_t> flat(1280u * 1280u, static_cast<std::uint16_t>(1000 * 16));
        MinimapCave::SetHeightLayer(flat.data(), 1280, 10240.0f);
        MinimapCave::SetMapEnabled(true);
        for (int i = 0; i < 70; ++i)
        {
            std::int64_t x = 0, y = 0, z = 0;
            MinimapCave::WorldToFixed(3000.0 + i, x);
            MinimapCave::WorldToFixed(950.0, y);
            MinimapCave::WorldToFixed(3000.0, z);
            MinimapCave::OnPosition(90000u + static_cast<std::uint32_t>(i) * 100u, x, y, z, 30, 1);
        }
        MinimapCave::Sample ring[MinimapCave::kSampleRingSize];
        std::uint32_t dropped = 0;
        const std::size_t n = MinimapCave::DrainSamples(ring, MinimapCave::kSampleRingSize, dropped);
        Check(n == 64 && dropped == 6 && ring[0].state == State::Underground, "recorder: the 64-entry sample ring counts its overflow (6 dropped)");
        MinimapCave::SetMapEnabled(false);
        MinimapCave::SetHeightLayer(nullptr, 0, 0.0f);
    }

    // ------------------------------------------------------------------ 3. floors

    void TestFloors()
    {
        CM::Core core;
        core.SetMode(CM::ViewMode::Cave);
        std::uint32_t t = 1000;
        const auto feed = [&](float x, float y) { core.Feed(S(t, x, y, 300.0f, State::Underground, t == 1000 ? MinimapCave::SampleFresh : 0), nullptr, 0); t += 100; };
        float x = 100.0f;
        feed(x, 100.0f);
        Check(core.HaveFloor() && core.FloorY() == 100.0f, "floor: set to the player's y when the view becomes shown");
        for (int i = 0; i < 40; ++i)
            feed(x += 0.5f, 100.0f + ((i % 2) ? 2.0f : -2.0f));
        Check(core.FloorY() == 100.0f, "floor: +-2 m bumps keep floorY");
        for (int i = 0; i < 9; ++i)
            feed(x += 0.5f, 106.0f);
        Check(core.FloorY() == 100.0f, "floor: a 6 m step held 0.8 s keeps floorY");
        feed(x += 0.5f, 106.0f);
        feed(x += 0.5f, 106.0f);
        Check(core.FloorY() == 106.0f, "floor: a 6 m step changes it after 1 s");
        feed(x += 0.5f, 97.0f);
        Check(core.FloorY() == 106.0f, "floor: a 9 m drop within 0.1 s (falling) keeps floorY in the air");
        feed(x += 0.5f, 97.0f);
        Check(core.FloorY() == 97.0f, "floor: the 9 m drop changes it at once on the first sample after the landing");
        // a ramp going up 0.05 m per sample (0.5 m/s): changes in steps of 3..4 m
        std::vector<float> floors;
        float y = 97.0f;
        float last = core.FloorY();
        for (int i = 0; i < 600; ++i)
        {
            y += 0.05f;
            feed(x += 0.1f, y);
            if (core.FloorY() != last)
            {
                floors.push_back(core.FloorY() - last);
                last = core.FloorY();
            }
        }
        bool steps = floors.size() >= 5;
        for (float d : floors)
            steps = steps && d > 3.0f && d < 4.1f;
        Check(steps, "floor: a ramp updates floorY in 3..4 m steps (" + std::to_string(floors.size()) + " steps)");

        // A long drop (the Springlands hall, 08:42:16Z: 236 -> 191 m): no floor in the air, one change on landing.
        {
            CM::Core fall;
            fall.SetMode(CM::ViewMode::Cave);
            std::uint32_t ft = 1000;
            CM::Note notes[CM::kMaxNotes];
            int floorNotes = 0;
            std::vector<float> seen;
            const auto step = [&](float fx, float fy) {
                const int n = fall.Feed(S(ft, fx, fy, 8914.0f, State::Hall, ft == 1000 ? MinimapCave::SampleFresh : 0, 400.0f, 0x2A), notes, CM::kMaxNotes);
                for (int i = 0; i < n; ++i)
                    floorNotes += notes[i].kind == CM::NoteKind::Floor ? 1 : 0;
                seen.push_back(fall.FloorY());
                ft += 100;
            };
            float fx = 1126.0f;
            for (int i = 0; i < 20; ++i)
                step(fx += 0.4f, 236.0f);                   // on the ledge
            float fy = 236.0f, vy = 0.0f;
            while (fy > 191.0f)
            {
                vy += 9.8f * 0.1f;                          // free fall (m/s), 0.1 s steps: about 3 s
                fy = (std::max)(191.0f, fy - vy * 0.1f);
                step(fx += 0.3f, fy);
            }
            const std::size_t landed = seen.size();
            for (int i = 0; i < 20; ++i)
                step(fx += 0.4f, 191.0f);
            bool air = true;
            for (std::size_t i = 0; i + 1 < landed; ++i)
                air = air && seen[i] == 236.0f;
            Check(air && seen.back() == 191.0f && floorNotes == 1,
                "floor: a 45 m drop moves floor_y once, after the landing (" + std::to_string(floorNotes) + " floor notes)");
        }
        // A fast stair run (5 m/s up) is no fall: it still follows after 1 s.
        {
            CM::Core run;
            run.SetMode(CM::ViewMode::Cave);
            std::uint32_t rt = 1000;
            float ry = 100.0f;
            run.Feed(S(rt, 50.0f, ry, 50.0f, State::Underground, MinimapCave::SampleFresh), nullptr, 0);
            for (int i = 1; i <= 16; ++i)
                run.Feed(S(rt += 100, 50.0f + 0.5f * i, ry += 0.5f, 50.0f, State::Underground), nullptr, 0);
            for (int i = 0; i < 12; ++i)
                run.Feed(S(rt += 100, 58.0f + 0.5f * i, ry, 50.0f, State::Underground), nullptr, 0);
            Check(run.FloorY() == ry, "floor: a run up stairs at 5 m/s still moves floor_y");
        }
    }

    // ------------------------------------------------------------------ 3b. forced view mode (the cave view key)

    // The Springlands Hollow Hall session of 2026-12-06 (UTC): portal into the hall at 08:24:22,
    // the key twice at 08:56:00 and 08:56:03 (Surface, then Cave), the portal out to the cave at
    // 09:17:02, fast travel home at 09:17:30, then walking at home (down the house steps).
    void TestForcedMode()
    {
        const auto T = [](int h, int m, double s) { return static_cast<std::uint32_t>(((h * 60 + m) * 60) * 1000 + std::lround(s * 1000.0)); };
        constexpr std::uint32_t kHall = 0x6B1D2C3Au;
        CM::Core core;
        CM::Note notes[CM::kMaxNotes];
        std::vector<CM::Note> got;
        const auto feed = [&](const Sample& s) {
            const int n = core.Feed(s, notes, CM::kMaxNotes);
            got.insert(got.end(), notes, notes + n);
        };
        const auto countKind = [&](CM::NoteKind kind) {
            std::size_t n = 0;
            for (const CM::Note& note : got)
                n += note.kind == kind ? 1 : 0;
            return n;
        };
        // before: the cave near 2770/1380 (underground), then the portal
        std::uint32_t t = T(8, 23, 50);
        for (int i = 0; t < T(8, 24, 22); ++i, t += 100)
            feed(S(t, 2769.5f, 978.5f, 1378.8f - 0.01f * i, State::Underground, i == 0 ? MinimapCave::SampleFresh : 0, 290.0f));
        feed(S(t = T(8, 24, 22), 1396.8f, 285.0f, 8916.2f, State::Hall, MinimapCave::SampleFresh | MinimapCave::SampleJump, 400.0f, kHall));
        Check(core.Shown() && core.Mode() == CM::ViewMode::Auto, "forced: the portal into the hall shows the cave view (auto)");
        // walking in the hall (a slow loop), the key twice at 08:56:00 / 08:56:03
        bool pressed1 = false, pressed2 = false;
        for (int i = 0; (t += 100) < T(9, 17, 2); ++i)
        {
            if (!pressed1 && t >= T(8, 56, 0))
            {
                core.SetMode(CM::NextViewMode(core.Mode()));
                core.Refresh();
                pressed1 = true;
                Check(core.Mode() == CM::ViewMode::Surface && !core.Shown(), "forced: the first press forces the surface in the hall");
            }
            if (!pressed2 && t >= T(8, 56, 3))
            {
                core.SetMode(CM::NextViewMode(core.Mode()));
                core.Refresh();
                pressed2 = true;
                Check(core.Mode() == CM::ViewMode::Cave && core.Shown(), "forced: the second press forces the cave (looks like auto in the hall)");
            }
            const float a = 0.002f * static_cast<float>(i);
            feed(S(t, 1300.0f + 60.0f * std::cos(a), 285.0f, 8900.0f + 40.0f * std::sin(a), State::Hall, 0, 400.0f, kHall));
        }
        Check(core.Mode() == CM::ViewMode::Cave, "forced: 21 minutes of walking in the hall keep the forced mode");
        const std::size_t modeBefore = countKind(CM::NoteKind::Mode);
        // the portal out: back to the cave mouth (underground, a jump)
        feed(S(t = T(9, 17, 2), 2769.8f, 978.0f, 1379.2f, State::Underground, MinimapCave::SampleFresh | MinimapCave::SampleJump, 290.2f));
        const CM::Note* mode = nullptr;
        for (const CM::Note& note : got)
            if (note.kind == CM::NoteKind::Mode)
                mode = &note;
        Check(modeBefore == 0 && countKind(CM::NoteKind::Mode) == 1 && mode != nullptr && mode->exitKind == static_cast<std::uint8_t>(CM::ViewMode::Cave) &&
            std::strcmp(mode->view.reason, "jump") == 0 && mode->view.cave, "forced: the portal jump ends the forced Cave (one Mode note, was cave, view cave)");
        Check(core.Mode() == CM::ViewMode::Auto && core.Shown(), "forced: after the portal jump the mode is Auto and the auto view shows the cave");
        for (int i = 0; (t += 100) < T(9, 17, 30); ++i)
            feed(S(t, 2769.5f, 977.0f, 1379.2f + 0.2f * static_cast<float>(i % 30), State::Underground, 0, 290.0f));
        // fast travel home: surface, depth -5.6 m
        const std::size_t cellsBefore = CountCells(core.store());
        const std::size_t stairsBefore = core.store().stairs().size();
        feed(S(t = T(9, 17, 30), 3309.8f, 815.2f, 2432.0f, State::Surface, MinimapCave::SampleFresh | MinimapCave::SampleJump, -5.6f));
        Check(core.Mode() == CM::ViewMode::Auto && !core.Shown() && !core.AutoCave(), "forced: at home the surface view is shown (auto)");
        Check(countKind(CM::NoteKind::Mode) == 1, "forced: the second jump (already auto) adds no Mode note");
        // walking at home: to the steps, down 815 -> 810.3 m, around the cellar, back up (2 minutes)
        for (int i = 0; i < 40; ++i)
            feed(S(t += 100, 3309.8f + 0.2f * i, 815.2f, 2432.0f - 0.08f * i, State::Surface, 0, -5.6f));
        for (int i = 0; i < 40; ++i)
            feed(S(t += 100, 3317.6f + 0.1f * i, 815.0f - 0.1175f * i, 2428.7f + 0.075f * i, State::Surface, 0, -0.7f));
        for (int i = 0; i < 1100; ++i)
            feed(S(t += 100, 3321.5f + 3.0f * std::sin(0.01f * i), 810.4f, 2431.7f + 3.0f * std::cos(0.01f * i), State::Surface, 0, -0.7f));
        Check(core.Mode() == CM::ViewMode::Auto && !core.Shown(), "forced: the replay 08:56 .. 09:17:30 ends in Auto with the surface view at home");
        Check(CountCells(core.store()) == cellsBefore && core.store().stairs().size() == stairsBefore,
            "forced: nothing recorded at home (no cells, no stair at the house steps)");
        std::printf("forced replay: %zu notes, mode notes %zu, cells %zu, stairs %zu, mode %s, view %s\n", got.size(), countKind(CM::NoteKind::Mode),
            CountCells(core.store()), core.store().stairs().size(), CM::ViewModeName(core.Mode()), core.Shown() ? "cave" : "surface");

        // Forced Cave chosen at home (no jump afterwards): shown, but the yard and the house are not recorded;
        // a cave the detector calls surface (2 m or more under the terrain) and unknown (no terrain) are.
        {
            CM::Core home;
            std::uint32_t h = 5000;
            home.Feed(S(h, 3309.8f, 815.2f, 2432.0f, State::Surface, MinimapCave::SampleFresh, -5.6f), nullptr, 0);
            home.SetMode(CM::ViewMode::Cave);
            home.Refresh();
            for (int i = 0; i < 60; ++i)
                home.Feed(S(h += 100, 3309.8f + 0.5f * i, 815.2f - 0.08f * i, 2432.0f, State::Surface, 0, -0.5f), nullptr, 0);
            Check(home.Shown() && home.store().chunks().empty() && home.store().stairs().empty(),
                "forced: forced Cave on open ground shows the cave view but records nothing");
            for (int i = 0; i < 20; ++i)
                home.Feed(S(h += 100, 3340.0f + 0.5f * i, 806.0f, 2432.0f, State::Surface, 0, 1.9f), nullptr, 0);
            Check(home.store().chunks().empty(), "forced: 1.9 m under the terrain still counts as surface (the detector's leave depth is 2 m)");
            for (int i = 0; i < 20; ++i)
                home.Feed(S(h += 100, 3350.0f + 0.5f * i, 804.0f, 2432.0f, State::Surface, 0, 3.5f), nullptr, 0);
            Check(home.store().TestCell(3355, 2432, CM::BandOf(804.0f)), "forced: a shallow cave the detector calls surface (3.5 m under the terrain) is recorded");
            for (int i = 0; i < 20; ++i)
                home.Feed(S(h += 100, 3370.0f + 0.5f * i, 804.0f, 2440.0f, State::Unknown, 0, std::nanf("")), nullptr, 0);
            Check(home.store().TestCell(3375, 2440, CM::BandOf(804.0f)), "forced: unknown (no terrain) is recorded under forced Cave");
            CM::Core autoHome;                              // the same shallow cave in Auto: not recorded (unchanged)
            h = 5000;
            for (int i = 0; i < 20; ++i)
                autoHome.Feed(S(h += 100, 3350.0f + 0.5f * i, 804.0f, 2432.0f, State::Surface, i == 0 ? MinimapCave::SampleFresh : 0, 3.5f), nullptr, 0);
            Check(autoHome.store().chunks().empty(), "forced: Auto still records no surface sample");
        }
        // Forced Surface ends at a jump too (into a hall: the cave view at once); walking does not end it.
        {
            CM::Core fs;
            std::uint32_t h = 1000;
            fs.SetMode(CM::ViewMode::Surface);
            fs.Feed(S(h, 100.0f, 50.0f, 100.0f, State::Surface, MinimapCave::SampleFresh, 0.0f), nullptr, 0);
            for (int i = 0; i < 600; ++i)                   // walking into a cave and staying 50 s: still forced
                fs.Feed(S(h += 100, 100.0f + 0.3f * i, 40.0f, 100.0f, i < 100 ? State::Surface : State::Underground, 0, i < 100 ? 0.0f : 20.0f), nullptr, 0);
            Check(fs.Mode() == CM::ViewMode::Surface && !fs.Shown() && fs.AutoCave(), "forced: walking into a cave keeps forced Surface");
            const int n = fs.Feed(S(h += 100, 700.0f, 250.0f, 9900.0f, State::Hall, MinimapCave::SampleFresh | MinimapCave::SampleJump, 400.0f, kHall), notes, CM::kMaxNotes);
            bool modeFirst = n >= 1 && notes[0].kind == CM::NoteKind::Mode && notes[0].exitKind == static_cast<std::uint8_t>(CM::ViewMode::Surface) &&
                notes[0].view.cave;
            Check(modeFirst && fs.Mode() == CM::ViewMode::Auto && fs.Shown(), "forced: a portal jump ends forced Surface (Mode note first, view cave)");
            // a jump with notes == nullptr: still ends the mode
            CM::Core quiet;
            quiet.SetMode(CM::ViewMode::Cave);
            quiet.Feed(S(1000, 10.0f, 10.0f, 10.0f, State::Surface, MinimapCave::SampleFresh | MinimapCave::SampleJump, 0.0f), nullptr, 0);
            Check(quiet.Mode() == CM::ViewMode::Auto && !quiet.Shown(), "forced: a jump ends the mode without a note buffer too");
        }
    }

    // ------------------------------------------------------------------ 4. stairs

    void TestStairs()
    {
        CM::Core core;
        std::uint32_t t = 1000;
        int notes = 0;
        CM::Note buf[CM::kMaxNotes];
        const auto feed = [&](float x, float y, float z) {
            const int n = core.Feed(S(t, x, y, z, State::Underground, t == 1000 ? MinimapCave::SampleFresh : 0), buf, CM::kMaxNotes);
            for (int i = 0; i < n; ++i) notes += buf[i].kind == CM::NoteKind::Stair ? 1 : 0;
            t += 100;
        };
        for (int i = 0; i <= 80; ++i)                       // a ladder: 8 m up within 1 m
            feed(500.0f + 0.01f * (i % 3), 100.0f + 0.1f * i, 600.0f + 0.01f * (i % 2));
        Check(core.store().stairs().size() == 1, "stairs: a ladder 8 m up gives one feature (" + std::to_string(core.store().stairs().size()) + ")");
        const CM::Stair st = core.store().stairs().empty() ? CM::Stair{} : core.store().stairs()[0];
        Check(st.yLow <= 100.5f && st.yHigh >= 107.5f, "stairs: the feature spans the ladder");
        for (int i = 0; i <= 80; ++i)                       // and down again
            feed(500.0f + 0.01f * (i % 3), 108.0f - 0.1f * i, 600.0f);
        Check(core.store().stairs().size() == 1, "stairs: climbing it twice merges into the same feature");
        Check(CM::ClassifyStair(st, 100.0f) == CM::SpriteUp && CM::ClassifyStair(st, st.yHigh) == CM::SpriteDown &&
            CM::ClassifyStair(st, 104.0f) == -1 && CM::ClassifyStair(st, 130.0f) == -1, "stairs: shown as up / down / hidden by floorY");

        CM::Core ramp;
        t = 1000;
        for (int i = 0; i <= 200; ++i)                      // a 30 degree ramp: 1 m horizontal, 0.577 m up per sample
            ramp.Feed(S(t += 100, 100.0f + i, 100.0f + 0.57735f * i, 100.0f, State::Underground, i == 0 ? MinimapCave::SampleFresh : 0), nullptr, 0);
        Check(ramp.store().stairs().empty(), "stairs: a 30 degree ramp gives none");
        CM::Core steep;
        t = 1000;
        for (int i = 0; i <= 40; ++i)                       // 50 degree stairs
            steep.Feed(S(t += 100, 100.0f + 0.6f * i, 100.0f + 0.715f * i, 100.0f, State::Underground, i == 0 ? MinimapCave::SampleFresh : 0), nullptr, 0);
        Check(!steep.store().stairs().empty(), "stairs: 50 degree stairs give a feature");
    }

    // ------------------------------------------------------------------ 5. entrances

    // Walks into a cave mouth: depth 0 .. 1.5 on the surface, then deeper; the detector switches at depth 9.
    std::uint32_t WalkToMouth(CM::Core& core, std::uint32_t t)
    {
        for (int i = 0; i <= 40; ++i)
        {
            const float depth = i < 20 ? 0.0f : 0.5f * (i - 17);    // < 2 m up to i = 20
            core.Feed(S(t += 100, 1000.0f + 0.5f * i, 300.0f - 0.2f * i, 2000.0f, State::Surface, i == 0 ? MinimapCave::SampleFresh : 0, depth), nullptr, 0);
        }
        return t;
    }

    void TestEntrances()
    {
        CM::Core core;
        std::uint32_t t = WalkToMouth(core, 1000);
        Check(core.store().chunks().empty(), "entrance: nothing recorded on the surface before");
        CM::Note notes[CM::kMaxNotes];
        int n = core.Feed(S(t += 100, 1020.5f, 291.8f, 2000.0f, State::Underground, 0, 12.0f), notes, CM::kMaxNotes);
        Check(core.store().exits().empty(), "entrance: surface -> underground only makes the mouth a candidate (the auto view is still on the surface)");
        bool exitNote = false, viewNote = false;
        for (int i = 1; i <= 60 && !viewNote; ++i)
        {
            n = core.Feed(S(t += 100, 1020.5f + 0.2f * i, 291.8f, 2000.0f, State::Underground, 0, 12.0f), notes, CM::kMaxNotes);
            for (int k = 0; k < n; ++k)
            {
                exitNote = exitNote || notes[k].kind == CM::NoteKind::Exit;
                viewNote = viewNote || (notes[k].kind == CM::NoteKind::View && notes[k].view.cave);
            }
            if (!viewNote)
                Check(core.store().exits().empty() || i == 60, "entrance: no exit before the auto view enters");
        }
        Check(viewNote && core.store().exits().size() == 1 && core.store().exits()[0].kind == CM::ExitMouth && exitNote,
            "entrance: the mouth exit is added when the auto view enters (6 s underground)");
        const CM::Exit e = core.store().exits().empty() ? CM::Exit{} : core.store().exits()[0];
        Check(std::fabs(e.x - 1010.0f) < 0.6f, "entrance: at the newest sample with depth < 2 m (x " + std::to_string(e.x) + ")");
        Check(core.store().TestCell(1015, 2000, CM::BandOf(300.0f - 0.2f * 30)), "entrance: the trail is back-filled from the mouth");

        // on a mapped cave floor the view enters after 1.5 s, before the detector's 2 s: the same mouth
        CM::Core quick;
        t = WalkToMouth(quick, 1000);
        for (int i = 0; i < 40; ++i)
            quick.Feed(S(t += 100, 1020.5f + 0.2f * i, 291.8f, 2000.0f, i < 20 ? State::Surface : State::Underground, 0, 12.0f), nullptr, 0,
                { true, true, true });
        Check(quick.AutoCave() && quick.store().exits().size() == 1 && std::fabs(quick.store().exits()[0].x - 1010.0f) < 0.6f &&
            quick.store().TestCell(1015, 2000, CM::BandOf(300.0f - 0.2f * 30)), "entrance: a quick entry on mapped rock finds the same mouth and back-fills");

        // a false alarm: 4 s underground, then the surface again: no exit, ever
        CM::Core alarm;
        t = WalkToMouth(alarm, 1000);
        for (int i = 0; i < 40; ++i)
            alarm.Feed(S(t += 100, 1020.5f + 0.1f * i, 291.8f, 2000.0f, State::Underground, 0, 12.0f), nullptr, 0);
        for (int i = 0; i < 150; ++i)
            alarm.Feed(S(t += 100, 1024.5f, 291.8f, 2000.0f, State::Surface, 0, 0.0f), nullptr, 0);
        Check(alarm.store().exits().empty() && !alarm.AutoCave(), "entrance: a 4 s false alarm adds no exit");

        // a surface spell inside a cave (the view stays on, 8 s) adds no exit when it ends. Since 2.0.0
        // it is the floor plan that keeps the view on (1.0.0: the 10 s hold), so the plan is given here.
        CM::Core spell;
        t = WalkToMouth(spell, 1000);
        for (int i = 0; i < 70; ++i)
            spell.Feed(S(t += 100, 1020.5f + 0.3f * i, 291.8f, 2000.0f, State::Underground, 0, 12.0f), nullptr, 0);
        const std::size_t before = spell.store().exits().size();
        for (int i = 0; i < 80; ++i)                        // 8 s "surface" deep inside (depth < 2 m by the height layer)
            spell.Feed(S(t += 100, 1060.0f + 0.3f * i, 285.0f, 2000.0f, State::Surface, 0, 1.0f), nullptr, 0, { true, true, true });
        for (int i = 0; i < 70; ++i)
            spell.Feed(S(t += 100, 1084.0f + 0.3f * i, 285.0f, 2000.0f, State::Underground, 0, 12.0f), nullptr, 0);
        Check(before == 1 && spell.store().exits().size() == 1 && spell.AutoCave(), "entrance: a surface spell inside the cave view adds no exit");

        // a teleport before the view entered drops the candidate (the jump adds its own exit)
        CM::Core tele;
        t = WalkToMouth(tele, 1000);
        tele.Feed(S(t += 100, 1020.5f, 291.8f, 2000.0f, State::Underground, 0, 12.0f), nullptr, 0);
        tele.Feed(S(t += 100, 5000.0f, 500.0f, 5000.0f, State::Surface, MinimapCave::SampleFresh | MinimapCave::SampleJump, 0.0f), nullptr, 0);
        for (int i = 0; i < 70; ++i)
            tele.Feed(S(t += 100, 5000.0f, 500.0f, 5000.0f + 0.2f * i, State::Surface, 0, 0.0f), nullptr, 0);
        Check(tele.store().exits().empty(), "entrance: a teleport drops the pending mouth");

        CM::Core hall;
        t = 1000;
        hall.Feed(S(t, 5937.8f, 700.0f, 4347.6f, State::Surface, MinimapCave::SampleFresh, 0.0f), nullptr, 0);
        hall.Feed(S(t += 100, 1789.5f, 405.5f, 9934.5f, State::Hall, MinimapCave::SampleFresh | MinimapCave::SampleJump, 400.0f, 0x12F68CCF), nullptr, 0);
        Check(hall.store().exits().size() == 1 && hall.store().exits()[0].kind == CM::ExitPortal, "entrance: a jump into a hall adds a portal");
        hall.Feed(S(t += 100, 1790.5f, 405.5f, 9934.5f, State::Hall, 0, 400.0f, 0x12F68CCF), nullptr, 0);
        hall.Feed(S(t += 100, 5937.8f, 700.0f, 4347.6f, State::Surface, MinimapCave::SampleFresh | MinimapCave::SampleJump, 0.0f), nullptr, 0);
        hall.Feed(S(t += 100, 1792.0f, 405.5f, 9938.0f, State::Hall, MinimapCave::SampleFresh | MinimapCave::SampleJump, 400.0f, 0x12F68CCF), nullptr, 0);
        Check(hall.store().exits().size() == 1, "entrance: a second portal within 10 m is the same exit");
    }

    // A long, gentle entry ramp (the mouth found long before the view enters): 5 s outside, a 22 s
    // ramp the detector still calls surface (depth >= 2.5 m), then underground at 4 m/s. gapMs > 0:
    // the underground part has position-lost gaps of gapMs after every 3 s (gaps times), which delay
    // the auto view. Returns the ramp cells recorded (of *total) and the exits.
    int FeedRamp(CM::Core& core, int gaps, std::uint32_t gapMs, int* total, std::size_t* exits, bool* entered)
    {
        std::uint32_t t = 100000;
        float x = 3000.0f;
        const auto feed = [&](State st, float depth) {
            core.Feed(S(t, x, 800.0f, 3000.0f, st, 0, depth), nullptr, 0);
            t += 100;
            x += 0.4f;
        };
        for (int i = 0; i < 50; ++i)
            feed(State::Surface, 0.5f);
        const float mouthX = x - 0.4f;
        for (int i = 0; i < 220; ++i)
            feed(State::Surface, 2.5f + i * 0.025f);
        const float detX = x;
        for (int g = 0; g < gaps; ++g)
        {
            for (int i = 0; i < 30; ++i)
                feed(State::Underground, 12.0f);
            t += gapMs;                                     // no sample: the position is lost
        }
        for (int i = 0; i < 100; ++i)
            feed(State::Underground, 12.0f);                // the view enters after 6 s
        int recorded = 0;
        *total = 0;
        for (int cx = static_cast<int>(mouthX) + 1; cx < static_cast<int>(detX); ++cx)
        {
            ++*total;
            recorded += core.store().TestCell(cx, 3000, CM::BandOf(800.0f)) ? 1 : 0;
        }
        *exits = core.store().exits().size();
        *entered = core.AutoCave();
        return recorded;
    }

    void TestMouthBackFill()
    {
        int total = 0;
        std::size_t exits = 0;
        bool entered = false;
        // 22 s of ramp + 6 s to the view: more than the 256-sample history (the build before: 78 of 87)
        CM::Core ramp;
        int got = FeedRamp(ramp, 0, 0, &total, &exits, &entered);
        Check(entered && exits == 1 && total == 87 && got == total,
            "back-fill: a 22 s ramp is back-filled from the mouth although the view enters 28 s later (" + std::to_string(got) + " of " +
                std::to_string(total) + ")");
        // position-lost gaps of 2 s restart the 6 s hold four times: the view enters about 48 s after the mouth
        CM::Core gaps;
        got = FeedRamp(gaps, 4, 2000, &total, &exits, &entered);
        Check(entered && exits == 1 && got == total, "back-fill: a commit delayed by position-lost gaps still starts at the mouth (" +
            std::to_string(got) + " of " + std::to_string(total) + ")");
        // a candidate pending longer than the buffer (40 gaps: about 140 s, > 1024 samples): bounded, still from the mouth
        CM::Core bounded;
        got = FeedRamp(bounded, 40, 1500, &total, &exits, &entered);
        Check(entered && exits == 1 && got == total, "back-fill: a candidate pending longer than its buffer stays bounded and starts at the mouth (" +
            std::to_string(got) + " of " + std::to_string(total) + ")");
        // a reset drops the candidate (and its samples): no exit, no ramp
        CM::Core reset;
        {
            std::uint32_t t = 100000;
            float x = 3000.0f;
            for (int i = 0; i < 270; ++i, t += 100, x += 0.4f)
                reset.Feed(S(t, x, 800.0f, 3000.0f, State::Surface, 0, i < 50 ? 0.5f : 2.5f), nullptr, 0);
            reset.Feed(S(t, x, 800.0f, 3000.0f, State::Underground, 0, 12.0f), nullptr, 0);
            reset.ResetView();
            for (int i = 0; i < 100; ++i)
                reset.Feed(S(t += 100, x += 0.4f, 800.0f, 3000.0f, State::Underground, 0, 12.0f), nullptr, 0);
            Check(reset.AutoCave() && reset.store().exits().empty() && !reset.store().TestCell(3050, 3000, CM::BandOf(800.0f)),
                "back-fill: a detector reset drops the pending mouth and its samples");
        }
    }

    // ------------------------------------------------------------------ 5b. the 2026-12-05 log through Core

    // Positions of the detector state, jump, position lost/back and summary lines of the log,
    // interpolated at 10 Hz (no interpolation across a teleport). depth: -5 m on open ground and in the
    // 3 s before a switch to the surface (the detector's hold), 10 m in the 2.1 s before a switch to
    // underground (its other hold), 50 m underground. The floor plan is loaded but does not know the
    // place, so the view enters after 6 s underground, as in 1.0.0, and leaves after 1.3 s.
    void TestCoreReplay()
    {
        const auto T = [](int h, int m, double s) { return static_cast<std::uint32_t>(((h * 60 + m) * 60) * 1000 + std::lround(s * 1000.0)); };
        const State Su = State::Surface, U = State::Underground;
        struct Key { std::uint32_t t; float x, y, z; State s; bool jumpTo; };
        const Key k[] = {
            { T(22,11,54), 3309.8f, 815.2f, 2432.0f, Su, false }, { T(22,14,42.9), 3313.5f, 814.6f, 2428.0f, Su, false },
            { T(22,14,43), 5299.2f, 930.8f, 2723.0f, Su, true }, { T(22,15,27.9), 5300.0f, 929.6f, 2722.1f, Su, false },
            { T(22,15,28), 5992.2f, 871.2f, 2703.5f, Su, true }, { T(22,17,2), 6030.8f, 815.5f, 2255.4f, U, false },
            { T(22,17,6), 6034.1f, 820.1f, 2233.0f, Su, false }, { T(22,17,8), 6037.8f, 817.9f, 2222.7f, Su, false },
            { T(22,20,11), 5863.7f, 770.5f, 1578.4f, Su, false }, { T(22,21,41), 5899.3f, 755.0f, 1495.0f, U, false },
            { T(22,22,1), 5882.9f, 762.3f, 1492.4f, Su, false }, { T(22,22,6), 5898.7f, 761.0f, 1499.3f, U, false },
            { T(22,22,10), 5890.8f, 768.6f, 1508.4f, Su, false }, { T(22,22,29), 5901.5f, 762.5f, 1492.3f, U, false },
            { T(22,22,34), 5918.2f, 762.0f, 1477.7f, U, false }, { T(22,22,59), 5924.3f, 764.0f, 1441.3f, U, false },
            { T(22,23,29), 5893.0f, 757.5f, 1468.2f, U, false }, { T(22,23,37), 5882.0f, 757.1f, 1467.0f, Su, false },
            { T(22,23,50), 5891.7f, 760.0f, 1454.3f, U, false }, { T(22,24,1), 5869.6f, 758.5f, 1454.3f, Su, false },
            { T(22,26,47), 5883.3f, 757.7f, 1440.4f, U, false }, { T(22,27,17), 5957.7f, 754.2f, 1444.8f, U, false },
            { T(22,27,47), 5993.7f, 750.4f, 1413.8f, U, false }, { T(22,27,51.5), 5995.3f, 749.8f, 1413.2f, U, false },
            { T(22,28,48), 5889.3f, 755.9f, 1427.6f, U, false }, { T(22,29,18), 5895.7f, 763.0f, 1417.9f, U, false },
            { T(22,29,21), 5895.4f, 762.7f, 1419.5f, U, false }, { T(22,30,18), 5900.9f, 758.0f, 1408.3f, U, false },
            { T(22,30,48), 5923.6f, 767.0f, 1401.0f, U, false }, { T(22,31,18), 5922.2f, 774.4f, 1400.8f, U, false },
            { T(22,31,48), 5957.0f, 770.5f, 1354.4f, U, false }, { T(22,32,19), 5973.1f, 770.5f, 1378.4f, U, false },
            { T(22,32,49), 5940.2f, 773.5f, 1355.5f, U, false }, { T(22,33,19), 5940.6f, 778.0f, 1384.2f, U, false },
            { T(22,33,49), 5934.8f, 788.5f, 1372.3f, U, false }, { T(22,34,20), 5957.6f, 771.3f, 1359.6f, U, false },
            { T(22,34,50), 6014.9f, 760.1f, 1330.5f, U, false }, { T(22,35,20), 5974.6f, 748.6f, 1350.9f, U, false },
            { T(22,35,50), 5934.3f, 777.1f, 1340.4f, U, false }, { T(22,36,20), 5926.0f, 783.5f, 1364.1f, U, false },
            { T(22,36,51), 5889.2f, 764.6f, 1401.6f, U, false }, { T(22,37,21), 5880.2f, 757.4f, 1440.7f, U, false },
            { T(22,37,51), 5910.5f, 767.5f, 1378.2f, U, false }, { T(22,38,21), 5926.2f, 769.5f, 1377.0f, U, false },
            { T(22,38,51), 5908.4f, 774.9f, 1346.5f, U, false }, { T(22,39,21), 5906.4f, 769.5f, 1348.0f, U, false },
            { T(22,39,52), 5874.5f, 769.7f, 1363.7f, U, false }, { T(22,39,53), 5877.5f, 771.4f, 1364.6f, Su, false },
            { T(22,41,22), 5847.6f, 772.0f, 1363.8f, Su, false }, { T(22,42,48), 5889.0f, 777.0f, 1322.6f, U, false },
            { T(22,42,51), 5882.5f, 778.5f, 1333.5f, Su, false }, { T(22,42,55), 5891.0f, 781.6f, 1328.8f, U, false },
            { T(22,43,26), 5907.5f, 776.5f, 1312.0f, U, false }, { T(22,43,56), 5896.7f, 781.0f, 1303.0f, U, false },
            { T(22,44,7), 5873.9f, 776.5f, 1307.7f, Su, false }, { T(22,46,48), 5880.8f, 763.0f, 1375.0f, U, false },
            { T(22,47,17), 5852.1f, 776.2f, 1399.7f, Su, false }, { T(22,49,3), 5910.3f, 756.5f, 1446.4f, U, false },
            { T(22,49,33), 6014.4f, 760.0f, 1346.4f, U, false }, { T(22,50,3), 5977.9f, 768.5f, 1305.2f, U, false },
            { T(22,50,33), 5973.5f, 782.5f, 1296.4f, U, false }, { T(22,50,50), 6017.4f, 783.0f, 1321.6f, Su, false },
            { T(22,50,58), 6015.2f, 781.5f, 1325.0f, U, false }, { T(22,51,28), 5963.1f, 776.5f, 1347.0f, U, false },
            { T(22,51,58), 5885.6f, 778.5f, 1282.7f, U, false }, { T(22,52,4), 5877.8f, 783.5f, 1268.0f, Su, false },
            { T(22,56,40.9), 5878.6f, 754.0f, 1251.0f, Su, false }, { T(22,56,41), 3309.8f, 815.2f, 2432.0f, Su, true },
            { T(22,59,15), 3318.0f, 810.3f, 2430.6f, Su, false } };
        const std::size_t keys = sizeof(k) / sizeof(k[0]);
        const std::uint32_t lost[6][2] = { { T(22, 17, 8.2), T(22, 17, 12) }, { T(22, 20, 11.9), T(22, 20, 14) }, { T(22, 22, 34), T(22, 22, 36.2) },
            { T(22, 27, 51.5), T(22, 28, 19) }, { T(22, 29, 21), T(22, 29, 48) }, { T(22, 41, 21.7), T(22, 41, 31) } };

        CM::Core core;
        CM::Note notes[CM::kMaxNotes];
        std::vector<Switch> views;
        struct ExitAt { std::uint32_t t; float x, y, z; bool enteredNow; };
        std::vector<ExitAt> exits;
        std::size_t ki = 0;
        bool first = true, prevLost = false;
        std::uint32_t prevT = 0;
        std::uint32_t cellsFalseAlarm = 0;
        for (std::uint32_t t = k[0].t; t <= T(22, 59, 17); t += 100)
        {
            while (ki + 1 < keys && k[ki + 1].t <= t)
                ++ki;
            bool isLost = false;
            for (const auto& l : lost)
                isLost = isLost || (t > l[0] && t < l[1]);
            if (isLost)
            {
                prevLost = true;
                continue;
            }
            const Key& a = k[ki];
            const Key& b = ki + 1 < keys ? k[ki + 1] : k[ki];
            float f = b.t > a.t ? static_cast<float>(t - a.t) / static_cast<float>(b.t - a.t) : 0.0f;
            if (b.jumpTo)
                f = 0.0f;
            Sample s = S(t, a.x + (b.x - a.x) * f, a.y + (b.y - a.y) * f, a.z + (b.z - a.z) * f, a.s, 0, a.s == U ? 50.0f : -5.0f);
            if (a.s == Su && b.s == U && b.t - t <= 2100)
                s.depth = 10.0f;
            if (a.s == U && b.s == Su && b.t - t <= 3000)
                s.depth = -5.0f;
            s.ground = s.y + s.depth;
            if (first || prevLost)
                s.flags |= MinimapCave::SampleFresh;
            if (a.jumpTo && a.t > prevT && a.t <= t)
                s.flags |= MinimapCave::SampleFresh | MinimapCave::SampleJump;
            first = prevLost = false;
            prevT = t;
            const std::uint32_t cellsBefore = core.stats().cells;
            const int n = core.Feed(s, notes, CM::kMaxNotes, { true, false, false });
            if (t >= T(22, 17, 0) && t < T(22, 17, 30))
                cellsFalseAlarm += core.stats().cells - cellsBefore;
            bool entered = false;
            for (int i = 0; i < n; ++i)
                if (notes[i].kind == CM::NoteKind::View)
                {
                    views.push_back({ t, notes[i].view.cave, notes[i].view.reason });
                    entered = entered || notes[i].view.cave;
                }
            for (int i = 0; i < n; ++i)
                if (notes[i].kind == CM::NoteKind::Exit)
                    exits.push_back({ t, notes[i].x, notes[i].y, notes[i].z, entered });
        }
        std::printf("core replay: %zu switches:", views.size());
        for (const Switch& v : views)
            std::printf(" %s %02u:%02u:%04.1f (%s)", v.cave ? "enter" : "leave", v.tick / 3600000, v.tick / 60000 % 60, (v.tick % 60000) / 1000.0, v.reason.c_str());
        std::printf("\n");
        bool onlyAtEntry = true, falseAlarm = false, insideSpell = false;
        for (const ExitAt& e : exits)
        {
            std::printf("core replay: exit at %02u:%02u:%04.1f %.1f/%.1f/%.1f%s\n", e.t / 3600000, e.t / 60000 % 60, (e.t % 60000) / 1000.0, e.x, e.y,
                e.z, e.enteredNow ? " (the view entered)" : "");
            onlyAtEntry = onlyAtEntry && e.enteredNow;
            falseAlarm = falseAlarm || (std::fabs(e.x - 6030.0f) < 30.0f && std::fabs(e.z - 2260.0f) < 30.0f);
            insideSpell = insideSpell || (std::fabs(e.x - 6016.0f) < 20.0f && std::fabs(e.z - 1324.0f) < 20.0f);
        }
        std::printf("core replay: %zu exits (the build before: 8), %zu chunks, %u cells in the 4 s false alarm\n", core.store().exits().size(),
            core.store().chunks().size(), cellsFalseAlarm);
        Check(onlyAtEntry && !exits.empty(), "core replay: every mouth is added when the auto view enters");
        Check(!falseAlarm, "core replay: the 4 s false alarm at 6030/2255 adds no exit");
        // Changed on purpose: 1.0.0 took the 8 s surface spell at 22:50:50 for a place inside the cave. The
        // floor plan of the game has no cave floor there: it is open sky, and the way in again is a mouth.
        Check(insideSpell, "core replay: the way in again after 8 s under the open sky (22:50:58) is a mouth");
        bool atCamp = true;
        for (const CM::Exit& e : core.store().exits())
            atCamp = atCamp && ((e.x > 5860.0f && e.x < 5930.0f && e.z > 1310.0f && e.z < 1510.0f) || (std::fabs(e.x - 6016.0f) < 20.0f && std::fabs(e.z - 1324.0f) < 20.0f));
        Check(core.store().exits().size() == 7 && atCamp,
            "core replay: 7 exits, six at the cliff camp mouths and the one of 22:50:58 (was 8 with the false alarm)");
    }

    // ------------------------------------------------------------------ 6. store bound

    void TestStoreBound()
    {
        CM::TrailStore store;
        for (int i = 0; i < 20000; ++i)
            store.MarkCell((i % 100) * 32 + 1, (i / 100) * 32 + 1, 10);
        const std::size_t capacity = store.chunks().capacity();
        Check(store.chunks().size() == CM::kMaxChunks && store.Evictions() == 20000 - 16384, "store: 20000 chunks -> 16384 kept");
        Check(!store.TestCell(1, 1, 10) && store.TestCell(99 * 32 + 1, 199 * 32 + 1, 10), "store: the oldest were evicted, the newest kept");
        const std::size_t bytes = store.MemoryBytes();
        std::printf("store: %zu chunks, about %.2f MB\n", store.chunks().size(), bytes / 1048576.0);
        // 0.7 MB with the 4096 chunks of 1.0.0; now 4 x the chunks and the index
        Check(bytes <= 2621440, "store: memory estimate <= 2.5 MB");
        for (int i = 0; i < 3000; ++i)
            store.MarkCell(-(i % 100) * 32 - 5, -(i / 100) * 32 - 5, -3);
        Check(store.chunks().size() == CM::kMaxChunks && store.chunks().capacity() == capacity && store.MemoryBytes() <= bytes + 65536,
            "store: no growth on further inserts");
        Check(!store.MarkCell(701 * 32, 0, 0) && !store.MarkCell(0, 0, 2001), "store: cells outside the file's ranges are refused");
        // touch: a re-touched old chunk survives
        CM::TrailStore lru;
        for (int i = 0; i < static_cast<int>(CM::kMaxChunks); ++i)
            lru.MarkCell((i % 64) * 32, (i / 64) * 32, 0);
        lru.MarkCell(1, 0, 0);                              // touch chunk 0 again
        lru.MarkCell(0, 32 * 300, 0);                       // one new chunk (the full store has 256 rows): evicts chunk 1, the least recently touched
        Check(lru.TestCell(0, 0, 0) && !lru.TestCell(32, 0, 0), "store: eviction takes the least recently touched chunk");
        bool merged = false;
        CM::TrailStore s;
        s.AddStair(10, 10, 100, 104, &merged);
        s.AddStair(12, 11, 105, 110, &merged);
        Check(s.stairs().size() == 1 && merged && s.stairs()[0].yLow == 100 && s.stairs()[0].yHigh == 110, "store: stairs within 5 m and 2 m slack merge");
        s.AddStair(20, 10, 100, 104);
        s.AddStair(10, 10, 120, 124);
        Check(s.stairs().size() == 3, "store: stairs 10 m apart or 10 m higher stay separate");
        s.AddExit(0, 0, 0, CM::ExitMouth);
        Check(!s.AddExit(5, 5, 5, CM::ExitPortal) && s.AddExit(10, 10, 10, CM::ExitMouth) && s.exits().size() == 2 && s.exits()[0].kind == CM::ExitMouth,
            "store: exits within 10 m keep the first");
    }

    // ------------------------------------------------------------------ 7. raster

    struct ThrowingUnderlay : CM::CaveUnderlay
    {
        const char* Name() const override { return "throws"; }
        bool Fill(const CM::RasterWindow&, std::uint8_t*) override { throw std::bad_alloc(); }
    };
    struct FlatUnderlay : CM::CaveUnderlay
    {
        const char* Name() const override { return "flat"; }
        bool Fill(const CM::RasterWindow& w, std::uint8_t* plane) override { std::memset(plane, 200, static_cast<std::size_t>(w.size) * w.size); return true; }
    };
    // Sees the trail: B = 150 only where R (the current floor, already rasterized) is 255.
    struct TrailUnderlay : CM::CaveUnderlay
    {
        int calls = 0;
        const char* Name() const override { return "trail"; }
        bool Fill(const CM::RasterWindow&, std::uint8_t*) override { return false; }
        bool FillWithTrail(const CM::RasterWindow& w, const std::uint8_t* trailRgba, std::uint8_t* plane) override
        {
            ++calls;
            if (trailRgba == nullptr)
                return false;
            const std::size_t n = static_cast<std::size_t>(w.size) * w.size;
            for (std::size_t i = 0; i < n; ++i)
                plane[i] = trailRgba[i * 4] == 255 ? 150 : 0;
            return true;
        }
    };

    void TestRaster()
    {
        CM::TrailStore store;
        store.MarkCell(100, 200, CM::BandOf(50.0f));         // current floor (band 25, centre 51)
        store.MarkCell(140, 220, CM::BandOf(40.0f));         // 10 m lower: other floor
        store.MarkCell(1, 250, CM::BandOf(50.0f));           // at the west border
        CM::RasterWindow w;
        w.westX = 0; w.northZ = 300; w.size = 256; w.floorY = 50.0f;
        std::vector<std::uint8_t> rgba(256u * 256u * 4u, 77), scratch(256u * 256u * 2u, 9);
        const int result = CM::Rasterize(store, w, nullptr, rgba.data(), scratch.data());
        const auto at = [&](int col, int row, int ch) { return static_cast<int>(rgba[(static_cast<std::size_t>(row) * 256 + col) * 4 + ch]); };
        const int row = 300 - 1 - 200;                      // 99
        Check(result == 0 && at(100, row, 0) == 255 && at(101, row, 0) == 217 && at(101, row + 1, 0) == 185 && at(102, row, 0) == 90 &&
            at(100, row - 2, 0) == 90 && at(103, row, 0) == 0 && at(100, row, 1) == 0,
            "raster: centre 255, neighbour 217, diagonal 185, 2 away 90, 3 away 0 (R)");
        Check(at(140, 300 - 1 - 220, 1) == 255 && at(140, 300 - 1 - 220, 0) == 0, "raster: a cell 10 m below floorY is in G");
        Check(at(1, 300 - 1 - 250, 0) == 0 && at(2, 300 - 1 - 250, 0) == 217, "raster: 2 texels at the border are zero");
        Check(at(100, row, 2) == 0 && at(100, row, 3) == 0, "raster: B = 0 without an underlay, A = 0");
        CM::TrailStore north;
        north.MarkCell(10, 290, CM::BandOf(50.0f));
        CM::Rasterize(north, w, nullptr, rgba.data(), scratch.data());
        Check(at(10, 9, 0) == 255, "raster: row 0 is north (z = northZ - 1 - row)");
        w.floorY = 40.0f;
        CM::Rasterize(store, w, nullptr, rgba.data(), scratch.data());
        Check(at(140, 79, 0) == 255 && at(100, row, 1) == 255, "raster: the R/G split follows floorY");

        ThrowingUnderlay bad;
        FlatUnderlay good;
        Check(CM::Rasterize(store, w, &bad, rgba.data(), scratch.data()) == -1 && at(50, 50, 2) == 0, "raster: an underlay that throws reports -1, B = 0");
        Check(CM::Rasterize(store, w, &good, rgba.data(), scratch.data()) == 1 && at(50, 50, 2) == 200 && at(0, 0, 2) == 0,
            "raster: an underlay fills B (border zero)");
        TrailUnderlay trail;
        Check(CM::Rasterize(store, w, &trail, rgba.data(), scratch.data()) == 1 && trail.calls == 1 && at(140, 79, 2) == 150 &&
            at(141, 79, 2) == 0 && at(100, row, 2) == 0, "raster: FillWithTrail sees the current floor (R) of this raster");
        Check(std::string(good.Status()) == "on", "raster: the default underlay status is on");

        // worst case: every cell of the window set on the current floor
        CM::TrailStore full;
        for (int z = 44; z < 300; ++z)
            for (int x = 0; x < 256; ++x)
                full.MarkCell(x, z, CM::BandOf(50.0f));
        w.floorY = 50.0f;
        std::vector<double> times;
        for (int i = 0; i < 21; ++i)
        {
            const auto a = std::chrono::steady_clock::now();
            CM::Rasterize(full, w, nullptr, rgba.data(), scratch.data());
            times.push_back(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - a).count());
        }
        // The tests run at idle priority: a single run can be preempted, so the check uses the median.
        std::sort(times.begin(), times.end());
        std::printf("raster worst case (window fully set): median %.3f ms, max %.3f ms (21 runs)\n", times[10], times.back());
        Check(times[10] < 3.0, "raster: the worst case takes < 3 ms (median of 21 runs)");
        Check(at(128, 128, 0) == 255 && at(128, 128, 1) == 0, "raster: a full window is all current floor");
    }

    // ------------------------------------------------------------------ 8. storage

    std::vector<std::uint8_t> ReadBytes(const std::wstring& path)
    {
        std::ifstream f(path, std::ios::binary);
        return std::vector<std::uint8_t>((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    }
    void WriteBytes(const std::wstring& path, const std::vector<std::uint8_t>& b)
    {
        std::ofstream f(path, std::ios::binary | std::ios::trunc);
        f.write(reinterpret_cast<const char*>(b.data()), static_cast<std::streamsize>(b.size()));
    }
    bool Exists(const std::wstring& path) { return GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES; }
    void FixCrc(std::vector<std::uint8_t>& b)
    {
        std::uint32_t crc = MinimapLayers::Crc32(b.data(), 60);
        crc = MinimapLayers::Crc32(b.data() + 64, b.size() - 64, crc);
        for (int i = 0; i < 4; ++i)
            b[60 + static_cast<std::size_t>(i)] = static_cast<std::uint8_t>(crc >> (8 * i));
    }

    // ReplaceFileW as it fails with ERROR_UNABLE_TO_MOVE_REPLACEMENT_2: the old file was renamed to the
    // backup name, the replacement keeps its name. g_holdTmp: the .tmp is also held open (no move).
    bool g_holdTmp = false;
    HANDLE g_heldTmp = INVALID_HANDLE_VALUE;
    int Replace1177(const wchar_t* bin, const wchar_t* tmp, const wchar_t* bak)
    {
        MoveFileExW(bin, bak, MOVEFILE_REPLACE_EXISTING);
        if (g_holdTmp)
            g_heldTmp = CreateFileW(tmp, GENERIC_READ, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        SetLastError(1177);
        return 0;
    }

    CM::TrailStore SampleStore()
    {
        CM::TrailStore s;
        for (int i = 0; i < 300; ++i)
            s.MarkCell(5800 + i, 1400 + (i * 7) % 90, 380 + i % 3);
        s.MarkCell(-5, -7, -2);
        s.AddStair(5901.5f, 1492.3f, 748.0f, 762.5f);
        s.AddStair(5950.0f, 1450.0f, 740.0f, 752.0f);
        s.AddExit(5882.9f, 762.3f, 1492.4f, CM::ExitMouth);
        s.AddExit(700.2f, 250.4f, 9900.1f, CM::ExitPortal);
        return s;
    }

    void TestStorage(const std::wstring& tempRoot)
    {
        const CM::TrailStore store = SampleStore();
        std::vector<std::uint8_t> bytes, again;
        CM::Serialize(store, "local-0", bytes);
        Check(bytes.size() == CM::FileSize(store.chunks().size(), 2, 2), "file: size = 64 + 136c + 16s + 16e");
        CM::TrailStore parsed;
        std::string error;
        Check(CM::Parse(bytes.data(), bytes.size(), "local-0", parsed, error) == CM::ParseStatus::Ok && !parsed.Dirty(), "file: parse ok");
        CM::Serialize(parsed, "local-0", again);
        Check(again == bytes && CountCells(parsed) == CountCells(store), "file: round trip identical");
        const auto bad = [&](std::vector<std::uint8_t> b, const char* expect, const char* what, bool fixCrc = false,
            CM::ParseStatus want = CM::ParseStatus::Invalid, const char* key = "local-0") {
            if (fixCrc)
                FixCrc(b);
            CM::TrailStore t;
            std::string e;
            const CM::ParseStatus status = CM::Parse(b.data(), b.size(), key, t, e);
            Check(status == want && e.find(expect) != std::string::npos && t.chunks().empty(), std::string("file: ") + what + " (" + e + ")");
        };
        std::vector<std::uint8_t> b = bytes;
        b.resize(b.size() - 5);
        bad(b, "size ", "truncated");
        b = bytes;
        b[200] ^= 0x40;
        bad(b, "crc mismatch (stored 0x", "a flipped bit");
        b = bytes;
        b.push_back(0);
        bad(b, "size ", "one byte more");
        b = bytes;
        b[0] = 'X';
        bad(b, "bad magic", "magic");
        bad(bytes, "world key mismatch", "key mismatch", false, CM::ParseStatus::Invalid, "local-1");
        b = bytes;
        b[48] = 0x01; b[49] = 0x10;                         // 4097 chunks
        bad(b, "over the limits", "count over the limit of version 1", true);
        b[8] = 2;
        bad(b, "size ", "the same count is fine in version 2", true);
        b[48] = 0x01; b[49] = 0x40;                         // 16385 chunks
        bad(b, "over the limits", "count over the limit of version 2", true);
        b = bytes;
        const std::size_t stairAt = 64 + store.chunks().size() * 136;
        b[stairAt + 3] = 0x7F; b[stairAt + 2] = 0xC0; b[stairAt + 1] = 0; b[stairAt] = 0;   // NaN
        bad(b, "stair 0 invalid", "a non-finite float", true);
        b = bytes;
        b[64 + 2] = 0x00; b[64 + 3] = 0x10;                 // cz 4096
        bad(b, "out of range", "a chunk out of range", true);
        b = bytes;
        b[8] = 3;
        bad(b, "version 3 (newer mod)", "newer version", false, CM::ParseStatus::Newer);

        // folder operations
        const std::wstring dir = tempRoot + L"\\cave_trails";
        CreateDirectoryW(tempRoot.c_str(), nullptr);
        for (const wchar_t* f : { L"local-0.bin", L"local-0.bak", L"local-0.bad", L"local-0.bin.tmp", L"local-9.bin", L"local-9.bak", L"local-9.bad" })
            DeleteFileW((dir + L"\\" + f).c_str());
        CM::LoadOutcome outcome;
        CM::LoadWorld(dir, "local-0", outcome);
        Check(outcome.kind == CM::LoadOutcome::Kind::Missing && outcome.store.chunks().empty(), "folder: no file is a new world");
        WriteBytes(dir + L".tmpcheck", {});                 // (the folder does not exist yet)
        DeleteFileW((dir + L".tmpcheck").c_str());
        Check(CM::SaveWorld(dir, "local-0", bytes, error) && Exists(dir + L"\\local-0.bin") && !Exists(dir + L"\\local-0.bak"),
            "folder: the first save creates the folder and the file (" + error + ")");
        std::vector<std::uint8_t> second;
        CM::TrailStore more = store;
        more.MarkCell(1, 2, 3);
        CM::Serialize(more, "local-0", second);
        WriteBytes(dir + L"\\local-0.bin.tmp", { 1, 2, 3 });  // a leftover tmp
        Check(CM::SaveWorld(dir, "local-0", second, error) && ReadBytes(dir + L"\\local-0.bin") == second &&
            ReadBytes(dir + L"\\local-0.bak") == bytes && !Exists(dir + L"\\local-0.bin.tmp"),
            "folder: the second save replaces the file, keeps the old one as .bak, ignores a leftover .tmp");
        CM::LoadWorld(dir, "local-0", outcome);
        Check(outcome.kind == CM::LoadOutcome::Kind::Loaded && outcome.bytes == second.size() && CountCells(outcome.store) == CountCells(more),
            "folder: load reads the saved trail");
        // ReplaceFileW fails with 1177 after it moved the old file to .bak (antivirus holding the .tmp):
        // the new file is moved in, or else the old one back; a .bin always exists afterwards.
        CM::TrailStore third = more;
        third.MarkCell(7, 8, 9);
        std::vector<std::uint8_t> thirdBytes;
        CM::Serialize(third, "local-0", thirdBytes);
        CM::SetReplaceHookForTest(&Replace1177);
        Check(CM::SaveWorld(dir, "local-0", thirdBytes, error) && ReadBytes(dir + L"\\local-0.bin") == thirdBytes &&
            ReadBytes(dir + L"\\local-0.bak") == second && !Exists(dir + L"\\local-0.bin.tmp"),
            "folder: ReplaceFileW error 1177 -> the new file is moved to .bin (" + error + ")");
        g_holdTmp = true;
        CM::TrailStore fourth = third;
        fourth.MarkCell(9, 9, 9);
        std::vector<std::uint8_t> fourthBytes;
        CM::Serialize(fourth, "local-0", fourthBytes);
        const bool fourthOk = CM::SaveWorld(dir, "local-0", fourthBytes, error);
        Check(!fourthOk && error.find("ReplaceFileW error 1177") != std::string::npos && error.find("previous file restored") != std::string::npos &&
            ReadBytes(dir + L"\\local-0.bin") == thirdBytes, "folder: ... and when the .tmp cannot be moved either, the previous file is .bin again (" + error + ")");
        CM::SetReplaceHookForTest(nullptr);
        g_holdTmp = false;
        if (g_heldTmp != INVALID_HANDLE_VALUE)
        {
            CloseHandle(g_heldTmp);
            g_heldTmp = INVALID_HANDLE_VALUE;
        }
        CM::LoadWorld(dir, "local-0", outcome);
        Check(outcome.kind == CM::LoadOutcome::Kind::Loaded && CountCells(outcome.store) == CountCells(third), "folder: the next load reads that .bin");
        Check(CM::SaveWorld(dir, "local-0", fourthBytes, error) && ReadBytes(dir + L"\\local-0.bin") == fourthBytes && !Exists(dir + L"\\local-0.bin.tmp"),
            "folder: the next save works again over the leftover .tmp");
        WriteBytes(dir + L"\\local-0.bin", second);           // the state the tests below expect
        WriteBytes(dir + L"\\local-0.bak", bytes);
        b = second;
        b[300] ^= 1;
        WriteBytes(dir + L"\\local-0.bin", b);
        CM::LoadWorld(dir, "local-0", outcome);
        Check(outcome.kind == CM::LoadOutcome::Kind::Corrupt && outcome.keptBad && outcome.usedBak && Exists(dir + L"\\local-0.bad") &&
            !Exists(dir + L"\\local-0.bin") && CountCells(outcome.store) == CountCells(store) && outcome.store.Dirty(),
            "folder: a corrupt file is kept as .bad and the .bak is used (" + outcome.reason + ")");
        char line[CM::kLineSize];
        CM::FormatFileLine(line, sizeof(line), "local-0", outcome);
        std::printf("  %s\n", line);
        Check(std::strstr(line, "| result=corrupt (crc mismatch (stored 0x") != nullptr && std::strstr(line, "| kept as .bad | using .bak (") != nullptr,
            "folder: the file line names the reason, .bad and .bak");
        b = bytes;
        b[8] = 3;
        WriteBytes(dir + L"\\local-9.bin", b);
        CM::LoadWorld(dir, "local-9", outcome);
        Check(outcome.kind == CM::LoadOutcome::Kind::Newer && ReadBytes(dir + L"\\local-9.bin") == b && !Exists(dir + L"\\local-9.bad"),
            "folder: a newer file is left untouched (saving goes off)");
        WriteBytes(dir + L"\\local-9.bin", { 'E', 'M' });
        WriteBytes(dir + L"\\local-9.bak", { 'E', 'M', 'C' });
        CM::LoadWorld(dir, "local-9", outcome);
        Check(outcome.kind == CM::LoadOutcome::Kind::Corrupt && !outcome.usedBak && !outcome.bakReason.empty() && outcome.store.chunks().empty(),
            "folder: a corrupt file with a corrupt .bak starts empty");
        // a folder that cannot be written: "cave_trails" is a file
        const std::wstring blocked = tempRoot + L"\\blocked";
        WriteBytes(blocked, { 1 });
        Check(!CM::SaveWorld(blocked, "local-0", bytes, error) && !error.empty(), "folder: a save that cannot write fails (" + error + ")");
        DeleteFileW(blocked.c_str());
        // merge of a late-loaded file
        CM::TrailStore live;
        live.MarkCell(1, 1, 1);
        live.AddExit(5882.0f, 762.0f, 1492.0f, CM::ExitMouth);
        live.Merge(store);
        Check(CountCells(live) == CountCells(store) + 1 && live.exits().size() == 2 && live.stairs().size() == 2,
            "file: a late-loaded file merges into the live trail (bits ORed, lists united)");
        for (const wchar_t* f : { L"local-0.bin", L"local-0.bak", L"local-0.bad", L"local-0.bin.tmp", L"local-9.bin", L"local-9.bak", L"local-9.bad" })
            DeleteFileW((dir + L"\\" + f).c_str());
    }

    // ------------------------------------------------------------------ file versions 1 and 2

    CM::TrailStore StoreOf(int chunks)
    {
        CM::TrailStore s = SampleStore();
        for (int i = 0; static_cast<int>(s.chunks().size()) < chunks; ++i)
            s.MarkCell((i % 128) * 32 + i % 31, -6400 + (i / 128) * 32 + i % 29, i % 5 - 2);
        return s;
    }

    // Chunks, stairs and exits in the same order with the same content.
    template <typename Chunks, typename Stairs, typename Exits>
    bool SameContent(const CM::TrailStore& a, const Chunks& chunks, const Stairs& stairs, const Exits& exits)
    {
        bool same = a.chunks().size() == chunks.size() && a.stairs().size() == stairs.size() && a.exits().size() == exits.size();
        for (std::size_t i = 0; same && i < chunks.size(); ++i)
        {
            const CM::Chunk* c = a.FindChunk(chunks[i].cx, chunks[i].cz, chunks[i].band);
            same = c != nullptr && c->flags == chunks[i].flags && std::memcmp(c->bits, chunks[i].bits, sizeof(c->bits)) == 0;
        }
        for (std::size_t i = 0; same && i < stairs.size(); ++i)
            same = a.stairs()[i].x == stairs[i].x && a.stairs()[i].z == stairs[i].z && a.stairs()[i].yLow == stairs[i].yLow && a.stairs()[i].yHigh == stairs[i].yHigh;
        for (std::size_t i = 0; same && i < exits.size(); ++i)
            same = a.exits()[i].x == exits[i].x && a.exits()[i].y == exits[i].y && a.exits()[i].z == exits[i].z && a.exits()[i].kind == exits[i].kind;
        return same;
    }

    void TestFileVersions(const std::wstring& tempRoot)
    {
        const std::wstring dir = tempRoot + L"\\version_trails", kept = dir + L"\\v1\\local-0.bin";
        for (const wchar_t* f : { L"local-0.bin", L"local-0.bak", L"local-0.bad", L"local-0.bin.tmp", L"v1\\local-0.bin", L"v1\\local-0.bin.tmp", L"v1" })
            DeleteFileW((dir + L"\\" + f).c_str());
        std::string error;
        std::vector<std::uint8_t> bytes, again;
        CM::LoadOutcome outcome;
        Trails100::TrailStore old;
        for (const int chunks : { 4096, 4097, 16384 })
        {
            const CM::TrailStore store = StoreOf(chunks);
            CM::Serialize(store, "local-0", bytes);
            const std::string name = std::to_string(chunks) + " chunks";
            Check(bytes[8] == (chunks > 4096 ? 2 : 1) && bytes.size() <= CM::kMaxFileBytes, "versions: " + name + " are written as version " + std::to_string(bytes[8]));
            Check(CM::SaveWorld(dir, "local-0", bytes, error), "versions: " + name + " are saved (" + error + ")");
            CM::LoadWorld(dir, "local-0", outcome);
            CM::Serialize(outcome.store, "local-0", again);
            Check(outcome.kind == CM::LoadOutcome::Kind::Loaded && SameContent(outcome.store, store.chunks(), store.stairs(), store.exits()) && again == bytes,
                "versions: " + name + " survive save and load, the next file is the same");
            const CM::ParseStatus status = Trails100::Parse(bytes.data(), bytes.size(), "local-0", old, error);
            Check(chunks > 4096 ? status == CM::ParseStatus::Newer && error == "version 2 (newer mod)" && old.chunks.empty()
                                : status == CM::ParseStatus::Ok && SameContent(store, old.chunks, old.stairs, old.exits),
                "versions: 1.0.0 " + std::string(chunks > 4096 ? "leaves the file alone (" + error + ")" : "reads the file"));
        }
        DeleteFileW((dir + L"\\local-0.bin").c_str());
        DeleteFileW((dir + L"\\local-0.bak").c_str());
        DeleteFileW(kept.c_str());

        // version 1, then three saves in version 2
        std::vector<std::uint8_t> original;
        CM::TrailStore store = StoreOf(4096);
        CM::Serialize(store, "local-0", original);
        Check(CM::SaveWorld(dir, "local-0", original, error) && !Exists(kept), "versions: a version 1 save keeps no extra copy");
        for (int i = 0; i < 3; ++i)
        {
            store.MarkCell(9000 + i * 32, 9000, 0);
            CM::Serialize(store, "local-0", bytes);
            Check(bytes[8] == 2 && CM::SaveWorld(dir, "local-0", bytes, error) && ReadBytes(dir + L"\\local-0.bin") == bytes, "versions: version 2 save " + std::to_string(i + 1));
        }
        const std::vector<std::uint8_t> copy = ReadBytes(kept);
        Check(copy == original && ReadBytes(dir + L"\\local-0.bak")[8] == 2, "versions: after three version 2 saves v1\\local-0.bin is the original");
        Check(Trails100::Parse(copy.data(), copy.size(), "local-0", old, error) == CM::ParseStatus::Ok && old.chunks.size() == 4096, "versions: and 1.0.0 reads it");

        // The .bin was damaged and put aside: the version 1 file is the .bak.
        DeleteFileW(kept.c_str());
        DeleteFileW((dir + L"\\local-0.bin").c_str());
        WriteBytes(dir + L"\\local-0.bak", original);
        Check(CM::SaveWorld(dir, "local-0", bytes, error) && ReadBytes(kept) == original, "versions: without a .bin the version 1 .bak is kept");

        // No copy, no version 2 file: "v1" is a file here.
        DeleteFileW(kept.c_str());
        RemoveDirectoryW((dir + L"\\v1").c_str());
        WriteBytes(dir + L"\\v1", { 1 });
        WriteBytes(dir + L"\\local-0.bin", original);
        Check(!CM::SaveWorld(dir, "local-0", bytes, error) && ReadBytes(dir + L"\\local-0.bin") == original,
            "versions: when the copy fails, the version 1 file stays (" + error + ")");
        DeleteFileW((dir + L"\\v1").c_str());
        DeleteFileW((dir + L"\\local-0.bin").c_str());
        DeleteFileW((dir + L"\\local-0.bak").c_str());
    }

    // Real trail files (a folder given on the command line, only read): the same content as in 1.0.0.
    void TestRealTrails(const std::string& folder)
    {
        std::size_t files = 0;
        for (const auto& entry : std::filesystem::directory_iterator(folder))
        {
            const std::filesystem::path& path = entry.path();
            if (path.extension() != ".bin" && path.extension() != ".bak")
                continue;
            ++files;
            const std::string key = path.stem().string();
            const std::vector<std::uint8_t> bytes = ReadBytes(path.wstring());
            Trails100::TrailStore old;
            CM::TrailStore now;
            std::string error;
            std::vector<std::uint8_t> again;
            const bool read = Trails100::Parse(bytes.data(), bytes.size(), key, old, error) == CM::ParseStatus::Ok &&
                CM::Parse(bytes.data(), bytes.size(), key, now, error) == CM::ParseStatus::Ok;
            CM::Serialize(now, key, again);
            Check(read && SameContent(now, old.chunks, old.stairs, old.exits) && again == bytes, "real trails: file " + std::to_string(files) + " " + error);
            std::printf("real trail %zu: %zu bytes, %zu chunks, %zu cells, %zu stairs, %zu exits: same content, same bytes when saved\n", files, bytes.size(),
                now.chunks().size(), CountCells(now), now.stairs().size(), now.exits().size());
        }
        Check(files > 0, "real trails: files found");
    }

    // ------------------------------------------------------------------ 9. world key, 10. key resolve

    void TestWorldKey()
    {
        std::string key;
        const auto from = [&](const std::string& text) { return CM::WorldKeyFromLog(text.data(), text.size(), key); };
        Check(from("x\n[play] Load local save Slot: '0 ( Local )'\n[SessionPlayer] finished transition from 'Local' to 'Local_InSession'\n") ==
            CM::KeySource::Log && key == "local-0", "world: Slot '0 ( Local )' -> local-0");
        Check(from("[play] Load local save Slot: '3 ( Local )'\n") == CM::KeySource::Log && key == "local-3", "world: slot 3 -> local-3");
        Check(from("[play] Load local save Slot: '1 ( Local )'\n[play] start destruction step Session\n[play] Load local save Slot: '2 ( Local )'\n") ==
            CM::KeySource::Log && key == "local-2", "world: the newest slot after a left pattern wins");
        Check(from("[play] Load local save Slot: '1 ( Local )'\n[play] start destruction step Session\n") == CM::KeySource::None && key.empty(),
            "world: a slot before the newest left pattern is not used");
        Check(from("[play] Load local save Slot: '1 ( Local )'\n[Session] finished transition from 'Client_Online' to 'Lobby'\n"
            "[Session] finished transition from 'Lobby' to 'Client_Online'\n") == CM::KeySource::Online && key == "online",
            "world: Client_Online -> online");
        Check(from("nothing here") == CM::KeySource::None, "world: no pattern -> none");
        Check(CM::SanitizeWorldKey("My World!") == "my_world_" && CM::SanitizeWorldKey("") == "" && CM::SanitizeWorldKey("auto") == "" &&
            CM::SanitizeWorldKey("SRV-1_x") == "srv-1_x" && CM::SanitizeWorldKey(std::string(40, 'a')).size() == 32,
            "world: cave_world is sanitised (lower case, [a-z0-9_-], max 32, \"\"/auto = automatic)");

        bool fell = false;
        Check(CM::ResolveViewKey(0x76, 0x79, &fell) == 0x76 && !fell, "key: F7 is used");
        Check(CM::ResolveViewKey(0, 0x79, &fell) == 0x76 && fell, "key: unknown -> F7");
        Check(CM::ResolveViewKey(0x76, 0x76, &fell) == 0x75 && fell, "key: F7 taken by the toggle key -> F6");
        Check(CM::ResolveViewKey(0x78, 0x79, &fell) == 0x78 && !fell, "key: another free key is used");
        Check(CM::ResolveViewKey(0x70, 0x79, &fell) == 0x76 && fell && CM::ResolveViewKey(0x7B, 0x79, &fell) == 0x76 && fell &&
            CM::ResolveViewKey(0x6A, 0x79, &fell) == 0x76 && fell, "key: F1, F12 and Numpad * fall back");
        Check(CM::ResolveViewKey(0x79, 0x79, &fell) == 0x76 && fell, "key: the toggle key falls back");
        Check(std::strcmp(CM::KeyName(0x76), "F7") == 0 && std::strcmp(CM::KeyName(0x2D), "Insert") == 0, "key: names");
    }

    // ------------------------------------------------------------------ 11. no allocation, 12. update time

    void TestNoAllocation()
    {
        std::vector<std::uint16_t> flat(1280u * 1280u, static_cast<std::uint16_t>(1000 * 16));
        MinimapCave::SetHeightLayer(flat.data(), 1280, 10240.0f);
        MinimapCave::SetEnabled(true);
        MinimapCave::SetMapEnabled(true);
        MinimapCave::Sample ring[MinimapCave::kSampleRingSize];
        std::uint32_t dropped = 0;
        const std::size_t before = g_newCalls.load();
        std::size_t drained = 0;
        for (int i = 0; i < 100000; ++i)
        {
            std::int64_t x = 0, y = 0, z = 0;
            MinimapCave::WorldToFixed(3000.0 + (i % 500) * 0.7, x);
            MinimapCave::WorldToFixed((i / 3000) % 2 ? 950.0 : 1000.0, y);
            MinimapCave::WorldToFixed(3000.0 + (i % 777) * 0.3, z);
            MinimapCave::OnPosition(200000u + static_cast<std::uint32_t>(i) * 50u, x, y, z, 30, 1);
            if (i % 200 == 0)
                drained += MinimapCave::DrainSamples(ring, MinimapCave::kSampleRingSize, dropped);
        }
        const std::size_t calls = g_newCalls.load() - before;
        std::printf("100000 OnPosition (log and map on): %zu samples drained, %zu operator new calls\n", drained, calls);
        Check(calls == 0 && drained > 10000, "no allocation: 100,000 OnPosition calls with log and map on");
        MinimapCave::SetMapEnabled(false);
        MinimapCave::SetEnabled(false);
        MinimapCave::SetHeightLayer(nullptr, 0, 0.0f);
    }

    void TestUpdateTime()
    {
        CM::Core core;
        core.SetMode(CM::ViewMode::Cave);
        for (int i = 0; i < static_cast<int>(CM::kMaxChunks); ++i)
            core.store().MarkCell(3600 + (i % 64) * 32 + (i % 7), 1300 + (i / 64) * 32 + (i % 5), 380 + (i % 3));
        std::vector<std::uint8_t> rgba(256u * 256u * 4u), scratch(256u * 256u * 2u);
        CM::Sprite sprites[CM::kMaxSprites];
        std::vector<double> times;
        std::uint32_t t = 5000;
        CM::Note notes[CM::kMaxNotes];
        for (int round = 0; round < 21; ++round)
        {
            const auto a = std::chrono::steady_clock::now();
            for (int i = 0; i < 64; ++i, t += 100)
                core.Feed(S(t, 3746.0f + 0.8f * (t / 100 % 300), 762.0f, 1429.0f + 0.3f * (t / 100 % 200), State::Underground), notes, CM::kMaxNotes);
            CM::RasterWindow w;
            w.westX = 3746 - 128; w.northZ = 1429 + 128; w.floorY = core.FloorY();
            CM::Rasterize(core.store(), w, nullptr, rgba.data(), scratch.data());
            CM::BuildSprites(core.store(), w, 3746.0f, 1429.0f, sprites, CM::kMaxSprites);
            times.push_back(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - a).count());
        }
        std::sort(times.begin(), times.end());
        std::printf("update (64 samples + raster + sprites, full store of %zu chunks): median %.3f ms, max %.3f ms (21 rounds)\n",
            core.store().chunks().size(), times[10], times.back());
        Check(core.store().chunks().size() == CM::kMaxChunks && times[10] < 3.0, "update: 64 samples and a raster on a full store take < 3 ms (median of 21)");
        // The save path of an Update: the copy of the full store for the I/O worker. Until 1.0.0 the
        // Update serialised itself, with the same limit; that runs on the worker now.
        std::vector<std::uint8_t> bytes;
        CM::TrailStore copy;
        std::vector<double> ser, copies;
        for (int round = 0; round < 21; ++round)
        {
            const auto a = std::chrono::steady_clock::now();
            copy = core.store();
            const auto b = std::chrono::steady_clock::now();
            CM::Serialize(copy, "local-0", bytes);
            copies.push_back(std::chrono::duration<double, std::milli>(b - a).count());
            ser.push_back(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - b).count());
        }
        std::sort(ser.begin(), ser.end());
        std::sort(copies.begin(), copies.end());
        std::printf("copy for a save (full store): median %.3f ms, max %.3f ms (21 rounds)\n", copies[10], copies.back());
        std::printf("serialize (full store, %zu bytes): median %.3f ms, max %.3f ms (21 rounds)\n", bytes.size(), ser[10], ser.back());
        Check(copies[10] < 1.5, "update: copying a full store for a save takes < 1.5 ms (median of 21)");
        // a new chunk on a full store looks for the oldest one
        std::vector<double> evictions;
        for (int round = 0; round < 21; ++round)
        {
            const auto a = std::chrono::steady_clock::now();
            core.store().MarkCell(-3200 - round * 32, 0, 0);
            evictions.push_back(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - a).count());
        }
        std::sort(evictions.begin(), evictions.end());
        std::printf("a new chunk on a full store: median %.3f ms, max %.3f ms (21 rounds)\n", evictions[10], evictions.back());
        Check(evictions[10] < 0.5, "update: a new chunk on a full store takes < 0.5 ms (median of 21)");
    }

    // ------------------------------------------------------------------ runtime smoke test

    std::vector<std::string> g_lines;
    void Sink(const char* line) { g_lines.emplace_back(line); }
    std::size_t Count(const char* text)
    {
        std::size_t n = 0;
        for (const std::string& l : g_lines)
            n += l.find(text) != std::string::npos ? 1 : 0;
        return n;
    }

    void TestRuntime(const std::wstring& tempRoot)
    {
        const std::wstring dir = tempRoot + L"\\runtime_trails";
        DeleteFileW((dir + L"\\local-5.bin").c_str());
        DeleteFileW((dir + L"\\local-5.bak").c_str());
        CM::SetStorageDirectory(dir);
        CM::Config config;
        config.enabled = true;
        config.save = true;
        CM::SetConfig(config);
        CM::UpdateContext ctx;
        ctx.renderer = "cave";
        g_lines.clear();
        std::vector<Sample> walk;
        std::uint32_t t = 100000;
        walk.push_back(S(t, 3746.0f, 803.0f, 1430.0f, State::Surface, MinimapCave::SampleFresh, 0.0f)); // a step of more than 15 m would be a jump
        for (int i = 0; i < 80; ++i)
            walk.push_back(S(t += 100, 3746.0f + 0.5f * i, 800.0f, 1430.0f, State::Underground, 0, 40.0f));
        CM::InjectForTest(walk.data(), walk.size());
        CM::Update(t, ctx, &Sink);
        Check(CM::IsViewShown() && CM::PublishedRasterVersion() != 0, "runtime: 8 s underground shows the cave view and publishes a raster");
        Check(Count("[Minimap] cave view=cave (was surface) | reason=deep 5.9s | mode=auto | floor_y=800.0") == 1, "runtime: the view line");
        CM::PresentFrame frame;
        Check(CM::CopyPresentFrame(frame) && frame.viewShown && frame.raster && frame.size == 256 && frame.tail, "runtime: the present frame");
        struct Got { std::uint64_t version = 0; std::uint32_t size = 0; int r = 0; } got;
        std::uint64_t version = 0;
        const bool copied = CM::CopyRasterIfNewer(version, [](void* c, const CM::PublishedRaster& p) {
            Got& g = *static_cast<Got*>(c);
            g.version = p.version; g.size = p.size;
            const int col = 3770 - p.westX, row = p.northZ - 1 - 1430;
            g.r = p.rgba[(static_cast<std::size_t>(row) * p.size + col) * 4];
        }, &got);
        Check(copied && got.size == 256 && got.r == 255 && version == got.version, "runtime: the raster has the walked path");
        Check(!CM::CopyRasterIfNewer(version, [](void*, const CM::PublishedRaster&) {}, nullptr),
            "runtime: the same version is not copied twice");
        CM::NoteWorldKey("local-5", CM::KeySource::Log);
        CM::Update(t += 500, ctx, &Sink);
        CM::WaitIdleForTest(2000);
        CM::Update(t += 500, ctx, &Sink);
        Check(Count("[Minimap] cave map world | key=local-5 | source=log") == 1 &&
            Count("[Minimap] cave map ready | world=local-5 (log) | file=new | key=F7 | zoom=6 | view=auto | renderer=cave") == 1,
            "runtime: world and ready lines");
        CM::WaitIdleForTest(2000);
        CM::Update(t += 500, ctx, &Sink);
        Check(Count("[Minimap] cave map saved | world=local-5 |") == 1 && Exists(dir + L"\\local-5.bin"), "runtime: the first save");
        CM::SetViewModeForTest(CM::ViewMode::Surface);
        Check(!CM::IsViewShown(), "runtime: mode surface hides the cave view at once");
        CM::OnViewKey(&Sink);
        Check(CM::Mode() == CM::ViewMode::Cave && Count("[Minimap] cave view mode=cave | key=F7") == 1, "runtime: the key cycles and logs");
        CM::SetViewModeForTest(CM::ViewMode::Auto);
        std::vector<Sample> more;
        for (int i = 0; i < 30; ++i)
            more.push_back(S(t += 100, 3786.0f + 0.5f * i, 800.0f, 1430.0f, State::Underground, 0, 40.0f));
        CM::InjectForTest(more.data(), more.size());
        CM::Update(t += 500, ctx, &Sink);
        const std::vector<std::uint8_t> before = ReadBytes(dir + L"\\local-5.bin");
        CM::ResetSession(2000, &Sink);
        const std::vector<std::uint8_t> after = ReadBytes(dir + L"\\local-5.bin");
        Check(after != before && after.size() >= before.size() && !CM::IsViewShown() && CM::PublishedRasterVersion() == 0,
            "runtime: the session end saves the dirty trail and clears the view");
        // a new session of the same world loads it again
        CM::NoteWorldKey("local-5", CM::KeySource::Log);
        CM::Update(t += 500, ctx, &Sink);
        CM::WaitIdleForTest(2000);
        CM::Update(t += 500, ctx, &Sink);
        Check(Count("[Minimap] cave map ready | world=local-5 (log) | file=loaded ") == 1, "runtime: the next session loads the file");
        CM::SetBroken("exception in update (bad_alloc)", &Sink);
        Check(!CM::IsActive() && !CM::IsViewShown() && Count("[Minimap] cave map off | reason=exception in update (bad_alloc)") == 1,
            "runtime: SetBroken turns the map off with one line");
        CM::OnViewKey(&Sink);
        CM::OnViewKey(&Sink);
        Check(Count("cave view key ignored") == 1, "runtime: a key press while off logs once");
        CM::ResetSession(2000, &Sink);
        CM::Shutdown(5000);
        for (const std::string& l : g_lines)
            std::printf("  %s\n", l.c_str());
        DeleteFileW((dir + L"\\local-5.bin").c_str());
        DeleteFileW((dir + L"\\local-5.bak").c_str());
        RemoveDirectoryW(dir.c_str());
    }

    // The runtime side of the forced mode: the key forces, a jump (Update) and the session ends
    // (ResetSession, the detector's session reset) fall back to Auto with one line each; the
    // present frame carries the mode for the badge.
    void CleanDir(const std::wstring& dir);

    void TestRuntimeForcedMode(const std::wstring& tempRoot)
    {
        const std::wstring dir = tempRoot + L"\forced_trails";
        CM::ResetBrokenForTest();                           // TestRuntime ends with SetBroken
        CM::SetStorageDirectory(dir);
        CM::Config config;
        config.enabled = true;
        config.save = false;
        CM::SetConfig(config);
        CM::SetViewModeForTest(CM::ViewMode::Auto);
        CM::UpdateContext ctx;
        ctx.renderer = "cave";
        g_lines.clear();
        std::uint32_t t = 300000;
        std::vector<Sample> s;
        s.push_back(S(t, 1396.8f, 285.0f, 8916.2f, State::Hall, MinimapCave::SampleFresh | MinimapCave::SampleJump, 400.0f, 0x6B1D2C3Au));
        for (int i = 0; i < 30; ++i)
            s.push_back(S(t += 100, 1396.8f - 0.5f * i, 285.0f, 8916.2f, State::Hall, 0, 400.0f, 0x6B1D2C3Au));
        CM::InjectForTest(s.data(), s.size());
        CM::Update(t += 500, ctx, &Sink);
        Check(CM::IsViewShown() && CM::Mode() == CM::ViewMode::Auto, "runtime forced: the hall shows the cave view");
        CM::OnViewKey(&Sink);
        CM::OnViewKey(&Sink);
        CM::PresentFrame frame;
        CM::CopyPresentFrame(frame);
        Check(CM::Mode() == CM::ViewMode::Cave && CM::IsViewShown() && frame.mode == CM::ViewMode::Cave && frame.viewShown,
            "runtime forced: two presses force the cave; the present frame carries the mode (badge)");
        s.clear();
        for (int i = 0; i < 50; ++i)                        // walking: the mode stays
            s.push_back(S(t += 100, 1380.0f + 0.5f * i, 285.0f, 8916.2f, State::Hall, 0, 400.0f, 0x6B1D2C3Au));
        CM::InjectForTest(s.data(), s.size());
        CM::Update(t += 500, ctx, &Sink);
        Check(CM::Mode() == CM::ViewMode::Cave, "runtime forced: walking keeps the forced mode");
        s.clear();
        s.push_back(S(t += 100, 3309.8f, 815.2f, 2432.0f, State::Surface, MinimapCave::SampleFresh | MinimapCave::SampleJump, -5.6f));
        for (int i = 0; i < 20; ++i)
            s.push_back(S(t += 100, 3309.8f + 0.4f * i, 815.2f, 2432.0f, State::Surface, 0, -5.6f));
        CM::InjectForTest(s.data(), s.size());
        CM::Update(t += 500, ctx, &Sink);
        CM::CopyPresentFrame(frame);
        Check(CM::Mode() == CM::ViewMode::Auto && !CM::IsViewShown() && frame.mode == CM::ViewMode::Auto && !frame.viewShown,
            "runtime forced: the jump home ends the forced mode: Auto, the surface view, no badge");
        Check(Count("[Minimap] cave view mode=auto (was cave) | reason=jump | view=surface") == 1 &&
            Count("[Minimap] cave view=surface (was cave) | reason=jump 0.0s | mode=auto") == 1,
            "runtime forced: one mode line, then the view line with mode=auto");
        // the key again: Surface; the session end puts it back to Auto with one line
        CM::OnViewKey(&Sink);
        Check(CM::Mode() == CM::ViewMode::Surface, "runtime forced: the next press starts the cycle again (surface)");
        CM::ResetSession(2000, &Sink);
        Check(CM::Mode() == CM::ViewMode::Auto && Count("[Minimap] cave view mode=auto (was surface) | reason=session end | view=surface") == 1,
            "runtime forced: the session end ends a forced mode with one line");
        CM::ResetSession(2000, &Sink);
        Check(Count("[Minimap] cave view mode=auto") == 2, "runtime forced: a session end in Auto writes no mode line");
        // the detector's session reset (world change, the detector switched on)
        CM::Update(t += 500, ctx, &Sink);
        CM::SetViewModeForTest(CM::ViewMode::Cave);
        CM::Update(t += 500, ctx, &Sink);
        Check(CM::IsViewShown(), "runtime forced: forced Cave shows the cave view");
        MinimapCave::ResetSession();
        CM::Update(t += 500, ctx, &Sink);
        Check(CM::Mode() == CM::ViewMode::Auto && !CM::IsViewShown() &&
            Count("[Minimap] cave view mode=auto (was cave) | reason=detector reset | view=surface") == 1,
            "runtime forced: the detector's session reset ends a forced mode with one line");
        CM::ResetSession(2000, &Sink);
        CM::Shutdown(5000);
        for (const std::string& l : g_lines)
            std::printf("  %s\n", l.c_str());
        CleanDir(dir);
    }

    // ------------------------------------------------------------------ runtime: config changes, read retry, session end

    bool HasCell(const std::wstring& path, const char* key, int x, int z, int band)
    {
        const std::vector<std::uint8_t> b = ReadBytes(path);
        CM::TrailStore s;
        std::string e;
        return !b.empty() && CM::Parse(b.data(), b.size(), key, s, e) == CM::ParseStatus::Ok && s.TestCell(x, z, band);
    }

    void Seed(const std::wstring& dir, const char* key, int x, int z, int band)
    {
        CreateDirectoryW(dir.c_str(), nullptr);
        for (const wchar_t* ext : { L".bin", L".bak", L".bad", L".bin.tmp" })
            DeleteFileW((dir + L"\\" + std::wstring(key, key + std::strlen(key)) + ext).c_str());
        CM::TrailStore old;
        old.MarkCell(x, z, band);
        std::vector<std::uint8_t> bytes;
        CM::Serialize(old, key, bytes);
        std::string e;
        CM::SaveWorld(dir, key, bytes, e);
    }

    std::vector<Sample> Walk(std::uint32_t& t, float x0, int n, bool fresh = false)
    {
        std::vector<Sample> v;
        for (int i = 0; i < n; ++i)
            v.push_back(S(t += 100, x0 + 0.5f * i, 800.0f, 3000.0f, State::Underground, fresh && i == 0 ? MinimapCave::SampleFresh : 0, 40.0f));
        return v;
    }

    void Step(std::uint32_t& t, std::uint32_t ms, const CM::UpdateContext& ctx)
    {
        CM::Update(t += ms, ctx, &Sink);
        CM::WaitIdleForTest(3000);
    }

    void CleanDir(const std::wstring& dir)
    {
        WIN32_FIND_DATAW data;
        const HANDLE find = FindFirstFileW((dir + L"\\*").c_str(), &data);
        if (find != INVALID_HANDLE_VALUE)
        {
            do
                if ((data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0)
                    DeleteFileW((dir + L"\\" + data.cFileName).c_str());
            while (FindNextFileW(find, &data));
            FindClose(find);
        }
        RemoveDirectoryW(dir.c_str());
    }

    void TestRuntimeConfigChanges(const std::wstring& tempRoot)
    {
        CM::ResetBrokenForTest();
        CM::SetViewModeForTest(CM::ViewMode::Auto);
        const std::wstring dir = tempRoot + L"\\config_trails";
        CM::SetStorageDirectory(dir);
        CM::UpdateContext ctx;
        ctx.renderer = "cave";
        const int oldBand = CM::BandOf(500.0f);

        // cave_map_save false at the start, switched on during the session: the file is read and
        // merged before the first save (the earlier trail stays in .bin and .bak).
        Seed(dir, "local-7", 100, 100, oldBand);
        g_lines.clear();
        CM::Config config;
        config.save = false;
        CM::SetConfig(config);
        std::uint32_t t = 200000;
        CM::NoteWorldKey("local-7", CM::KeySource::Log);
        std::vector<Sample> walk = Walk(t, 3000.0f, 80, true);
        CM::InjectForTest(walk.data(), walk.size());
        Step(t, 0, ctx);
        Step(t, 500, ctx);
        Check(Count("| file=off (cave_map_save=false) |") == 1 && HasCell(dir + L"\\local-7.bin", "local-7", 100, 100, oldBand),
            "runtime: cave_map_save=false reads and writes nothing");
        config.save = true;
        CM::SetConfig(config);
        for (int i = 0; i < 4; ++i)
            Step(t, 500, ctx);
        Check(Count("[Minimap] cave map saving on | world=local-7 | file=loaded 1 chunks, 0 stairs, 0 exits") == 1,
            "runtime: switching cave_map_save on loads the world's file (one line)");
        Check(Count("[Minimap] cave map saved | world=local-7 |") == 1 && HasCell(dir + L"\\local-7.bin", "local-7", 100, 100, oldBand) &&
            HasCell(dir + L"\\local-7.bin", "local-7", 3010, 3000, CM::BandOf(800.0f)),
            "runtime: ... and the first save keeps the earlier trail next to the new one");
        walk = Walk(t, 3040.0f, 20);
        CM::InjectForTest(walk.data(), walk.size());
        Step(t, 31000, ctx);
        Step(t, 500, ctx);
        Check(HasCell(dir + L"\\local-7.bin", "local-7", 100, 100, oldBand) && HasCell(dir + L"\\local-7.bak", "local-7", 100, 100, oldBand),
            "runtime: ... also after the next save (.bin and .bak)");

        // cave_map off and on again: nothing happens while off, the session goes on after
        config.enabled = false;
        CM::SetConfig(config);
        const std::size_t linesOff = g_lines.size();
        walk = Walk(t, 3060.0f, 20);
        CM::InjectForTest(walk.data(), walk.size());
        Step(t, 500, ctx);
        Check(!CM::IsActive() && !CM::IsViewShown() && g_lines.size() == linesOff, "runtime: cave_map=false: Update does nothing");
        config.enabled = true;
        CM::SetConfig(config);
        Step(t, 500, ctx);
        // the detector restarts with the map (a new detector session), so the view starts on the surface again
        Check(CM::IsActive() && !CM::IsViewShown(), "runtime: cave_map on again: active, the view starts on the surface");
        walk = Walk(t, 3062.0f, 70);
        CM::InjectForTest(walk.data(), walk.size());
        Step(t, 500, ctx);
        Check(CM::IsViewShown(), "runtime: ... and enters the cave view after 6 s underground");
        Check(Count("[Minimap] cave map ready | world=local-7") == 1 && Count("cave map world | key=local-7") == 1,
            "runtime: cave_map on again continues the same session (no second ready line)");

        // cave_world set during the session: the old world is saved, the new one starts with its own file
        Seed(dir, "myserver", 200, 200, oldBand);
        walk = Walk(t, 3080.0f, 20);
        CM::InjectForTest(walk.data(), walk.size());
        config.world = "myserver";
        CM::SetConfig(config);
        Step(t, 500, ctx);
        Step(t, 500, ctx);
        Step(t, 500, ctx);
        Check(Count("[Minimap] cave map world | key=myserver | source=config") == 1 &&
            Count("[Minimap] cave map ready | world=myserver (config) | file=loaded 1 chunks, 0 stairs, 0 exits") == 1,
            "runtime: cave_world set: world line and the new world's file");
        Check(HasCell(dir + L"\\local-7.bin", "local-7", 3085, 3000, CM::BandOf(800.0f)) && !HasCell(dir + L"\\myserver.bin", "myserver", 3085, 3000, CM::BandOf(800.0f)),
            "runtime: ... the old world's trail was saved to its own file before the change");
        config.world.clear();
        CM::SetConfig(config);
        Step(t, 500, ctx);
        Check(Count("[Minimap] cave map world | key=local-7 | source=log") == 2, "runtime: cave_world cleared: back to the key from the log");

        // shutdown frees the runtime: the noted key is gone, the next Update starts afresh
        CM::ResetSession(2000, &Sink);
        CM::NoteWorldKey("local-7", CM::KeySource::Log);
        Check(CM::HasWorldKey(), "runtime: a noted key");
        Check(CM::Shutdown(5000) && !CM::HasWorldKey() && CM::PublishedRasterVersion() == 0, "runtime: Shutdown joins the worker and frees the runtime");
        Step(t, 500, ctx);
        Check(CM::IsActive(), "runtime: an Update after Shutdown works");
        CM::Shutdown(5000);
        for (const std::string& l : g_lines)
            std::printf("  %s\n", l.c_str());
        CleanDir(dir);
    }

    int SlowReplace(const wchar_t* bin, const wchar_t* tmp, const wchar_t* bak)
    {
        Sleep(2500);
        return ReplaceFileW(bin, tmp, bak, REPLACEFILE_IGNORE_MERGE_ERRORS, nullptr, nullptr);
    }

    void TestRuntimeReadRetry(const std::wstring& tempRoot)
    {
        CM::ResetBrokenForTest();
        const std::wstring dir = tempRoot + L"\\retry_trails";
        CM::SetStorageDirectory(dir);
        CM::Config config;
        config.debug = true;                                // every save writes a line
        CM::SetConfig(config);
        CM::UpdateContext ctx;
        ctx.renderer = "cave";
        const int oldBand = CM::BandOf(500.0f);
        const std::wstring bin = dir + L"\\local-8.bin";

        // a passing sharing violation: retried, then loaded and merged; nothing written before
        Seed(dir, "local-8", 100, 100, oldBand);
        const std::vector<std::uint8_t> seeded = ReadBytes(bin);
        HANDLE held = CreateFileW(bin.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        Check(held != INVALID_HANDLE_VALUE, "retry: the test holds the file without sharing");
        g_lines.clear();
        std::uint32_t t = 400000;
        CM::NoteWorldKey("local-8", CM::KeySource::Log);
        std::vector<Sample> walk = Walk(t, 3000.0f, 80, true);
        CM::InjectForTest(walk.data(), walk.size());
        Step(t, 0, ctx);
        Step(t, 500, ctx);
        Check(Count("[Minimap] cave map file | world=local-8 | result=read error (open error 32) | retry 1 of 3 in 2 s") == 1 &&
            Count("cave map ready") == 0, "retry: a sharing violation is retried (one line, no ready line yet)");
        Step(t, 1000, ctx);
        CloseHandle(held);
        Step(t, 1000, ctx);                                 // 2.5 s after the failure: the second try
        Step(t, 500, ctx);
        Step(t, 500, ctx);
        Check(Count("[Minimap] cave map ready | world=local-8 (log) | file=loaded 1 chunks, 0 stairs, 0 exits") == 1,
            "retry: the second try loads the file");
        Check(Count("[Minimap] cave map saved | world=local-8 |") == 1 && HasCell(bin, "local-8", 100, 100, oldBand) &&
            HasCell(bin, "local-8", 3010, 3000, CM::BandOf(800.0f)), "retry: the save keeps the file's trail and the session's");
        Check(Count("result=read error") == 1 && Count("save skipped") == 0, "retry: no other file line");
        CM::ResetSession(2000, &Sink);

        // a lasting read error: 3 retries (2, 4, 8 s), then memory only and the file is never written
        Seed(dir, "local-8", 100, 100, oldBand);
        const std::vector<std::uint8_t> before = ReadBytes(bin);
        held = CreateFileW(bin.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        g_lines.clear();
        CM::NoteWorldKey("local-8", CM::KeySource::Log);
        walk = Walk(t, 3100.0f, 80, true);
        CM::InjectForTest(walk.data(), walk.size());
        int steps = 0;
        while (Count("cave map ready") == 0 && steps++ < 80)
            Step(t, 500, ctx);
        Check(Count("retry 1 of 3 in 2 s") == 1 && Count("[Minimap] cave map file | world=local-8 | result=read error (open error 32) | keeping the trail in memory") == 1 &&
            Count("[Minimap] cave map ready | world=local-8 (log) | file=read error (memory only)") == 1,
            "retry: a lasting read error gives up after 4 tries (" + std::to_string(steps) + " updates)");
        Check(steps >= 28 && steps <= 36, "retry: ... after about 14 s (2 + 4 + 8 s)");
        Step(t, 31000, ctx);
        CloseHandle(held);
        CM::ResetSession(2000, &Sink);
        Check(ReadBytes(bin) == before && Count("cave map saved") == 0, "retry: ... and the file is never written");

        // session end while the worker is still writing the previous save: one "skipped" line
        g_lines.clear();
        DeleteFileW(bin.c_str());
        DeleteFileW((dir + L"\\local-8.bak").c_str());
        CM::NoteWorldKey("local-8", CM::KeySource::Log);
        walk = Walk(t, 3200.0f, 40, true);
        CM::InjectForTest(walk.data(), walk.size());
        Step(t, 500, ctx);
        Step(t, 500, ctx);
        Step(t, 500, ctx);                                  // the first save (MoveFileExW, no hook)
        Check(Count("[Minimap] cave map saved | world=local-8 |") == 1, "session end: the first save");
        CM::SetReplaceHookForTest(&SlowReplace);
        walk = Walk(t, 3220.0f, 20);
        CM::InjectForTest(walk.data(), walk.size());
        CM::Update(t += 31000, ctx, &Sink);                 // queues a save; the worker sits 2.5 s in ReplaceFileW
        walk = Walk(t, 3230.0f, 20);
        CM::InjectForTest(walk.data(), walk.size());
        CM::Update(t += 100, ctx, &Sink);                   // dirty again
        CM::ResetSession(500, &Sink);
        Check(Count("[Minimap] cave map save skipped at session end | world=local-8 | reason=the previous save is still running") == 1,
            "session end: a dirty trail behind a running save writes one line");
        CM::WaitIdleForTest(5000);

        // session end whose save takes longer than the wait: one "not confirmed" line
        g_lines.clear();
        CM::SetReplaceHookForTest(nullptr);
        CM::NoteWorldKey("local-8", CM::KeySource::Log);
        Step(t, 500, ctx);
        Step(t, 500, ctx);
        walk = Walk(t, 3300.0f, 40, true);
        CM::InjectForTest(walk.data(), walk.size());
        Step(t, 500, ctx);                                  // the first save of this session
        walk = Walk(t, 3320.0f, 20);
        CM::InjectForTest(walk.data(), walk.size());
        Step(t, 1000, ctx);                                 // dirty, < 30 s: no save
        CM::SetReplaceHookForTest(&SlowReplace);
        CM::ResetSession(800, &Sink);
        Check(Count("[Minimap] cave map save not confirmed at session end | world=local-8 | waited ") == 1,
            "session end: a save slower than the wait writes one line");
        CM::WaitIdleForTest(5000);
        CM::SetReplaceHookForTest(nullptr);
        Check(HasCell(bin, "local-8", 3325, 3000, CM::BandOf(800.0f)), "session end: ... the worker still finished it");

        // session end before the world key or before the file was read: one line each
        g_lines.clear();
        walk = Walk(t, 3400.0f, 20, true);
        CM::InjectForTest(walk.data(), walk.size());
        CM::Update(t += 500, ctx, &Sink);
        CM::ResetSession(500, &Sink);
        Check(Count("[Minimap] cave map save skipped at session end | world=pending | reason=world key unknown") == 1,
            "session end: a trail without a world key writes one line");

        // leaving the cave view saves at most every 10 s (cycling the key on the surface)
        g_lines.clear();
        CM::NoteWorldKey("local-8", CM::KeySource::Log);
        CM::SetViewModeForTest(CM::ViewMode::Cave);
        walk = Walk(t, 3500.0f, 20, true);
        CM::InjectForTest(walk.data(), walk.size());
        Step(t, 500, ctx);
        Step(t, 500, ctx);                                  // loaded, the first save
        Step(t, 500, ctx);                                  // its line
        const std::size_t saves = Count("cave map saved");
        for (int i = 0; i < 6; ++i)                         // six cave -> surface changes 2 s apart, each with new trail
        {
            CM::SetViewModeForTest(CM::ViewMode::Cave);
            walk = Walk(t, 3520.0f + 10.0f * i, 4);
            CM::InjectForTest(walk.data(), walk.size());
            Step(t, 1000, ctx);
            CM::SetViewModeForTest(CM::ViewMode::Surface);
            Step(t, 1000, ctx);
        }
        Check(saves == 1 && Count("cave map saved") == 2, "save on leaving: six changes within 12 s write once (" + std::to_string(Count("cave map saved")) + ")");
        CM::SetViewModeForTest(CM::ViewMode::Auto);
        CM::ResetSession(2000, &Sink);
        CM::Shutdown(5000);
        for (const std::string& l : g_lines)
            std::printf("  %s\n", l.c_str());
        CleanDir(dir);
    }

    // cave_trace: a file per session next to cave_trails, positions relative to the first sample, at most 20 minutes.
    void TestTrace(const std::wstring& tempRoot)
    {
        const std::filesystem::path folder = std::filesystem::path(tempRoot) / "trace";
        std::filesystem::remove_all(folder);
        std::filesystem::create_directories(folder);
        CM::SetStorageDirectory((folder / "cave_trails").wstring());
        CM::Config config;
        config.save = false;
        CM::SetConfig(config);
        CM::UpdateContext ctx;
        ctx.renderer = "cave";
        g_lines.clear();
        std::uint32_t t = 5000;
        const auto walk = [&](int samples) {
            for (int i = 0; i < samples; ++i)
            {
                const Sample s = S(t += 100, 3746.0f + 0.1f * static_cast<float>(i % 100), 800.0f, 1430.0f, State::Underground, 0, 40.0f);
                CM::InjectForTest(&s, 1);
                CM::Update(t, ctx, &Sink);
            }
        };
        const auto lines = [&](const char* name) {
            std::ifstream in(folder / name);
            std::vector<std::string> out;
            for (std::string line; std::getline(in, line);)
                out.push_back(line);
            return out;
        };
        walk(20);
        Check(std::filesystem::is_empty(folder), "trace: off by default, no file");
        config.trace = true;
        CM::SetConfig(config);
        walk(80);
        CM::ResetSession(0, &Sink);
        const std::vector<std::string> first = lines("cave_trace-1.csv");
        Check(first.size() == 81 && first[1].compare(0, 22, "0,0.00,0.00,0.00,40.00") == 0, "trace: a header and one line per sample, from zero");
        Check(first.size() == 81 && first[1].back() == '0' && first[80].back() == '1', "trace: the view is in it");
        bool relative = true;
        for (const std::string& line : first)
            relative = relative && line.find("3746") == std::string::npos && line.find("1430") == std::string::npos;
        Check(relative, "trace: no real position");
        walk(12100);
        const std::vector<std::string> second = lines("cave_trace-2.csv");
        Check(second.size() == 12002 && Count("[Minimap] cave trace started | file=cave_trace-") == 2 && Count("[Minimap] cave trace ended | reason=20 minutes") == 1,
            "trace: a new session has its own file, it ends after 20 minutes with one line (" + std::to_string(second.size()) + " lines)");
        config.trace = false;
        CM::SetConfig(config);
        CM::ResetSession(0, &Sink);
        CM::Shutdown(1000);
        std::filesystem::remove_all(folder);
    }

    // ------------------------------------------------------------------ runtime: allocation failures (no hang, no terminate)

    struct FailureRun
    {
        const char* mode;
        std::wstring dir;
        bool updateThrew = false;
    };

    bool GuardedUpdate(std::uint32_t t)
    {
        CM::UpdateContext ctx;
        ctx.renderer = "cave";
        try
        {
            CM::Update(t, ctx, &Sink);
            return true;
        }
        catch (const std::bad_alloc&)
        {
            CM::SetBroken("exception in update (bad_alloc)", &Sink);    // as ServiceCaveMap
        }
        catch (...)
        {
            CM::SetBroken("exception in update", &Sink);
        }
        return false;
    }

    DWORD WINAPI FailureThread(void* p)
    {
        FailureRun& run = *static_cast<FailureRun*>(p);
        const std::string mode = run.mode;
        std::uint32_t t = 600000;
        std::vector<Sample> walk = Walk(t, 3000.0f, 600, true);   // 300 m: about 10 chunks, a file of more than 1 KB
        if (mode == "publish")
        {
            // the 2nd raster-sized allocation of a fresh runtime is the front buffer (the 1st the back buffer)
            CM::InjectForTest(walk.data(), walk.size());
            g_failRasterNth.store(2);
            run.updateThrew = !GuardedUpdate(t);
            g_failRasterNth.store(0);
        }
        else
        {
            // the first save: Serialize's buffer (>= 1 KB) fails
            CM::InjectForTest(walk.data(), walk.size());
            GuardedUpdate(t);
            CM::NoteWorldKey("local-9", CM::KeySource::Log);
            GuardedUpdate(t += 500);
            CM::WaitIdleForTest(3000);
            g_failMin.store(1024);
            run.updateThrew = !GuardedUpdate(t += 500);
            g_failMin.store(0);
        }
        CM::ResetSession(2000, &Sink);                      // saves the still dirty trail
        CM::Shutdown(2000);
        return 0;
    }

    void TestFailures(const std::wstring& tempRoot)
    {
        for (const char* mode : { "publish", "serialize" })
        {
            CM::ResetBrokenForTest();
            FailureRun run;
            run.mode = mode;
            run.dir = tempRoot + L"\\failure_trails";
            CleanDir(run.dir);
            CM::SetStorageDirectory(run.dir);
            CM::SetConfig(CM::Config{});
            CM::Shutdown(2000);                             // a fresh runtime (and front buffer) for the allocation count
            g_lines.clear();
            HANDLE thread = CreateThread(nullptr, 0, &FailureThread, &run, 0, nullptr);
            if (WaitForSingleObject(thread, 10000) == WAIT_TIMEOUT)
            {
                std::printf("FAIL: failure %s: Update / SetBroken / ResetSession / Shutdown hang (deadlock)\n", mode);
                std::fflush(stdout);
                TerminateProcess(GetCurrentProcess(), 3);
            }
            CloseHandle(thread);
            Check(run.updateThrew && Count("[Minimap] cave map off | reason=exception in update (bad_alloc)") == 1,
                std::string("failure ") + mode + ": bad_alloc in Update -> cave map off, and SetBroken, ResetSession, Shutdown return");
            for (const std::string& l : g_lines)
                std::printf("  %s\n", l.c_str());
            if (std::string(mode) == "serialize")
                Check(HasCell(run.dir + L"\\local-9.bin", "local-9", 3050, 3000, CM::BandOf(800.0f)), "failure serialize: the session end still saved the trail");
            CleanDir(run.dir);
        }

        // the I/O worker's allocations fail (here: all of them, on every thread but this one): the load is
        // marked failed (memory only), the process lives on
        CM::ResetBrokenForTest();
        const std::wstring dir = tempRoot + L"\\worker_trails";
        CM::SetStorageDirectory(dir);
        CM::SetConfig(CM::Config{});
        g_lines.clear();
        std::uint32_t t = 700000;
        std::vector<Sample> walk = Walk(t, 3000.0f, 40, true);
        CM::InjectForTest(walk.data(), walk.size());
        CM::NoteWorldKey("local-10", CM::KeySource::Log);
        g_failSkipThread.store(GetCurrentThreadId());
        g_failMin.store(1);
        CM::UpdateContext ctx;
        ctx.renderer = "cave";
        CM::Update(t += 500, ctx, &Sink);                   // queues the load
        CM::WaitIdleForTest(3000);
        g_failMin.store(0);
        g_failSkipThread.store(0);
        CM::Update(t += 500, ctx, &Sink);
        Check(Count("[Minimap] cave map ready | world=local-10 (log) | file=load failed (memory only)") == 1,
            "failure worker: bad_alloc in the I/O worker -> load failed (memory only), the process lives on");
        CM::ResetSession(2000, &Sink);
        CM::Shutdown(5000);
        for (const std::string& l : g_lines)
            std::printf("  %s\n", l.c_str());
        CleanDir(dir);
    }

    // The session-end save throws (operator new fails from 1 KB on, so Serialize's buffer): ResetSession
    // returns and writes one "save skipped" line. The sink turns the failure off again (the reset after
    // the line allocates).
    void FailOffSink(const char* line)
    {
        g_failMin.store(0);
        g_lines.emplace_back(line);
    }

    void TestSessionEndException(const std::wstring& tempRoot)
    {
        CM::ResetBrokenForTest();
        const std::wstring dir = tempRoot + L"\\session_end_trails";
        CleanDir(dir);
        CM::SetStorageDirectory(dir);
        CM::SetConfig(CM::Config{});
        CM::Shutdown(2000);                                 // a fresh runtime: its save buffer has no capacity yet
        g_lines.clear();
        CM::UpdateContext ctx;
        ctx.renderer = "cave";
        std::uint32_t t = 800000;
        std::vector<Sample> walk = Walk(t, 3000.0f, 600, true);   // 300 m: a file of more than 1 KB
        CM::InjectForTest(walk.data(), walk.size());
        CM::NoteWorldKey("local-11", CM::KeySource::Log);
        Step(t, 500, ctx);
        Step(t, 500, ctx);
        Step(t, 500, ctx);                                  // loaded, the first save and its line
        walk = Walk(t, 3300.0f, 20);
        CM::InjectForTest(walk.data(), walk.size());
        Step(t, 1000, ctx);                                 // dirty, < 30 s: no save
        const bool saved = Count("[Minimap] cave map saved | world=local-11 |") == 1;
        g_lines.clear();
        g_lines.reserve(16);                                // the sink itself does not grow the vector
        bool threw = false;
        g_failMin.store(1024);
        try { CM::ResetSession(2000, &FailOffSink); }
        catch (...) { threw = true; }
        g_failMin.store(0);
        Check(saved && !threw && g_lines.size() == 1 &&
                Count("[Minimap] cave map save skipped at session end | world=local-11 | reason=exception | the trail since the last save is lost") == 1,
            "session end: a save that throws writes one \"save skipped\" line (reason=exception)");
        CM::Shutdown(5000);
        for (const std::string& l : g_lines)
            std::printf("  %s\n", l.c_str());
        CleanDir(dir);
    }

    // ------------------------------------------------------------------ world key fallback (dllmain ServiceCaveWorldKey)

    struct FakeLog { int reads = 0; std::string text; bool ok = true; };
    bool ReadFake(void* ctx, std::string& text)
    {
        FakeLog& log = *static_cast<FakeLog*>(ctx);
        ++log.reads;
        text = log.text;
        return log.ok;
    }

    void TestWorldKeyFallback()
    {
        const std::string none = "[Session] nothing here\n";
        std::string key;
        {
            CM::WorldKeyWait wait;
            FakeLog log;
            const std::string slot = "[play] Load local save Slot: '4 ( Local )'\n";
            Check(CM::ResolveWorldKey(slot.data(), slot.size(), 5000, wait, &ReadFake, &log, key) == CM::KeySource::Log &&
                key == "local-4" && log.reads == 0, "world fallback: a key in the tail is used at once");
        }
        CM::WorldKeyWait wait;
        FakeLog log;
        log.text = "old\n[play] Load local save Slot: '2 ( Local )'\nmore\n";
        Check(CM::ResolveWorldKey(none.data(), none.size(), 10000, wait, &ReadFake, &log, key) == CM::KeySource::None && key.empty() &&
            wait.onlineSince == 10000, "world fallback: no key -> waiting from now");
        Check(CM::ResolveWorldKey(none.data(), none.size(), 69999, wait, &ReadFake, &log, key) == CM::KeySource::None && log.reads == 0,
            "world fallback: 59.999 s: still waiting, no full read");
        Check(CM::ResolveWorldKey(none.data(), none.size(), 70000, wait, &ReadFake, &log, key) == CM::KeySource::Log && key == "local-2" &&
            log.reads == 1, "world fallback: 60 s: one full read finds local-2");
        CM::WorldKeyWait wait2;
        FakeLog empty;
        empty.text = none;
        CM::ResolveWorldKey(none.data(), none.size(), 0, wait2, &ReadFake, &empty, key);
        Check(wait2.onlineSince == 1, "world fallback: tick 0 counts as 1 (0 = not waiting)");
        Check(CM::ResolveWorldKey(none.data(), none.size(), 60001, wait2, &ReadFake, &empty, key) == CM::KeySource::Default && key == "default" &&
            empty.reads == 1, "world fallback: nothing in the full log either -> default");
        Check(CM::ResolveWorldKey(none.data(), none.size(), 200000, wait2, &ReadFake, &empty, key) == CM::KeySource::None && empty.reads == 1,
            "world fallback: never a second full read");
        CM::WorldKeyWait wait3;
        FakeLog failing;
        failing.ok = false;
        CM::ResolveWorldKey(none.data(), none.size(), 0xFFFFF000u, wait3, &ReadFake, &failing, key);
        Check(CM::ResolveWorldKey(none.data(), none.size(), 0xFFFFF000u + 60000u, wait3, &ReadFake, &failing, key) == CM::KeySource::Default &&
            key == "default" && failing.reads == 1, "world fallback: the tick wrap is safe, an unreadable log gives default");
        wait3.Reset();
        Check(wait3.onlineSince == 0 && !wait3.fullRead, "world fallback: Reset at the session end");
        const std::string online = "[Session] finished transition from 'Lobby' to 'Client_Online'\n";
        Check(CM::ResolveWorldKey(online.data(), online.size(), 5, wait3, &ReadFake, &failing, key) ==
            CM::KeySource::Online && key == "online", "world fallback: Client_Online -> online at once");
    }

    // ------------------------------------------------------------------ 13. log line examples

    void Same(const char* got, const char* want)
    {
        Check(std::strcmp(got, want) == 0, std::string("line:\n    got  ") + got + "\n    want " + want);
    }

    void TestLines()
    {
        char l[CM::kLineSize];
        CM::LoadOutcome loaded;
        loaded.kind = CM::LoadOutcome::Kind::Loaded;
        for (int i = 0; i < 312; ++i)
            loaded.store.MarkCell(i * 32, 0, 0);
        for (int i = 0; i < 14; ++i)
            loaded.store.AddStair(i * 20.0f, 0.0f, 0.0f, 5.0f);
        for (int i = 0; i < 3; ++i)
            loaded.store.AddExit(i * 20.0f, 0.0f, 0.0f, CM::ExitMouth);
        loaded.bytes = 44134;
        CM::FormatReadyLine(l, sizeof(l), "local-0", CM::KeySource::Log, CM::DescribeLoaded(loaded).c_str(), "F7", 6, CM::ViewMode::Auto, "cave",
            "full");
        Same(l, "[Minimap] cave map ready | world=local-0 (log) | file=loaded 312 chunks, 14 stairs, 3 exits (43.1 KB) | key=F7 | zoom=6 | view=auto | renderer=cave | layout=full");
        CM::FormatReadyLine(l, sizeof(l), "local-0", CM::KeySource::Log, "new", "F7", 6, CM::ViewMode::Auto, "cave", nullptr);
        Same(l, "[Minimap] cave map ready | world=local-0 (log) | file=new | key=F7 | zoom=6 | view=auto | renderer=cave | layout=none");
        CM::FormatWorldLine(l, sizeof(l), "local-0", CM::KeySource::Log);
        Same(l, "[Minimap] cave map world | key=local-0 | source=log");
        CM::ViewChange in;
        in.cave = true;
        std::snprintf(in.reason, sizeof(in.reason), "mapped %.1fs", 1.4);
        CM::FormatViewLine(l, sizeof(l), in, CM::ViewMode::Auto, true, 762.5f, 5899.3f, 755.0f, 1495.0f, 312);
        Same(l, "[Minimap] cave view=cave (was surface) | reason=mapped 1.4s | mode=auto | floor_y=762.5 | player=5899.3/755.0/1495.0 | chunks=312");
        CM::ViewChange out;
        out.cave = false;
        std::snprintf(out.reason, sizeof(out.reason), "sky %.1fs", 1.2);
        CM::FormatViewLine(l, sizeof(l), out, CM::ViewMode::Auto, true, 762.5f, 5882.0f, 757.1f, 1467.0f, 318);
        Same(l, "[Minimap] cave view=surface (was cave) | reason=sky 1.2s | mode=auto | player=5882.0/757.1/1467.0 | chunks=318");
        CM::FormatModeLine(l, sizeof(l), CM::ViewMode::Surface, "F7");
        Same(l, "[Minimap] cave view mode=surface | key=F7");
        CM::FormatModeAutoLine(l, sizeof(l), CM::ViewMode::Cave, "jump", false);
        Same(l, "[Minimap] cave view mode=auto (was cave) | reason=jump | view=surface");
        CM::FormatModeAutoLine(l, sizeof(l), CM::ViewMode::Surface, "session end", true);
        Same(l, "[Minimap] cave view mode=auto (was surface) | reason=session end | view=cave");
        CM::LoadOutcome corrupt;
        corrupt.kind = CM::LoadOutcome::Kind::Corrupt;
        corrupt.reason = "crc mismatch (stored 0x1234ABCD, computed 0x0BADF00D)";
        corrupt.keptBad = true;
        corrupt.usedBak = true;
        for (int i = 0; i < 300; ++i)
            corrupt.store.MarkCell(i * 32, 64, 0);
        CM::FormatFileLine(l, sizeof(l), "local-0", corrupt);
        Same(l, "[Minimap] cave map file | world=local-0 | result=corrupt (crc mismatch (stored 0x1234ABCD, computed 0x0BADF00D)) | kept as .bad | using .bak (300 chunks)");
        CM::FormatSavedLine(l, sizeof(l), "local-0", 318, 15, 4, 45056, true);
        Same(l, "[Minimap] cave map saved | world=local-0 | 318 chunks, 15 stairs, 4 exits | 44.0 KB | first save this session");
        CM::FormatSaveFailedLine(l, sizeof(l), "local-0", "ReplaceFileW error 5");
        Same(l, "[Minimap] cave map save failed | world=local-0 | reason=ReplaceFileW error 5 | keeping the trail in memory");
        CM::FormatFullLine(l, sizeof(l), "local-0");
        Same(l, "[Minimap] cave map full | world=local-0 | limit 16384 chunks | oldest evicted");
        CM::FormatOffLine(l, sizeof(l), "exception in update (bad_alloc)");
        Same(l, "[Minimap] cave map off | reason=exception in update (bad_alloc)");
        CM::FormatKeyLine(l, sizeof(l), "F9", 0x76);
        Same(l, "[Minimap] cave view key | cave_view_key \"F9\" rejected (F1, F12, Numpad *, the toggle key or unknown); using F7");
        CM::FormatFloorLine(l, sizeof(l), 750.0f, 762.5f, 5995.3f, 749.8f, 1413.2f);
        Same(l, "[Minimap] cave floor | floor_y=750.0 (was 762.5) | player=5995.3/749.8/1413.2");
        CM::FormatStairLine(l, sizeof(l), 5901.5f, 1492.3f, 762.5f, 748.0f, 15);
        Same(l, "[Minimap] cave stair | dir=down | at=5901.5/1492.3 | y=762.5..748.0 | stairs=15");
        CM::FormatExitLine(l, sizeof(l), CM::ExitMouth, 5882.9f, 762.3f, 1492.4f, 4);
        Same(l, "[Minimap] cave exit | kind=mouth | at=5882.9/762.3/1492.4 | exits=4");
        CM::FormatSaveSkippedLine(l, sizeof(l), "local-0", "the previous save is still running");
        Same(l, "[Minimap] cave map save skipped at session end | world=local-0 | reason=the previous save is still running | the trail since the last save is lost");
        CM::FormatSaveUnconfirmedLine(l, sizeof(l), "local-0", 2000);
        Same(l, "[Minimap] cave map save not confirmed at session end | world=local-0 | waited 2000 ms | the worker is still writing");
        CM::FormatReadRetryLine(l, sizeof(l), "local-0", "open error 32", 1, 3, 2000);
        Same(l, "[Minimap] cave map file | world=local-0 | result=read error (open error 32) | retry 1 of 3 in 2 s | not saving until it is read");
        CM::FormatSavingOnLine(l, sizeof(l), "local-0", "loaded 312 chunks, 14 stairs, 3 exits (43.1 KB)");
        Same(l, "[Minimap] cave map saving on | world=local-0 | file=loaded 312 chunks, 14 stairs, 3 exits (43.1 KB)");
        CM::Summary s;
        s.viewSeconds = 95; s.samples = 950; s.recorded = 402; s.cells = 380; s.chunks = 318; s.rasterBuilds = 12;
        s.rasterMaxMs = 0.41; s.updateMaxMs = 0.62; s.updateMeanMs = 0.08; s.uploads = 12; s.dropped = 0;
        CM::FormatSummaryLine(l, sizeof(l), s);
        Same(l, "[Minimap] cave map summary | view=cave for 95s | samples=950 recorded=402 cells=+380 chunks=318 | raster builds=12 max=0.41ms | update max=0.62ms mean=0.08ms | uploads=12 | dropped=0");
    }
}

int main(int argc, char** argv)
{
    if (argc != 3 && argc != 4)
    {
        std::printf("usage: cave_map_test.exe <repo root> <temp folder> [folder with trail files]\nFAIL: arguments\n");
        return 1;
    }
    const std::string temp(argv[2]);
    CreateDirectoryA(temp.c_str(), nullptr);
    const std::wstring tempRoot(temp.begin(), temp.end());

    TestViewTraces();
    TestViewController();
    TestRecorder();
    TestFloors();
    TestForcedMode();
    TestStairs();
    TestEntrances();
    TestMouthBackFill();
    TestCoreReplay();
    TestStoreBound();
    TestRaster();
    TestStorage(tempRoot);
    TestFileVersions(tempRoot);
    if (argc == 4)
        TestRealTrails(argv[3]);
    TestWorldKey();
    TestWorldKeyFallback();
    TestNoAllocation();
    TestUpdateTime();
    TestRuntime(tempRoot);
    TestRuntimeForcedMode(tempRoot);
    TestRuntimeConfigChanges(tempRoot);
    TestRuntimeReadRetry(tempRoot);
    TestTrace(tempRoot);
    TestFailures(tempRoot);
    TestSessionEndException(tempRoot);
    TestLines();

    std::printf("cave_map_test: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
