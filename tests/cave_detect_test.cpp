// cave_detect_test: MinimapCave without the game (docs/cave-detect.md 5).
// Build (developer prompt, repo root):
//   cl /nologo /O2 /EHsc /W4 /std:c++17 /I src /I tools tests\cave_detect_test.cpp src\rework\cave_detect.cpp src\rework\map_layers.cpp /Fe:build\tests\cave_detect_test.exe
// Usage: cave_detect_test.exe <folder with assets\embervale_height_1280.u16 and
// assets\embervale_shroud_1280.bin> (the repo root, or "." from it). Without the layers the run fails.

#include "rework/cave_detect.h"
#include "rework/map_layers.h"

#include <windows.h>

#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>
#include <random>
#include <string>
#include <vector>

// Counts every global operator new of the process (test 13: Step never allocates).
static std::atomic<std::size_t> g_newCalls{ 0 };
void* operator new(std::size_t size)
{
    ++g_newCalls;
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
    using MinimapCave::Detector;
    using MinimapCave::Event;
    using MinimapCave::EventKind;
    using MinimapCave::HeightView;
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

    std::int64_t F(double metres)
    {
        std::int64_t value = 0;
        MinimapCave::WorldToFixed(metres, value);
        return value;
    }

    constexpr std::uint32_t kN = 1280;

    // Flat synthetic layer at `metres` (raw = metres * 16).
    std::vector<std::uint16_t> Flat(double metres)
    {
        return std::vector<std::uint16_t>(static_cast<std::size_t>(kN) * kN, static_cast<std::uint16_t>(metres * 16.0));
    }

    HeightView View(const std::vector<std::uint16_t>& values)
    {
        HeightView view;
        view.values = values.data();
        view.size = kN;
        view.worldSize = 10240.0f;
        return view;
    }

    // One sample; returns the events.
    struct Stepper
    {
        Detector detector;
        HeightView view;
        Event events[2];
        int count = 0;
        explicit Stepper(const HeightView& v) : view(v) {}
        int Step(std::uint32_t tick, double x, double y, double z)
        {
            count = detector.Step(tick, F(x), F(y), F(z), view, events);
            return count;
        }
        const Event* Change() const
        {
            for (int i = 0; i < count; ++i)
                if (events[i].kind == EventKind::StateChange)
                    return &events[i];
            return nullptr;
        }
        const Event* Jump() const
        {
            for (int i = 0; i < count; ++i)
                if (events[i].kind == EventKind::Jump)
                    return &events[i];
            return nullptr;
        }
        State state() const { return detector.snapshot().state; }
    };

    // ---- 1. SampleTerrain on a synthetic grid ----
    void TestSampleSynthetic()
    {
        std::vector<std::uint16_t> grid(static_cast<std::size_t>(kN) * kN);
        for (std::uint32_t r = 0; r < kN; ++r)
            for (std::uint32_t c = 0; c < kN; ++c)
                grid[static_cast<std::size_t>(r) * kN + c] = static_cast<std::uint16_t>(16 * (1000 + c) + (r % 16));
        const HeightView view = View(grid);
        MinimapCave::Terrain t;
        const auto col = [&](float x) { MinimapCave::Terrain s; return MinimapCave::SampleTerrain(view, x, 5000.0f, s) ? static_cast<int>(s.column) : -1; };
        const auto row = [&](float z) { MinimapCave::Terrain s; return MinimapCave::SampleTerrain(view, 5000.0f, z, s) ? static_cast<int>(s.row) : -1; };
        Check(col(0.0f) == 0 && col(7.999f) == 0 && col(8.0f) == 1 && col(10239.9f) == 1279, "columns at x = 0, 7.999, 8 and 10239.9");
        Check(row(10239.9f) == 0 && row(0.01f) == 1279, "rows at z = 10239.9 and 0.01 (row 0 = north)");
        const float nan = std::nanf(""), inf = INFINITY;
        Check(col(-0.01f) < 0 && col(10240.0f) < 0 && col(nan) < 0 && col(inf) < 0 && col(-inf) < 0, "x < 0, >= 10240, NaN and inf are invalid");
        // MinimapCoords::WorldToTexel flips z (row = (10240 - z) / 8), so the valid z range is (0, 10240].
        Check(row(10240.0f) == 0 && row(-0.01f) < 0 && row(0.0f) < 0 && row(10240.01f) < 0 && row(nan) < 0 && row(inf) < 0,
            "z = 10240 is row 0; z <= 0, > 10240, NaN and inf are invalid");
        Check(MinimapCave::SampleTerrain(view, 100.0f, 10240.0f - 85.0f, t) && t.column == 12 && t.row == 10 &&
            t.cell == 1000.0f + 12.0f + 10.0f / 16.0f, "terrain = raw / 16, exactly");
        Check(t.min3 == 1000.0f + 11.0f + 9.0f / 16.0f, "min3 is the lowest of the 3x3 cells");
        HeightView wrong = view;
        wrong.worldSize = 10000.0f;
        Check(!MinimapCave::SampleTerrain(wrong, 100.0f, 100.0f, t) && !t.valid, "a layer of another world size is not used");
        wrong = view;
        wrong.size = 640;
        Check(!MinimapCave::SampleTerrain(wrong, 100.0f, 100.0f, t), "a layer of another size is not used");
        Check(!MinimapCave::SampleTerrain(HeightView{}, 100.0f, 100.0f, t), "no layer: invalid");

        // A single low cell in each corner: min3 sees it from the corner and the diagonal, not two cells away.
        std::vector<std::uint16_t> corner = Flat(2000.0);
        corner[0] = 100 * 16;
        corner[static_cast<std::size_t>(kN) * kN - 1] = 200 * 16;
        const HeightView cv = View(corner);
        const auto min3At = [&](std::uint32_t c, std::uint32_t r) {
            MinimapCave::Terrain s;
            MinimapCave::SampleTerrain(cv, c * 8.0f + 4.0f, 10240.0f - (r * 8.0f + 4.0f), s);
            return s.column == c && s.row == r ? s.min3 : -1.0f;
        };
        Check(min3At(0, 0) == 100.0f && min3At(1, 1) == 100.0f && min3At(2, 2) == 2000.0f && min3At(0, 2) == 2000.0f,
            "corner (0,0): clamped neighbours, min3 at (0,0) and (1,1) sees the low cell, (2,2) does not");
        Check(min3At(1279, 1279) == 200.0f && min3At(1278, 1278) == 200.0f && min3At(1277, 1277) == 2000.0f,
            "corner (1279,1279): the same at the far edge");
    }

    // ---- 2. The real layer ----
    void TestRealLayer(const HeightView& real)
    {
        struct Vector { double x, y, z; float min3, depth; int column, row; };
        const Vector vectors[] = {
            { 5302.7, 855.0, 2861.2, 1072.5625f, 217.5625f, 662, 922 },
            { 5379.9, 940.1, 2337.3, 1073.6875f, 133.5875f, 672, 987 },
            { 3746.25, 843.243, 1430.5, 842.6875f, -0.5555f, 468, 1101 },
            { 3744.51, 843.027, 1421.19, 842.75f, -0.277f, 468, 1102 },
        };
        for (const Vector& v : vectors)
        {
            MinimapCave::Terrain t;
            const bool ok = MinimapCave::SampleTerrain(real, static_cast<float>(v.x), static_cast<float>(v.z), t);
            const float depth = t.min3 - MinimapCave::FixedToMetres(F(v.y));
            char what[160];
            std::snprintf(what, sizeof(what), "real layer at %.2f/%.3f/%.2f: min3 %.4f depth %.4f cell %d/%d", v.x, v.y, v.z, v.min3, v.depth, v.column, v.row);
            Check(ok && std::fabs(t.min3 - v.min3) < 0.01f && std::fabs(depth - v.depth) < 0.01f &&
                static_cast<int>(t.column) == v.column && static_cast<int>(t.row) == v.row, what);
        }
        MinimapCave::Terrain a, b;
        Check(MinimapCave::SampleTerrain(real, 4.0f, 10236.0f, a) && a.cell == 568.625f &&
            MinimapCave::SampleTerrain(real, 10236.0f, 4.0f, b) && b.cell == 567.0625f, "corner cells 568.625 and 567.0625");

        // The 7 logged underground samples of 2026-12-04 (bericht 5.1): Underground at once.
        const double samples[7][3] = { { 5302.7, 855, 2861.2 }, { 5368.8, 941, 2409.9 }, { 5379.9, 940.1, 2337.3 }, { 5448.3, 922.1, 2444.9 },
            { 5469.5, 929.4, 2462.3 }, { 5485.8, 940.8, 2397.7 }, { 5338.1, 943.7, 2401.8 } };
        const float depths[7] = { 217.6f, 191.3f, 133.6f, 223.1f, 201.6f, 154.8f, 199.7f };
        bool all = true;
        for (int i = 0; i < 7; ++i)
        {
            Stepper s(real);
            s.Step(1000, samples[i][0], samples[i][1], samples[i][2]);
            const Event* change = s.Change();
            all = all && change != nullptr && change->from == State::Unknown && change->to == State::Underground &&
                change->heldMs == 0 && std::fabs(change->depth - depths[i]) < 0.06f && s.detector.snapshot().boxes.mask == 0;
        }
        Check(all, "all 7 logged night-temple samples are Underground at once (depth 133.6 .. 223.1 m)");
    }

    // ---- 3. Hysteresis ----
    // Flat ground at 1000 m; y = 1000 - depth.
    struct Walk
    {
        Stepper s;
        std::uint32_t tick = 0;
        double x = 5000.0;
        explicit Walk(const HeightView& v) : s(v) {}
        // `ms` of samples every 100 ms at `depth`; returns the first change (or null).
        const Event* Hold(double depth, std::uint32_t ms, Event* store)
        {
            const Event* first = nullptr;
            for (std::uint32_t t = 0; t < ms; t += 100)
            {
                tick += 100;
                s.Step(tick, x, 1000.0 - depth, 5000.0);
                if (first == nullptr && s.Change() != nullptr)
                {
                    *store = *s.Change();
                    first = store;
                }
            }
            return first;
        }
    };

    void TestHysteresis(const HeightView& flat)
    {
        Event e;
        Walk w(flat);
        w.s.Step(0, 5000.0, 1000.0, 5000.0);
        Check(w.s.state() == State::Surface && w.s.Change() != nullptr && w.s.Change()->heldMs == 0, "the first sample on the ground: Surface at once");
        Check(w.Hold(9.0, 2000, &e) == nullptr && w.s.state() == State::Surface, "9 m below for 1.9 s (20 samples): still Surface");
        const Event* change = w.Hold(9.0, 100, &e);
        Check(change != nullptr && change->to == State::Underground && change->heldMs == 2000, "at 2.0 s: Underground, held 2000 ms");

        bool steady = true;
        Walk a(flat);
        a.s.Step(0, 5000.0, 1000.0, 5000.0);
        for (int i = 0; i < 600; ++i)
            steady = steady && a.Hold(i % 2 ? 8.1 : 7.9, 100, &e) == nullptr;
        Check(steady && a.s.state() == State::Surface, "7.9 / 8.1 m alternating for 60 s: no change");

        Check(w.Hold(1.9, 3000, &e) == nullptr && w.s.state() == State::Underground, "1.9 m for 2.9 s (30 samples): still Underground");
        change = w.Hold(1.9, 100, &e);
        Check(change != nullptr && change->to == State::Surface && change->heldMs == 3000, "at 3.0 s: Surface, held 3000 ms");

        Check(w.Hold(5.0, 600000, &e) == nullptr && w.s.state() == State::Surface, "5 m for 10 min on the surface: no change");

        // The first sample in the 2..8 m band decides nothing: unknown while the depth stays there
        // (docs/cave-detect.md 2), then the timers as usual.
        Walk k(flat);
        k.s.Step(0, 5000.0, 1000.0 - 5.0, 5000.0);
        Check(k.s.Change() == nullptr && k.s.state() == State::Unknown && k.Hold(5.0, 20000, &e) == nullptr &&
            k.s.state() == State::Unknown, "starting 5 m below for 20 s: unknown, no line");
        Check(k.Hold(12.0, 2000, &e) == nullptr && k.s.state() == State::Unknown, "then 12 m below for 1.9 s: still unknown");
        change = k.Hold(12.0, 100, &e);
        Check(change != nullptr && change->from == State::Unknown && change->to == State::Underground && change->heldMs == 2000,
            "at 2.0 s: underground (was unknown), held 2000 ms");
        Walk u(flat);
        u.s.Step(0, 5000.0, 1000.0 - 25.0, 5000.0);
        Check(u.s.state() == State::Underground && u.Hold(5.0, 600000, &e) == nullptr && u.s.state() == State::Underground,
            "5 m for 10 min underground: no change");

        // Exactly 8.0 (not > 8) and exactly 2.0 (not < 2) restart the timers.
        Walk b(flat);
        b.s.Step(0, 5000.0, 1000.0, 5000.0);
        b.Hold(9.0, 1500, &e);
        b.Hold(8.0, 100, &e);
        Check(b.Hold(9.0, 2000, &e) == nullptr, "one sample at exactly 8.0 m restarts the enter timer");
        change = b.Hold(9.0, 100, &e);
        Check(change != nullptr && change->to == State::Underground && change->heldMs == 2000, "then 2.0 s more: Underground");
        b.Hold(1.0, 2500, &e);
        b.Hold(2.0, 100, &e);
        Check(b.Hold(1.0, 3000, &e) == nullptr && b.s.state() == State::Underground, "one sample at exactly 2.0 m restarts the leave timer");
        change = b.Hold(1.0, 100, &e);
        Check(change != nullptr && change->to == State::Surface && change->heldMs == 3000, "then 3.0 s more: Surface");
    }

    // ---- 4. Jitter and the clock wrap ----
    struct Transition { State to; std::uint32_t at, held; };
    std::vector<Transition> RunJitter(const HeightView& flat, std::uint32_t start, int& ignoredOk)
    {
        std::mt19937 rng(1234);
        std::uniform_int_distribution<int> spacing(50, 150);
        Stepper s(flat);
        std::vector<Transition> out;
        std::uint32_t elapsed = 0, lastAccepted = 0;
        bool have = false;
        ignoredOk = 1;
        while (elapsed < 60000)
        {
            const double depth = elapsed < 5000 ? 0.0 : elapsed < 15000 ? 9.0 : elapsed < 20000 ? 5.0 : elapsed < 30000 ? 1.0 : elapsed < 33000 ? 12.0 : 0.5;
            const MinimapCave::Snapshot before = s.detector.snapshot();
            s.Step(start + elapsed, 5000.0, 1000.0 - depth, 5000.0);
            const MinimapCave::Snapshot& after = s.detector.snapshot();
            if (have && elapsed - lastAccepted < 100)
                ignoredOk = ignoredOk && s.count == 0 && after.tick == before.tick && after.state == before.state && after.stats.samples == before.stats.samples;
            if (after.tick == start + elapsed)
            {
                lastAccepted = elapsed;
                have = true;
            }
            if (const Event* change = s.Change())
                out.push_back({ change->to, change->tick - start, change->heldMs });
            elapsed += static_cast<std::uint32_t>(spacing(rng));
        }
        return out;
    }

    void TestJitter(const HeightView& flat)
    {
        int ignoredA = 0, ignoredB = 0;
        const std::vector<Transition> a = RunJitter(flat, 0, ignoredA);
        const std::vector<Transition> b = RunJitter(flat, 0xFFFFF000u, ignoredB);
        bool same = a.size() == b.size();
        for (std::size_t i = 0; same && i < a.size(); ++i)
            same = a[i].to == b[i].to && a[i].at == b[i].at && a[i].held == b[i].held;
        Check(ignoredA && ignoredB, "samples less than 100 ms after the last accepted one change nothing");
        // Accepted samples are 100..249 ms apart, so a timer fires 0..248 ms late.
        Check(a.size() == 5 && a[0].to == State::Surface && a[1].to == State::Underground && a[1].held >= 2000 && a[1].held < 2250 &&
            a[2].to == State::Surface && a[2].held >= 3000 && a[2].held < 3250 && a[3].to == State::Underground && a[3].held >= 2000 &&
            a[3].held < 2250 && a[4].to == State::Surface && a[4].held >= 3000,
            "jittered 50..150 ms samples: surface, underground, surface, underground, surface");
        Check(same, "a clock that wraps during the run (start 0xFFFFF000) gives the same transitions as start 0");
    }

    // ---- 5. Gaps, and lost/back through Service ----
    std::vector<std::string> g_lines;
    void Sink(const char* line) { g_lines.emplace_back(line); }
    std::size_t Count(const char* text)
    {
        std::size_t n = 0;
        for (const std::string& line : g_lines)
            n += line.find(text) != std::string::npos ? 1 : 0;
        return n;
    }

    MinimapCave::Context GoodContext()
    {
        MinimapCave::Context ctx;
        ctx.posValid = true;
        ctx.posAgeMs = 16;
        ctx.channel = 30;
        ctx.channelName = "camera";
        ctx.posVerified = true;
        ctx.fogGate = 1;
        ctx.gateRva = 0x30FB80;
        ctx.gateOffset = 0x34;
        ctx.gateMask = 0x40000;
        ctx.revealKnown = true;
        ctx.revealAgeMs = 16;
        ctx.markers = 2;
        ctx.markerValidAgeMs = 80;
        ctx.markerHookAgeMs = 80;
        return ctx;
    }

    void TestGaps(const HeightView& flat)
    {
        Event e;
        Walk w(flat);
        w.s.Step(0, 5000.0, 1000.0, 5000.0);
        w.Hold(9.0, 1500, &e);
        w.tick += 1100;                                         // the next sample comes 1.2 s later
        Check(w.Hold(9.0, 700, &e) == nullptr, "after a 1.2 s gap the enter timer starts again (0.6 s: no change)");
        const Event* change = w.Hold(9.0, 1400, &e);
        Check(change != nullptr && change->to == State::Underground && change->heldMs == 2000, "2.0 s after the gap: Underground");
        Check(w.s.detector.snapshot().stats.gaps == 1 && w.s.detector.snapshot().stats.maxGapMs == 1200, "stats: 1 gap, max 1200 ms");

        Walk g(flat);
        g.s.Step(0, 5000.0, 1000.0, 5000.0);
        g.tick = 1500;
        g.s.Step(g.tick, 5000.0, 1000.0 - 25.0, 5000.0);
        Check(g.s.Change() != nullptr && g.s.Change()->to == State::Underground && g.s.Change()->heldMs == 0,
            "after a gap, more than 20 m below: Underground at once");

        // Service with a fake clock.
        static std::vector<std::uint16_t> layer = Flat(1000.0);
        MinimapCave::SetHeightLayer(layer.data(), kN, 10240.0f);
        MinimapCave::SetEnabled(true);
        MinimapCave::ResetSession();
        g_lines.clear();
        const MinimapCave::Context ctx = GoodContext();
        std::uint32_t t = 100000;
        for (int i = 0; i < 20; ++i, t += 100)
        {
            MinimapCave::OnPosition(t, F(5000.0), F(1000.0 - 30.0), F(5000.0), 30, 1);
            MinimapCave::Service(t, ctx, &Sink);
        }
        const std::uint32_t last = t - 100;
        MinimapCave::Service(last + 1999, ctx, &Sink);
        Check(Count("cave position lost") == 0, "1999 ms without a sample: no lost line");
        MinimapCave::Service(last + 2000, ctx, &Sink);
        MinimapCave::Service(last + 5000, ctx, &Sink);
        MinimapCave::Service(last + 9000, ctx, &Sink);
        Check(Count("[Minimap] cave position lost | age=2000ms | last=5000.0/970.0/5000.0 | state=underground (kept)") == 1,
            "2000 ms without a sample: exactly one lost line, state kept");
        MinimapCave::OnPosition(last + 12400, F(5003.2), F(970.0), F(5000.0), 30, 1);
        MinimapCave::Service(last + 12400, ctx, &Sink);
        MinimapCave::OnPosition(last + 12500, F(5003.2), F(970.0), F(5000.0), 30, 1);
        MinimapCave::Service(last + 12500, ctx, &Sink);
        Check(Count("[Minimap] cave position back | gap=12.4s | moved=3.2m | state=underground") == 1, "samples again: one back line");
        Check(Count("cave state=") == 1 && Count("cave detector ready") == 1, "no state line for the gap, one ready line");

        // A feed with gaps of 2.5 s: at most one lost line per 5 s, a back line only after a written lost line;
        // the summary still counts every gap and the dropped lost lines.
        MinimapCave::ResetSession();
        g_lines.clear();
        t = 150000;
        std::uint32_t nextSample = t;
        for (const std::uint32_t end = t + 60000; t < end; t += 100)
        {
            if (t == nextSample)
            {
                MinimapCave::OnPosition(t, F(5000.0), F(970.0), F(5000.0), 30, 1);
                nextSample += 2500;
            }
            MinimapCave::Service(t, ctx, &Sink);
        }
        const std::size_t lost = Count("cave position lost"), back = Count("cave position back");
        std::printf("60 s of samples 2.5 s apart: %zu lines, %zu lost, %zu back\n", g_lines.size(), lost, back);
        Check(lost == 12 && back == 12, "samples 2.5 s apart for 60 s: 12 lost and 12 back lines (one pair per 5 s, not per gap)");
        Check(Count("gaps=12 max_gap=2500ms") == 1 && Count("| suppressed=6 dropped=0") == 1,
            "the summary counts all 12 gaps and the 6 dropped lost lines of its 30 s");

        // A long gap that starts within 5 s of a lost line still gets its lost line once the 5 s are over.
        MinimapCave::ResetSession();
        g_lines.clear();
        t = 300000;
        MinimapCave::OnPosition(t, F(5000.0), F(970.0), F(5000.0), 30, 1);
        for (std::uint32_t i = 0; i <= 25; ++i)
            MinimapCave::Service(t + i * 100, ctx, &Sink);                     // lost at +2.0 s
        MinimapCave::OnPosition(t + 2500, F(5000.0), F(970.0), F(5000.0), 30, 1);
        MinimapCave::Service(t + 2500, ctx, &Sink);                           // back
        for (std::uint32_t i = 26; i <= 150; ++i)
            MinimapCave::Service(t + i * 100, ctx, &Sink);                     // no sample for 12.5 s
        MinimapCave::OnPosition(t + 15100, F(5000.0), F(970.0), F(5000.0), 30, 1);
        MinimapCave::Service(t + 15100, ctx, &Sink);
        Check(Count("cave position lost | age=2000ms") == 1 && Count("cave position lost | age=4500ms") == 1 &&
            Count("cave position back | gap=2.5s") == 1 && Count("cave position back | gap=12.6s") == 1 && Count("cave position") == 4,
            "a gap that starts 2.5 s after a lost line: its lost line comes when the 5 s are over (age 4500 ms), then its back line");

        // The state line names the sample that caused it, not the newest one.
        MinimapCave::ResetSession();
        g_lines.clear();
        MinimapCave::OnPosition(t, F(5000.0), F(1000.0), F(5000.0), 30, 0);   // no player id: a fallback sample
        MinimapCave::Service(t + 300, ctx, &Sink);                           // ctx: the newest sample verified, 16 ms old
        Check(Count("cave state=surface (was unknown)") == 1 && Count("| pos=camera age=300ms id=fallback |") == 1,
            "a state line from a fallback sample says id=fallback and that sample's age");
    }

    // ---- 6. Jumps ----
    void TestJumps(const HeightView& flat)
    {
        Event e;
        Walk w(flat);
        w.s.Step(0, 5000.0, 1000.0, 5000.0);
        w.Hold(9.0, 1500, &e);
        w.tick += 120;
        w.x = 7000.0;
        w.s.Step(w.tick, w.x, 991.0, 5000.0);
        Check(w.s.Jump() != nullptr && w.s.Jump()->distance > 1999.0f && w.s.Jump()->dtMs == 120 && w.s.Change() == nullptr,
            "2000 m in 120 ms: one jump");
        Check(w.Hold(9.0, 1900, &e) == nullptr && w.Hold(9.0, 100, &e) != nullptr, "the jump restarted the enter timer");

        Stepper s(flat);
        s.Step(0, 5000.0, 1000.0, 5000.0);
        s.Step(100, 5099.0, 1000.0, 5000.0);
        Check(s.Jump() == nullptr, "99 m in 100 ms: no jump");
        s.Step(2100, 5249.0, 1000.0, 5000.0);
        Check(s.Jump() == nullptr && s.detector.snapshot().stats.gaps == 1, "150 m after a 2 s gap (limit 200 m): no jump");

        // Teleport into box 12 (a Nomad Highlands hall) 800 m below the flat ground, and out again.
        Stepper t(flat);
        t.Step(0, 3746.3, 1000.0, 1430.5);
        t.Step(120, 200.0, 200.0, 9900.0);
        const Event* jump = t.Jump();
        const Event* in = t.Change();
        Check(jump != nullptr && in != nullptr && t.count == 2 && t.events[0].kind == EventKind::Jump && jump->from == State::Surface &&
            jump->to == State::Hall && in->from == State::Surface && in->to == State::Hall && in->heldMs == 0 &&
            in->hallMarker == 0x12F68CCFu && (in->boxes.mask & (1u << 12)) != 0, "teleport into box 12: a jump, then Hall at once");
        t.Step(600, 200.0, 200.0, 9900.0);
        t.Step(720, 3746.3, 1000.0, 1430.5);
        Check(t.Jump() != nullptr && t.Change() != nullptr && t.Change()->from == State::Hall && t.Change()->to == State::Surface &&
            t.count == 2, "teleport out: Surface at once, no underground step between");
    }

    // ---- 7. Boxes ----
    void TestBoxes(const HeightView& flat)
    {
        const std::size_t count = sizeof(CaveHalls::kBoxes) / sizeof(CaveHalls::kBoxes[0]);
        bool centre = true, minHit = true, maxMiss = true, maxLess = true, minLess = true;
        for (std::size_t i = 0; i < count; ++i)
        {
            const CaveHalls::Box& b = CaveHalls::kBoxes[i];
            const std::uint32_t bit = 1u << i;
            const auto hit = [&](std::int64_t x, std::int64_t y, std::int64_t z) { return (MinimapCave::TestBoxes(x, y, z).mask & bit) != 0; };
            centre = centre && hit((b.min[0] + b.max[0]) / 2, (b.min[1] + b.max[1]) / 2, (b.min[2] + b.max[2]) / 2);
            minHit = minHit && hit(b.min[0], b.min[1], b.min[2]);
            maxLess = maxLess && hit(b.max[0] - 1, b.max[1] - 1, b.max[2] - 1);
            for (int axis = 0; axis < 3; ++axis)
            {
                std::int64_t p[3] = { b.min[0], b.min[1], b.min[2] };
                p[axis] = b.max[axis];
                maxMiss = maxMiss && !hit(p[0], p[1], p[2]);
                std::int64_t q[3] = { b.min[0], b.min[1], b.min[2] };
                q[axis] = b.min[axis] - 1;
                minLess = minLess && !hit(q[0], q[1], q[2]);
            }
        }
        Check(centre, "every box holds its centre");
        Check(minHit, "min is inside (min <= p)");
        Check(maxMiss, "max is outside on every axis (p < max)");
        Check(maxLess, "max - 1 fixed unit is inside");
        Check(minLess, "min - 1 fixed unit is outside on every axis");

        const auto at = [](double x, double y, double z) { return MinimapCave::TestBoxes(F(x), F(y), F(z)); };
        MinimapCave::BoxHit h = at(800, 302, 9450);
        Check(h.mask == ((1u << 0) | (1u << 9)) && h.gameMarker == 0xB12CE8FCu, "(800, 302, 9450): boxes 0 and 9, Kindlewastes (array order)");
        h = at(318.81, 370.10, 9577.80);
        Check(h.mask == (1u << 5) && h.gameMarker == 0x7991AF3Eu, "box 5 centre: only box 5, the Event Honor Hall");
        h = at(370, 370, 9577.8);
        Check(h.mask == ((1u << 0) | (1u << 5)) && h.gameMarker == 0xB12CE8FCu, "(370, 370, 9577.8): boxes 0 and 5, Kindlewastes");
        h = at(1400, 200, 9000);
        Check(h.mask == ((1u << 3) | (1u << 4)) && h.gameMarker == 0xB12CE8FCu, "(1400, 200, 9000): boxes 3 and 4, Kindlewastes");
        Check(at(5379.9, 940.1, 2337.3).mask == 0 && at(5379.9, 940.1, 2337.3).gameMarker == 0, "a place in the normal world: no box");

        // Sticky name: from Revelwood box 9 into the 0/9 overlap, walking (no jump).
        Stepper s(flat);
        std::uint32_t tick = 0;
        s.Step(tick, 800.0, 200.0, 9300.0);
        Check(s.state() == State::Hall && s.detector.snapshot().hallMarker == 0x0356B963u, "fresh in box 9: Revelwood Hollow Halls");
        bool kept = true;
        for (int i = 1; i <= 30; ++i)
        {
            tick += 100;
            s.Step(tick, 800.0, 200.0 + 102.0 * i / 30.0, 9300.0 + 150.0 * i / 30.0);
            kept = kept && s.state() == State::Hall && s.detector.snapshot().hallMarker == 0x0356B963u && s.Jump() == nullptr;
        }
        Check(kept && s.detector.snapshot().boxes.mask == ((1u << 0) | (1u << 9)), "in the 0/9 overlap the name stays Revelwood (sticky)");
        Stepper f(flat);
        f.Step(0, 800.0, 302.0, 9450.0);
        Check(f.state() == State::Hall && f.detector.snapshot().hallMarker == 0xB12CE8FCu, "fresh straight into the overlap: Kindlewastes");
        Stepper o(flat);
        o.Step(0, 318.81, 370.10, 9577.80);
        Check(o.state() == State::Hall && o.detector.snapshot().hallMarker == 0x7991AF3Eu, "box 5 alone: state hall, Event Honor Hall");

        // Hall timers, walking over the floor of the Veilwater box 6 (y 530.32).
        Stepper v(flat);
        v.Step(0, 1500.0, 529.0, 8400.0);
        Check(v.state() == State::Underground, "below box 6: underground (470 m below the flat layer)");
        std::uint32_t t = 0;
        bool waiting = true;
        for (int i = 0; i < 5; ++i)
        {
            t += 100;
            v.Step(t, 1500.0, 531.0, 8400.0);
            waiting = waiting && v.state() == State::Underground;
        }
        Check(waiting, "0.4 s inside the box: not yet Hall");
        t += 100;
        v.Step(t, 1500.0, 531.0, 8400.0);
        Check(v.state() == State::Hall && v.Change() != nullptr && v.Change()->heldMs == 500 && v.detector.snapshot().hallMarker == 0x46EBE7A9u,
            "0.5 s inside: Hall (Veilwater Basin), held 500 ms");
        waiting = true;
        for (int i = 0; i < 10; ++i)
        {
            t += 100;
            v.Step(t, 1500.0, 529.0, 8400.0);
            waiting = waiting && v.state() == State::Hall;
        }
        Check(waiting, "0.9 s outside: still Hall");
        t += 100;
        v.Step(t, 1500.0, 529.0, 8400.0);
        Check(v.state() == State::Underground && v.Change() != nullptr && v.Change()->heldMs == 1000, "1.0 s outside: back to the depth state");
    }

    // ---- 8. Table invariants ----
    void TestTable()
    {
        const std::size_t boxes = sizeof(CaveHalls::kBoxes) / sizeof(CaveHalls::kBoxes[0]);
        const std::size_t halls = sizeof(CaveHalls::kHalls) / sizeof(CaveHalls::kHalls[0]);
        Check(boxes == 14, "14 boxes");
        bool ok = true;
        for (const CaveHalls::Box& b : CaveHalls::kBoxes)
        {
            ok = ok && b.flags == 1 && MinimapCave::FindHall(b.marker) != nullptr;
            for (int a = 0; a < 3; ++a)
                ok = ok && b.min[a] < b.max[a];
            ok = ok && MinimapCave::FixedToMetres(b.max[0]) < 1961.0f && MinimapCave::FixedToMetres(b.min[2]) > 7938.0f;
        }
        Check(ok, "every box: flags 1, min < max, in the hidden north-west corner, marker in kHalls");
        const char* const keys[] = { "grassland", "deepforest", "steppes", "desert", "coldheights", "wetlands" };
        int hollow = 0;
        bool keysOnce = true;
        for (const char* key : keys)
        {
            int seen = 0;
            for (const CaveHalls::Hall& h : CaveHalls::kHalls)
                seen += std::strcmp(h.key, key) == 0 && h.hollowHall ? 1 : 0;
            keysOnce = keysOnce && seen == 1;
        }
        for (const CaveHalls::Hall& h : CaveHalls::kHalls)
            hollow += h.hollowHall ? 1 : 0;
        const CaveHalls::Hall* honor = MinimapCave::FindHall(0x7991AF3Eu);
        Check(halls == 7 && hollow == 6 && keysOnce && honor != nullptr && !honor->hollowHall,
            "7 hall ids: 6 Hollow Halls (each region key once) and the Event Honor Hall");
        Check(MinimapCave::FindHall(0x12345678u) == nullptr && CaveHalls::kDataVersion == 1317040u, "unknown id: none; table of data 1317040");
    }

    // ---- 9. No height layer ----
    void TestNoLayer()
    {
        Stepper s(HeightView{});
        bool unknown = true;
        for (std::uint32_t t = 0; t <= 3000; t += 100)
        {
            s.Step(t, 5000.0, 500.0, 5000.0);
            unknown = unknown && s.state() == State::Unknown && s.count == 0;
        }
        Check(unknown, "no height layer: Unknown outside the boxes");
        s.Step(3120, 200.0, 200.0, 9900.0);
        Check(s.Jump() != nullptr && s.Change() != nullptr && s.state() == State::Hall && std::isnan(s.Change()->depth),
            "no height layer: jump and Hall still work (depth n/a)");
    }

    // ---- 10. Non-finite and off-map input ----
    void TestBadInput(const HeightView& flat)
    {
        std::int64_t v = 0;
        Check(!MinimapCave::WorldToFixed(std::nan(""), v) && !MinimapCave::WorldToFixed(INFINITY, v) &&
            !MinimapCave::WorldToFixed(-INFINITY, v) && !MinimapCave::WorldToFixed(3e9, v), "NaN, inf and 3e9 m have no fixed-point value");
        Stepper s(flat);
        s.Step(0, 5000.0, 1000.0, 5000.0);
        bool same = true;
        std::uint32_t t = 0;
        const double bad[][3] = { { -5.0, 1000.0, 5000.0 }, { 5000.0, 1000.0, 20000.0 }, { -5.0, -1999.0, 20000.0 } };
        for (const auto& p : bad)
        {
            t += 3000;
            s.Step(t, p[0], p[1], p[2]);
            same = same && s.Change() == nullptr && s.state() == State::Surface && std::isnan(s.detector.snapshot().depth);
        }
        Check(same, "x = -5, z = 20000: no terrain, no state change, depth n/a");
    }

    // ---- 11. Rate limits ----
    void TestRateLimits()
    {
        static std::vector<std::uint16_t> layer = Flat(1000.0);
        MinimapCave::SetHeightLayer(layer.data(), kN, 10240.0f);
        MinimapCave::ResetSession();
        g_lines.clear();
        const MinimapCave::Context ctx = GoodContext();
        std::uint32_t t = 200000;
        for (int i = 0; i <= 100; ++i, t += 100)
        {
            MinimapCave::OnPosition(t, F(5000.0), F(1000.0), F(5000.0), 30, 1);
            if (i % 5 == 0)
                MinimapCave::Service(t, ctx, &Sink);
        }
        Check(Count("cave state=surface (was unknown)") == 1, "the first sample: one state line");
        g_lines.clear();
        // 20 teleports in 10 s, between a hall and the surface: 20 state changes.
        for (int i = 1; i <= 20; ++i)
        {
            t += 400;                                           // 500 ms apart
            const bool hall = i % 2 == 1;
            MinimapCave::OnPosition(t, F(hall ? 200.0 : 5000.0), F(hall ? 200.0 : 1000.0), F(hall ? 9900.0 : 5000.0), 30, 1);
            MinimapCave::Service(t, ctx, &Sink);
            t += 100;
        }
        Check(Count("cave state=") == 6, "20 state changes in 10 s: 6 state lines");
        const std::size_t jumps = Count("cave jump");
        Check(jumps == 2, "20 jumps in 10 s: 2 jump lines (5 s apart)");
        t += 400;
        MinimapCave::OnPosition(t, F(200.0), F(200.0), F(9900.0), 30, 1);
        MinimapCave::Service(t, ctx, &Sink);
        Check(Count("cave state=hall (was surface)") == 4 && g_lines.size() >= 1 &&
            g_lines.back().find("| suppressed=14") != std::string::npos, "the next state line reports suppressed=14");

        // Summaries: every 30 s underground or in a hall, never on the surface.
        g_lines.clear();
        for (int i = 0; i < 650; ++i)
        {
            t += 100;
            MinimapCave::OnPosition(t, F(200.0), F(200.0), F(9900.0), 30, 1);
            if (i % 5 == 0)
                MinimapCave::Service(t, ctx, &Sink);
        }
        Check(Count("cave summary | state=hall for ") == 2, "65 s in a hall: 2 summary lines");
        t += 3000;
        g_lines.clear();
        for (int i = 0; i < 650; ++i)
        {
            t += 100;
            MinimapCave::OnPosition(t, F(5000.0), F(1000.0), F(5000.0), 30, 1);
            if (i % 5 == 0)
                MinimapCave::Service(t, ctx, &Sink);
        }
        Check(Count("cave summary") == 0 && Count("cave state=surface (was hall)") == 1, "65 s on the surface: no summary");
    }

    // ---- 12. game_flag ----
    void TestGameFlag()
    {
        MinimapCave::Context ctx = GoodContext();
        using MinimapCave::GameFlag;
        ctx.fogGate = -1;
        Check(MinimapCave::InferGameFlag(ctx) == GameFlag::NotAvailable, "fog capture off: n/a");
        ctx.fogGate = 0;
        Check(MinimapCave::InferGameFlag(ctx) == GameFlag::NotAvailable, "gate not decoded: n/a");
        ctx = GoodContext();
        ctx.revealKnown = false;
        Check(MinimapCave::InferGameFlag(ctx) == GameFlag::NotAvailable, "no local reveal object: n/a");
        ctx = GoodContext();
        Check(MinimapCave::InferGameFlag(ctx) == GameFlag::Off, "reveal 16 ms: 0");
        ctx.revealAgeMs = 1100;
        ctx.posAgeMs = 14;
        Check(MinimapCave::InferGameFlag(ctx) == GameFlag::On, "reveal 1100 ms, position 14 ms: 1");
        ctx.posAgeMs = 3000;
        Check(MinimapCave::InferGameFlag(ctx) == GameFlag::Unknown, "reveal 1100 ms, position 3000 ms: ?");
        ctx.revealAgeMs = 700;
        ctx.posAgeMs = 14;
        Check(MinimapCave::InferGameFlag(ctx) == GameFlag::Unknown, "reveal 700 ms: ?");

        MinimapCave::ResetSession();
        g_lines.clear();
        std::uint32_t t = 400000;
        const auto at = [&](std::uint32_t revealAge) {
            MinimapCave::Context c = GoodContext();
            c.revealAgeMs = revealAge;
            c.posAgeMs = 14;
            t += 500;
            MinimapCave::OnPosition(t, F(200.0), F(200.0), F(9900.0), 30, 1);
            MinimapCave::Service(t, c, &Sink);
        };
        at(16);
        at(16);
        at(1100);
        Check(Count("[Minimap] cave game_flag 0->1 | reveal_age=1100ms | pos age=14ms | state=hall | boxes=12") == 1, "0->1: one line");
        at(16);
        at(1100);
        Check(Count("cave game_flag") == 1, "no second line within 5 s");
        for (int i = 0; i < 10; ++i)
            at(1100);
        at(16);
        Check(Count("[Minimap] cave game_flag 1->0") == 1, "a change after 5 s is logged again");
    }

    // ---- 13. No allocation in Step ----
    void TestNoAllocation(const HeightView& real, const HeightView& flat)
    {
        Detector d;
        Event events[2];
        std::mt19937 rng(77);
        std::uniform_real_distribution<double> unit(0.0, 1.0);
        double points[6][3] = { { 5302.7, 855, 2861.2 }, { 3746.25, 843.243, 1430.5 }, { 200.0, 200.0, 9900.0 },
            { 800.0, 302.0, 9450.0 }, { -5.0, 900.0, 20000.0 }, { 1500.0, 531.0, 8400.0 } };
        std::int64_t fixedPoints[6][3];
        for (int i = 0; i < 6; ++i)
            for (int a = 0; a < 3; ++a)
                fixedPoints[i][a] = F(points[i][a]);
        static std::uint32_t steps[100000];
        for (std::uint32_t& s : steps)
            s = static_cast<std::uint32_t>(unit(rng) * 1000000.0);
        const std::size_t before = g_newCalls.load();
        std::uint32_t tick = 0xFFFF0000u, changes = 0;
        for (std::uint32_t i = 0; i < 100000; ++i)
        {
            const std::uint32_t r = steps[i];
            tick += 50 + r % 1500;
            const int p = static_cast<int>(r % 6);
            const double wobble = (r % 97) / 10.0;
            changes += static_cast<std::uint32_t>(d.Step(tick, fixedPoints[p][0], fixedPoints[p][1] - F(wobble), fixedPoints[p][2],
                (r & 1) ? real : ((r & 2) ? flat : HeightView{}), events));
            if (r % 5000 == 0)
                d.Reset();
        }
        const std::size_t calls = g_newCalls.load() - before;
        std::printf("100000 Steps (all cases mixed): %u events, %zu operator new calls\n", changes, calls);
        Check(calls == 0 && changes > 1000, "100,000 Steps: no operator new");
    }

    // ---- 14. The example lines of docs/cave-detect.md, byte for byte ----
    // The terrain and the depth come from the real layer, like in the game. The sample is a camera
    // sample with the local player's id, taken at tick 1000.
    Event Example(const HeightView& real, State from, State to, std::uint32_t held, float x, float y, float z, std::uint32_t mask,
        std::uint32_t marker)
    {
        Event e;
        e.kind = EventKind::StateChange;
        e.from = from;
        e.to = to;
        e.heldMs = held;
        e.tick = 1000;
        e.channel = 30;
        e.verified = true;
        e.x = x; e.y = y; e.z = z;
        MinimapCave::SampleTerrain(real, x, z, e.terrain);
        e.depth = e.terrain.min3 - y;
        e.boxes.mask = mask;
        e.hallMarker = marker;
        return e;
    }

    void Same(const char* got, const char* want, const char* what)
    {
        const bool same = std::strcmp(got, want) == 0;
        Check(same, what);
        if (!same)
            std::printf("  got:  %s\n  want: %s\n", got, want);
    }

    void TestFormat(const MinimapLayers::ShroudLayer& shroud, const HeightView& real)
    {
        MinimapCave::SetShroudLevels(shroud.level.data(), shroud.size);
        MinimapCave::SetHeightLayer(real.values, real.size, real.worldSize);
        char line[MinimapCave::kLineSize];
        MinimapCave::Context ctx = GoodContext();

        MinimapCave::FormatReadyLine(line, sizeof(line), ctx);
        Same(line, "[Minimap] cave detector ready | height=ok 1280 | halls=6 (+1 other) ids, 14 boxes, table 1317040 | dungeon_gate=ok 0x30fb80 +0x34 bit 18 | log=on",
            "ready line");
        MinimapCave::SetHeightLayer(nullptr, 0, 0.0f);
        MinimapCave::Context missing = ctx;
        missing.heightStatus = "file not found";
        missing.gateRva = 0;
        missing.fogGate = 0;
        MinimapCave::FormatReadyLine(line, sizeof(line), missing);
        Same(line, "[Minimap] cave detector ready | height=missing (file not found) | halls=6 (+1 other) ids, 14 boxes, table 1317040 | dungeon_gate=missing | log=on",
            "ready line without the layer and the gate");
        MinimapCave::SetHeightLayer(real.values, real.size, real.worldSize);

        // Every box lies in the hidden corner (zone=outside), so hall lines mark the corner terrain.
        bool boxesInCorner = true;
        for (const CaveHalls::Box& b : CaveHalls::kBoxes)
            boxesInCorner = boxesInCorner && std::strcmp(MinimapCave::ZoneAt(MinimapCave::FixedToMetres((b.min[0] + b.max[0]) / 2),
                MinimapCave::FixedToMetres((b.min[2] + b.max[2]) / 2)), "outside") == 0;
        Check(boxesInCorner, "the centre of every box is zone=outside");

        MinimapCave::FormatStateLine(line, sizeof(line),
            Example(real, State::Surface, State::Underground, 2000, 5368.8f, 941.0f, 2409.9f, 0, 0), 1016, ctx, 0);
        Same(line, "[Minimap] cave state=underground (was surface) | held=2.0s | depth=191.3m | terrain_y=1132.3 (cell 1133.7) | player=5368.8/941.0/2409.9 | cell=671/978 | zone=world | pos=camera age=16ms id=verified | hall=none | boxes=- | game_flag=0 (reveal 16ms) | markers=ok (valid 80ms, hook 80ms)",
            "state line underground");

        MinimapCave::Context inHall = ctx;
        inHall.posAgeMs = 12;
        inHall.revealAgeMs = 4200;
        inHall.markers = 3;
        inHall.markerValidAgeMs = 6100;
        inHall.markerHookAgeMs = 6100;
        MinimapCave::FormatStateLine(line, sizeof(line),
            Example(real, State::Underground, State::Hall, 500, 700.2f, 250.4f, 9900.1f, 1u << 13, 0x12F68CCFu), 1012, inHall, 0);
        Same(line, "[Minimap] cave state=hall (was underground) | held=0.5s | hall=Nomad Highlands Hollow Halls / Hallen der Erloschenen (Nomaden-Anh\xC3\xB6hen) 0x12F68CCF | depth=428.0m (corner terrain) | terrain_y=678.4 (cell 678.6) | player=700.2/250.4/9900.1 | cell=87/42 | zone=outside | pos=camera age=12ms id=verified | boxes=13 | game_flag=1 (reveal 4200ms) | markers=stale (valid 6100ms, hook 6100ms)",
            "state line hall");

        MinimapCave::Context back = ctx;
        back.posAgeMs = 15;
        back.revealAgeMs = 15;
        back.markerValidAgeMs = 90;
        back.markerHookAgeMs = 90;
        MinimapCave::FormatStateLine(line, sizeof(line),
            Example(real, State::Hall, State::Surface, 0, 3746.3f, 843.2f, 1430.5f, 0, 0), 1015, back, 0);
        Same(line, "[Minimap] cave state=surface (was hall) | held=0.0s | depth=-0.5m | terrain_y=842.7 (cell 842.8) | player=3746.3/843.2/1430.5 | cell=468/1101 | zone=world | pos=camera age=15ms id=verified | hall=none | boxes=- | game_flag=0 (reveal 15ms) | markers=ok (valid 90ms, hook 90ms)",
            "state line surface");

        MinimapCave::Snapshot snap;
        snap.have = true;
        snap.state = State::Underground;
        snap.stateSinceTick = 1000;
        snap.x = 5469.5f; snap.y = 929.4f; snap.z = 2462.3f;
        MinimapCave::SampleTerrain(real, snap.x, snap.z, snap.terrain);
        snap.depth = snap.terrain.min3 - snap.y;
        snap.stats.samples = 290;
        snap.stats.gaps = 1;
        snap.stats.maxGapMs = 2400;
        snap.stats.haveDepth = true;
        snap.stats.depthMin = 133.6f;
        snap.stats.depthMax = 230.2f;
        snap.stats.haveY = true;
        snap.stats.yMin = 915.2f;
        snap.stats.yMax = 940.8f;
        MinimapCave::Context sum = ctx;
        sum.posAgeMs = 20;
        sum.revealAgeMs = 18;
        sum.markerValidAgeMs = 60;
        sum.markerHookAgeMs = 60;
        MinimapCave::FormatSummaryLine(line, sizeof(line), snap, 96000, sum, 0, 0, 0);
        Same(line, "[Minimap] cave summary | state=underground for 95s | depth=201.6m (min 133.6, max 230.2) | terrain_y=1131.0 (cell 1141.9) | player=5469.5/929.4/2462.3 | cell=683/972 | zone=world | y_range=915.2..940.8 | pos=camera age=20ms id=verified | samples=290 gaps=1 max_gap=2400ms jumps=0 | hall=none boxes=- | game_flag=0 (reveal 18ms, flag=1 for 0.0s) | markers=ok (valid 60ms, hook 60ms) | suppressed=0 dropped=0",
            "summary line");

        // Worst cases: the longest hall name, all 14 boxes, every counter and age at its maximum.
        {
            const std::uint32_t big = 0xFFFFFFFFu - 1;
            MinimapCave::Context worst = ctx;
            worst.channelName = nullptr;
            worst.channel = big;
            worst.posAgeMs = big;
            worst.revealAgeMs = big;
            worst.markers = 3;
            worst.markerValidAgeMs = big;
            worst.markerHookAgeMs = big;
            MinimapCave::Snapshot w;
            w.have = true;
            w.state = State::Hall;
            w.hallMarker = 0x16A5184Du;
            w.boxes.mask = (1u << 14) - 1;
            w.x = -99999.9f; w.y = -99999.9f; w.z = -99999.9f;
            w.depth = -99999.9f;
            w.terrain.valid = true;
            w.terrain.min3 = 4095.9f;
            w.terrain.cell = 4095.9f;
            w.terrain.column = 1279;
            w.terrain.row = 1279;
            w.stats.samples = w.stats.gaps = w.stats.maxGapMs = w.stats.jumps = big;
            w.stats.haveDepth = w.stats.haveY = true;
            w.stats.depthMin = w.stats.depthMax = w.stats.yMin = w.stats.yMax = -99999.9f;
            const std::size_t summary = MinimapCave::FormatSummaryLine(line, sizeof(line), w, 0, worst, big, big, big);
            Event e = Example(real, State::Underground, State::Hall, big, -99999.9f, -99999.9f, -99999.9f, (1u << 14) - 1, 0x16A5184Du);
            e.depth = -99999.9f;
            e.terrain = w.terrain;
            e.channel = big;
            e.tick = 1;
            const std::size_t state = MinimapCave::FormatStateLine(line, sizeof(line), e, 0, worst, big);
            std::printf("longest lines: summary %zu, state %zu bytes (kLineSize %zu)\n", summary, state, MinimapCave::kLineSize);
            Check(summary < MinimapCave::kLineSize - 1 && state < MinimapCave::kLineSize - 1, "the worst-case summary and state lines fit");
        }

        // A hall summary: depth is the corner's terrain; the floors show in y_range.
        MinimapCave::Snapshot hall;
        hall.have = true;
        hall.state = State::Hall;
        hall.hallMarker = 0x12F68CCFu;
        hall.boxes.mask = 1u << 13;
        hall.stateSinceTick = 1000;
        hall.x = 700.2f; hall.y = 281.0f; hall.z = 9900.1f;
        MinimapCave::SampleTerrain(real, hall.x, hall.z, hall.terrain);
        hall.depth = hall.terrain.min3 - hall.y;
        hall.stats.samples = 300;
        hall.stats.haveDepth = true;
        hall.stats.depthMin = 282.5f;
        hall.stats.depthMax = 428.0f;
        hall.stats.haveY = true;
        hall.stats.yMin = 281.0f;
        hall.stats.yMax = 300.0f;
        MinimapCave::Context hallCtx = ctx;
        hallCtx.posAgeMs = 14;
        hallCtx.revealAgeMs = 31000;
        hallCtx.markers = 3;
        hallCtx.markerValidAgeMs = 31000;
        hallCtx.markerHookAgeMs = 31000;
        MinimapCave::FormatSummaryLine(line, sizeof(line), hall, 31000, hallCtx, 30000, 0, 0);
        Same(line, "[Minimap] cave summary | state=hall for 30s | depth=397.4m (min 282.5, max 428.0, corner terrain) | terrain_y=678.4 (cell 678.6) | player=700.2/281.0/9900.1 | cell=87/42 | zone=outside | y_range=281.0..300.0 | pos=camera age=14ms id=verified | samples=300 gaps=0 max_gap=0ms jumps=0 | hall=Nomad Highlands Hollow Halls / Hallen der Erloschenen (Nomaden-Anh\xC3\xB6hen) 0x12F68CCF boxes=13 | game_flag=1 (reveal 31000ms, flag=1 for 30.0s) | markers=stale (valid 31000ms, hook 31000ms) | suppressed=0 dropped=0",
            "hall summary line");

        Event jump;
        jump.kind = EventKind::Jump;
        jump.from = State::Underground;
        jump.distance = 8540.3f;
        jump.dtMs = 120;
        jump.fromX = 6177.8f; jump.fromY = 885.6f; jump.fromZ = 5809.2f;
        jump.x = 700.2f; jump.y = 250.4f; jump.z = 9900.1f;
        jump.boxes.mask = 1u << 13;
        MinimapCave::FormatJumpLine(line, sizeof(line), jump);
        Same(line, "[Minimap] cave jump | dist=8540.3m in 120ms | from=6177.8/885.6/5809.2 to=700.2/250.4/9900.1 | state=underground | boxes=13",
            "jump line");

        MinimapCave::Snapshot lost;
        lost.have = true;
        lost.state = State::Underground;
        lost.x = 5379.9f; lost.y = 940.1f; lost.z = 2337.3f;
        MinimapCave::Context stale = ctx;
        stale.posAgeMs = 2000;
        stale.revealAgeMs = 2000;
        stale.markers = 3;
        stale.markerValidAgeMs = 2400;
        stale.markerHookAgeMs = 2400;
        MinimapCave::FormatLostLine(line, sizeof(line), lost, 2000, stale);
        Same(line, "[Minimap] cave position lost | age=2000ms | last=5379.9/940.1/2337.3 | state=underground (kept) | markers=stale (valid 2400ms, hook 2400ms) | game_flag=?",
            "lost line");
        MinimapCave::FormatBackLine(line, sizeof(line), 12400, 3.2f, State::Underground);
        Same(line, "[Minimap] cave position back | gap=12.4s | moved=3.2m | state=underground", "back line");

        MinimapCave::Context flag = ctx;
        flag.revealAgeMs = 1100;
        flag.posAgeMs = 14;
        MinimapCave::BoxHit boxes;
        boxes.mask = 1u << 13;
        MinimapCave::FormatFlagLine(line, sizeof(line), MinimapCave::GameFlag::Off, MinimapCave::GameFlag::On, flag, State::Hall, boxes);
        Same(line, "[Minimap] cave game_flag 0->1 | reveal_age=1100ms | pos age=14ms | state=hall | boxes=13", "game_flag line");

        // The same kind of lines from real samples through the detector and Service (printed as examples).
        MinimapCave::ResetSession();
        g_lines.clear();
        std::uint32_t t = 600000;
        const auto feed = [&](double x, double y, double z, int ms, std::uint32_t revealAge) {
            MinimapCave::Context c = GoodContext();
            c.revealAgeMs = revealAge;
            for (int i = 0; i < ms; i += 100, t += 100)
            {
                MinimapCave::OnPosition(t, F(x), F(y), F(z), 30, 1);
                if (i % 500 == 0)
                    MinimapCave::Service(t, c, &Sink);
            }
        };
        feed(3746.25, 843.243, 1430.5, 1000, 16);               // surface
        feed(5368.8, 941.0, 2409.9, 31000, 16);                 // the night temple, 191 m below
        feed(700.2, 250.4, 9900.1, 6000, 2000);                 // a Hollow Hall (teleport), the reveal silent
        feed(3746.25, 843.243, 1430.5, 1000, 16);               // out again
        std::printf("example lines (real layer):\n");
        for (const std::string& l : g_lines)
            std::printf("  %s\n", l.c_str());
        Check(Count("cave state=surface (was unknown)") == 1 && Count("cave state=underground (was surface) | held=0.0s") == 1 &&
            Count("cave summary | state=underground for 30s") == 1 && Count("cave state=hall (was underground)") == 1 &&
            Count("zone=outside") == 1 && Count("cave state=surface (was hall)") == 1 && Count("cave jump") == 3 &&
            Count("cave game_flag 0->1") == 1 && Count("cave game_flag 1->0") == 1, "the walk produces the expected lines");
        Check(Count("| y_range=941.0..941.0 |") == 1 && Count("depth=428.0m (corner terrain)") == 1,
            "the summary has the player's y range; the hall line marks the corner terrain");

        // Underground, then straight into a hall: the hall's first summary holds only hall samples.
        MinimapCave::ResetSession();
        g_lines.clear();
        feed(3746.25, 843.243, 1430.5, 1000, 16);
        feed(5368.8, 941.0, 2409.9, 10000, 16);
        feed(700.2, 250.4, 9900.1, 31000, 2000);
        Check(Count("cave summary | state=underground") == 0 && Count("cave summary | state=hall for 30s") == 1 &&
            Count("| y_range=250.4..250.4 |") == 1 && Count("y_range=250.4..941.0") == 0 && Count("jumps=0") == 1,
            "underground -> hall restarts the summary period (no world samples in the hall summary)");
    }

    // Cave map additions (docs/cave-map.md 2.1): acceptedSerial, the sample ring, log/map split.
    void TestMapSamples(const HeightView& flat)
    {
        Detector d;
        Event ev[2];
        Check(d.snapshot().acceptedSerial == 0, "map: a new detector has serial 0");
        d.Step(1000, F(3000.0), F(1000.0), F(3000.0), flat, ev);
        Check(d.snapshot().acceptedSerial == 1 && d.snapshot().lastFresh && !d.snapshot().lastJump, "map: the first sample is accepted and fresh");
        d.Step(1050, F(3000.5), F(1000.0), F(3000.0), flat, ev);
        Check(d.snapshot().acceptedSerial == 1, "map: a sample inside the interval is not accepted");
        d.Step(1100, F(3001.0), F(1000.0), F(3000.0), flat, ev);
        Check(d.snapshot().acceptedSerial == 2 && !d.snapshot().lastFresh && !d.snapshot().lastJump, "map: the next sample is not fresh");
        d.Step(1200, F(4000.0), F(1000.0), F(3000.0), flat, ev);
        Check(d.snapshot().acceptedSerial == 3 && d.snapshot().lastFresh && d.snapshot().lastJump, "map: a jump is fresh and a jump");
        d.Step(2600, F(4001.0), F(1000.0), F(3000.0), flat, ev);
        Check(d.snapshot().acceptedSerial == 4 && d.snapshot().lastFresh && !d.snapshot().lastJump, "map: a gap is fresh, not a jump");
        d.ResetStats();
        Check(d.snapshot().acceptedSerial == 4, "map: ResetStats keeps the serial");
        d.Reset();
        Check(d.snapshot().acceptedSerial == 0 && !d.snapshot().lastFresh, "map: Reset clears the serial");

        MinimapCave::SetEnabled(false);
        MinimapCave::SetMapEnabled(false);
        MinimapCave::SetHeightLayer(flat.values, flat.size, flat.worldSize);
        MinimapCave::Sample samples[MinimapCave::kSampleRingSize + 8];
        std::uint32_t dropped = 99;
        std::uint32_t generation = MinimapCave::SessionGeneration();
        MinimapCave::SetMapEnabled(true);
        Check(MinimapCave::IsMapEnabled() && !MinimapCave::IsEnabled() && MinimapCave::SessionGeneration() != generation,
            "map: turning the map on (detector idle) resets the session, the log stays off");
        const auto feed = [](std::uint32_t start, int count, double x)
        {
            for (int i = 0; i < count; ++i)
                MinimapCave::OnPosition(start + static_cast<std::uint32_t>(i) * 100u, F(x + i), F(1000.0), F(3000.0), 30, 7);
        };
        feed(50000, 10, 3000.0);
        std::size_t n = MinimapCave::DrainSamples(samples, MinimapCave::kSampleRingSize, dropped);
        Check(n == 10 && dropped == 0 && samples[0].tick == 50000 && samples[0].flags == MinimapCave::SampleFresh &&
            samples[1].flags == 0 && samples[9].tick == 50900 && samples[9].state == State::Surface &&
            std::fabs(samples[9].x - 3009.0f) < 0.01f && std::fabs(samples[9].depth - 0.0f) < 0.01f,
            "map: every accepted Step of the map is one sample (tick, flags, state, position, depth)");
        n = MinimapCave::DrainSamples(samples, MinimapCave::kSampleRingSize, dropped);
        Check(n == 0 && dropped == 0, "map: a drain empties the ring");
        generation = MinimapCave::SessionGeneration();
        MinimapCave::SetEnabled(true);
        Check(MinimapCave::IsEnabled() && MinimapCave::SessionGeneration() == generation,
            "map: turning the log on while the map steps keeps the session");
        MinimapCave::SetEnabled(false);
        Check(!MinimapCave::IsEnabled() && MinimapCave::IsMapEnabled(), "map: the log goes off alone");
        feed(51000, MinimapCave::kSampleRingSize + 6, 3020.0);
        n = MinimapCave::DrainSamples(samples, MinimapCave::kSampleRingSize + 8, dropped);
        Check(n == MinimapCave::kSampleRingSize && dropped == 6 && samples[0].tick == 51000,
            "map: a full ring keeps the oldest 64 samples and counts 6 dropped");
        feed(60000, 5, 3100.0);
        n = MinimapCave::DrainSamples(samples, 2, dropped);
        Check(n == 2 && dropped == 3, "map: a short drain buffer counts the rest as dropped");
        MinimapCave::SetMapEnabled(false);
        feed(61000, 5, 3200.0);
        n = MinimapCave::DrainSamples(samples, MinimapCave::kSampleRingSize, dropped);
        Check(n == 0 && dropped == 0, "map and log off: OnPosition records nothing");
        MinimapCave::SetEnabled(true);
        generation = MinimapCave::SessionGeneration();
        MinimapCave::SetMapEnabled(true);
        Check(MinimapCave::SessionGeneration() == generation, "map: turning the map on while the log steps keeps the session");
        feed(70000, 3, 3300.0);
        n = MinimapCave::DrainSamples(samples, MinimapCave::kSampleRingSize, dropped);
        Check(n == 3, "map: log and map on: the samples arrive");
        MinimapCave::ResetSession();
        Check(MinimapCave::SessionGeneration() == generation + 1, "map: ResetSession bumps the generation");
        feed(80000, 2, 3400.0);
        MinimapCave::ResetSession();
        n = MinimapCave::DrainSamples(samples, MinimapCave::kSampleRingSize, dropped);
        Check(n == 0 && dropped == 0, "map: ResetSession clears the sample ring");
        MinimapCave::SetMapEnabled(false);
    }
}

