// cave_layout_test: MinimapCaveLayout (the cave floor plan, docs/cave-map.md "Floor plan") without the
// game or a GPU: the EMCAVL01 reader on synthetic files (a small encoder below) and on the shipped
// assets\embervale_caves.bin, Fill (floors, walls, the continuation of ramps leaving the band) against
// a per-cell reference, the near mask, the config value, the load line, the provider and its kept
// plan, and the time of Fill and of the whole raster at the densest windows of the file.
// Build (developer prompt, repo root):
//   cl /nologo /O2 /EHsc /W4 /std:c++17 /I src tests\cave_layout_test.cpp src\rework\cave_layout.cpp src\rework\cave_map.cpp src\rework\cave_levels.cpp src\rework\cave_detect.cpp src\rework\map_layers.cpp /Fe:build\tests\cave_layout_test.exe
// Usage: cave_layout_test.exe <repo root>
// Reads only; writes nothing.

#include "best_time.h"
#include "rework/cave_layout.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>
#include <string>
#include <thread>
#include <vector>

// Counts every global operator new of the process (the no-allocation checks).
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
    namespace CL = MinimapCaveLayout;
    namespace CM = MinimapCaveMap;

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

    // ------------------------------------------------------------------ synthetic encoder

    // One strand: cells x0.., z, heights in 0.5 m units, optional edge flags.
    struct Run
    {
        std::int32_t x0 = 0, z = 0;
        std::vector<std::uint32_t> h;
        std::vector<bool> edge;                             // empty: no edge mask
        bool inside = false;
    };

    Run MakeRun(std::int32_t x0, std::int32_t z, std::vector<std::uint32_t> h, std::vector<bool> edge = {})
    {
        Run r;
        r.x0 = x0; r.z = z; r.h = std::move(h); r.edge = std::move(edge);
        return r;
    }

    void Put16(std::vector<std::uint8_t>& b, std::size_t at, std::uint32_t v)
    {
        b[at] = static_cast<std::uint8_t>(v); b[at + 1] = static_cast<std::uint8_t>(v >> 8);
    }
    void Put32(std::vector<std::uint8_t>& b, std::size_t at, std::uint32_t v)
    {
        for (int i = 0; i < 4; ++i)
            b[at + i] = static_cast<std::uint8_t>(v >> (8 * i));
    }

    void FixCrc(std::vector<std::uint8_t>& file)
    {
        Put32(file, CL::kCrcOffset, CL::FileCrc(file.data(), file.size()));
    }

    // Encodes runs (each inside one chunk row, len 1..32, deltas -7..7) as an EMCAVL01 file.
    std::vector<std::uint8_t> Encode(const std::vector<Run>& runs, std::uint32_t build = CL::kExpectedBuild, std::uint32_t data = CL::kExpectedData)
    {
        constexpr std::uint32_t n = 320;
        std::vector<std::vector<const Run*>> perChunk(n * n);
        for (const Run& r : runs)
            perChunk[static_cast<std::size_t>(r.z >> 5) * n + static_cast<std::size_t>(r.x0 >> 5)].push_back(&r);
        std::vector<std::uint8_t> file(CL::kHeaderBytes + 4u * n * n, 0);
        std::uint32_t chunks = 0, strands = 0, floors = 0;
        for (std::uint32_t i = 0; i < n * n; ++i)
        {
            std::vector<const Run*> list = perChunk[i];
            if (list.empty())
                continue;
            std::sort(list.begin(), list.end(), [](const Run* a, const Run* b) {
                if ((a->z & 31) != (b->z & 31))
                    return (a->z & 31) < (b->z & 31);
                if (a->x0 != b->x0)
                    return a->x0 < b->x0;
                return a->h[0] < b->h[0];
            });
            std::vector<std::uint8_t> strandData;
            std::uint32_t rowStart[33] = {};
            std::uint32_t minH = 0x1FFF, maxH = 0;
            std::size_t k = 0;
            for (std::uint32_t row = 0; row < 32; ++row)
            {
                rowStart[row] = static_cast<std::uint32_t>(strandData.size());
                for (; k < list.size() && static_cast<std::uint32_t>(list[k]->z & 31) == row; ++k)
                {
                    const Run& r = *list[k];
                    const std::uint32_t len = static_cast<std::uint32_t>(r.h.size());
                    const bool edges = !r.edge.empty();
                    strandData.push_back(static_cast<std::uint8_t>((r.x0 & 31) | (edges ? 32 : 0) | (r.inside ? 64 : 0)));
                    strandData.push_back(static_cast<std::uint8_t>(len));
                    strandData.push_back(static_cast<std::uint8_t>(r.h[0]));
                    strandData.push_back(static_cast<std::uint8_t>(((r.h[0] >> 8) & 0x1F) | 0x20));
                    std::vector<std::uint8_t> deltas(len / 2, 0);
                    for (std::uint32_t j = 1; j < len; ++j)
                    {
                        const int d = static_cast<int>(r.h[j]) - static_cast<int>(r.h[j - 1]);
                        deltas[(j - 1) >> 1] |= static_cast<std::uint8_t>((d & 15) << (((j - 1) & 1) * 4));
                    }
                    strandData.insert(strandData.end(), deltas.begin(), deltas.end());
                    if (edges)
                    {
                        std::vector<std::uint8_t> mask((len + 7) / 8, 0);
                        for (std::uint32_t j = 0; j < len; ++j)
                            if (r.edge[j])
                                mask[j >> 3] |= static_cast<std::uint8_t>(1u << (j & 7));
                        strandData.insert(strandData.end(), mask.begin(), mask.end());
                    }
                    for (std::uint32_t hh : r.h)
                    {
                        minH = (std::min)(minH, hh);
                        maxH = (std::max)(maxH, hh);
                    }
                    ++strands;
                    floors += len;
                }
            }
            rowStart[32] = static_cast<std::uint32_t>(strandData.size());
            const std::size_t at = file.size();
            file.resize(at + CL::kChunkHeadBytes + ((strandData.size() + 3) & ~static_cast<std::size_t>(3)), 0);
            Put16(file, at, minH); Put16(file, at + 2, maxH);
            Put16(file, at + 4, static_cast<std::uint32_t>(list.size())); Put16(file, at + 6, static_cast<std::uint32_t>(strandData.size()));
            for (int r = 0; r < 33; ++r)
                Put16(file, at + 8 + 2 * r, rowStart[r]);
            std::memcpy(file.data() + at + CL::kChunkHeadBytes, strandData.data(), strandData.size());
            Put32(file, CL::kHeaderBytes + 4u * i, static_cast<std::uint32_t>(at));
            ++chunks;
        }
        std::memcpy(file.data(), CL::kMagic, 8);
        Put32(file, 8, CL::kVersion); Put32(file, 12, CL::kHeaderBytes); Put32(file, 16, build); Put32(file, 20, data);
        Put32(file, 24, 10240); Put16(file, 28, 32); Put16(file, 30, n); Put16(file, 32, 2); Put16(file, 34, 0);
        Put32(file, 36, CL::kHeaderBytes); Put32(file, 40, chunks); Put32(file, 44, strands); Put32(file, 48, floors);
        Put32(file, 52, static_cast<std::uint32_t>(file.size()));
        FixCrc(file);
        return file;
    }

    std::uint32_t H(float metres) { return static_cast<std::uint32_t>(std::lround(metres * 2.0f)); }

    // The synthetic world used by most tests.
    std::vector<Run> SyntheticRuns()
    {
        std::vector<Run> runs;
        // a 10 x 6 room at 20 m (x 100..109, z 200..205), edge cells on its border
        for (int z = 200; z < 206; ++z)
        {
            std::vector<std::uint32_t> h(10, H(20.0f));
            std::vector<bool> e(10, z == 200 || z == 205);
            e[0] = e[9] = true;
            runs.push_back(MakeRun(100, z, h, e));
        }
        // a second floor 10 m above the room's west half, no edges
        for (int z = 200; z < 206; ++z)
            runs.push_back(MakeRun(100, z, std::vector<std::uint32_t>(5, H(30.0f))));
        // a ramp in chunk (4, 6): x 130..140, z 210, heights 20.0, 20.5, ... 25.0 m (4-bit deltas of +1)
        {
            std::vector<std::uint32_t> h;
            for (int i = 0; i < 11; ++i)
                h.push_back(H(20.0f) + static_cast<std::uint32_t>(i));
            runs.push_back(MakeRun(130, 210, h));
        }
        // world corners
        runs.push_back(MakeRun(0, 0, { H(5.0f) }));
        runs.push_back(MakeRun(10239, 10239, { H(6.0f) }));
        runs.push_back(MakeRun(0, 10239, { H(7.0f), H(7.0f) }));
        return runs;
    }

    std::size_t CountValue(const std::vector<std::uint8_t>& plane, std::uint8_t v)
    {
        return static_cast<std::size_t>(std::count(plane.begin(), plane.end(), v));
    }

    // ------------------------------------------------------------------ 1. open and validation

    void TestOpen()
    {
        std::vector<std::uint8_t> file = Encode(SyntheticRuns());
        CL::Reader reader;
        const char* error = nullptr;
        Check(reader.Open(file.data(), file.size(), &error) && reader.IsOpen(), "open: a valid synthetic file opens");
        Check(reader.Head().gameBuild == CL::kExpectedBuild && reader.Head().dataVersion == CL::kExpectedData && reader.Head().chunkCount == 5 &&
            reader.Head().strandCount == 16 && reader.Head().floorCount == 60 + 30 + 11 + 1 + 1 + 2, "open: header fields (chunks, strands, floors)");
        std::string reason;
        Check(CL::CheckBuild(reader.Head(), reason) && reason.empty(), "open: the expected build passes CheckBuild");

        const auto openError = [](std::vector<std::uint8_t> bytes, bool crc = true) {
            CL::Reader r;
            const char* e = "";
            const bool ok = r.Open(bytes.data(), bytes.size(), &e, crc);
            return ok ? std::string("ok") : std::string(e);
        };
        {
            std::vector<std::uint8_t> bad = file;
            bad[0] = 'X';
            Check(openError(bad) == "bad magic", "open: bad magic");
        }
        {
            std::vector<std::uint8_t> bad = file;
            bad[bad.size() - 80] ^= 0x40;                   // inside the last chunk's strand data, CRC not fixed
            Check(openError(bad) == "crc mismatch", "open: one flipped bit -> crc mismatch");
            bad = file;
            bad[CL::kCrcOffset] ^= 1;
            Check(openError(bad) == "crc mismatch", "open: a wrong stored crc -> crc mismatch");
        }
        {
            std::vector<std::uint8_t> bad(file.begin(), file.end() - 4);
            Check(openError(bad) == "size mismatch", "open: truncated by 4 bytes -> size mismatch");
            bad.assign(file.begin(), file.begin() + 40);
            Check(openError(bad) == "file too small", "open: truncated inside the header -> file too small");
            bad.assign(file.begin(), file.begin() + 64 + 1000);
            Put32(bad, 52, static_cast<std::uint32_t>(bad.size()));
            FixCrc(bad);
            Check(openError(bad) == "index out of range", "open: truncated inside the index (size fixed) -> index out of range");
            Check(openError({}) == "file too small", "open: empty -> file too small");
            CL::Reader r;
            Check(!r.Open(nullptr, 100) && !r.IsOpen(), "open: null data");
        }
        {
            std::vector<std::uint8_t> bad = file;
            Put32(bad, 8, CL::kVersion + 1);
            FixCrc(bad);
            Check(openError(bad) == "unsupported version", "open: a later version");
            bad = file;
            Put16(bad, 28, 16);
            FixCrc(bad);
            Check(openError(bad) == "unsupported grid", "open: chunk size 16");
            bad = file;
            Put32(bad, 24, 10000);
            FixCrc(bad);
            Check(openError(bad) == "bad world size", "open: world size does not match the grid");
            bad = file;
            Put32(bad, 40, 6);
            FixCrc(bad);
            Check(openError(bad) == "count mismatch", "open: chunk count in the header differs");
        }
        {
            // a broken strand with a valid crc: len 0 in the first chunk record
            std::vector<std::uint8_t> bad = file;
            std::uint32_t off = 0;
            for (std::uint32_t i = 0; i < 320u * 320u && off == 0; ++i)
                off = CL::Rd32(bad.data() + CL::kHeaderBytes + 4u * i);
            bad[off + CL::kChunkHeadBytes + 1] = 0;
            FixCrc(bad);
            Check(openError(bad) == "bad strand", "open: a strand of length 0 (crc fixed) -> bad strand");
            Check(openError(bad, false) == "bad strand", "open: strands are checked without the crc too");
            bad = file;
            Put32(bad, CL::kHeaderBytes, 6);                // chunk (0, 0) at an unaligned offset
            FixCrc(bad);
            Check(openError(bad) == "chunk offset out of range", "open: unaligned chunk offset");
            bad = file;
            Put16(bad, off + 8 + 2 * 32, CL::Rd16(bad.data() + off + 6) + 4);   // rowStart[32] != dataBytes
            FixCrc(bad);
            Check(openError(bad) == "bad row table", "open: row table end differs from dataBytes");
        }
        {
            // wrong build: opens, CheckBuild and ValidateBytes refuse
            std::vector<std::uint8_t> other = Encode(SyntheticRuns(), 27063612, 1300000);
            CL::Reader r;
            Check(r.Open(other.data(), other.size()), "build: a file of another build is well-formed");
            std::string why;
            Check(!CL::CheckBuild(r.Head(), why) && why == "wrong build (file 27063612 data 1300000, mod 27410447 data 1326332)",
                "build: CheckBuild names both builds");
            CL::LoadResult result;
            result.file = CL::kFileName;
            CL::ValidateBytes(other, result);
            Check(result.kind == CL::LoadResult::Kind::WrongBuild && result.bytes.empty(), "build: ValidateBytes -> WrongBuild, bytes not kept");
            char line[CM::kLineSize];
            CL::FormatLoadLine(line, sizeof(line), result, CL::Mode::Full);
            Check(std::string(line) == "[Minimap] cave layout unavailable | reason=wrong build (file 27063612 data 1300000, mod 27410447 data 1326332) | "
                "file=embervale_caves.bin | mode=full | the cave view shows the trail only", std::string("build: the unavailable line: ") + line);
            std::vector<std::uint8_t> sameBuildOtherData = Encode(SyntheticRuns(), CL::kExpectedBuild, CL::kExpectedData + 1);
            CL::Reader r2;
            Check(r2.Open(sameBuildOtherData.data(), sameBuildOtherData.size()) && !CL::CheckBuild(r2.Head(), why), "build: the data version is checked too");
        }
    }

    // ------------------------------------------------------------------ 2. Fill

    void TestFill()
    {
        std::vector<std::uint8_t> file = Encode(SyntheticRuns());
        CL::Reader reader;
        Check(reader.Open(file.data(), file.size()), "fill: open");
        std::vector<std::uint8_t> plane(256u * 256u, 7);
        const auto at = [&](std::int32_t westX, std::int32_t northZ, std::int32_t x, std::int32_t z) {
            return static_cast<int>(plane[static_cast<std::size_t>(northZ - 1 - z) * 256 + static_cast<std::size_t>(x - westX)]);
        };

        // empty window: nothing there, the plane is cleared
        Check(!reader.Fill(5000, 5000, 256, 20.0f, 3.5f, plane.data()) && CountValue(plane, 0) == plane.size(), "fill: an empty window clears the plane, false");

        // the room at 20 m, without walls
        const std::int32_t wx = 0, nz = 256;
        Check(reader.Fill(wx, nz, 256, 20.0f, 3.5f, plane.data()), "fill: the room is in the window");
        Check(at(wx, nz, 100, 200) == 255 && at(wx, nz, 109, 205) == 255 && at(wx, nz, 110, 205) == 0 && at(wx, nz, 99, 200) == 0 &&
            at(wx, nz, 105, 206) == 0, "fill: room cells 255, outside 0 (texel = cell (westX + col, northZ - 1 - row))");
        Check(CountValue(plane, 255) == 60 + 8, "fill: 60 room cells plus the 8 ramp cells within 20 +- 3.5 m");
        Check(CountValue(plane, 96) == 0, "fill: no walls when wallValue is 0");

        // band selection: the upper floor at 30 m, the band edges inclusive
        reader.Fill(wx, nz, 256, 30.0f, 3.5f, plane.data());
        Check(CountValue(plane, 255) == 30 && at(wx, nz, 104, 203) == 255 && at(wx, nz, 105, 203) == 0, "fill: floorY 30 shows only the upper floor");
        reader.Fill(wx, nz, 256, 25.0f, 5.0f, plane.data());
        Check(at(wx, nz, 104, 203) == 255 && at(wx, nz, 105, 203) == 255, "fill: |h - floorY| == floorHalf is inside (20 and 30 with 25 +- 5)");
        reader.Fill(wx, nz, 256, 25.0f, 4.9f, plane.data());
        Check(at(wx, nz, 104, 203) == 0 && at(wx, nz, 105, 203) == 0, "fill: 25 +- 4.9 misses both floors");
        // the ramp: 20.0 .. 25.0 m in 0.5 m steps from x 130
        reader.Fill(wx, nz, 256, 24.0f, 1.0f, plane.data());
        Check(at(wx, nz, 135, 210) == 0 && at(wx, nz, 136, 210) == 255 && at(wx, nz, 140, 210) == 255 && CountValue(plane, 255) == 5,
            "fill: the ramp's deltas place each cell's height (23..25 m)");
        Check(!reader.Fill(wx, nz, 256, 100.0f, 3.5f, plane.data()), "fill: a band above every chunk is empty");
        Check(!reader.Fill(wx, nz, 256, std::nanf(""), 3.5f, plane.data()) && !reader.Fill(wx, nz, 256, 20.0f, -1.0f, plane.data()),
            "fill: NaN floorY or a negative half width");

        // walls: empty texels 8-adjacent to an edge floor
        reader.Fill(wx, nz, 256, 20.0f, 3.5f, plane.data(), 255, 96);
        Check(at(wx, nz, 99, 199) == 96 && at(wx, nz, 110, 206) == 96 && at(wx, nz, 105, 199) == 96 && at(wx, nz, 99, 203) == 96,
            "fill: the room's outline is wall (96)");
        Check(at(wx, nz, 104, 202) == 255 && at(wx, nz, 100, 200) == 255, "fill: edge and inner floors stay floor (255)");
        Check(at(wx, nz, 98, 203) == 0 && at(wx, nz, 129, 210) == 0, "fill: two texels out and next to a floor without edge flags: 0");
        Check(CountValue(plane, 96) == 12 * 8 - 60 && CountValue(plane, 254) == 0, "fill: 36 wall texels, no temporary marks left");
        reader.Fill(wx, nz, 256, 20.0f, 3.5f, plane.data(), 200, 199);
        Check(CountValue(plane, 199) == 0 && CountValue(plane, 200) == 0, "fill: wallValue >= floorValue - 1 is refused");

        // world edges: windows hanging over the border
        Check(reader.Fill(-100, 10300, 256, 7.0f, 0.5f, plane.data()) && at(-100, 10300, 0, 10239) == 255 && at(-100, 10300, 1, 10239) == 255 &&
            CountValue(plane, 255) == 2, "fill: north-west corner (window partly outside the world)");
        Check(reader.Fill(10100, 10300, 256, 6.0f, 0.5f, plane.data()) && at(10100, 10300, 10239, 10239) == 255 && CountValue(plane, 255) == 1,
            "fill: north-east corner");
        Check(reader.Fill(-200, 40, 256, 5.0f, 0.5f, plane.data()) && at(-200, 40, 0, 0) == 255 && CountValue(plane, 255) == 1, "fill: south-west corner");
        Check(!reader.Fill(-300, 10300, 256, 7.0f, 0.5f, plane.data()) && !reader.Fill(10240, 300, 256, 7.0f, 0.5f, plane.data()) &&
            !reader.Fill(0, 0, 256, 5.0f, 0.5f, plane.data()) && !reader.Fill(0, 10496, 256, 5.0f, 0.5f, plane.data()),
            "fill: windows completely outside the world are empty");
        Check(!reader.Fill(INT32_MIN, INT32_MIN, 256, 5.0f, 0.5f, plane.data()) && !reader.Fill(INT32_MAX, INT32_MAX, 256, 5.0f, 0.5f, plane.data()) &&
            !reader.Fill(INT32_MAX - 10, INT32_MIN + 10, 256, 5.0f, 0.5f, plane.data()), "fill: extreme window corners (no overflow)");
        Check(CountValue(plane, 0) == plane.size(), "fill: ... and leave the plane cleared");

        // cell entries
        std::uint16_t e[8] = {};
        Check(reader.CellEntries(100, 200, e, 8) == 2 && CL::EntryHeight(e[0]) == H(20.0f) && CL::EntryEdge(e[0]) &&
            CL::EntryHeight(e[1]) == H(30.0f) && !CL::EntryEdge(e[1]) && (e[0] & CL::kEntryFloor) != 0,
            "entries: two floors in one cell, sorted by height, edge flag on the edge floor");
        Check(reader.CellEntries(105, 202, e, 8) == 1 && !CL::EntryEdge(e[0]), "entries: an inner cell is no edge");
        Check(reader.CellEntries(100, 200, e, 1) == 2 && reader.CellEntries(100, 200, nullptr, 0) == 2, "entries: the count when max is too small");
        Check(reader.CellEntries(-1, 5, e, 8) == 0 && reader.CellEntries(10240, 5, e, 8) == 0 && reader.CellEntries(50, 50, e, 8) == 0,
            "entries: outside the world and empty cells");

        // the view's evidence for a place (Probe): the room at 20 m starts at 100/200
        const auto probe = [&](float x, float y, float z) {
            const MinimapCaveMap::PlanEvidence p = reader.Probe(x, y, z);
            return std::string(p.known ? "k" : "-") + (p.mapped ? "m" : "-") + (p.nearRock ? "n" : "-");
        };
        Check(probe(105.5f, 20.0f, 203.5f) == "kmn" && probe(105.5f, 21.5f, 203.5f) == "kmn" && probe(105.5f, 18.5f, 203.5f) == "kmn",
            "probe: on the floor (up to 1.5 m off): mapped");
        Check(probe(105.5f, 22.9f, 203.5f) == "k-n" && probe(105.5f, 23.6f, 203.5f) == "k--", "probe: up to 3 m above the floor is only near rock");
        Check(probe(100.5f, 20.0f, 200.5f) == "kmn" && probe(98.5f, 20.0f, 202.5f) == "k-n" && probe(97.5f, 20.0f, 202.5f) == "k-n" &&
            probe(96.5f, 20.0f, 202.5f) == "k--", "probe: the corner has 4 floor cells of 9; near rock ends 3 cells away");
        Check(probe(-1.0f, 20.0f, -50.0f) == "k--" && probe(1e9f, 20.0f, 0.0f) == "---" && probe(std::nanf(""), 20.0f, 0.0f) == "---",
            "probe: outside the world there is no rock, nonsense is not known");

        // inside strands: a 6 x 6 room at 20 m whose west half is inside
        {
            std::vector<Run> runs;
            for (int z = 200; z < 206; ++z)
            {
                runs.push_back(MakeRun(100, z, { H(20.0f), H(20.0f), H(20.0f) }, { true, false, false }));
                runs.back().inside = true;
                runs.push_back(MakeRun(103, z, { H(20.0f), H(20.0f), H(20.0f) }));
            }
            const std::vector<std::uint8_t> rooms = Encode(runs);
            CL::Reader r;
            Check(r.Open(rooms.data(), rooms.size()) && r.CellEntries(100, 202, e, 8) == 1 && e[0] == (H(20.0f) | CL::kEntryFloor | CL::kEntryEdge | CL::kEntryInside) &&
                r.CellEntries(103, 202, e, 8) == 1 && e[0] == (H(20.0f) | CL::kEntryFloor), "inside: the entries of both halves");
            const auto at20 = [&](float x, float y) { return r.Probe(x, y, 202.5f); };
            Check(at20(101.5f, 20.0f).inside && at20(103.5f, 20.0f).inside && !at20(104.5f, 20.0f).inside && at20(104.5f, 20.0f).mapped,
                "inside: Probe wants 3 inside cells of the 3x3, like mapped");
            Check(!at20(101.5f, 22.5f).inside && at20(101.5f, 22.5f).nearRock, "inside: never without mapped");
            std::vector<std::uint8_t> version1 = rooms;
            Put32(version1, 8, 1);
            FixCrc(version1);
            Check(!r.Open(version1.data(), version1.size()), "inside: a file of version 1 (without the marks) is refused");
        }

        CL::Reader closed;
        Check(!closed.Fill(0, 256, 256, 20.0f, 3.5f, plane.data()) && closed.Chunk(3, 6) == nullptr && closed.CellEntries(100, 200, e, 8) == 0,
            "fill: a closed reader is empty");
        Check(!reader.Fill(0, 256, 256, 20.0f, 3.5f, nullptr) && !reader.Fill(0, 256, 0, 20.0f, 3.5f, plane.data()), "fill: null plane, size 0");
    }

    // ------------------------------------------------------------------ 2b. the continuation (ramps leaving the band)

    void TestContinuation()
    {
        // band 20 +- 3.5 m = units 33..47; kContinueStep 4 (2 m)
        std::vector<Run> runs;
        {
            std::vector<std::uint32_t> up, down;
            for (int i = 0; i < 16; ++i)
            {
                up.push_back(H(20.0f) + static_cast<std::uint32_t>(i));     // 40 .. 55: in the band up to x 307
                down.push_back(H(20.0f) - static_cast<std::uint32_t>(i));   // 40 .. 25: in the band up to x 307
            }
            runs.push_back(MakeRun(300, 300, up, std::vector<bool>(16, true)));   // every cell an edge cell
            runs.push_back(MakeRun(300, 320, down));
        }
        // steps at the limits: in-band floor -> the next cell
        runs.push_back(MakeRun(300, 340, { 47, 47, 47, 47, 52 }));          // 5 units above hi: no continuation
        runs.push_back(MakeRun(300, 342, { 47, 47, 47, 47, 51 }));          // 4 units above hi: continuation
        runs.push_back(MakeRun(300, 344, { 42, 42, 42, 42, 48 }));          // in-band floor 5 below hi: none
        runs.push_back(MakeRun(300, 346, { 43, 43, 43, 43, 48 }));          // 4 below hi: continuation
        runs.push_back(MakeRun(300, 348, { 34, 34, 34, 34, 29 }));          // 4 below lo next to 1 above lo: continuation
        runs.push_back(MakeRun(300, 350, { 34, 34, 34, 34, 28 }));          // 5 below lo: none
        // diagonal: the in-band floor is the north-west neighbour
        runs.push_back(MakeRun(300, 361, { 47 }));
        runs.push_back(MakeRun(301, 360, { 49 }));
        // a cell with an in-band floor and a floor just above it stays floor
        runs.push_back(MakeRun(300, 370, { 47, 47 }));
        runs.push_back(MakeRun(301, 370, { 49 }));
        std::vector<std::uint8_t> file = Encode(runs);
        CL::Reader reader;
        Check(reader.Open(file.data(), file.size()), "continuation: open");
        const std::int32_t wx = 256, nz = 512;
        std::vector<std::uint8_t> plane(256u * 256u, 7), scratch(256u * 256u, 0xA5);
        const auto at = [&](std::int32_t x, std::int32_t z) {
            return static_cast<int>(plane[static_cast<std::size_t>(nz - 1 - z) * 256 + static_cast<std::size_t>(x - wx)]);
        };
        Check(reader.Fill(wx, nz, 256, 20.0f, 3.5f, plane.data(), 255, 96, 40, scratch.data()), "continuation: fill");
        Check(at(307, 300) == 255 && at(308, 300) == 40 && at(309, 300) == 0, "continuation: ramp up: the last in-band step 255, the next 40, then 0");
        Check(at(308, 299) == 96 && at(308, 301) == 96 && at(299, 300) == 96, "continuation: the ramp's sides and its lower end stay walls");
        Check(at(307, 320) == 255 && at(308, 320) == 40 && at(309, 320) == 0, "continuation: ramp down");
        Check(at(304, 340) == 0 && at(304, 342) == 40, "continuation: a floor 5 units above the band is none, 4 units is one");
        Check(at(304, 344) == 0 && at(304, 346) == 40, "continuation: the in-band floor must lie within 4 units of the band's end");
        Check(at(304, 348) == 40 && at(304, 350) == 0, "continuation: below the band the same (4 units yes, 5 no)");
        Check(at(301, 360) == 40, "continuation: an 8-neighbour (diagonal) counts");
        Check(at(301, 370) == 255 && at(302, 370) == 0, "continuation: a cell with floors in and just above the band stays floor");
        Check(CountValue(plane, 40) == 6 && CountValue(plane, 254) == 0, "continuation: 6 continuation texels, no temporary marks left");
        // the same without the continuation: the ramp's end is a wall (edge floor) or rock
        std::fill(plane.begin(), plane.end(), static_cast<std::uint8_t>(7));
        reader.Fill(wx, nz, 256, 20.0f, 3.5f, plane.data(), 255, 96);
        Check(at(308, 300) == 96 && at(308, 320) == 0 && CountValue(plane, 40) == 0, "continuation: off (continueValue 0): wall at the edge ramp, rock at the other");
        // continuation without walls
        reader.Fill(wx, nz, 256, 20.0f, 3.5f, plane.data(), 255, 0, 40, scratch.data());
        Check(at(308, 300) == 40 && at(308, 299) == 0 && CountValue(plane, 96) == 0 && CountValue(plane, 40) == 6, "continuation: without walls");
        // refused parameters: false and the plane all 0
        const auto refused = [&](std::uint8_t floorV, std::uint8_t wallV, std::uint8_t contV, std::uint8_t* sc) {
            std::fill(plane.begin(), plane.end(), static_cast<std::uint8_t>(7));
            return !reader.Fill(wx, nz, 256, 20.0f, 3.5f, plane.data(), floorV, wallV, contV, sc) && CountValue(plane, 0) == plane.size();
        };
        Check(refused(255, 96, 40, nullptr), "continuation: refused without scratch");
        Check(refused(255, 96, 96, scratch.data()), "continuation: refused when it equals the wall value");
        Check(refused(255, 96, 1, scratch.data()) && refused(255, 96, 254, scratch.data()) && refused(255, 1, 40, scratch.data()),
            "continuation: refused values 1 and floorValue - 1 (and wall 1)");
        Check(!refused(200, 3, 2, scratch.data()) && at(308, 300) == 2 && at(308, 299) == 3 && at(307, 300) == 200, "continuation: other values (200, 3, 2)");
    }

    // ------------------------------------------------------------------ 2c. Fill against a plain reference

    // Reader::Fill per cell from CellEntries, without row flags, strand rejects or SSE2: only the cells of
    // the window count (a neighbour outside the window is none).
    struct CellInfo
    {
        bool band = false, edgeOnly = false, zoneTop = false, zoneBottom = false, nearAbove = false, nearBelow = false;
    };

    bool ReferenceFill(const CL::Reader& r, std::int32_t westX, std::int32_t northZ, int size, float floorY, float floorHalf,
        std::uint8_t floorValue, std::uint8_t wallValue, std::uint8_t continueValue, std::vector<std::uint8_t>& out)
    {
        out.assign(static_cast<std::size_t>(size) * size, 0);
        std::int32_t lo = 0, hi = -1;
        if (!CL::BandUnits(floorY, floorHalf, lo, hi))
            return false;
        const std::int32_t step = static_cast<std::int32_t>(CL::kContinueStep);
        const int W = size + 2;
        std::vector<CellInfo> info(static_cast<std::size_t>(W) * W);
        std::vector<std::uint16_t> e(512);
        bool any = false;
        for (int row = 0; row < size; ++row)
            for (int col = 0; col < size; ++col)
            {
                CellInfo& ci = info[static_cast<std::size_t>(row + 1) * W + (col + 1)];
                const std::uint32_t n = r.CellEntries(westX + col, northZ - 1 - row, e.data(), 512);
                bool allEdge = true;
                for (std::uint32_t i = 0; i < n && i < 512; ++i)
                {
                    const std::int32_t h = static_cast<std::int32_t>(CL::EntryHeight(e[i]));
                    if (h >= lo && h <= hi)
                    {
                        ci.band = true;
                        allEdge = allEdge && CL::EntryEdge(e[i]);
                        ci.zoneTop = ci.zoneTop || hi - h <= step;
                        ci.zoneBottom = ci.zoneBottom || h - lo <= step;
                    }
                    else if (h > hi && h - hi <= step)
                        ci.nearAbove = true;
                    else if (h < lo && lo - h <= step)
                        ci.nearBelow = true;
                }
                ci.edgeOnly = ci.band && allEdge;
                any = any || ci.band;
            }
        if (!any)
            return false;
        for (int row = 0; row < size; ++row)
            for (int col = 0; col < size; ++col)
            {
                const CellInfo& ci = info[static_cast<std::size_t>(row + 1) * W + (col + 1)];
                std::uint8_t& o = out[static_cast<std::size_t>(row) * size + col];
                if (ci.band)
                {
                    o = floorValue;
                    continue;
                }
                bool top = false, bottom = false, edge = false;
                for (int dr = 0; dr < 3; ++dr)
                    for (int dc = 0; dc < 3; ++dc)
                    {
                        const CellInfo& nb = info[static_cast<std::size_t>(row + dr) * W + (col + dc)];
                        top = top || nb.zoneTop;
                        bottom = bottom || nb.zoneBottom;
                        edge = edge || nb.edgeOnly;
                    }
                if (continueValue != 0 && ((ci.nearAbove && top) || (ci.nearBelow && bottom)))
                    o = continueValue;
                else if (wallValue != 0 && edge)
                    o = wallValue;
            }
        return true;
    }

    // Random worlds (overlapping strands, ramps, steps, edge masks) and windows of every size class.
    void TestFillReference()
    {
        std::uint32_t seed = 777;
        const auto rnd = [&]() { seed = seed * 1664525u + 1013904223u; return seed >> 8; };
        int cases = 0, same = 0;
        for (int world = 0; world < 6; ++world)
        {
            std::vector<Run> runs;
            const int strands = 300 + static_cast<int>(rnd() % 900);
            for (int i = 0; i < strands; ++i)
            {
                const std::int32_t z = 64 + static_cast<std::int32_t>(rnd() % 128);
                const std::int32_t chunkX = 64 + 32 * static_cast<std::int32_t>(rnd() % 4);
                const std::uint32_t sx = rnd() % 32, len = 1 + rnd() % (32 - sx);
                std::vector<std::uint32_t> h;
                std::int32_t v = 20 + static_cast<std::int32_t>(rnd() % 50);
                for (std::uint32_t k = 0; k < len; ++k)
                {
                    if (k != 0)
                    {
                        const std::uint32_t kind = rnd() % 8;
                        const std::int32_t d = kind < 4 ? 0 : (kind < 6 ? static_cast<std::int32_t>(rnd() % 3) - 1 : static_cast<std::int32_t>(rnd() % 16) - 8);
                        v = (std::min)(90, (std::max)(5, v + d));
                    }
                    h.push_back(static_cast<std::uint32_t>(v));
                }
                std::vector<bool> edge;
                if (rnd() % 2 == 0)
                    for (std::uint32_t k = 0; k < len; ++k)
                        edge.push_back(rnd() % 3 == 0);
                runs.push_back(MakeRun(chunkX + static_cast<std::int32_t>(sx), z, h, edge));
            }
            std::vector<std::uint8_t> file = Encode(runs);
            CL::Reader reader;
            if (!reader.Open(file.data(), file.size()))
            {
                Check(false, "fill reference: a random world opens");
                continue;
            }
            const int sizes[] = { 256, 1, 2, 15, 16, 17, 31, 33, 100, 255 };
            for (int k = 0; k < 40; ++k)
            {
                const int size = sizes[k % 10];
                const std::int32_t westX = 40 + static_cast<std::int32_t>(rnd() % 160), northZ = 60 + static_cast<std::int32_t>(rnd() % 170);
                const float floorY = 5.0f + static_cast<float>(rnd() % 80) * 0.25f;
                const float halves[] = { 0.5f, 2.0f, 3.5f, 6.0f, 0.0f };
                const float half = halves[rnd() % 5];
                struct V { std::uint8_t f, w, c; } const values[] = { { 255, 0, 0 }, { 255, 96, 0 }, { 255, 96, 40 }, { 255, 0, 40 }, { 200, 3, 2 } };
                const V v = values[k % 5];
                std::vector<std::uint8_t> plane(static_cast<std::size_t>(size) * size, 0x5A), scratch(plane.size(), 0xA5), expected;
                const bool got = reader.Fill(westX, northZ, static_cast<std::uint32_t>(size), floorY, half, plane.data(), v.f, v.w, v.c,
                    v.c != 0 ? scratch.data() : nullptr);
                const bool want = ReferenceFill(reader, westX, northZ, size, floorY, half, v.f, v.w, v.c, expected);
                ++cases;
                if (got == want && plane == expected)
                    ++same;
                else
                    std::printf("fill reference: world %d case %d (size %d, %d/%d, y %.2f +- %.1f, values %d/%d/%d) differs\n", world, k, size, westX,
                        northZ, floorY, half, v.f, v.w, v.c);
            }
        }
        Check(same == cases, "fill: Reader::Fill equals the per-cell reference on " + std::to_string(cases) + " random windows of 6 random worlds");
    }

    // ------------------------------------------------------------------ 5b. the provider's kept plan

    void TestPlanCache()
    {
        std::vector<std::uint8_t> file = Encode(SyntheticRuns());
        CL::Reader ref;
        Check(ref.Open(file.data(), file.size()), "cache: reference open");
        CL::Provider p;
        std::string error;
        Check(p.AdoptForTest(file, error), "cache: adopt");
        CM::RasterWindow w;
        w.westX = 0; w.northZ = 256; w.size = 256; w.floorY = 20.0f; w.floorHalf = 3.5f;
        std::vector<std::uint8_t> plane(256u * 256u, 9), expected(256u * 256u), scratch(256u * 256u), dist(256u * 256u), rgba(256u * 256u * 4u, 0);
        const auto expect = [&](const CM::RasterWindow& win) {
            return ref.Fill(win.westX, win.northZ, win.size, win.floorY, win.floorHalf, expected.data(), CL::kFloorValue, CL::kWallValue,
                CL::kContinueValue, scratch.data());
        };
        const auto counts = [&](std::uint64_t fills, std::uint64_t hits) { return p.PlanFills() == fills && p.PlanHits() == hits; };
        Check(counts(0, 0), "cache: nothing kept before the first fill");
        expect(w);
        Check(p.Fill(w, plane.data()) && plane == expected && counts(1, 0), "cache: the first fill reads the file (floors, walls, continuation)");
        Check(plane[static_cast<std::size_t>(255 - 210) * 256 + 138] == CL::kContinueValue && plane[static_cast<std::size_t>(255 - 210) * 256 + 137] == 255,
            "cache: the synthetic ramp leaves the band at x 138 (continuation)");
        std::fill(plane.begin(), plane.end(), static_cast<std::uint8_t>(9));
        const std::size_t before = g_newCalls.load();
        const bool hit = p.Fill(w, plane.data());
        const bool noAllocation = g_newCalls.load() == before;     // before the check's message string is built
        Check(hit && plane == expected && counts(1, 1) && noAllocation, "cache: the same window again copies the kept plan (no file read, no allocation)");
        // the band in 0.5 m units is the key: 20.2 and 20.4 m are both 34..47
        w.floorY = 20.2f;
        expect(w);
        Check(p.Fill(w, plane.data()) && plane == expected && counts(2, 1), "cache: another band (33..47 -> 34..47) reads again");
        w.floorY = 20.4f;
        Check(p.Fill(w, plane.data()) && plane == expected && counts(2, 2), "cache: a floor height inside the same band units reuses the plan");
        w.westX = 1;
        expect(w);
        Check(p.Fill(w, plane.data()) && plane == expected && counts(3, 2), "cache: a moved window (west) reads again");
        w.northZ = 257;
        expect(w);
        Check(p.Fill(w, plane.data()) && plane == expected && counts(4, 2), "cache: a moved window (north) reads again");
        // near: the kept plan, masked with the trail
        p.SetMode(CL::Mode::Near);
        rgba[(static_cast<std::size_t>(256 - 202) * 256 + 99) * 4] = 255;       // walked: cell (100, 202) of the window west 1, north 257
        std::vector<std::uint8_t> nearExpected = expected;
        const bool nearAny = CL::MaskNear(rgba.data(), 256, CL::kNearRadius, nearExpected.data(), dist.data());
        Check(p.FillWithTrail(w, rgba.data(), plane.data()) == nearAny && nearAny && plane == nearExpected && counts(4, 3),
            "cache: near masks a copy of the kept plan (a mode change reads nothing)");
        p.SetMode(CL::Mode::Full);
        Check(p.FillWithTrail(w, rgba.data(), plane.data()) && plane == expected && counts(4, 4), "cache: back to full, the kept plan is unmasked");
        // a band without floors: kept as empty
        w.floorY = 100.0f;
        Check(!p.Fill(w, plane.data()) && CountValue(plane, 0) == plane.size() && counts(5, 4), "cache: an empty band is read once");
        Check(!p.Fill(w, plane.data()) && CountValue(plane, 0) == plane.size() && counts(5, 5), "cache: ... and kept as empty");
        // larger than the raster: Reader::Fill directly (walls, no continuation), the kept plan untouched
        CM::RasterWindow big = w;
        big.size = 300; big.floorY = 20.0f; big.westX = 0; big.northZ = 300;
        std::vector<std::uint8_t> bigPlane(300u * 300u, 9), bigExpected(300u * 300u);
        ref.Fill(big.westX, big.northZ, 300, 20.0f, 3.5f, bigExpected.data(), CL::kFloorValue, CL::kWallValue);
        Check(p.Fill(big, bigPlane.data()) && bigPlane == bigExpected && CountValue(bigPlane, CL::kContinueValue) == 0 && counts(5, 5),
            "cache: a window larger than the raster is filled directly (no continuation without the scratch)");
        Check(!p.Fill(w, plane.data()) && counts(5, 6), "cache: ... and the kept plan stays");
        p.SetMode(CL::Mode::Off);
        Check(!p.Fill(w, plane.data()) && counts(5, 6), "cache: off reads and copies nothing");
        p.SetMode(CL::Mode::Full);
        // shutdown drops the plan; a new file never sees the old plan
        Check(p.Shutdown(1000) && !p.Fill(w, plane.data()), "cache: shutdown");
        std::vector<Run> other = SyntheticRuns();
        other.erase(other.begin(), other.begin() + 6);                             // without the room at 20 m
        std::vector<std::uint8_t> otherFile = Encode(other);
        CL::Reader otherRef;
        otherRef.Open(otherFile.data(), otherFile.size());
        Check(p.AdoptForTest(otherFile, error), "cache: adopt another file after shutdown");
        w.westX = 0; w.northZ = 256; w.floorY = 20.0f;
        otherRef.Fill(0, 256, 256, 20.0f, 3.5f, expected.data(), CL::kFloorValue, CL::kWallValue, CL::kContinueValue, scratch.data());
        Check(p.Fill(w, plane.data()) && plane == expected && plane[static_cast<std::size_t>(255 - 202) * 256 + 105] == 0 && counts(6, 6),
            "cache: the same window after a new file reads the new file");
        Check(p.Shutdown(1000), "cache: shutdown again");
    }

    // ------------------------------------------------------------------ 3. near mask

    void TestNear()
    {
        const std::uint32_t S = 256;
        std::vector<std::uint8_t> rgba(S * S * 4, 0), plane(S * S, 255), dist(S * S, 0);
        const auto setTrail = [&](int col, int row, std::uint8_t r) { rgba[(static_cast<std::size_t>(row) * S + col) * 4] = r; };
        Check(!CL::MaskNear(rgba.data(), S, 24.0f, plane.data(), dist.data()) && CountValue(plane, 0) == plane.size(), "near: no trail -> nothing is near");

        std::fill(plane.begin(), plane.end(), static_cast<std::uint8_t>(255));
        setTrail(128, 128, 255);
        setTrail(10, 10, 217);                              // a dilated texel is no trail cell
        Check(CL::MaskNear(rgba.data(), S, 24.0f, plane.data(), dist.data()), "near: one trail cell keeps something");
        const auto p = [&](int col, int row) { return static_cast<int>(plane[static_cast<std::size_t>(row) * S + col]); };
        Check(p(128, 128) == 255 && p(128 + 24, 128) == 255 && p(128 + 25, 128) == 0 && p(128, 128 - 24) == 255 && p(128, 128 - 25) == 0,
            "near: straight 24 m kept, 25 m dropped");
        Check(p(128 + 16, 128 + 16) == 255 && p(128 + 18, 128 + 18) == 0, "near: diagonal (22.6 m kept, 25.5 m dropped)");
        Check(p(10, 10) == 0, "near: R = 217 is no seed");
        // Chamfer 5-7 (straight 5, diagonal 7, per 1/5 m) is exact along the axes, 1 % short on the
        // diagonals and up to 7.7 % long in between: everything within 22.2 m is kept, nothing past 24.3 m.
        std::size_t kept = CountValue(plane, 255), expected = 0;
        bool insideKept = true, outsideDropped = true;
        for (int row = 0; row < 256; ++row)
            for (int col = 0; col < 256; ++col)
            {
                const int dx = std::abs(col - 128), dy = std::abs(row - 128);
                const int chamfer = 5 * (std::max)(dx, dy) + 2 * (std::min)(dx, dy);
                expected += chamfer <= 120 ? 1 : 0;
                const double d = std::sqrt(static_cast<double>(dx * dx + dy * dy));
                if (d <= 22.2 && p(col, row) != 255)
                    insideKept = false;
                if (d > 24.3 && p(col, row) != 0)
                    outsideDropped = false;
            }
        const double area = 3.14159265 * 24.0 * 24.0;
        std::printf("near: %zu texels kept around one cell (chamfer octagon %zu, disc of 24 m %.0f)\n", kept, expected, area);
        Check(kept == expected, "near: the kept area is the chamfer 5-7 octagon of 24 m");
        Check(insideKept && outsideDropped, "near: everything within 22.2 m kept, nothing farther than 24.3 m");

        // texels that were 0 stay 0, the plan's own values are kept
        std::fill(plane.begin(), plane.end(), static_cast<std::uint8_t>(0));
        plane[128 * S + 130] = 96;
        plane[128 * S + 200] = 255;
        Check(CL::MaskNear(rgba.data(), S, 24.0f, plane.data(), dist.data()) && p(130, 128) == 96 && p(200, 128) == 0 && CountValue(plane, 0) == plane.size() - 1,
            "near: wall values survive, far floors are cut, zeros stay zero");
        plane[128 * S + 130] = 0;
        Check(!CL::MaskNear(rgba.data(), S, 24.0f, plane.data(), dist.data()), "near: false when the plan near the trail is empty");
        Check(!CL::MaskNear(nullptr, S, 24.0f, plane.data(), dist.data()) && !CL::MaskNear(rgba.data(), S, -1.0f, plane.data(), dist.data()),
            "near: null trail, negative radius");
    }

    // The plain raster-order chamfer 5-7 over the whole plane: the reference for MaskNear (which
    // works in a bounding box with row steps and SSE2).
    bool ReferenceNear(const std::uint8_t* rgba, int S, int limit, std::uint8_t* plane)
    {
        std::vector<int> d(static_cast<std::size_t>(S) * S);
        for (int i = 0; i < S * S; ++i)
            d[i] = rgba[static_cast<std::size_t>(i) * 4] == 255 ? 0 : 255;
        const auto at = [&](int x, int y) -> int& { return d[static_cast<std::size_t>(y) * S + x]; };
        for (int y = 0; y < S; ++y)
            for (int x = 0; x < S; ++x)
            {
                int v = at(x, y);
                if (x > 0) v = (std::min)(v, at(x - 1, y) + 5);
                if (y > 0) v = (std::min)(v, at(x, y - 1) + 5);
                if (x > 0 && y > 0) v = (std::min)(v, at(x - 1, y - 1) + 7);
                if (x + 1 < S && y > 0) v = (std::min)(v, at(x + 1, y - 1) + 7);
                at(x, y) = (std::min)(v, 255);
            }
        bool any = false;
        for (int y = S - 1; y >= 0; --y)
            for (int x = S - 1; x >= 0; --x)
            {
                int v = at(x, y);
                if (x + 1 < S) v = (std::min)(v, at(x + 1, y) + 5);
                if (y + 1 < S) v = (std::min)(v, at(x, y + 1) + 5);
                if (x + 1 < S && y + 1 < S) v = (std::min)(v, at(x + 1, y + 1) + 7);
                if (x > 0 && y + 1 < S) v = (std::min)(v, at(x - 1, y + 1) + 7);
                at(x, y) = (std::min)(v, 255);
                std::uint8_t& o = plane[static_cast<std::size_t>(y) * S + x];
                if (v > limit)
                    o = 0;
                any = any || o != 0;
            }
        return any;
    }

    void TestNearReference()
    {
        std::uint32_t seed = 12345;
        const auto rnd = [&]() { seed = seed * 1664525u + 1013904223u; return seed >> 8; };
        const int sizes[] = { 256, 1, 2, 15, 16, 17, 33, 100, 255 };
        int cases = 0, same = 0;
        for (int S : sizes)
            for (int k = 0; k < 12; ++k)
            {
                std::vector<std::uint8_t> rgba(static_cast<std::size_t>(S) * S * 4, 0), plane(static_cast<std::size_t>(S) * S), dist(plane.size(), 0x5A);
                const int seeds = k == 0 ? 0 : static_cast<int>(rnd() % (k < 6 ? 4u : 60u)) + 1;
                for (int i = 0; i < seeds; ++i)
                    rgba[static_cast<std::size_t>(rnd() % static_cast<std::uint32_t>(S * S)) * 4] = 255;
                for (std::size_t i = 0; i < rgba.size(); i += 4)
                    if (rgba[i] != 255 && rnd() % 7 == 0)
                        rgba[i] = static_cast<std::uint8_t>(rnd() % 255);   // other values are no seeds
                for (std::uint8_t& v : plane)
                    v = rnd() % 3 == 0 ? 0 : (rnd() % 2 == 0 ? 255 : 96);
                std::vector<std::uint8_t> expected = plane;
                const float radius = k % 3 == 0 ? 24.0f : (k % 3 == 1 ? 3.0f : 50.0f);
                const float scaled = radius * 5.0f + 0.5f;
                const int limit = scaled >= 254.0f ? 254 : static_cast<int>(scaled);
                const bool refAny = ReferenceNear(rgba.data(), S, limit, expected.data());
                const bool any = CL::MaskNear(rgba.data(), static_cast<std::uint32_t>(S), radius, plane.data(), dist.data());
                ++cases;
                if (any == refAny && plane == expected)
                    ++same;
                else
                    std::printf("near reference: size %d, case %d, radius %.0f differs\n", S, k, radius);
            }
        Check(same == cases, "near: MaskNear equals the plain two-pass chamfer on " + std::to_string(cases) + " random planes (sizes 1..256)");
    }

    // ------------------------------------------------------------------ 4. config and lines

    void TestConfigAndLines()
    {
        bool valid = false;
        Check(CL::ParseMode("full", &valid) == CL::Mode::Full && valid, "mode: full");
        Check(CL::ParseMode(" Near ", &valid) == CL::Mode::Near && valid, "mode: near (case, spaces)");
        Check(CL::ParseMode("\"OFF\"", &valid) == CL::Mode::Off && valid, "mode: off (quotes)");
        Check(CL::ParseMode("on", &valid) == CL::Mode::Full && valid && CL::ParseMode("false", &valid) == CL::Mode::Off && valid &&
            CL::ParseMode("none", &valid) == CL::Mode::Off && valid, "mode: on / false / none");
        Check(CL::ParseMode("nearby", &valid) == CL::Mode::Full && !valid && CL::ParseMode("", &valid) == CL::Mode::Full && !valid,
            "mode: unknown -> full, invalid");
        Check(std::string(CL::ModeName(CL::Mode::Off)) == "off" && std::string(CL::ModeName(CL::Mode::Near)) == "near" &&
            std::string(CL::ModeName(CL::Mode::Full)) == "full", "mode: names");

        CL::LoadResult missing;
        CL::LoadFile({ "C:\\nonexistent-cave-layout-folder\\embervale_caves.bin", "C:\\nonexistent-cave-layout-folder\\sub\\embervale_caves.bin" }, missing);
        char line[CM::kLineSize];
        CL::FormatLoadLine(line, sizeof(line), missing, CL::Mode::Near);
        Check(missing.kind == CL::LoadResult::Kind::Missing && std::string(line) ==
            "[Minimap] cave layout unavailable | reason=missing (embervale_caves.bin) | mode=near | the cave view shows the trail only",
            std::string("line: missing: ") + line);
        CL::LoadResult invalid;
        invalid.file = CL::kFileName;
        CL::ValidateBytes(std::vector<std::uint8_t>(100, 1), invalid);
        CL::FormatLoadLine(line, sizeof(line), invalid, CL::Mode::Full);
        Check(invalid.kind == CL::LoadResult::Kind::Invalid && std::string(line) ==
            "[Minimap] cave layout unavailable | reason=invalid (bad magic) | file=embervale_caves.bin | mode=full | the cave view shows the trail only",
            std::string("line: invalid: ") + line);
        char tiny[16];
        Check(CL::FormatLoadLine(tiny, sizeof(tiny), invalid, CL::Mode::Full) < sizeof(tiny) && std::strlen(tiny) == sizeof(tiny) - 1,
            "line: truncated to the buffer");
    }

    // ------------------------------------------------------------------ 5. provider

    void TestProvider()
    {
        CM::RasterWindow w;
        w.westX = 0; w.northZ = 256; w.size = 256; w.floorY = 20.0f; w.floorHalf = 3.5f;
        std::vector<std::uint8_t> plane(256u * 256u, 9), rgba(256u * 256u * 4u, 0);
        {
            CL::Provider p;
            Check(std::string(p.Name()) == "cave layout" && std::string(p.Status()) == "full (not loaded)" && p.GetState() == CL::Provider::State::Idle,
                "provider: idle, full (not loaded)");
            Check(!p.Fill(w, plane.data()) && !p.Changed(), "provider: nothing before a load");
            std::string error;
            Check(!p.AdoptForTest(Encode(SyntheticRuns(), 1, 2), error) && error.find("wrong build") == 0 && p.GetState() == CL::Provider::State::Failed &&
                std::string(p.Status()) == "unavailable", "provider: a wrong build -> unavailable");
            char line[CM::kLineSize];
            Check(p.TakeLine(line, sizeof(line)) && std::string(line).find("reason=wrong build (file 1 data 2") != std::string::npos && !p.TakeLine(line, sizeof(line)),
                "provider: the unavailable line once");
            Check(!p.Fill(w, plane.data()), "provider: unavailable fills nothing");
        }
        CL::Provider p;
        std::string error;
        Check(p.AdoptForTest(Encode(SyntheticRuns()), error) && p.GetState() == CL::Provider::State::Ready && std::string(p.Status()) == "full",
            "provider: a valid file -> ready, full");
        char line[CM::kLineSize];
        Check(p.TakeLine(line, sizeof(line)) && std::string(line).find("[Minimap] cave layout ready | mode=full | file=embervale_caves.bin (") == 0 &&
            std::string(line).find("5 chunks, 105 floor cells) | build=27410447 data=1326332 | load=") != std::string::npos, std::string("provider: ready line: ") + line);
        Check(p.Changed() && !p.Changed(), "provider: Changed once after the load");
        Check(p.Fill(w, plane.data()) && plane[static_cast<std::size_t>(255 - 200) * 256 + 100] == 255 && CountValue(plane, 96) == 36,
            "provider: full fills floors (255) and walls (96)");
        Check(!p.AdoptForTest(Encode(SyntheticRuns()), error) && error == "already loaded", "provider: a second adopt is refused");

        p.SetMode(CL::Mode::Near);
        Check(p.Changed() && std::string(p.Status()) == "near", "provider: a mode change is reported, status near");
        Check(!p.Fill(w, plane.data()), "provider: near without the trail shows nothing (Rasterize clears B)");
        Check(!p.FillWithTrail(w, rgba.data(), plane.data()), "provider: near with an empty trail shows nothing");
        rgba[(static_cast<std::size_t>(255 - 202) * 256 + 100) * 4] = 255;    // walked: cell (100, 202)
        Check(p.FillWithTrail(w, rgba.data(), plane.data()) && plane[static_cast<std::size_t>(255 - 200) * 256 + 109] == 255 &&
            plane[static_cast<std::size_t>(255 - 210) * 256 + 136] == 0, "provider: near keeps the room, drops the ramp 30 m away");
        p.SetMode(CL::Mode::Near);
        Check(!p.Changed(), "provider: the same mode again is no change");
        p.SetMode(CL::Mode::Off);
        Check(p.Changed() && std::string(p.Status()) == "off" && !p.FillWithTrail(w, rgba.data(), plane.data()), "provider: off fills nothing");
        p.SetMode(CL::Mode::Full);
        Check(p.FillWithTrail(w, rgba.data(), plane.data()) && plane[static_cast<std::size_t>(255 - 210) * 256 + 136] == 255, "provider: full ignores the trail");
        Check(p.Shutdown(1000) && p.GetState() == CL::Provider::State::Idle && !p.Fill(w, plane.data()), "provider: shutdown frees the file");

        // off: StartLoad starts nothing
        CL::Provider off;
        off.SetMode(CL::Mode::Off);
        Check(!off.StartLoad({ "C:\\nonexistent-cave-layout-folder\\embervale_caves.bin" }) && off.GetState() == CL::Provider::State::Idle,
            "provider: off loads nothing");
        // a background load of a missing file
        CL::Provider bg;
        Check(bg.StartLoad({ "C:\\nonexistent-cave-layout-folder\\embervale_caves.bin" }), "provider: StartLoad starts the loader");
        Check(!bg.StartLoad({ "C:\\nonexistent-cave-layout-folder\\embervale_caves.bin" }), "provider: a second StartLoad starts nothing");
        for (int i = 0; i < 500 && bg.GetState() == CL::Provider::State::Loading; ++i)
            Sleep(10);
        Check(bg.GetState() == CL::Provider::State::Failed && bg.TakeLine(line, sizeof(line)) &&
            std::string(line) == "[Minimap] cave layout unavailable | reason=missing (embervale_caves.bin) | mode=full | the cave view shows the trail only",
            std::string("provider: background load of a missing file: ") + line);
        Check(bg.Shutdown(5000), "provider: shutdown after the loader ended");
    }

    // ------------------------------------------------------------------ 6. the shipped file

    struct Spot
    {
        const char* name;
        std::int32_t x, z;
        float y;
    };
    const Spot kSpots[] = {
        { "Nomad hall", 1700, 9934, 412.5f },
        { "Nomad hall (cross)", 1500, 9934, 379.5f },
        { "scavenger cave", 5900, 1495, 760.5f },
        { "temple", 5449, 2421, 920.5f },
        { "cellar in a slope", 8895, 1838, 741.0f },
        { "cellar in a slope, upper room", 8900, 1840, 747.0f },
        { "cave below the cellar, reached by a drop", 8874, 1849, 704.5f },
    };

    // The densest windows of the file (named by the window's west / north edge, not its centre): the
    // review's worst Fill (5744/3600 at 753.5 m), the Hollow Halls window around 896/9916 at 151.5 m and
    // the two worst of a scan of the 200 densest windows at every floor height (2 m steps).
    struct Window
    {
        const char* name;
        std::int32_t westX, northZ;
        float y;
    };
    const Window kWorst[] = {
        { "review 5744/3600", 5744, 3600, 753.5f },
        { "Hollow Halls 896/9916", 896 - 128, 9916 + 128, 151.5f },
        { "scan 5872/3600", 5872, 3600, 756.0f },
        { "scan halls 784/10064", 784, 10064, 149.0f },
    };

    double Median(std::vector<double> t)
    {
        std::sort(t.begin(), t.end());
        return t[t.size() / 2];
    }

    void TestBestTime()
    {
        const auto run = [](std::vector<double> times, int& used) {
            used = 0;
            return BestTime(0.5, [&] { return times[static_cast<std::size_t>(used++)]; }, std::chrono::milliseconds(0));
        };
        int used = 0;
        Check(run({ 0.4 }, used) == 0.4 && used == 1, "timing: a time below the limit is measured once");
        Check(run({ 1.1, 0.8, 0.45 }, used) == 0.45 && used == 3, "timing: a busy PC does not fail the check");
        Check(run({ 0.9, 0.7, 0.6, 0.51, 0.5, 0.8, 0.7, 0.6 }, used) == 0.5 && used == kTimingTries, "timing: code that is too slow stays over the limit");
    }

    double Ms(std::chrono::steady_clock::time_point a, std::chrono::steady_clock::time_point b)
    {
        return std::chrono::duration<double, std::milli>(b - a).count();
    }

    void TestShippedFile(const std::string& root)
    {
        CL::LoadResult result;
        CL::LoadFile({ root + "\\assets\\" + CL::kFileName }, result);
        char line[CM::kLineSize];
        CL::FormatLoadLine(line, sizeof(line), result, CL::Mode::Full);
        std::printf("%s\n", line);
        Check(result.kind == CL::LoadResult::Kind::Ok, "shipped: assets\\embervale_caves.bin loads and validates (crc, strands, build)");
        if (result.kind != CL::LoadResult::Kind::Ok)
            return;
        const CL::Header& h = result.header;
        Check(h.gameBuild == CL::kExpectedBuild && h.dataVersion == CL::kExpectedData && h.chunkCount == 39129 && h.strandCount == 1572830 &&
            h.floorCount == 10905845 && h.fileSize == result.bytes.size() && h.fileSize == 16610432,
            "shipped: build 27410447, data 1326332, 39129 chunks, 1572830 strands, 10905845 floor cells, 16610432 bytes");
        Check(result.bytes.size() < 20u * 1024u * 1024u, "shipped: the file is under 20 MB");

        CL::Reader reader;
        Check(reader.Open(result.bytes.data(), result.bytes.size()), "shipped: reader open");
        std::uint16_t e[64] = {};
        for (const Spot& s : kSpots)
        {
            const std::uint32_t n = reader.CellEntries(s.x, s.z, e, 64);
            bool found = false;
            for (std::uint32_t i = 0; i < n && i < 64; ++i)
                found = found || CL::EntryHeight(e[i]) == H(s.y);
            Check(found, std::string("shipped: a floor at ") + s.name);
        }

        // Probe equals its definition cell by cell (CellEntries) at 4000 places around the spots, and is
        // cheap enough for every sample.
        {
            std::uint32_t seed = 99;
            const auto rnd = [&](std::uint32_t n) { seed = seed * 1664525u + 1013904223u; return (seed >> 8) % n; };
            int same = 0, mapped = 0, nearRock = 0;
            double ms = 0;
            constexpr int kPlaces = 4000;
            for (int i = 0; i < kPlaces; ++i)
            {
                const Spot& s = kSpots[i % std::size(kSpots)];
                const std::int32_t x = s.x - 60 + static_cast<std::int32_t>(rnd(120)), z = s.z - 60 + static_cast<std::int32_t>(rnd(120));
                const float y = s.y - 8.0f + 0.25f * static_cast<float>(rnd(64));
                int stands = 0, enclosed = 0;
                bool rock = false;
                for (std::int32_t dz = -3; dz <= 3; ++dz)
                    for (std::int32_t dx = -3; dx <= 3; ++dx)
                    {
                        const std::uint32_t n = reader.CellEntries(x + dx, z + dz, e, 64);
                        bool here = false, in = false;
                        for (std::uint32_t k = 0; k < n; ++k)
                        {
                            const float dy = std::fabs(static_cast<float>(CL::EntryHeight(e[k])) * 0.5f - y);
                            here = here || dy <= 1.5f;
                            in = in || (dy <= 1.5f && (e[k] & CL::kEntryInside) != 0);
                            rock = rock || (dy <= 3.0f && dx * dx + dz * dz <= 9);
                        }
                        stands += here && std::abs(dx) <= 1 && std::abs(dz) <= 1 ? 1 : 0;
                        enclosed += in && std::abs(dx) <= 1 && std::abs(dz) <= 1 ? 1 : 0;
                    }
                const auto t0 = std::chrono::steady_clock::now();
                const MinimapCaveMap::PlanEvidence p = reader.Probe(static_cast<float>(x) + 0.5f, y, static_cast<float>(z) + 0.5f);
                ms += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
                same += p.known && p.mapped == (stands >= 3) && p.inside == (enclosed >= 3) && p.nearRock == rock ? 1 : 0;
                mapped += p.mapped ? 1 : 0;
                nearRock += p.nearRock ? 1 : 0;
            }
            std::printf("shipped: %d places probed: %d mapped, %d near rock, %.4f ms each\n", kPlaces, mapped, nearRock, ms / kPlaces);
            Check(same == kPlaces && mapped > 0 && nearRock > mapped, "shipped: Probe equals its definition at every place");
        }

        // What the view needs at places the player was at (logged): the terrain there is no help.
        Check(reader.Probe(8895.3f, 741.1f, 1838.7f).inside && reader.Probe(8900.7f, 747.0f, 1840.4f).inside && reader.Probe(8900.9f, 743.9f, 1831.9f).inside,
            "shipped: the cellar in a slope is inside on both floors and on the stairs");
        Check(reader.Probe(8871.0f, 708.2f, 1848.9f).inside && reader.Probe(8922.3f, 692.8f, 1814.3f).inside, "shipped: the cave below it is mapped");
        Check(!reader.Probe(3309.8f, 815.2f, 2432.0f).inside && !reader.Probe(3305.1f, 809.5f, 2438.7f).inside && !reader.Probe(3303.9f, 809.5f, 2439.7f).inside,
            "shipped: a house on flat land is not inside");
        bool wholeFloor = true;
        for (float x = 8387.5f; x < 8416.0f; x += 1.0f)
            wholeFloor = wholeFloor && reader.Probe(x, 982.0f, 2460.5f).mapped;
        Check(wholeFloor && reader.Probe(8416.5f, 982.0f, 2460.5f).inside, "shipped: the ground floor of a tower is mapped from wall to wall");
        Check(!reader.Probe(3704.5f, 631.0f, 7209.5f).inside && !reader.Probe(5391.5f, 1073.0f, 2352.5f).inside && !reader.Probe(4555.5f, 846.0f, 4508.5f).inside,
            "shipped: a rock arch, a bridge and a colonnade with a high roof are not inside");
        const auto floorAt = [&](std::int32_t x, float y, std::int32_t z) {
            const std::uint32_t k = reader.CellEntries(x, z, e, 64);
            return std::any_of(e, e + (std::min)(k, 64u), [&](std::uint16_t v) { return CL::EntryHeight(v) == H(y); });
        };
        Check(floorAt(510, 521.0f, 9960) && floorAt(323, 166.0f, 9858), "shipped: the narrow rooms of the Hollow Halls are there");

        // Floors per cell: no cap of 6 any more (cavegen kept the lowest 6 of a cell and cut holes into
        // the upper levels of the Hollow Halls).
        {
            const int n = static_cast<int>(reader.Head().chunksPerAxis);
            std::uint32_t maxPerCell = 0;
            std::size_t over6 = 0;
            std::vector<std::uint8_t> count(32 * 32);
            for (int cz = 0; cz < n; ++cz)
                for (int cx = 0; cx < n; ++cx)
                {
                    const std::uint8_t* c = reader.Chunk(cx, cz);
                    if (c == nullptr)
                        continue;
                    std::fill(count.begin(), count.end(), static_cast<std::uint8_t>(0));
                    for (std::uint32_t row = 0; row < 32; ++row)
                        CL::Reader::ForRow(c, row, [&](std::uint32_t x, std::uint32_t, bool, bool) { ++count[row * 32 + x]; });
                    for (const std::uint8_t k : count)
                    {
                        maxPerCell = (std::max)(maxPerCell, static_cast<std::uint32_t>(k));
                        over6 += k > 6 ? 1 : 0;
                    }
                }
            const std::uint32_t k = reader.CellEntries(1508, 9782, e, 64);
            bool upper = false;
            for (std::uint32_t i = 0; i < k && i < 64; ++i)
                upper = upper || CL::EntryHeight(e[i]) == H(410.0f);
            std::printf("shipped: up to %u floors per cell, %zu cells with more than 6; cell 1508/9782: %u floors\n", maxPerCell, over6, k);
            Check(maxPerCell > 6 && maxPerCell <= 64 && over6 > 0, "shipped: cells with more than 6 floors are kept (cap 64)");
            Check(k > 6 && upper, "shipped: the Nomad hall cell 1508/9782 keeps its 7th floor at 410.0 m (dropped by the old cap of 6)");
        }

        // Reader::Fill equals the per-cell reference on the worst and on random windows of the file.
        {
            std::uint32_t seed = 4242;
            const auto rnd = [&]() { seed = seed * 1664525u + 1013904223u; return seed >> 8; };
            std::vector<Window> windows(std::begin(kWorst), std::end(kWorst));
            windows.push_back({ "Nomad ramp", 1540 - 128, 9934 + 128, 380.5f });
            for (const Spot& s : kSpots)
                windows.push_back({ s.name, s.x - 128, s.z + 128, s.y });
            for (int i = 0; i < 6; ++i)
            {
                const Spot& s = kSpots[rnd() % 4];
                windows.push_back({ "random near a spot", s.x - 256 + static_cast<std::int32_t>(rnd() % 256), s.z + static_cast<std::int32_t>(rnd() % 256),
                    s.y - 20.0f + static_cast<float>(rnd() % 80) * 0.5f });
            }
            std::vector<std::uint8_t> plane(256u * 256u), scratch(256u * 256u), expected;
            int same = 0;
            for (const Window& w : windows)
            {
                const bool got = reader.Fill(w.westX, w.northZ, 256, w.y, 3.5f, plane.data(), CL::kFloorValue, CL::kWallValue, CL::kContinueValue, scratch.data());
                const bool want = ReferenceFill(reader, w.westX, w.northZ, 256, w.y, 3.5f, CL::kFloorValue, CL::kWallValue, CL::kContinueValue, expected);
                if (got == want && plane == expected)
                    ++same;
                else
                    std::printf("shipped reference: %s %d/%d y %.1f differs\n", w.name, w.westX, w.northZ, w.y);
            }
            Check(same == static_cast<int>(windows.size()), "shipped: Reader::Fill equals the per-cell reference on " + std::to_string(windows.size()) +
                " windows (the worst, the spots, random ones)");
        }

        // Fill and FillWithTrail at the spots: no allocation, full and near (the kept plan after the first call)
        CL::Provider provider;
        std::string error;
        Check(provider.AdoptForTest(result.bytes, error), "shipped: the provider adopts the file");
        std::vector<std::uint8_t> plane(256u * 256u), rgba(256u * 256u * 4u, 0), scratch(256u * 256u);
        for (const Spot& s : kSpots)
        {
            CM::RasterWindow w;
            w.westX = s.x - 128; w.northZ = s.z + 128; w.size = 256; w.floorY = s.y; w.floorHalf = 3.5f;
            std::fill(rgba.begin(), rgba.end(), static_cast<std::uint8_t>(0));
            rgba[(static_cast<std::size_t>(127) * 256 + 128) * 4] = 255;  // the spot is walked
            for (int mode = 0; mode < 2; ++mode)
            {
                provider.SetMode(mode == 0 ? CL::Mode::Full : CL::Mode::Near);
                std::size_t allocations = 0;
                bool any = false;
                for (int i = 0; i < 5; ++i)
                {
                    const std::size_t before = g_newCalls.load();
                    any = provider.FillWithTrail(w, rgba.data(), plane.data());
                    allocations += g_newCalls.load() - before;
                }
                const std::size_t before = g_newCalls.load();
                provider.Fill(w, plane.data());
                allocations += g_newCalls.load() - before;
                Check(any, std::string("shipped: the plan has floor texels at ") + s.name + (mode == 0 ? " (full)" : " (near)"));
                Check(allocations == 0, std::string("shipped: Fill / FillWithTrail allocate nothing at ") + s.name);
            }
            // the walked cell itself is floor in the plan
            provider.SetMode(CL::Mode::Full);
            provider.Fill(w, plane.data());
            Check(plane[static_cast<std::size_t>(127) * 256 + 128] == 255, std::string("shipped: the spot's own cell is floor at ") + s.name);
        }
        Check(provider.Shutdown(1000), "shipped: shutdown");

        // ---- timing (the tests run at idle priority: a single run can be preempted, the checks use medians)
        // (a) Reader::Fill as the provider calls it when the window moved (floors, walls, continuation):
        //     a scan of the 100 densest windows (9 x 9 chunks by floor cells) at every floor height in 2 m
        //     steps, one run each. A preempted run makes even an empty window look slow, so the 50
        //     slowest single runs are timed again (median of 21 runs) and the 3 slowest of those medians
        //     join the named worst windows, all timed with 21 runs (median).
        const int n = static_cast<int>(reader.Head().chunksPerAxis);
        std::vector<std::uint32_t> cells(static_cast<std::size_t>(n) * n, 0);
        for (int cz = 0; cz < n; ++cz)
            for (int cx = 0; cx < n; ++cx)
                if (const std::uint8_t* c = reader.Chunk(cx, cz))
                {
                    std::uint32_t k = 0;
                    for (std::uint32_t row = 0; row < 32; ++row)
                        CL::Reader::ForRow(c, row, [&](std::uint32_t, std::uint32_t, bool, bool) { ++k; });
                    cells[static_cast<std::size_t>(cz) * n + cx] = k;
                }
        struct Dense { std::uint64_t sum; int cx, cz; };
        std::vector<Dense> dense;
        for (int cz = 0; cz + 8 < n; ++cz)
            for (int cx = 0; cx + 8 < n; ++cx)
            {
                std::uint64_t s = 0;
                for (int dz = 0; dz < 9; ++dz)
                    for (int dx = 0; dx < 9; ++dx)
                        s += cells[static_cast<std::size_t>(cz + dz) * n + cx + dx];
                if (s != 0)
                    dense.push_back({ s, cx, cz });
            }
        std::sort(dense.begin(), dense.end(), [](const Dense& a, const Dense& b) { return a.sum > b.sum; });
        struct Timed { double t; Window w; };
        std::vector<Timed> scanned;
        const auto fillTimes = [&](const Window& w, int runs) {
            std::vector<double> t;
            for (int i = 0; i < runs; ++i)
            {
                const auto a = std::chrono::steady_clock::now();
                reader.Fill(w.westX, w.northZ, 256, w.y, 3.5f, plane.data(), CL::kFloorValue, CL::kWallValue, CL::kContinueValue, scratch.data());
                t.push_back(Ms(a, std::chrono::steady_clock::now()));
            }
            return t;
        };
        const std::size_t top = (std::min)(dense.size(), static_cast<std::size_t>(100));
        for (std::size_t i = 0; i < top; ++i)
        {
            // a window 16 m inside the 9 x 9 chunks (as the raster's 12 m steps place it)
            const Window w0{ "scan", dense[i].cx * 32 + 16, dense[i].cz * 32 + 16 + 256, 0.0f };
            int lo = 8191, hi = 0;
            for (int dz = 0; dz < 9; ++dz)
                for (int dx = 0; dx < 9; ++dx)
                    if (const std::uint8_t* c = reader.Chunk(dense[i].cx + dx, dense[i].cz + dz))
                    {
                        lo = (std::min)(lo, static_cast<int>(CL::Rd16(c)));
                        hi = (std::max)(hi, static_cast<int>(CL::Rd16(c + 2)));
                    }
            for (int u = lo; u <= hi; u += 4)
            {
                Window w = w0;
                w.y = u * 0.5f + 0.5f;
                scanned.push_back({ fillTimes(w, 1)[0], w });
            }
        }
        const auto slower = [](const Timed& a, const Timed& b) { return a.t > b.t; };
        std::sort(scanned.begin(), scanned.end(), slower);
        const double slowestRun = scanned.empty() ? 0.0 : scanned[0].t;
        const std::size_t candidates = (std::min)(scanned.size(), static_cast<std::size_t>(50));
        for (std::size_t i = 0; i < candidates; ++i)
            scanned[i].t = Median(fillTimes(scanned[i].w, 21));
        std::sort(scanned.begin(), scanned.begin() + static_cast<std::ptrdiff_t>(candidates), slower);
        std::vector<Window> timed(std::begin(kWorst), std::end(kWorst));
        for (std::size_t i = 0; i < 3 && i < scanned.size(); ++i)
            timed.push_back(scanned[i].w);
        constexpr double kFillLimit = 0.5, kTrailLimit = 0.6, kMovedLimit = 1.0;   // ms
        double worstFill = 0.0;
        for (const Window& w : timed)
        {
            const double t = BestTime(kFillLimit, [&] { return Median(fillTimes(w, 21)); });
            reader.Fill(w.westX, w.northZ, 256, w.y, 3.5f, plane.data(), CL::kFloorValue, CL::kWallValue, CL::kContinueValue, scratch.data());
            std::printf("shipped: Fill %-24s %5d/%5d y %6.1f (floor %5zu wall %4zu continuation %4zu): median %.3f ms (21 runs)\n", w.name, w.westX, w.northZ,
                w.y, CountValue(plane, 255), CountValue(plane, 96), CountValue(plane, 40), t);
            worstFill = (std::max)(worstFill, t);
        }
        std::printf("shipped: Fill scan of %zu windows x heights (%zu fills): slowest single run %.3f ms, slowest median of the %zu slowest runs %.3f ms\n",
            top, scanned.size(), slowestRun, candidates, scanned.empty() ? 0.0 : scanned[0].t);
        Check(worstFill < kFillLimit, "shipped: Reader::Fill (floors, walls, continuation) takes < 0.5 ms at the worst windows (median of 21 runs)");

        // (b) the whole raster (MinimapCaveMap::Rasterize) at the named worst windows with a cross-shaped
        //     trail through the window: the trail grew (the kept plan is copied) and the window moved
        //     (Reader::Fill runs), full and near.
        double worstTrail = 0.0, worstMoved = 0.0;
        std::size_t rasterAllocations = 0;
        for (const Window& win : kWorst)
            for (int mode = 0; mode < 2; ++mode)
            {
                CL::Provider p;
                p.AdoptForTest(result.bytes, error);
                p.SetMode(mode == 0 ? CL::Mode::Full : CL::Mode::Near);
                CM::TrailStore store;
                const std::int32_t cx = win.westX + 128, cz = win.northZ - 128;
                for (int i = -127; i < 128; ++i)
                {
                    store.MarkCell(cx + i, cz, CM::BandOf(win.y));
                    store.MarkCell(cx, cz + i, CM::BandOf(win.y));
                }
                std::vector<std::uint8_t> raster(256u * 256u * 4u), rasterScratch(256u * 256u * 2u);
                const std::uint64_t fills0 = p.PlanFills(), hits0 = p.PlanHits();
                int runs = 0;                               // goes on over the series, so every run moves the window
                double tm = 1e9, tt = 1e9;
                const auto series = [&] {
                    std::vector<double> moved, trail;
                    for (int k = 0; k < 31; ++k, ++runs)
                    {
                        CM::RasterWindow w;
                        w.westX = win.westX + (runs & 1); w.northZ = win.northZ; w.size = 256; w.floorY = win.y; w.floorHalf = 3.5f;
                        const std::size_t before = g_newCalls.load();
                        const auto a = std::chrono::steady_clock::now();
                        CM::Rasterize(store, w, &p, raster.data(), rasterScratch.data());
                        const auto b = std::chrono::steady_clock::now();
                        CM::Rasterize(store, w, &p, raster.data(), rasterScratch.data());
                        const auto c = std::chrono::steady_clock::now();
                        rasterAllocations += g_newCalls.load() - before;
                        moved.push_back(Ms(a, b));
                        trail.push_back(Ms(b, c));
                    }
                    tm = (std::min)(tm, Median(moved));
                    tt = (std::min)(tt, Median(trail));
                    return (std::max)(tm / kMovedLimit, tt / kTrailLimit);
                };
                BestTime(1.0, series);                      // until both times are below their limits
                std::printf("shipped: Rasterize %-24s %s: trail grew (kept plan) median %.3f ms, window moved median %.3f ms (31 runs)\n", win.name,
                    mode == 0 ? "full" : "near", tt, tm);
                const std::uint64_t expected = static_cast<std::uint64_t>(runs);
                Check(p.PlanFills() - fills0 == expected && p.PlanHits() - hits0 == expected, std::string("shipped: one plan read per moved window, a copy per trail change at ") + win.name);
                worstTrail = (std::max)(worstTrail, tt);
                worstMoved = (std::max)(worstMoved, tm);
                p.Shutdown(1000);
            }
        Check(rasterAllocations == 0, "shipped: Rasterize with the plan allocates nothing");
        Check(worstTrail < kTrailLimit, "shipped: Rasterize with the plan takes < 0.6 ms when the trail grew (kept plan, full and near, median)");
        Check(worstMoved < kMovedLimit, "shipped: Rasterize with the plan takes < 1 ms when the window moved (Reader::Fill, full and near, median)");
    }

}

int main(int argc, char** argv)
{
    if (argc != 2)
    {
        std::printf("usage: cave_layout_test.exe <repo root>\nFAIL: arguments\n");
        return 1;
    }
    TestOpen();
    TestFill();
    TestContinuation();
    TestFillReference();
    TestNear();
    TestNearReference();
    TestConfigAndLines();
    TestProvider();
    TestPlanCache();
    TestBestTime();
    TestShippedFile(argv[1]);
    std::printf("cave_layout_test: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
