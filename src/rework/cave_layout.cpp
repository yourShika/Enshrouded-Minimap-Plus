#include "pch.h"
#include "cave_layout.h"

#include <algorithm>
#include <cctype>
#include <climits>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <utility>

#include <emmintrin.h>                                   // SSE2 (x64): the near mask, Fill's row scans
#include <intrin.h>                                      // _BitScanForward

namespace MinimapCaveLayout
{
    namespace
    {
        struct CrcTable
        {
            std::uint32_t v[256];
            CrcTable()
            {
                for (std::uint32_t i = 0; i < 256; ++i)
                {
                    std::uint32_t c = i;
                    for (int k = 0; k < 8; ++k)
                        c = (c & 1u) != 0 ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
                    v[i] = c;
                }
            }
        };

        const char* FileNameOf(const std::string& path)
        {
            const std::size_t slash = path.find_last_of("\\/");
            return path.c_str() + (slash == std::string::npos ? 0 : slash + 1);
        }

        double QpcMs(const LARGE_INTEGER& a, const LARGE_INTEGER& b)
        {
            LARGE_INTEGER f{};
            QueryPerformanceFrequency(&f);
            return f.QuadPart > 0 ? static_cast<double>(b.QuadPart - a.QuadPart) * 1000.0 / static_cast<double>(f.QuadPart) : 0.0;
        }

        std::size_t Format(char* out, std::size_t size, const char* format, ...)
        {
            if (out == nullptr || size == 0)
                return 0;
            va_list args;
            va_start(args, format);
            const int written = std::vsnprintf(out, size, format, args);
            va_end(args);
            if (written < 0)
            {
                out[0] = '\0';
                return 0;
            }
            return static_cast<std::size_t>(written) < size ? static_cast<std::size_t>(written) : size - 1;
        }
    }

    // ================================================================== format

    std::uint32_t Crc32Update(std::uint32_t crc, const std::uint8_t* p, std::size_t n)
    {
        static const CrcTable table;                        // thread-safe static init, no heap
        crc = ~crc;
        for (std::size_t i = 0; i < n; ++i)
            crc = table.v[(crc ^ p[i]) & 0xFFu] ^ (crc >> 8);
        return ~crc;
    }

    std::uint32_t FileCrc(const std::uint8_t* data, std::size_t size)
    {
        static const std::uint8_t zero[4] = { 0, 0, 0, 0 };
        std::uint32_t c = Crc32Update(0, data, kCrcOffset);
        c = Crc32Update(c, zero, 4);
        return Crc32Update(c, data + kCrcOffset + 4, size - kCrcOffset - 4);
    }

    bool ParseStrand(const std::uint8_t* p, const std::uint8_t* end, Strand& s)
    {
        if (end - p < 4)
            return false;
        s.x0 = p[0] & 31u;
        const bool hasEdges = (p[0] & 32u) != 0;
        s.len = p[1];
        const std::uint16_t hk = Rd16(p + 2);
        if (s.len == 0 || s.x0 + s.len > 32 || (p[0] & 0x80u) != 0 || (hk >> 13) != 1)
            return false;
        s.h0 = hk & 0x1FFFu;
        s.inside = (p[0] & 64u) != 0;
        const std::uint32_t nd = s.len / 2, ne = hasEdges ? (s.len + 7) / 8 : 0;   // ceil((len-1)/2) == len/2
        s.bytes = 4 + nd + ne;
        if (static_cast<std::size_t>(end - p) < s.bytes)
            return false;
        s.deltas = p + 4;
        s.edges = hasEdges ? p + 4 + nd : nullptr;
        return true;
    }

    bool Reader::Open(const std::uint8_t* data, std::size_t size, const char** error, bool checkCrc)
    {
        Close();
        const auto fail = [&](const char* e) {
            if (error != nullptr)
                *error = e;
            return false;
        };
        if (data == nullptr || size < kHeaderBytes)
            return fail("file too small");
        if (std::memcmp(data, kMagic, 8) != 0)
            return fail("bad magic");
        Header h;
        h.version = Rd32(data + 8); h.headerBytes = Rd32(data + 12); h.gameBuild = Rd32(data + 16); h.dataVersion = Rd32(data + 20);
        h.worldSize = Rd32(data + 24); h.chunkSize = Rd16(data + 28); h.chunksPerAxis = Rd16(data + 30);
        h.unitsPerMetre = Rd16(data + 32); h.flags = Rd16(data + 34);
        h.indexOffset = Rd32(data + 36); h.chunkCount = Rd32(data + 40); h.strandCount = Rd32(data + 44);
        h.floorCount = Rd32(data + 48); h.fileSize = Rd32(data + 52); h.crc = Rd32(data + 56);
        if (h.version != kVersion)
            return fail("unsupported version");
        if (h.headerBytes != kHeaderBytes)
            return fail("bad header size");
        if (h.fileSize != size)
            return fail("size mismatch");
        if (h.chunkSize != 32 || h.unitsPerMetre != 2)
            return fail("unsupported grid");
        if (h.chunksPerAxis == 0 || h.chunksPerAxis * h.chunkSize != h.worldSize)
            return fail("bad world size");
        const std::uint64_t indexBytes = 4ull * h.chunksPerAxis * h.chunksPerAxis;
        if (h.indexOffset < kHeaderBytes || h.indexOffset + indexBytes > size)
            return fail("index out of range");
        if (checkCrc && FileCrc(data, size) != h.crc)
            return fail("crc mismatch");
        std::uint32_t chunks = 0;
        std::uint64_t strands = 0, floors = 0;
        for (std::uint32_t i = 0; i < h.chunksPerAxis * h.chunksPerAxis; ++i)
        {
            const std::uint32_t off = Rd32(data + h.indexOffset + 4ull * i);
            if (off == 0)
                continue;
            if ((off & 3u) != 0 || off < h.indexOffset + indexBytes || off + static_cast<std::uint64_t>(kChunkHeadBytes) > size)
                return fail("chunk offset out of range");
            const std::uint8_t* c = data + off;
            const std::uint32_t n = Rd16(c + 4), bytes = Rd16(c + 6);
            if (off + static_cast<std::uint64_t>(kChunkHeadBytes) + bytes > size)
                return fail("chunk data out of range");
            if (Rd16(c + 8) != 0 || Rd16(c + 8 + 2 * 32) != bytes)
                return fail("bad row table");
            const std::uint8_t* base = c + kChunkHeadBytes;
            std::uint32_t seen = 0;
            for (int r = 0; r < 32; ++r)
            {
                const std::uint32_t b0 = Rd16(c + 8 + 2 * r), b1 = Rd16(c + 8 + 2 * (r + 1));
                if (b0 > b1)
                    return fail("bad row table");
                const std::uint8_t* p = base + b0;
                while (p < base + b1)
                {
                    Strand s;
                    if (!ParseStrand(p, base + b1, s))
                        return fail("bad strand");
                    std::int32_t hh = static_cast<std::int32_t>(s.h0);
                    for (std::uint32_t k = 1; k < s.len; ++k)
                    {
                        hh += Nibble(s.deltas, k - 1);
                        if (hh < 0 || hh > 0x1FFF)
                            return fail("strand height out of range");
                    }
                    p += s.bytes;
                    ++seen;
                    floors += s.len;
                }
            }
            if (seen != n)
                return fail("strand count mismatch");
            ++chunks;
            strands += n;
        }
        if (chunks != h.chunkCount || strands != h.strandCount || floors != h.floorCount)
            return fail("count mismatch");
        m_header = h;
        m_data = data;
        m_index = data + h.indexOffset;
        return true;
    }

