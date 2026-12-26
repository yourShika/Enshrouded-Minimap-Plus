#pragma once

// Cave layout (docs/cave-map.md, "Floor plan"): the floor plan of the whole world, generated offline
// from the user's own local game files by tools/cavegen (format EMCAVL01, tools/cavegen/FORMAT.md),
// drawn by the cave view as the underlay (channel B of the raster, MinimapCaveMap::CaveUnderlay).
//
//   - Reader: zero-copy reader of embervale_caves.bin. Open() validates a buffer the caller owns
//     (magic, version, sizes, CRC, every strand) and never allocates; Fill() writes one byte per
//     1 m cell of a square window (row 0 north) and never allocates either.
//   - MaskNear: keeps only the texels within a radius of the trail cells already walked (cave_layout
//     "near"), a chamfer distance in a caller-owned scratch plane.
//   - Provider: the CaveUnderlay of the minimap. Loads the file once on its own background thread
//     (never on the present or Update thread), checks the build, keeps it in memory; Fill on the
//     Update thread (inside MinimapCaveMap::Rasterize) without allocation.
// No game memory is read and nothing is written anywhere.

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

#include "cave_map.h"

namespace MinimapCaveLayout
{
    // ------------------------------------------------------------------ format EMCAVL01

    constexpr char kMagic[8] = { 'E', 'M', 'C', 'A', 'V', 'L', '0', '1' };
    constexpr std::uint32_t kVersion = 2;                   // 2: inside strands
    constexpr std::uint32_t kHeaderBytes = 64;
    constexpr std::uint32_t kChunkHeadBytes = 76;           // u16 minH, maxH, strandCount, dataBytes; u16 rowStart[33]; u16 pad
    constexpr std::uint32_t kCrcOffset = 56;
    // The game this mod is made for: the file must have been generated from the same game data.
    constexpr std::uint32_t kExpectedBuild = 27410447;      // enshrouded.exe build
    constexpr std::uint32_t kExpectedData = 1326332;        // kfc data version
    constexpr std::size_t kMaxFileBytes = 64u * 1024u * 1024u;
    constexpr const char* kFileName = "embervale_caves.bin";

    // Cell entry (CellEntries): bits 0..12 floor height in 0.5 m units (the top of the floor voxel,
    // where the feet are), bit 13 = floor (always set), bit 14 = edge (rock wall in an 8-neighbour cell),
    // bit 15 = inside (the way to the open sky is long, PlanEvidence::inside).
    constexpr std::uint16_t kEntryFloor = 0x2000, kEntryEdge = 0x4000, kEntryInside = 0x8000;
    inline std::uint32_t EntryHeight(std::uint16_t e) { return e & 0x1FFFu; }
    inline bool EntryEdge(std::uint16_t e) { return (e & kEntryEdge) != 0; }

    inline std::uint16_t Rd16(const std::uint8_t* p) { return static_cast<std::uint16_t>(p[0] | (p[1] << 8)); }
    inline std::uint32_t Rd32(const std::uint8_t* p)
    {
        return static_cast<std::uint32_t>(p[0]) | (static_cast<std::uint32_t>(p[1]) << 8) | (static_cast<std::uint32_t>(p[2]) << 16) |
            (static_cast<std::uint32_t>(p[3]) << 24);
    }
    // Standard CRC-32 (zlib / PNG polynomial).
    std::uint32_t Crc32Update(std::uint32_t crc, const std::uint8_t* p, std::size_t n);
    // The file's CRC: the whole file with the 4 crc bytes counted as zero (size >= kHeaderBytes).
    std::uint32_t FileCrc(const std::uint8_t* data, std::size_t size);

    struct Header
    {
        std::uint32_t version = 0, headerBytes = 0, gameBuild = 0, dataVersion = 0;
        std::uint32_t worldSize = 0, chunkSize = 0, chunksPerAxis = 0, unitsPerMetre = 0, flags = 0;
        std::uint32_t indexOffset = 0, chunkCount = 0, strandCount = 0, floorCount = 0, fileSize = 0, crc = 0;
    };

    // One strand: a horizontal run of floor cells in one row, heights chained by 4-bit deltas.
    struct Strand
    {
        std::uint32_t x0 = 0, len = 0, h0 = 0;
        const std::uint8_t* deltas = nullptr;               // (len-1) signed nibbles, low nibble first
        const std::uint8_t* edges = nullptr;                // len bits LSB first, or nullptr (no edge cell)
        std::uint32_t bytes = 0;                            // encoded size
        bool inside = false;                                // all its cells are inside
    };
    // Parses the strand at p (end = row end). Returns false when malformed.
    bool ParseStrand(const std::uint8_t* p, const std::uint8_t* end, Strand& s);
    inline int Nibble(const std::uint8_t* d, std::uint32_t i)
    {
        const int v = (d[i >> 1] >> ((i & 1u) * 4)) & 15;
        return v >= 8 ? v - 16 : v;
    }