int main(int argc, char** argv)
{
    if (argc != 2)
    {
        std::printf("usage: cave_detect_test.exe <repo root>\nFAIL: no folder given\n");
        return 1;
    }
    const std::string root(argv[1]);
    MinimapLayers::HeightLayer height;
    MinimapLayers::ShroudLayer shroud;
    std::string error;
    if (!MinimapLayers::LoadHeightLayer(root + "\\assets\\embervale_height_1280.u16", height, error) ||
        !MinimapLayers::LoadShroudLayer(root + "\\assets\\embervale_shroud_1280.bin", shroud, error))
    {
        std::printf("FAIL: the map layers did not load (%s)\n", error.c_str());
        return 1;
    }
    HeightView real;
    real.values = height.values.data();
    real.size = height.size;
    real.worldSize = height.worldSize;
    const std::vector<std::uint16_t> flatValues = Flat(1000.0);
    const HeightView flat = View(flatValues);

    TestSampleSynthetic();
    TestRealLayer(real);
    TestHysteresis(flat);
    TestJitter(flat);
    TestGaps(flat);
    TestJumps(flat);
    TestBoxes(flat);
    TestTable();
    TestNoLayer();
    TestBadInput(flat);
    TestRateLimits();
    TestGameFlag();
    TestNoAllocation(real, flat);
    TestFormat(shroud, real);
    TestMapSamples(flat);
    MinimapCave::SetEnabled(false);

    std::printf("cave_detect_test: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