    const std::uint8_t* Reader::Chunk(std::int32_t cx, std::int32_t cz) const
    {
        const std::int32_t n = static_cast<std::int32_t>(m_header.chunksPerAxis);
        if (m_data == nullptr || cx < 0 || cz < 0 || cx >= n || cz >= n)
            return nullptr;
        const std::uint32_t off = Rd32(m_index + 4u * static_cast<std::uint32_t>(cz * n + cx));
        return off != 0 ? m_data + off : nullptr;
    }

    std::uint32_t Reader::CellEntries(std::int32_t x, std::int32_t z, std::uint16_t* out, std::uint32_t max) const
    {
        if (x < 0 || z < 0)
            return 0;
        const std::uint8_t* c = Chunk(x >> 5, z >> 5);
        if (c == nullptr)
            return 0;
        const std::uint32_t lx = static_cast<std::uint32_t>(x & 31);
        std::uint32_t n = 0;
        ForRow(c, static_cast<std::uint32_t>(z & 31), [&](std::uint32_t cx, std::uint32_t h, bool edge, bool inside) {
            if (cx != lx)
                return;
            if (n < max && out != nullptr)
                out[n] = static_cast<std::uint16_t>(h | kEntryFloor | (edge ? kEntryEdge : 0) | (inside ? kEntryInside : 0));
            ++n;
        });
        return n;
    }