    constexpr std::uint8_t kFloorValue = 255;               // B: walkable floor in the band
    constexpr std::uint8_t kWallValue = 96;                 // B: rock wall next to an edge floor
    constexpr std::uint8_t kContinueValue = 40;             // B: the passage goes on outside the band (ramp, stair)
    // A floor at most this far outside the band (0.5 m units: 2 m) next to an in-band floor that is at
    // most this far from it continues the passage (kContinueValue) instead of ending it.
    constexpr std::uint32_t kContinueStep = 4;
    constexpr std::uint32_t kMaxFillSize = 4096;            // window size limit of Fill (texels per side)
    constexpr std::uint32_t kMaxLevelWindow = 1024;         // the same for FillLevels

    // The band floorY +- floorHalf in 0.5 m units, both ends inclusive (lo = ceil, hi = floor, clamped
    // to 0..8191). false (lo > hi) when it is empty, NaN or outside 0..4095.5 m.
    bool BandUnits(float floorY, float floorHalf, std::int32_t& lo, std::int32_t& hi);

    class Reader
    {
    public:
        // Validates magic, version, sizes, CRC and every chunk record (strand by strand). error: static
        // text ("bad magic", "crc mismatch", ...). Does not check the build (CheckBuild). No allocation.
        bool Open(const std::uint8_t* data, std::size_t size, const char** error = nullptr, bool checkCrc = true);
        void Close() { m_data = nullptr; m_index = nullptr; m_header = Header{}; }
        bool IsOpen() const { return m_data != nullptr; }
        const Header& Head() const { return m_header; }

        // The chunk record of chunk (cx, cz) (32 m), or nullptr when empty or outside the world.
        const std::uint8_t* Chunk(std::int32_t cx, std::int32_t cz) const;

        // Calls f(x, h, edge, inside) for every floor cell of row r (0..31, r = 0 south) of chunk record c;
        // x = 0..31 inside the chunk, h in 0.5 m units.
        template <class F> static void ForRow(const std::uint8_t* c, std::uint32_t r, F&& f)
        {
            const std::uint8_t* base = c + kChunkHeadBytes;
            const std::uint8_t* p = base + Rd16(c + 8 + 2 * r);
            const std::uint8_t* e = base + Rd16(c + 8 + 2 * (r + 1));
            while (p < e)
            {
                Strand s;
                if (!ParseStrand(p, e, s))
                    return;                                 // validated in Open
                std::int32_t h = static_cast<std::int32_t>(s.h0);
                for (std::uint32_t k = 0; k < s.len; ++k)
                {
                    if (k != 0)
                        h += Nibble(s.deltas, k - 1);
                    f(s.x0 + k, static_cast<std::uint32_t>(h), s.edges != nullptr ? ((s.edges[k >> 3] >> (k & 7)) & 1) != 0 : false, s.inside);
                }
                p += s.bytes;
            }
        }

        // Floor entries of the 1 m cell (x, z) = world [x, x+1) x [z, z+1). Returns the count (may exceed max).
        std::uint32_t CellEntries(std::int32_t x, std::int32_t z, std::uint16_t* out, std::uint32_t max) const;

        // The view's evidence (MinimapCaveMap::PlanEvidence) for a player at (x, y, z): mapped = a floor
        // within 1.5 m of y in at least 3 of the 3x3 cells around, nearRock = one within 3 m of y in a
        // cell at most 3 m away, inside = as mapped, with inside floors only. known is set. No allocation.
        MinimapCaveMap::PlanEvidence Probe(float x, float y, float z) const;

        // MinimapCaveMap::CaveUnderlay::FillLevels for a window of size 1..kMaxLevelWindow; nearTiles (see
        // MarkNearTiles): only the floors near the trail. Returns true when there is any.
        bool FillLevels(const MinimapCaveMap::RasterWindow& window, const MinimapCaveMap::LevelPlanes& planes,
            const std::uint64_t* nearTiles = nullptr) const;