    MinimapCaveMap::PlanEvidence Reader::Probe(float x, float y, float z) const
    {
        MinimapCaveMap::PlanEvidence out;
        if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z) || std::fabs(x) > 65536.0f || std::fabs(z) > 65536.0f)
            return out;
        out.known = true;
        constexpr std::int32_t kReach = 3;
        const std::int32_t px = static_cast<std::int32_t>(std::floor(x)), pz = static_cast<std::int32_t>(std::floor(z));
        bool stands[3][3] = {}, enclosed[3][3] = {};
        for (std::int32_t cz = pz - kReach; cz <= pz + kReach; ++cz)
        {
            if (cz < 0)
                continue;
            for (std::int32_t chunkX = (std::max)(px - kReach, 0) >> 5; chunkX <= (px + kReach) >> 5; ++chunkX)
            {
                const std::uint8_t* c = Chunk(chunkX, cz >> 5);
                if (c == nullptr)
                    continue;
                ForRow(c, static_cast<std::uint32_t>(cz & 31), [&](std::uint32_t lx, std::uint32_t h, bool, bool inside) {
                    const std::int32_t dx = chunkX * 32 + static_cast<std::int32_t>(lx) - px, dz = cz - pz;
                    if (dx * dx + dz * dz > kReach * kReach)
                        return;
                    const float dy = std::fabs(static_cast<float>(h) * 0.5f - y);
                    out.nearRock = out.nearRock || dy <= 3.0f;
                    if (dy <= 1.5f && std::abs(dx) <= 1 && std::abs(dz) <= 1)
                    {
                        stands[dz + 1][dx + 1] = true;
                        enclosed[dz + 1][dx + 1] |= inside;
                    }
                });
            }
        }
        const auto cells = [](const bool (&grid)[3][3]) { return std::count(&grid[0][0], &grid[0][0] + 9, true); };
        out.mapped = cells(stands) >= 3;
        out.inside = cells(enclosed) >= 3;
        return out;
    }

    namespace
    {
        // The heights + 1 of eight neighbouring cells of a strand. nibbles: their 4-bit steps, the first one
        // leads from `before` to the first cell.
        inline __m128i EightValues(std::uint32_t nibbles, std::int32_t before)
        {
            const __m128i bytes = _mm_cvtsi32_si128(static_cast<int>(nibbles)), low = _mm_set1_epi8(15);
            const __m128i steps = _mm_unpacklo_epi8(_mm_and_si128(bytes, low), _mm_and_si128(_mm_srli_epi16(bytes, 4), low));
            __m128i sum = _mm_srai_epi16(_mm_unpacklo_epi8(_mm_setzero_si128(), _mm_slli_epi16(steps, 4)), 12);   // with sign
            sum = _mm_add_epi16(sum, _mm_slli_si128(sum, 2));
            sum = _mm_add_epi16(sum, _mm_slli_si128(sum, 4));
            sum = _mm_add_epi16(sum, _mm_slli_si128(sum, 8));
            return _mm_add_epi16(sum, _mm_set1_epi16(static_cast<short>(before + 1)));
        }

        // One row of LevelPlanes with room for a whole chunk on both sides of the window.
        struct LevelRow
        {
            static constexpr std::int64_t kMargin = 40;     // a strand is at most 32 cells, written in eights
            std::uint16_t floor[2][kMaxLevelWindow + 2 * kMargin];
            std::uint16_t wall[2][kMaxLevelWindow + 2 * kMargin];
        };
    }

    bool Reader::FillLevels(const MinimapCaveMap::RasterWindow& window, const MinimapCaveMap::LevelPlanes& planes,
        const std::uint64_t* nearTiles) const
    {
        const std::int64_t size = window.size;
        if (window.size == 0 || window.size > kMaxLevelWindow || !std::isfinite(window.floorY) ||
            (nearTiles != nullptr && window.size > kNearTiles * kNearTile))
            return false;
        using MinimapCaveMap::LevelPlanes;
        // The planes hold height + 1; `last` is the highest value at or below the reference.
        const __m128i last = _mm_set1_epi16(static_cast<short>((std::min)((std::max)(std::floor(window.floorY * 2.0f), -1.0f), 8191.0f) + 1.0f));
        const __m128i lanes = _mm_setr_epi16(0, 1, 2, 3, 4, 5, 6, 7), edgeBits = _mm_setr_epi16(1, 2, 4, 8, 16, 32, 64, 128);
        const __m128i noneAbove = _mm_set1_epi16(static_cast<short>(LevelPlanes::kNone[1]));
        static_assert(LevelPlanes::kNone[0] == 0, "a masked value is no floor below");
        // Floors are below band 2048: beyond that every one is in the first or the last band anyway.
        const std::int32_t firstBand = (std::min)((std::max)(NearFirstBand(window.floorY), -4096), 4096);
        const std::int64_t west = window.westX;
        bool any = false;
        LevelRow line;
        for (std::int64_t row = 0; row < size; ++row)
        {
            for (int side = 0; side < 2; ++side)
            {
                std::fill(line.floor[side], line.floor[side] + size + 2 * LevelRow::kMargin, LevelPlanes::kNone[side]);
                std::fill(line.wall[side], line.wall[side] + size + 2 * LevelRow::kMargin, LevelPlanes::kNone[side]);
            }
            const std::uint64_t* const tiles = nearTiles != nullptr ? nearTiles + (row / kNearTile) * kNearTiles : nullptr;
            const std::int64_t z = static_cast<std::int64_t>(window.northZ) - 1 - row;
            for (std::int64_t cx = west >> 5; cx <= (west + size - 1) >> 5; ++cx)
            {
                const std::uint8_t* const c = Chunk(static_cast<std::int32_t>(cx), static_cast<std::int32_t>(z >> 5));
                if (c == nullptr)
                    continue;
                const std::uint8_t* const rows = c + 8 + 2 * (z & 31);
                const std::uint8_t* const end = c + kChunkHeadBytes + Rd16(rows + 2);
                Strand s;
                for (const std::uint8_t* p = c + kChunkHeadBytes + Rd16(rows); p < end && ParseStrand(p, end, s); p += s.bytes)
                {
                    std::uint8_t steps[20] = {};            // one byte of 0 steps, then the strand's: nibble k + 1 leads to cell k
                    std::memcpy(steps + 1, s.deltas, s.len / 2);
                    std::int32_t before = static_cast<std::int32_t>(s.h0);
                    for (std::uint32_t k = 0; k < s.len; k += 8)
                    {
                        const std::uint32_t nibbles = (Rd32(steps + k / 2) >> 4) | (static_cast<std::uint32_t>(steps[k / 2 + 4]) << 28);
                        const __m128i values = EightValues(nibbles, before);
                        before = _mm_extract_epi16(values, 7) - 1;
                        const std::int64_t col = (cx << 5) - west + s.x0 + k;
                        __m128i shown = _mm_cmplt_epi16(lanes, _mm_set1_epi16(static_cast<short>(s.len - k)));
                        if (tiles != nullptr)
                        {
                            // the band of every cell, as MarkNearTiles counts them
                            const __m128i bands = _mm_sub_epi16(_mm_srli_epi16(_mm_sub_epi16(values, _mm_set1_epi16(1)), 2), _mm_set1_epi16(static_cast<short>(firstBand)));
                            alignas(16) std::uint16_t band[8], isNear[8] = {};
                            _mm_store_si128(reinterpret_cast<__m128i*>(band), _mm_min_epi16(_mm_max_epi16(bands, _mm_setzero_si128()), _mm_set1_epi16(63)));
                            const int first = static_cast<int>((std::max)(-col, std::int64_t{ 0 })), count = static_cast<int>((std::min)(size - col, std::int64_t{ 8 }));
                            for (int i = first; i < count; ++i)
                                isNear[i] = static_cast<std::uint16_t>(0u - ((tiles[(col + i) / kNearTile] >> band[i]) & 1u));
                            shown = _mm_and_si128(shown, _mm_load_si128(reinterpret_cast<const __m128i*>(isNear)));
                        }
                        const __m128i over = _mm_cmpgt_epi16(values, last);
                        const auto merge = [&](std::uint16_t (&target)[2][kMaxLevelWindow + 2 * LevelRow::kMargin], __m128i cells) {
                            __m128i* const low = reinterpret_cast<__m128i*>(target[0] + LevelRow::kMargin + col);
                            __m128i* const high = reinterpret_cast<__m128i*>(target[1] + LevelRow::kMargin + col);
                            const __m128i below = _mm_andnot_si128(over, cells), above = _mm_and_si128(over, cells);
                            _mm_storeu_si128(low, _mm_max_epi16(_mm_loadu_si128(low), _mm_and_si128(below, values)));
                            _mm_storeu_si128(high, _mm_min_epi16(_mm_loadu_si128(high), _mm_or_si128(_mm_and_si128(above, values), _mm_andnot_si128(above, noneAbove))));
                        };
                        merge(line.floor, shown);
                        if (s.edges != nullptr)
                            merge(line.wall, _mm_and_si128(shown, _mm_cmpeq_epi16(_mm_and_si128(_mm_set1_epi16(s.edges[k / 8]), edgeBits), edgeBits)));
                    }
                }
            }
            for (int side = 0; side < 2; ++side)
            {
                const std::uint16_t* const floor = line.floor[side] + LevelRow::kMargin;
                any = any || std::any_of(floor, floor + size, [side](std::uint16_t v) { return v != LevelPlanes::kNone[side]; });
                std::copy(floor, floor + size, planes.floor[side] + row * size);
                std::copy(line.wall[side] + LevelRow::kMargin, line.wall[side] + LevelRow::kMargin + size, planes.wall[side] + row * size);
            }
        }
        return any;
    }

    bool BandUnits(float floorY, float floorHalf, std::int32_t& lo, std::int32_t& hi)
    {
        lo = 0;
        hi = -1;
        if (!(floorHalf >= 0.0f))
            return false;
        const float loF = (floorY - floorHalf) * 2.0f, hiF = (floorY + floorHalf) * 2.0f;
        if (!(hiF >= 0.0f) || !(loF <= 8191.0f))
            return false;                                   // NaN or outside 0..4095.5 m
        std::int32_t l = loF < 0.0f ? 0 : static_cast<std::int32_t>(loF);
        if (static_cast<float>(l) < loF)
            ++l;                                            // ceil
        const std::int32_t h = hiF > 8191.0f ? 8191 : static_cast<std::int32_t>(hiF);   // floor
        if (l > h)
            return false;
        lo = l;
        hi = h;
        return true;
    }

    namespace
    {
        // Fill's per-row flags and its scratch bits (one byte per texel, continuation only).
        constexpr std::uint8_t kRowEdge = 1, kRowZone = 2, kRowNear = 4;
        constexpr std::uint8_t kZoneTop = 1;                // an in-band floor at most kContinueStep below hi
        constexpr std::uint8_t kZoneBottom = 2;             // an in-band floor at most kContinueStep above lo
        constexpr std::uint8_t kNearAbove = 4;              // a floor in (hi, hi + kContinueStep]
        constexpr std::uint8_t kNearBelow = 8;              // a floor in [lo - kContinueStep, lo)
        // bits 4..5: kZoneTop / kZoneBottom of the texel and its west and east neighbours (pass 2)

        alignas(16) const std::uint8_t kZeroRow[kMaxFillSize] = {};

        inline __m128i Load(const std::uint8_t* p) { return _mm_loadu_si128(reinterpret_cast<const __m128i*>(p)); }
        inline void Store(std::uint8_t* p, __m128i v) { _mm_storeu_si128(reinterpret_cast<__m128i*>(p), v); }

        // Signed 4-bit delta k of a strand (-8..7), without a branch.
        inline std::int32_t Delta(const std::uint8_t* d, std::int64_t k)
        {
            const unsigned v = (static_cast<unsigned>(d[k >> 1]) >> ((k & 1) * 4)) & 15u;
            return static_cast<std::int32_t>(v) - static_cast<std::int32_t>((v & 8u) << 1);
        }
    }

    bool Reader::Fill(std::int32_t westX, std::int32_t northZ, std::uint32_t size, float floorY, float floorHalf, std::uint8_t* plane,
        std::uint8_t floorValue, std::uint8_t wallValue, std::uint8_t continueValue, std::uint8_t* scratch) const
    {
        if (plane == nullptr || size == 0 || size > kMaxFillSize)
            return false;
        const std::size_t texels = static_cast<std::size_t>(size) * size;
        std::memset(plane, 0, texels);
        if (m_data == nullptr || floorValue < 2 || (wallValue != 0 && (wallValue < 2 || wallValue >= floorValue - 1)) ||
            (continueValue != 0 && (scratch == nullptr || continueValue < 2 || continueValue >= floorValue - 1 || continueValue == wallValue)))
            return false;
        std::int32_t lo = 0, hi = -1;
        if (!BandUnits(floorY, floorHalf, lo, hi))
            return false;
        const bool cont = continueValue != 0;
        // Floors up to kContinueStep outside the band are read too when the continuation is drawn.
        const std::int32_t ext = cont ? static_cast<std::int32_t>(kContinueStep) : 0;
        const std::int32_t extLo = lo - ext, extHi = hi + ext;
        const std::uint32_t extRange = static_cast<std::uint32_t>(extHi - extLo);
        const std::int32_t step = static_cast<std::int32_t>(kContinueStep);
        const std::int64_t S = static_cast<std::int64_t>(size);
        const std::int64_t x0 = westX, x1 = static_cast<std::int64_t>(westX) + S, z0 = static_cast<std::int64_t>(northZ) - S, z1 = northZ;
        const std::int64_t n = static_cast<std::int64_t>(m_header.chunksPerAxis);
        const std::int64_t world = n * 32;
        if (x1 <= 0 || z1 <= 0 || x0 >= world || z0 >= world)
            return false;
        const std::int64_t cx0 = x0 < 0 ? 0 : (x0 >> 5), cz0 = z0 < 0 ? 0 : (z0 >> 5);
        const std::int64_t cx1 = ((x1 > world ? world : x1) - 1) >> 5, cz1 = ((z1 > world ? world : z1) - 1) >> 5;
        const std::uint8_t edgeMark = static_cast<std::uint8_t>(floorValue - 1);   // temporary, edge floors
        const bool walls = wallValue != 0;
        std::uint8_t rowFlags[kMaxFillSize];
        std::memset(rowFlags, 0, size);
        if (cont)
            std::memset(scratch, 0, texels);
        bool any = false;

        // Pass 1: the floors in the band (edge floors marked when walls are drawn); with the
        // continuation also the zone bits of the floors near the band's ends and of the floors just
        // outside it (scratch).
        for (std::int64_t cz = cz0; cz <= cz1; ++cz)
            for (std::int64_t cx = cx0; cx <= cx1; ++cx)
            {
                const std::uint8_t* c = Chunk(static_cast<std::int32_t>(cx), static_cast<std::int32_t>(cz));
                if (c == nullptr)
                    continue;
                if (static_cast<std::int32_t>(Rd16(c + 2)) < extLo || static_cast<std::int32_t>(Rd16(c)) > extHi)
                    continue;                               // the chunk's heights miss the band
                const std::int64_t baseX = cx << 5, baseZ = cz << 5;
                std::int64_t r0 = z0 - baseZ, r1 = z1 - baseZ;
                if (r0 < 0)
                    r0 = 0;
                if (r1 > 32)
                    r1 = 32;
                const std::uint8_t* data = c + kChunkHeadBytes;
                for (std::int64_t r = r0; r < r1; ++r)
                {
                    const std::size_t rowIndex = static_cast<std::size_t>(static_cast<std::int64_t>(northZ) - 1 - (baseZ + r));
                    std::uint8_t* row = plane + rowIndex * size;
                    std::uint8_t* sc = cont ? scratch + rowIndex * size : nullptr;
                    std::uint8_t flags = 0;
                    const std::uint8_t* p = data + Rd16(c + 8 + 2 * r);
                    const std::uint8_t* const e = data + Rd16(c + 8 + 2 * (r + 1));
                    while (p < e)
                    {
                        // a strand (validated in Open): x0 | edges << 5, len, h0 | 1 << 13, deltas, edge mask
                        const std::uint32_t sx = p[0] & 31u, len = p[1];
                        const bool hasEdges = (p[0] & 32u) != 0;
                        const std::int32_t h0 = static_cast<std::int32_t>(Rd16(p + 2) & 0x1FFFu);
                        const std::uint8_t* deltas = p + 4;
                        const std::uint8_t* edges = hasEdges ? deltas + len / 2 : nullptr;
                        p += 4 + len / 2 + (hasEdges ? (len + 7) / 8 : 0);
                        // deltas are -8..7: the strand's heights lie in [h0 - 8 (len-1), h0 + 7 (len-1)]
                        const std::int32_t span = static_cast<std::int32_t>(len) - 1;
                        if (h0 + 7 * span < extLo || h0 - 8 * span > extHi)
                            continue;
                        const std::int64_t first = baseX + sx;          // world x of cell 0
                        const std::int64_t kEnd = x1 - first < static_cast<std::int64_t>(len) ? x1 - first : static_cast<std::int64_t>(len);
                        const std::int64_t kBegin = x0 > first ? x0 - first : 0;
                        if (kBegin >= kEnd)
                            continue;
                        std::int32_t h = h0;
                        for (std::int64_t k = 1; k <= kBegin; ++k)
                            h += Delta(deltas, k - 1);
                        std::uint8_t* t = row + (first + kBegin - x0);
                        for (std::int64_t k = kBegin;; ++t)
                        {
                            if (static_cast<std::uint32_t>(h - extLo) <= extRange)
                            {
                                if (h >= lo && h <= hi)
                                {
                                    if (cont)
                                    {
                                        const std::uint8_t zone = static_cast<std::uint8_t>((hi - h <= step ? kZoneTop : 0) | (h - lo <= step ? kZoneBottom : 0));
                                        sc[t - row] |= zone;
                                        flags |= zone != 0 ? kRowZone : 0;
                                    }
                                    if (walls && *t != floorValue && edges != nullptr && ((edges[k >> 3] >> (k & 7)) & 1) != 0)
                                    {
                                        *t = edgeMark;
                                        flags |= kRowEdge;
                                    }
                                    else
                                        *t = floorValue;
                                    any = true;
                                }
                                else
                                {
                                    sc[t - row] |= h > hi ? kNearAbove : kNearBelow;   // only reached with cont
                                    flags |= kRowNear;
                                }
                            }
                            if (++k >= kEnd)
                                break;
                            h += Delta(deltas, k - 1);
                        }
                    }
                    rowFlags[rowIndex] |= flags;
                }
            }
        if (!any)
            return false;
        const int Si = static_cast<int>(size);
        const __m128i zero = _mm_setzero_si128();
        // Pass 2: the continuation. An empty texel whose cell has a floor just above (below) the band
        // continues the plan when an 8-neighbour has an in-band floor near the band's top (bottom): a
        // ramp or stair leaving the band, at most 2 * kContinueStep (4 m) between the two floors.
        if (cont)
        {
            const __m128i three = _mm_set1_epi8(3), contVec = _mm_set1_epi8(static_cast<char>(continueValue));
            // 2a. bits 4..5 = the zone bits of the texel and its west and east neighbours
            for (int r = 0; r < Si; ++r)
            {
                if ((rowFlags[r] & kRowZone) == 0)
                    continue;
                std::uint8_t* s = scratch + static_cast<std::size_t>(r) * size;
                s[0] = static_cast<std::uint8_t>(s[0] | (((s[0] | (Si > 1 ? s[1] : 0)) & 3) << 4));
                int c = 1;
                for (; c + 17 <= Si; c += 16)
                {
                    const __m128i h = _mm_and_si128(_mm_or_si128(_mm_or_si128(Load(s + c - 1), Load(s + c)), Load(s + c + 1)), three);
                    Store(s + c, _mm_or_si128(Load(s + c), _mm_slli_epi16(h, 4)));
                }
                for (; c < Si; ++c)
                    s[c] = static_cast<std::uint8_t>(s[c] | (((s[c - 1] | s[c] | (c + 1 < Si ? s[c + 1] : 0)) & 3) << 4));
            }
            // 2b. rows with floors just outside the band: the 3x3 zone against the texel's own bits
            for (int r = 0; r < Si; ++r)
            {
                if ((rowFlags[r] & kRowNear) == 0)
                    continue;
                const std::uint8_t* s = scratch + static_cast<std::size_t>(r) * size;
                const std::uint8_t* up = r > 0 ? s - Si : kZeroRow;
                const std::uint8_t* down = r + 1 < Si ? s + Si : kZeroRow;
                std::uint8_t* row = plane + static_cast<std::size_t>(r) * size;
                int c = 0;
                for (; c + 16 <= Si; c += 16)
                {
                    const __m128i self = Load(s + c);
                    const __m128i zone = _mm_and_si128(_mm_srli_epi16(_mm_or_si128(_mm_or_si128(Load(up + c), self), Load(down + c)), 4), three);
                    const __m128i hit = _mm_and_si128(_mm_and_si128(_mm_srli_epi16(self, 2), three), zone);
                    const __m128i p = Load(row + c);
                    const __m128i sel = _mm_andnot_si128(_mm_cmpeq_epi8(hit, zero), _mm_cmpeq_epi8(p, zero));
                    Store(row + c, _mm_or_si128(p, _mm_and_si128(sel, contVec)));
                }
                for (; c < Si; ++c)
                {
                    const unsigned zone = ((up[c] | s[c] | down[c]) >> 4) & 3u, own = (s[c] >> 2) & 3u;
                    if (row[c] == 0 && (zone & own) != 0)
                        row[c] = continueValue;
                }
            }
        }
        // Pass 3: walls, the empty texels 8-adjacent to an edge floor; then the edge floors become floors.
        if (walls)
        {
            const __m128i edgeVec = _mm_set1_epi8(static_cast<char>(edgeMark)), wallVec = _mm_set1_epi8(static_cast<char>(wallValue)),
                          floorVec = _mm_set1_epi8(static_cast<char>(floorValue));
            alignas(16) std::uint8_t marks[kMaxFillSize + 32];   // marks[1 + c]: 0xFF at an edge floor, 0 at both ends
            for (int r = 0; r < Si; ++r)
            {
                if ((rowFlags[r] & kRowEdge) == 0)
                    continue;
                std::uint8_t* row = plane + static_cast<std::size_t>(r) * size;
                marks[0] = 0;
                int c = 0;
                for (; c + 16 <= Si; c += 16)
                    Store(marks + 1 + c, _mm_cmpeq_epi8(Load(row + c), edgeVec));
                for (; c < Si; ++c)
                    marks[1 + c] = row[c] == edgeMark ? 0xFF : 0;
                std::memset(marks + 1 + Si, 0, 17);
                for (int dr = (r > 0 ? -1 : 0); dr <= (r + 1 < Si ? 1 : 0); ++dr)
                {
                    std::uint8_t* q = row + static_cast<std::ptrdiff_t>(dr) * Si;
                    c = 0;
                    for (; c + 16 <= Si; c += 16)
                    {
                        const __m128i near3 = _mm_or_si128(_mm_or_si128(Load(marks + c), Load(marks + c + 1)), Load(marks + c + 2));
                        const __m128i v = Load(q + c);
                        const __m128i sel = _mm_and_si128(near3, _mm_cmpeq_epi8(v, zero));
                        Store(q + c, _mm_or_si128(v, _mm_and_si128(sel, wallVec)));
                    }
                    for (; c < Si; ++c)
                        if (q[c] == 0 && (marks[c] | marks[c + 1] | marks[c + 2]) != 0)
                            q[c] = wallValue;
                }
                c = 0;
                for (; c + 16 <= Si; c += 16)
                {
                    const __m128i v = Load(row + c);
                    const __m128i sel = _mm_cmpeq_epi8(v, edgeVec);
                    Store(row + c, _mm_or_si128(_mm_andnot_si128(sel, v), _mm_and_si128(sel, floorVec)));
                }
                for (; c < Si; ++c)
                    if (row[c] == edgeMark)
                        row[c] = floorValue;
            }
        }
        return true;
    }

    bool CheckBuild(const Header& header, std::string& reason)
    {
        if (header.gameBuild == kExpectedBuild && header.dataVersion == kExpectedData)
            return true;
        char text[160];
        std::snprintf(text, sizeof(text), "wrong build (file %u data %u, mod %u data %u)", header.gameBuild, header.dataVersion,
            kExpectedBuild, kExpectedData);
        reason = text;
        return false;
    }

    // ================================================================== near mask

    namespace
    {
        // 16 texels of an RGBA8 raster -> 16 bytes: 0 for a trail cell (R == 255), 255 otherwise.
        inline __m128i SeedBytes(const std::uint8_t* rgba)
        {
            const __m128i red = _mm_set1_epi32(0xFF);
            const __m128i a = _mm_and_si128(_mm_loadu_si128(reinterpret_cast<const __m128i*>(rgba)), red);
            const __m128i b = _mm_and_si128(_mm_loadu_si128(reinterpret_cast<const __m128i*>(rgba + 16)), red);
            const __m128i c = _mm_and_si128(_mm_loadu_si128(reinterpret_cast<const __m128i*>(rgba + 32)), red);
            const __m128i d = _mm_and_si128(_mm_loadu_si128(reinterpret_cast<const __m128i*>(rgba + 48)), red);
            const __m128i r = _mm_packus_epi16(_mm_packs_epi32(a, b), _mm_packs_epi32(c, d));
            const __m128i ones = _mm_set1_epi8(static_cast<char>(0xFF));
            return _mm_xor_si128(_mm_cmpeq_epi8(r, ones), ones);
        }

        inline int Low(int a, int b) { return a < b ? a : b; }

        // One chamfer pass's step from the finished neighbour row: row[x] = min(row[x], n[x] + 5,
        // n[x - 1] + 7, n[x + 1] + 7) for x0..x1 (saturating at 255).
        void RowStep(std::uint8_t* row, const std::uint8_t* n, int x0, int x1)
        {
            row[x0] = static_cast<std::uint8_t>(Low(row[x0], Low(n[x0] + 5, x0 < x1 ? n[x0 + 1] + 7 : 255)));
            int x = x0 + 1;
            const __m128i five = _mm_set1_epi8(5), seven = _mm_set1_epi8(7);
            for (; x + 16 <= x1; x += 16)
            {
                const __m128i s = _mm_adds_epu8(_mm_loadu_si128(reinterpret_cast<const __m128i*>(n + x)), five);
                const __m128i w = _mm_adds_epu8(_mm_loadu_si128(reinterpret_cast<const __m128i*>(n + x - 1)), seven);
                const __m128i e = _mm_adds_epu8(_mm_loadu_si128(reinterpret_cast<const __m128i*>(n + x + 1)), seven);
                __m128i* p = reinterpret_cast<__m128i*>(row + x);
                _mm_storeu_si128(p, _mm_min_epu8(_mm_loadu_si128(p), _mm_min_epu8(s, _mm_min_epu8(w, e))));
            }
            for (; x < x1; ++x)
                row[x] = static_cast<std::uint8_t>(Low(row[x], Low(n[x] + 5, Low(n[x - 1] + 7, n[x + 1] + 7))));
            if (x1 > x0)
                row[x1] = static_cast<std::uint8_t>(Low(row[x1], Low(n[x1] + 5, n[x1 - 1] + 7)));
        }
    }

    bool MaskNear(const std::uint8_t* trailRgba, std::uint32_t size, float radius, std::uint8_t* plane, std::uint8_t* dist)
    {
        if (trailRgba == nullptr || plane == nullptr || dist == nullptr || size == 0 || size > 4096 || !(radius >= 0.0f))
            return false;
        const std::size_t texels = static_cast<std::size_t>(size) * size;
        // Chamfer 5-7 in units of 1/5 m, capped at 255 (51 m): radius <= 50 m.
        const float scaled = radius * 5.0f + 0.5f;
        const int limit = scaled >= 254.0f ? 254 : static_cast<int>(scaled);
        const int S = static_cast<int>(size);
        // the seeds (dist 0 on trail cells, 255 elsewhere) and their bounding box
        int minX = S, maxX = -1, minY = S, maxY = -1;
        const __m128i zero = _mm_setzero_si128();
        for (int y = 0; y < S; ++y)
        {
            const std::uint8_t* src = trailRgba + static_cast<std::size_t>(y) * size * 4;
            std::uint8_t* row = dist + static_cast<std::size_t>(y) * size;
            int seeds = 0, x = 0;
            for (; x + 16 <= S; x += 16)
            {
                const __m128i v = SeedBytes(src + static_cast<std::size_t>(x) * 4);
                _mm_storeu_si128(reinterpret_cast<__m128i*>(row + x), v);
                seeds |= _mm_movemask_epi8(_mm_cmpeq_epi8(v, zero));
            }
            for (; x < S; ++x)
            {
                row[x] = src[static_cast<std::size_t>(x) * 4] == 255 ? 0 : 255;
                seeds |= row[x] == 0 ? 1 : 0;
            }
            if (seeds == 0)
                continue;
            int first = 0, last = S - 1;
            while (row[first] != 0)
                ++first;
            while (row[last] != 0)
                --last;
            minX = first < minX ? first : minX;
            maxX = last > maxX ? last : maxX;
            minY = y < minY ? y : minY;
            maxY = y;
        }
        if (maxY < 0)
        {
            std::memset(plane, 0, texels);
            return false;
        }
        // Every texel outside the box grown by limit/5 + 1 is farther than the limit (chamfer >= 5 *
        // the larger axis distance). Inside it the distance is exact: a chamfer path between two texels
        // stays inside their bounding rectangle.
        const int reach = limit / 5 + 1;
        const int x0 = minX - reach < 0 ? 0 : minX - reach, x1 = maxX + reach >= S ? S - 1 : maxX + reach;
        const int y0 = minY - reach < 0 ? 0 : minY - reach, y1 = maxY + reach >= S ? S - 1 : maxY + reach;
        if (y0 > 0)
            std::memset(plane, 0, static_cast<std::size_t>(y0) * size);
        if (y1 + 1 < S)
            std::memset(plane + static_cast<std::size_t>(y1 + 1) * size, 0, static_cast<std::size_t>(S - 1 - y1) * size);
        // Each pass: first the step from the finished row before (vertical and diagonal), then one
        // sweep along the row (horizontal). The same result as the usual raster-order chamfer passes.
        for (int y = y0; y <= y1; ++y)                      // forward: north-west, north, north-east; then west
        {
            std::uint8_t* row = dist + static_cast<std::size_t>(y) * size;
            if (y > y0)
                RowStep(row, row - size, x0, x1);
            int prev = row[x0];
            for (int x = x0 + 1; x <= x1; ++x)
            {
                prev = Low(row[x], prev + 5);
                row[x] = static_cast<std::uint8_t>(prev);
            }
        }
        bool any = false;
        const __m128i lim = _mm_set1_epi8(static_cast<char>(limit));
        for (int y = y1; y >= y0; --y)                      // backward: south-east, south, south-west; then east; then mask
        {
            std::uint8_t* row = dist + static_cast<std::size_t>(y) * size;
            if (y < y1)
                RowStep(row, row + size, x0, x1);
            int prev = row[x1];
            for (int x = x1 - 1; x >= x0; --x)
            {
                prev = Low(row[x], prev + 5);
                row[x] = static_cast<std::uint8_t>(prev);
            }
            std::uint8_t* out = plane + static_cast<std::size_t>(y) * size;
            if (x0 > 0)
                std::memset(out, 0, static_cast<std::size_t>(x0));
            if (x1 + 1 < S)
                std::memset(out + x1 + 1, 0, static_cast<std::size_t>(S - 1 - x1));
            int x = x0, kept = 0;
            for (; x + 16 <= x1 + 1; x += 16)
            {
                const __m128i d = _mm_loadu_si128(reinterpret_cast<const __m128i*>(row + x));
                const __m128i inside = _mm_cmpeq_epi8(_mm_min_epu8(d, lim), d); // d <= limit
                __m128i* p = reinterpret_cast<__m128i*>(out + x);
                const __m128i v = _mm_and_si128(_mm_loadu_si128(p), inside);
                _mm_storeu_si128(p, v);
                kept |= _mm_movemask_epi8(_mm_cmpeq_epi8(v, zero)) ^ 0xFFFF;
            }
            for (; x <= x1; ++x)
            {
                const std::uint8_t v = row[x] > limit ? 0 : out[x];
                out[x] = v;
                kept |= v;
            }
            any = any || kept != 0;
        }
        return any;
    }

    // ================================================================== config

    const char* ModeName(Mode mode)
    {
        switch (mode)
        {
        case Mode::Off: return "off";
        case Mode::Near: return "near";
        default: return "full";
        }
    }

    Mode ParseMode(const std::string& text, bool* valid)
    {
        std::string t;
        for (char ch : text)
            if (!std::isspace(static_cast<unsigned char>(ch)) && ch != '"')
                t.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
        if (valid != nullptr)
            *valid = true;
        if (t == "full" || t == "on" || t == "true" || t == "1")
            return Mode::Full;
        if (t == "near")
            return Mode::Near;
        if (t == "off" || t == "false" || t == "0" || t == "none")
            return Mode::Off;
        if (valid != nullptr)
            *valid = false;
        return Mode::Full;
    }

    // ================================================================== file load

    void ValidateBytes(std::vector<std::uint8_t> bytes, LoadResult& out)
    {
        Reader reader;
        const char* error = "invalid";
        if (!reader.Open(bytes.data(), bytes.size(), &error))
        {
            out.kind = LoadResult::Kind::Invalid;
            out.reason = error;
            return;
        }
        out.header = reader.Head();
        std::string reason;
        if (!CheckBuild(out.header, reason))
        {
            out.kind = LoadResult::Kind::WrongBuild;
            out.reason = reason;
            return;
        }
        out.kind = LoadResult::Kind::Ok;
        out.reason.clear();
        out.bytes = std::move(bytes);
    }

    void LoadFile(const std::vector<std::string>& candidates, LoadResult& out)
    {
        LARGE_INTEGER t0{}, t1{};
        QueryPerformanceCounter(&t0);
        out = LoadResult{};
        out.reason = "file not found";
        for (const std::string& path : candidates)
        {
            const HANDLE file = CreateFileA(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
            if (file == INVALID_HANDLE_VALUE)
            {
                const DWORD error = GetLastError();
                if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND || error == ERROR_INVALID_NAME)
                    continue;
                out.kind = LoadResult::Kind::ReadError;
                out.file = FileNameOf(path);
                char text[64];
                std::snprintf(text, sizeof(text), "cannot open (error %lu)", static_cast<unsigned long>(error));
                out.reason = text;
                break;
            }
            out.file = FileNameOf(path);
            LARGE_INTEGER fileSize{};
            std::vector<std::uint8_t> bytes;
            bool ok = GetFileSizeEx(file, &fileSize) != 0;
            if (!ok)
                out.reason = "cannot read the size";
            else if (fileSize.QuadPart < static_cast<LONGLONG>(kHeaderBytes) || fileSize.QuadPart > static_cast<LONGLONG>(kMaxFileBytes))
            {
                ok = false;
                char text[64];
                std::snprintf(text, sizeof(text), "size %lld bytes", static_cast<long long>(fileSize.QuadPart));
                out.kind = LoadResult::Kind::Invalid;
                out.reason = text;
                CloseHandle(file);
                break;
            }
            if (ok)
            {
                bytes.resize(static_cast<std::size_t>(fileSize.QuadPart));
                std::size_t done = 0;
                while (ok && done < bytes.size())
                {
                    const std::size_t left = bytes.size() - done;
                    const DWORD want = left > (1u << 24) ? (1u << 24) : static_cast<DWORD>(left);
                    DWORD got = 0;
                    if (!ReadFile(file, bytes.data() + done, want, &got, nullptr) || got == 0)
                    {
                        ok = false;
                        out.reason = "short read";
                    }
                    done += got;
                }
            }
            CloseHandle(file);
            if (!ok)
            {
                out.kind = LoadResult::Kind::ReadError;
                break;
            }
            ValidateBytes(std::move(bytes), out);
            break;
        }
        QueryPerformanceCounter(&t1);
        out.ms = QpcMs(t0, t1);
    }

    std::size_t FormatLoadLine(char* out, std::size_t size, const LoadResult& result, Mode mode)
    {
        if (result.kind == LoadResult::Kind::Ok)
            return Format(out, size,
                "[Minimap] cave layout ready | mode=%s | file=%s (%.1f MB, %u chunks, %u floor cells) | build=%u data=%u | load=%.0f ms",
                ModeName(mode), result.file.c_str(), result.bytes.size() / (1024.0 * 1024.0), result.header.chunkCount,
                result.header.floorCount, result.header.gameBuild, result.header.dataVersion, result.ms);
        const char* kind = result.kind == LoadResult::Kind::Missing ? "missing" : result.kind == LoadResult::Kind::ReadError ? "read error" :
            result.kind == LoadResult::Kind::WrongBuild ? "wrong build" : "invalid";
        if (result.kind == LoadResult::Kind::WrongBuild)
            return Format(out, size, "[Minimap] cave layout unavailable | reason=%s | file=%s | mode=%s | the cave view shows the trail only",
                result.reason.c_str(), result.file.c_str(), ModeName(mode));
        if (result.kind == LoadResult::Kind::Missing)
            return Format(out, size, "[Minimap] cave layout unavailable | reason=%s (%s) | mode=%s | the cave view shows the trail only", kind,
                kFileName, ModeName(mode));
        return Format(out, size, "[Minimap] cave layout unavailable | reason=%s (%s) | file=%s | mode=%s | the cave view shows the trail only",
            kind, result.reason.c_str(), result.file.c_str(), ModeName(mode));
    }

    std::int32_t NearFirstBand(float floorY)
    {
        return MinimapCaveMap::BandOf(floorY) - 32;
    }

    void MarkNearTiles(const MinimapCaveMap::RasterWindow& window, const MinimapCaveMap::TrailStore& trail, std::uint64_t* tiles)
    {
        constexpr int kTile = static_cast<int>(kNearTile), kTiles = static_cast<int>(kNearTiles);
        constexpr int kReach = static_cast<int>(kNearRadius) / kTile, kWide = kTiles + 2 * kReach;
        static_assert(kNearScratch == static_cast<std::uint32_t>(kTiles * kTiles + kWide * kWide), "tiles");
        std::uint64_t* const walked = tiles + kTiles * kTiles;   // the window's tiles and kReach more on every side
        std::fill(tiles, tiles + kNearScratch, std::uint64_t{ 0 });
        const int firstBand = NearFirstBand(window.floorY);
        for (const MinimapCaveMap::Chunk& chunk : trail.chunks())
        {
            // the texel of cell 0, counted from the first tile of `walked`; rows go down
            const int col0 = chunk.cx * 32 - window.westX + kReach * kTile, row0 = window.northZ - 1 - chunk.cz * 32 + kReach * kTile;
            if (col0 + 31 < 0 || col0 >= kWide * kTile || row0 < 0 || row0 - 31 >= kWide * kTile)
                continue;
            const std::uint64_t band = std::uint64_t{ 1 } << (std::min)((std::max)(chunk.band - firstBand, 0), 63);
            for (int z = 0; z < 32; ++z)
            {
                const int row = row0 - z;
                if (row < 0 || row >= kWide * kTile)
                    continue;
                std::uint32_t cells = static_cast<std::uint32_t>(chunk.bits[z >> 1] >> ((z & 1) * 32));
                for (int col = col0; cells != 0; ++col, cells >>= 1)
                    if ((cells & 1u) != 0 && col >= 0 && col < kWide * kTile)
                        walked[(row / kTile) * kWide + col / kTile] |= band | (band << 1) | (band >> 1);
            }
        }
        for (int row = 0; row < kWide; ++row)
            for (int col = 0; col < kWide; ++col)
            {
                const std::uint64_t bands = walked[row * kWide + col];
                if (bands == 0)
                    continue;
                for (int r = (std::max)(row - 2 * kReach, 0); r <= (std::min)(row, kTiles - 1); ++r)
                    for (int c = (std::max)(col - 2 * kReach, 0); c <= (std::min)(col, kTiles - 1); ++c)
                    {
                        const int dr = r + kReach - row, dc = c + kReach - col;
                        if (dr * dr + dc * dc <= kReach * kReach)
                            tiles[r * kTiles + c] |= bands;
                    }
            }
    }

    // ================================================================== provider

    Provider::Provider() = default;

    Provider::~Provider()
    {
        Shutdown(INFINITE);
    }

    bool Provider::FillPlan(const MinimapCaveMap::RasterWindow& window, std::uint8_t* plane)
    {
        const std::size_t texels = static_cast<std::size_t>(window.size) * window.size;
        if (window.size == 0 || texels > m_plan.size() || texels > m_dist.size())
        {
            // Not the raster's size (tests): no cache and no continuation (it needs the scratch).
            return m_reader.Fill(window.westX, window.northZ, window.size, window.floorY, window.floorHalf, plane, kFloorValue, kWallValue);
        }
        PlanKey key;
        key.westX = window.westX;
        key.northZ = window.northZ;
        key.size = window.size;
        key.bandOk = BandUnits(window.floorY, window.floorHalf, key.lo, key.hi);
        if (!m_planValid || !(key == m_planKey))
        {
            // m_dist is Fill's scratch here; MaskNear rewrites all of it before it reads it.
            m_planAny = m_reader.Fill(window.westX, window.northZ, window.size, window.floorY, window.floorHalf, m_plan.data(), kFloorValue,
                kWallValue, kContinueValue, m_dist.data());
            m_planKey = key;
            m_planValid = true;
            ++m_planFills;
        }
        else
            ++m_planHits;
        std::memcpy(plane, m_plan.data(), texels);
        return m_planAny;
    }

    bool Provider::Fill(const MinimapCaveMap::RasterWindow& window, std::uint8_t* plane)
    {
        return FillWithTrail(window, nullptr, plane);
    }

    bool Provider::FillWithTrail(const MinimapCaveMap::RasterWindow& window, const std::uint8_t* trailRgba, std::uint8_t* plane)
    {
        const Mode mode = GetMode();
        if (mode == Mode::Off || GetState() != State::Ready || plane == nullptr)
            return false;
        if (mode == Mode::Near)
        {
            const std::size_t texels = static_cast<std::size_t>(window.size) * window.size;
            if (trailRgba == nullptr || m_dist.size() < texels)
                return false;                               // no trail known: nothing is near
            if (!FillPlan(window, plane))
                return false;
            return MaskNear(trailRgba, window.size, kNearRadius, plane, m_dist.data());
        }
        return FillPlan(window, plane);
    }

    bool Provider::FillLevels(const MinimapCaveMap::RasterWindow& window, const MinimapCaveMap::TrailStore& trail,
        const MinimapCaveMap::LevelPlanes& planes)
    {
        const Mode mode = GetMode();
        if (mode == Mode::Off || GetState() != State::Ready)
            return false;
        if (mode != Mode::Near)
            return m_reader.FillLevels(window, planes);
        if (m_tiles.empty() || window.size > kNearTiles * kNearTile)
            return false;
        MarkNearTiles(window, trail, m_tiles.data());
        return m_reader.FillLevels(window, planes, m_tiles.data());
    }

    MinimapCaveMap::PlanEvidence Provider::Probe(float x, float y, float z) const
    {
        return GetMode() != Mode::Off && GetState() == State::Ready ? m_reader.Probe(x, y, z) : MinimapCaveMap::PlanEvidence{};
    }

    void Provider::AllocateBuffers()
    {
        // Update thread, before the loader starts (or the test adopts a file): Fill never allocates.
        const std::size_t texels = static_cast<std::size_t>(MinimapCaveMap::kRasterSize) * MinimapCaveMap::kRasterSize;
        if (m_dist.size() < texels)
            m_dist.assign(texels, 0);
        if (m_plan.size() < texels)
            m_plan.assign(texels, 0);
        m_tiles.assign(kNearScratch, 0);
        DropPlan();
    }

    void Provider::DropPlan()
    {
        m_planValid = false;
        m_planAny = false;
        m_planKey = PlanKey{};
    }

    bool Provider::Changed()
    {
        return m_changed.exchange(false);
    }

    const char* Provider::Status() const
    {
        const Mode mode = GetMode();
        if (mode == Mode::Off)
            return "off";
        const bool nearMode = mode == Mode::Near;
        switch (GetState())
        {
        case State::Ready: return nearMode ? "near" : "full";
        case State::Loading: return nearMode ? "near (loading)" : "full (loading)";
        case State::Failed: return "unavailable";
        default: return nearMode ? "near (not loaded)" : "full (not loaded)";
        }
    }

    void Provider::SetMode(Mode mode)
    {
        const int previous = m_mode.exchange(static_cast<int>(mode));
        if (previous != static_cast<int>(mode))
            m_changed.store(true);
    }

    void Provider::Publish(LoadResult& result)
    {
        // Loader thread (or AdoptForTest): everything is written before the state turns Ready.
        FormatLoadLine(m_line, sizeof(m_line), result, GetMode());
        if (result.kind == LoadResult::Kind::Ok)
        {
            m_bytes.swap(result.bytes);
            const char* error = nullptr;
            if (m_reader.Open(m_bytes.data(), m_bytes.size(), &error, false))
            {
                m_state.store(static_cast<int>(State::Ready));
                m_changed.store(true);
            }
            else
            {
                m_bytes.clear();
                m_bytes.shrink_to_fit();
                Format(m_line, sizeof(m_line), "[Minimap] cave layout unavailable | reason=invalid (%s) | mode=%s | the cave view shows the trail only",
                    error != nullptr ? error : "?", ModeName(GetMode()));
                m_state.store(static_cast<int>(State::Failed));
            }
        }
        else
            m_state.store(static_cast<int>(State::Failed));
        m_lineReady.store(true);
    }

    unsigned long __stdcall Provider::LoaderThread(void* self)
    {
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_LOWEST);
        Provider& p = *static_cast<Provider*>(self);
        // An exception escaping this thread would end the game process.
        try
        {
            LoadResult result;
            LoadFile(p.m_candidates, result);
            p.Publish(result);
        }
        catch (...)
        {
            Format(p.m_line, sizeof(p.m_line), "[Minimap] cave layout unavailable | reason=exception while loading | mode=%s | the cave view shows the trail only",
                ModeName(p.GetMode()));
            p.m_state.store(static_cast<int>(State::Failed));
            p.m_lineReady.store(true);
        }
        return 0;
    }

    bool Provider::StartLoad(const std::vector<std::string>& candidates)
    {
        if (GetMode() == Mode::Off || GetState() != State::Idle || m_thread != nullptr)
            return false;
        AllocateBuffers();
        m_candidates = candidates;
        m_state.store(static_cast<int>(State::Loading));
        m_thread = CreateThread(nullptr, 0, &Provider::LoaderThread, this, 0, nullptr);
        if (m_thread == nullptr)
        {
            Format(m_line, sizeof(m_line), "[Minimap] cave layout unavailable | reason=no loader thread (error %lu) | mode=%s | the cave view shows the trail only",
                static_cast<unsigned long>(GetLastError()), ModeName(GetMode()));
            m_state.store(static_cast<int>(State::Failed));
            m_lineReady.store(true);
            return false;
        }
        return true;
    }

    bool Provider::TakeLine(char* out, std::size_t size)
    {
        if (out == nullptr || size == 0 || !m_lineReady.load() || m_line[0] == '\0')
            return false;
        if (!m_lineReady.exchange(false))
            return false;
        Format(out, size, "%s", m_line);
        return true;
    }

    bool Provider::AdoptForTest(std::vector<std::uint8_t> bytes, std::string& error)
    {
        if (GetState() != State::Idle || m_thread != nullptr)
        {
            error = "already loaded";
            return false;
        }
        AllocateBuffers();
        LoadResult result;
        result.file = kFileName;
        ValidateBytes(std::move(bytes), result);
        Publish(result);
        if (GetState() != State::Ready)
        {
            error = result.reason;
            return false;
        }
        return true;
    }

    bool Provider::Shutdown(std::uint32_t timeoutMs)
    {
        if (m_thread != nullptr)
        {
            if (WaitForSingleObject(m_thread, timeoutMs) != WAIT_OBJECT_0)
                return false;
            CloseHandle(m_thread);
            m_thread = nullptr;
        }
        m_state.store(static_cast<int>(State::Idle));       // Fill sees Idle first and stops using the file
        m_reader.Close();
        std::vector<std::uint8_t>().swap(m_bytes);
        std::vector<std::uint8_t>().swap(m_dist);
        std::vector<std::uint8_t>().swap(m_plan);
        std::vector<std::uint64_t>().swap(m_tiles);
        DropPlan();
        m_lineReady.store(false);
        return true;
    }
}