        // plane[size*size] (size 1..kMaxFillSize), texel (col, row) = cell (westX + col, northZ - 1 - row)
        // (MinimapCaveMap::RasterWindow). Floor cells with |height - floorY| <= floorHalf get floorValue (> 1).
        // With continueValue != 0 (2 .. floorValue - 2, not wallValue; needs scratch[size*size]), an empty
        // texel whose cell has a floor up to kContinueStep outside the band, within kContinueStep of an
        // in-band floor in an 8-neighbour cell, gets continueValue: the ramp or stair leaves the band there.
        // Then, with wallValue != 0 (2 .. floorValue - 2), the empty texels 8-adjacent to an in-band edge
        // floor get wallValue. Everything else is 0. Returns true when any floor is in the band (false:
        // the plane is all 0). No allocation; scratch is overwritten.
        bool Fill(std::int32_t westX, std::int32_t northZ, std::uint32_t size, float floorY, float floorHalf, std::uint8_t* plane,
            std::uint8_t floorValue = kFloorValue, std::uint8_t wallValue = 0, std::uint8_t continueValue = 0, std::uint8_t* scratch = nullptr) const;

    private:
        const std::uint8_t* m_data = nullptr;
        const std::uint8_t* m_index = nullptr;
        Header m_header;
    };

    // The header's build and data version against kExpectedBuild / kExpectedData. reason: "wrong build
    // (file 27063612 data 1300000, mod 27410447 data 1326332)".
    bool CheckBuild(const Header& header, std::string& reason);

    // ------------------------------------------------------------------ near mask

    constexpr float kNearRadius = 24.0f;                    // m around the trail cells already walked
    // Zeroes every texel of plane farther than radius (m, texel = 1 m) from a trail cell: R == 255 in
    // trailRgba (the raster's current floor, size*size*4). dist: size*size scratch bytes. Chamfer 5-7
    // (exact along the axes, 1 % short on the diagonals, up to 7.7 % long in between: the kept area
    // reaches 22.2 to 24.3 m from the trail), two passes, no allocation. Returns true when any texel of
    // plane is still non-zero.
    bool MaskNear(const std::uint8_t* trailRgba, std::uint32_t size, float radius, std::uint8_t* plane, std::uint8_t* dist);

    // The same for all levels, as a filter for Reader::FillLevels. One tile is kNearTile x kNearTile m of
    // the window; its bit b says that something was walked within kNearRadius (in whole tiles) in the 2 m
    // height band NearFirstBand(floorY) + b or in one next to it; bits 0 and 63 stand for everything
    // below and above too. tiles: kNearScratch values, the first kNearTiles^2 are the result;
    // window.size at most kNearTiles * kNearTile.
    constexpr std::uint32_t kNearTile = 4, kNearTiles = MinimapCaveMap::kRasterSize / kNearTile;
    constexpr std::uint32_t kNearScratch = kNearTiles * kNearTiles + (kNearTiles + 12) * (kNearTiles + 12);
    std::int32_t NearFirstBand(float floorY);
    void MarkNearTiles(const MinimapCaveMap::RasterWindow& window, const MinimapCaveMap::TrailStore& trail, std::uint64_t* tiles);

    // ------------------------------------------------------------------ config

    enum class Mode : std::uint8_t { Off = 0, Near = 1, Full = 2 };
    const char* ModeName(Mode mode);                        // "off", "near", "full"
    // cave_layout: "full" / "near" / "off" (case and spaces ignored; also on/true = full, false = off).
    // Anything else: Full and *valid = false.
    Mode ParseMode(const std::string& text, bool* valid);

    // ------------------------------------------------------------------ file load

    struct LoadResult
    {
        enum class Kind : std::uint8_t { Ok, Missing, ReadError, Invalid, WrongBuild } kind = Kind::Missing;
        std::string reason;                                 // Missing: "file not found"; the others: what failed
        std::string file;                                   // the file name of the candidate used (no folder)
        std::vector<std::uint8_t> bytes;                    // Ok: the whole file
        Header header;
        double ms = 0.0;                                    // read + validation
    };
    // Reads the first candidate that exists (narrow paths, like the other asset loaders) and validates it (Reader::Open + CheckBuild).
    // A broken file is reported, not skipped for a later candidate. Allocates (the file).
    void LoadFile(const std::vector<std::string>& candidates, LoadResult& out);
    // Validates bytes already in memory (tests). out.bytes takes them.
    void ValidateBytes(std::vector<std::uint8_t> bytes, LoadResult& out);

    // "[Minimap] cave layout ready | mode=full | file=embervale_caves.bin (15.8 MB, 39129 chunks, 10905845 floor cells) |
    //  build=27410447 data=1326332 | load=61 ms" or "[Minimap] cave layout unavailable | reason=... | mode=full |
    //  the cave view shows the trail only"
    std::size_t FormatLoadLine(char* out, std::size_t size, const LoadResult& result, Mode mode);

    // ------------------------------------------------------------------ the provider

    class Provider final : public MinimapCaveMap::CaveUnderlay
    {
    public:
        enum class State : int { Idle = 0, Loading = 1, Ready = 2, Failed = 3 };

        Provider();
        ~Provider() override;
        Provider(const Provider&) = delete;
        Provider& operator=(const Provider&) = delete;

        // CaveUnderlay (Update thread, inside Rasterize). Fill: the plan without the trail ("near" then
        // shows nothing). FillWithTrail: "near" masks with the trail. Neither allocates. The plan of the
        // last window (westX, northZ, size and the band in 0.5 m units) is kept: a rebuild for new trail
        // cells only (the common case while exploring) copies it (and masks it in "near") instead of
        // reading the file again; Reader::Fill runs when the window moves (12 m) or the floor changes.
        const char* Name() const override { return "cave layout"; }
        bool Fill(const MinimapCaveMap::RasterWindow& window, std::uint8_t* plane) override;
        bool FillWithTrail(const MinimapCaveMap::RasterWindow& window, const std::uint8_t* trailRgba, std::uint8_t* plane) override;
        bool FillLevels(const MinimapCaveMap::RasterWindow& window, const MinimapCaveMap::TrailStore& trail,
            const MinimapCaveMap::LevelPlanes& planes) override;
        MinimapCaveMap::PlanEvidence Probe(float x, float y, float z) const override;   // not known until Ready, or when Off
        bool Changed() override;                            // once after the load finished or the mode changed
        const char* Status() const override;                // "full", "near", "off", "full (loading)", "unavailable", ...

        // Any thread. Off -> Near/Full starts nothing by itself; StartLoad does (when not off).
        void SetMode(Mode mode);
        Mode GetMode() const { return static_cast<Mode>(m_mode.load()); }
        State GetState() const { return static_cast<State>(m_state.load()); }

        // Update thread. Starts the background load once (later calls and Off: nothing). candidates:
        // full paths, in order. Returns true when a load was started now.
        bool StartLoad(const std::vector<std::string>& candidates);
        // Update thread: the load's one log line (ready or unavailable), once. false: nothing new.
        bool TakeLine(char* out, std::size_t size);
        // Tests: adopts a validated file synchronously (as if the background load had read it).
        bool AdoptForTest(std::vector<std::uint8_t> bytes, std::string& error);
        // Waits <= timeoutMs for the loader thread, then frees the file. The caller has removed the
        // provider from MinimapCaveMap::SetUnderlay first. false: the loader was still running.
        bool Shutdown(std::uint32_t timeoutMs);

        const Header& Head() const { return m_reader.Head(); }   // Ready only
        const Reader& GetReader() const { return m_reader; }     // Ready only
        // Update thread (tests): how often the kept plan was rebuilt by Reader::Fill / reused.
        std::uint64_t PlanFills() const { return m_planFills; }
        std::uint64_t PlanHits() const { return m_planHits; }

    private:
        struct PlanKey
        {
            std::int32_t westX = 0, northZ = 0, lo = 0, hi = -1;
            std::uint32_t size = 0;
            bool bandOk = false;
            bool operator==(const PlanKey& o) const
            {
                return westX == o.westX && northZ == o.northZ && lo == o.lo && hi == o.hi && size == o.size && bandOk == o.bandOk;
            }
        };

        static unsigned long __stdcall LoaderThread(void* self);
        void Publish(LoadResult& result);
        void AllocateBuffers();
        void DropPlan();
        bool FillPlan(const MinimapCaveMap::RasterWindow& window, std::uint8_t* plane);

        std::atomic<int> m_mode{ static_cast<int>(Mode::Full) };
        std::atomic<int> m_state{ static_cast<int>(State::Idle) };
        std::atomic<bool> m_changed{ false };
        std::atomic<bool> m_lineReady{ false };
        void* m_thread = nullptr;                           // HANDLE of the loader
        std::vector<std::string> m_candidates;              // loader input (set before the thread starts)
        std::vector<std::uint8_t> m_bytes;                  // the file (written by the loader before Ready)
        Reader m_reader;
        std::vector<std::uint8_t> m_dist;                   // near (and Fill) scratch, kRasterSize^2, allocated once
        std::vector<std::uint8_t> m_plan;                   // the kept plan, kRasterSize^2, allocated once
        std::vector<std::uint64_t> m_tiles;                 // MarkNearTiles, allocated once
        PlanKey m_planKey;
        bool m_planValid = false, m_planAny = false;
        std::uint64_t m_planFills = 0, m_planHits = 0;
        char m_line[MinimapCaveMap::kLineSize] = {};
    };
}
