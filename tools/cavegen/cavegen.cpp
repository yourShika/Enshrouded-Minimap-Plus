#define _CRT_SECURE_NO_WARNINGS
// cavegen.cpp - offline cave floor-plan generator for Enshrouded (game build 27410447).
//
// Reads the user's own local game files READ-ONLY:
//   enshrouded.kfc (KFC4 directory), enshrouded_NNN.dat (raw content), and the zstd-decompressed
//   kfc_resources blob that tools/mapdata/kfc_reader.js already cached (no zstd here).
// Decodes keen::VoxelWorldResource 509feadb level 6 (0.5 m voxels; port of voxdec.py), finds walkable
// floor cells at 1 m, and writes embervale_caves.bin (format EMCAVL01, FORMAT.md).
// Never writes into a Steam folder or into the <kfcDir>/<gameDir> folders (every output path is
// checked in canonical form, see the output guard).
//
// Modes:
//   cavegen verify  <kfcDir> <gameDir> <resCacheDir> <tilesDir> <out.txt>
//   cavegen gen     <kfcDir> <gameDir> <resCacheDir> <height.u16> <out.bin> [--threads N] [--tiles a,b,..|--rect tx0,tz0,tx1,tz1] [--minutes M] [--places]
//   cavegen report  <in.bin> <height.u16> <pois.tsv> <log_positions.txt> <pngDir> [--fill-bench]
//   cavegen guardtest <scratchDir>   (the output guard; writes only <scratchDir>\cavegen_guardtest)
//
// Build (x64 Native Tools prompt, repo root; tools/cavegen/README.md):
//   cl /nologo /O2 /EHsc /W4 /std:c++17 /I src tools\cavegen\cavegen.cpp src\rework\cave_layout.cpp /Fe:build\tools\cavegen.exe
// The file format and its reader are the minimap's own (src/rework/cave_layout.h), the Hollow Halls
// boxes are src/rework/cave_halls_table.h.

#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include "rework/cave_halls_table.h"
#include "rework/cave_layout.h"

namespace EmCave = MinimapCaveLayout;    // the minimap's own reader (src/rework/cave_layout.h)

using u8 = std::uint8_t;
using u16 = std::uint16_t;
using u32 = std::uint32_t;
using u64 = std::uint64_t;
using i32 = std::int32_t;
using i64 = std::int64_t;

[[noreturn]] static void Fail(const std::string& m) { throw std::runtime_error(m); }

static std::string Narrow(const std::wstring& w)
{
    if (w.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string s(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), &s[0], n, nullptr, nullptr);
    return s;
}

static double Now()
{
    using namespace std::chrono;
    return duration<double>(steady_clock::now().time_since_epoch()).count();
}

// ------------------------------------------------------------------ read-only file access

struct RoFile
{
    HANDLE h = INVALID_HANDLE_VALUE;
    u64 size = 0;
    std::wstring path;
    void Open(const std::wstring& p)
    {
        path = p;
        h = CreateFileW(p.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h == INVALID_HANDLE_VALUE) Fail("cannot open (read-only) " + Narrow(p));
        LARGE_INTEGER li;
        GetFileSizeEx(h, &li);
        size = (u64)li.QuadPart;
    }
    void Read(u64 off, void* dst, size_t n) const
    {
        if (off + n > size) Fail("read outside " + Narrow(path));
        u8* d = (u8*)dst;
        while (n)
        {
            DWORD want = (DWORD)std::min<size_t>(n, 1u << 30), got = 0;
            OVERLAPPED ov{};
            ov.Offset = (DWORD)off;
            ov.OffsetHigh = (DWORD)(off >> 32);
            if (!ReadFile(h, d, want, &got, &ov) || got == 0) Fail("short read " + Narrow(path));
            d += got; off += got; n -= got;
        }
    }
    ~RoFile() { if (h != INVALID_HANDLE_VALUE) CloseHandle(h); }
};

static std::vector<u8> ReadAll(const std::wstring& p)
{
    RoFile f;
    f.Open(p);
    std::vector<u8> v((size_t)f.size);
    if (!v.empty()) f.Read(0, v.data(), v.size());
    return v;
}

// ------------------------------------------------------------------ output guard
// Nothing is ever written into a Steam folder or into the game folders of this run
// (g_protected: the <kfcDir> and <gameDir> arguments, wherever the game is installed). Paths are
// compared in a canonical form: the full path (GetFullPathNameW), the \\?\ and \\.\ prefixes
// removed, lower case, and, up to the deepest part that exists, the final path
// (GetFinalPathNameByHandleW: a junction, symbolic link or subst drive resolves to its target).
// Network, UNC and device paths (\\server\share, \\?\UNC\..., \\localhost\C$\...) are refused
// outright. `cavegen guardtest <scratch>` checks the rules (tools/cavegen/README.md).

static std::vector<std::wstring> g_protected;   // canonical folders, no trailing backslash

static std::wstring Lower(std::wstring s)
{
    for (auto& c : s) c = (wchar_t)towlower(c);
    return s;
}

// Forward slashes -> backslashes; \\?\UNC\server -> \\server; \\?\x and \\.\x -> x.
static std::wstring StripPrefix(std::wstring s)
{
    for (auto& c : s) if (c == L'/') c = L'\\';
    const std::wstring l = Lower(s);
    if (l.rfind(L"\\\\?\\unc\\", 0) == 0) return L"\\\\" + s.substr(8);
    if (l.rfind(L"\\\\?\\", 0) == 0 || l.rfind(L"\\\\.\\", 0) == 0) return s.substr(4);
    return s;
}

static bool FullPath(const std::wstring& p, std::wstring& out)
{
    std::vector<wchar_t> buf(32768);
    const DWORD n = GetFullPathNameW(p.c_str(), (DWORD)buf.size(), buf.data(), nullptr);
    if (p.empty() || n == 0 || n >= buf.size()) return false;
    out.assign(buf.data(), n);
    return true;
}

static bool IsDrivePath(const std::wstring& s)
{
    return s.size() >= 3 && iswalpha(s[0]) && s[1] == L':' && s[2] == L'\\';
}

// The final path of the deepest existing part of the drive path s, plus the rest of s. Opens that
// folder (or file) with no access rights (a metadata query only); s itself when nothing resolves.
static std::wstring ResolveExisting(const std::wstring& s)
{
    std::wstring head = s, tail;
    while (head.size() > 3 && head.back() == L'\\') head.pop_back();
    for (;;)
    {
        if (GetFileAttributesW(head.c_str()) != INVALID_FILE_ATTRIBUTES) break;
        const size_t cut = head.find_last_of(L'\\');
        if (cut == std::wstring::npos || head.size() <= 3) return s;   // not even the drive root exists
        const size_t keep = cut == 2 ? 3 : cut;                          // "x:\" stays a root
        tail = head.substr(cut + 1) + (tail.empty() ? L"" : L"\\" + tail);
        head.resize(keep);
    }
    HANDLE h = CreateFileW(head.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                           FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (h == INVALID_HANDLE_VALUE) return s;
    std::vector<wchar_t> buf(32768);
    const DWORD n = GetFinalPathNameByHandleW(h, buf.data(), (DWORD)buf.size(), FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
    CloseHandle(h);
    if (n == 0 || n >= buf.size()) return s;
    std::wstring fin = StripPrefix(std::wstring(buf.data(), n));
    while (fin.size() > 3 && fin.back() == L'\\') fin.pop_back();
    if (tail.empty()) return fin;
    return fin.back() == L'\\' ? fin + tail : fin + L"\\" + tail;
}

// Lower-case canonical path without a trailing backslash ("" when p is no path at all).
static std::wstring CanonicalPath(const std::wstring& p)
{
    std::wstring full;
    if (!FullPath(p, full)) return L"";
    std::wstring s = Lower(StripPrefix(full));
    if (IsDrivePath(s)) s = Lower(ResolveExisting(s));
    while (s.size() > 3 && s.back() == L'\\') s.pop_back();
    return s;
}

static void ProtectFolder(const std::wstring& dir)
{
    const std::wstring c = CanonicalPath(dir);
    if (c.empty()) Fail("bad game folder " + Narrow(dir));
    g_protected.push_back(c);
}

// Why the lower-case path x must not be written, or "".
static std::string PathRefusal(const std::wstring& x)
{
    if (!IsDrivePath(x)) return "refusing a network, UNC or device path";
    if (x.find(L"steamapps") != std::wstring::npos || x.find(L"\\steam\\") != std::wstring::npos) return "refusing to write into a Steam folder";
    std::wstring t = x;
    while (t.size() > 3 && t.back() == L'\\') t.pop_back();
    for (const std::wstring& dir : g_protected)
    {
        const std::wstring root = dir.back() == L'\\' ? dir : dir + L"\\";
        if (t == dir || t.rfind(root, 0) == 0) return "refusing to write into the game folder";
    }
    return "";
}

// Why p must not be written, or "" when it may. The plain spelling is checked first, so a protected
// path is refused before anything there is looked at; then the resolved one (junctions, subst).
static std::string GuardRefusal(const std::wstring& p)
{
    std::wstring full;
    if (!FullPath(p, full)) return "bad output path";
    const std::string why = PathRefusal(Lower(StripPrefix(full)));
    if (!why.empty()) return why;
    return PathRefusal(CanonicalPath(p));
}

static void AssertWritable(const std::wstring& p)
{
    const std::string why = GuardRefusal(p);
    if (!why.empty()) Fail(why + " (" + Narrow(p) + ")");
}

static void WriteAll(const std::wstring& p, const void* data, size_t n)
{
    AssertWritable(p);
    std::wstring tmp = p + L".tmp";
    HANDLE h = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) Fail("cannot create " + Narrow(tmp));
    const u8* d = (const u8*)data;
    while (n)
    {
        DWORD w = 0, want = (DWORD)std::min<size_t>(n, 1u << 30);
        if (!WriteFile(h, d, want, &w, nullptr) || w == 0) { CloseHandle(h); Fail("write failed " + Narrow(tmp)); }
        d += w; n -= w;
    }
    CloseHandle(h);
    if (!MoveFileExW(tmp.c_str(), p.c_str(), MOVEFILE_REPLACE_EXISTING)) Fail("rename failed " + Narrow(p));
}

static u32 R32(const u8* p) { return EmCave::Rd32(p); }
static u16 R16(const u8* p) { return EmCave::Rd16(p); }
static u32 Crc(u32 c, const void* p, size_t n) { return EmCave::Crc32Update(c, (const u8*)p, n); }

// ------------------------------------------------------------------ KFC4 directory (port of kfc_reader.js, no zstd)

struct Kfc
{
    std::string version;
    struct Dat { u64 size; };
    std::vector<Dat> dats;
    struct Content { u8 key[16]; u32 offset; u16 flags; u16 dat; u64 reserved; };
    std::vector<Content> contents;   // sorted by key
    struct Resource { u8 guid[16]; u32 type, part, offset, size; };
    std::vector<Resource> resources;
    u64 decompressedSize = 0;
    std::wstring gameDir;
    std::vector<std::unique_ptr<RoFile>> datFiles;

    void Open(const std::wstring& kfcDir, const std::wstring& game)
    {
        gameDir = game;
        std::vector<u8> k = ReadAll(kfcDir + L"\\enshrouded.kfc");
        if (k.size() < 0x90 || std::memcmp(k.data(), "KFC4", 4) != 0) Fail("not a KFC4 directory");
        struct F { u32 at, entry; u64 abs, count; };
        F f[7] = { { 0x10, 1 }, { 0x18, 16 }, { 0x48, 16 }, { 0x50, 16 }, { 0x60, 32 }, { 0x68, 8 }, { 0x88, 20 } };
        for (auto& x : f)
        {
            i32 rel = (i32)R32(&k[x.at]);
            x.count = R32(&k[x.at + 4]);
            i64 abs = (i64)x.at + rel;
            if (abs < 0x90 || (u64)abs + x.count * x.entry > k.size()) Fail("kfc header field out of range");
            x.abs = (u64)abs;
        }
        version.assign((const char*)&k[f[0].abs], (size_t)f[0].count);
        for (u64 i = 0; i < f[1].count; ++i) dats.push_back({ *(const u64*)&k[f[1].abs + i * 16] });
        if (f[2].count != f[3].count || f[4].count != f[5].count) Fail("kfc count mismatch");
        contents.resize((size_t)f[2].count);
        for (u64 i = 0; i < f[2].count; ++i)
        {
            Content& c = contents[(size_t)i];
            std::memcpy(c.key, &k[f[2].abs + i * 16], 16);
            const u8* l = &k[f[3].abs + i * 16];
            c.offset = R32(l); c.flags = R16(l + 4); c.dat = R16(l + 6); c.reserved = *(const u64*)(l + 8);
        }
        std::sort(contents.begin(), contents.end(), [](const Content& a, const Content& b) { return std::memcmp(a.key, b.key, 16) < 0; });
        resources.resize((size_t)f[4].count);
        for (u64 i = 0; i < f[4].count; ++i)
        {
            Resource& r = resources[(size_t)i];
            const u8* kk = &k[f[4].abs + i * 32];
            std::memcpy(r.guid, kk, 16);
            r.type = R32(kk + 16); r.part = R32(kk + 20);
            const u8* l = &k[f[5].abs + i * 8];
            r.offset = R32(l); r.size = R32(l + 4);
        }
        for (u64 i = 0; i < f[6].count; ++i) decompressedSize += R32(&k[f[6].abs + i * 20 + 16]);
        datFiles.resize(dats.size());
    }

    const Content* Find(const u8* key) const
    {
        auto it = std::lower_bound(contents.begin(), contents.end(), key, [](const Content& a, const u8* k) { return std::memcmp(a.key, k, 16) < 0; });
        if (it == contents.end() || std::memcmp(it->key, key, 16) != 0) return nullptr;
        return &*it;
    }

    std::vector<u8> ReadContent(const u8* key)
    {
        const Content* c = Find(key);
        if (!c) Fail("content location missing");
        if (c->flags != 0) Fail("compressed content is not supported");
        if (c->reserved != 0) Fail("content location has unknown non-zero fields");
        const u32 size = R32(key);
        if (c->dat >= dats.size()) Fail("content dat index out of range");
        if ((u64)c->offset + size > dats[c->dat].size) Fail("content outside its dat");
        if (!datFiles[c->dat])
        {
            wchar_t name[64];
            swprintf(name, 64, L"\\enshrouded_%03u.dat", (unsigned)c->dat);
            datFiles[c->dat].reset(new RoFile());
            datFiles[c->dat]->Open(gameDir + name);
        }
        std::vector<u8> out(size);
        datFiles[c->dat]->Read(c->offset, out.data(), size);
        return out;
    }
};

// GUID 509feadb-4c60-425f-9c7c-deeefd9b6920 in MS mixed-endian byte order.
static const u8 kVoxelGuid[16] = { 0xdb, 0xea, 0x9f, 0x50, 0x60, 0x4c, 0x5f, 0x42, 0x9c, 0x7c, 0xde, 0xee, 0xfd, 0x9b, 0x69, 0x20 };
static const u32 kVoxelType = 0x75f48072u;

struct VoxelWorld
{
    Kfc kfc;
    std::vector<u8> res;      // resource bytes of 509feadb part 0
    u32 tileVoxels = 0, tilesX = 0, tilesZ = 0, tileCount = 0;
    u64 tableAt = 0;

    void Open(const std::wstring& kfcDir, const std::wstring& game, const std::wstring& resCacheDir, int level)
    {
        kfc.Open(kfcDir, game);
        // Cache key written by kfc_reader.js: the version string must match this kfc.
        std::vector<u8> key = ReadAll(resCacheDir + L"\\kfc_resources.dec.key.json");
        std::string ks(key.begin(), key.end());
        if (ks.find("\"" + kfc.version + "\"") == std::string::npos) Fail("resource cache is for another game version");
        if (ks.find(std::to_string(kfc.decompressedSize)) == std::string::npos) Fail("resource cache size key mismatch");
        const Kfc::Resource* r = nullptr;
        for (auto& x : kfc.resources)
            if (std::memcmp(x.guid, kVoxelGuid, 16) == 0 && x.type == kVoxelType && x.part == 0) { r = &x; break; }
        if (!r) Fail("VoxelWorldResource part 0 not found");
        RoFile dec;
        dec.Open(resCacheDir + L"\\kfc_resources.dec");
        if (dec.size != kfc.decompressedSize) Fail("resource cache size mismatch");
        res.resize(r->size);
        dec.Read(r->offset, res.data(), r->size);
        const u64 o = 4160 + (u64)level * 24;
        if (o + 24 > res.size()) Fail("level table out of range");
        tileVoxels = R32(&res[o]);
        tilesX = R32(&res[o + 8]);
        tilesZ = R32(&res[o + 12]);
        tileCount = R32(&res[o + 20]);
        const u64 relAt = o + 16;
        tableAt = relAt + (i64)(i32)R32(&res[relAt]);
        if (tileCount != tilesX * tilesZ || tableAt + 32ull * tileCount > res.size()) Fail("tile table out of range");
    }

    std::vector<u8> ReadTile(u32 i)
    {
        if (i >= tileCount) Fail("tile index out of range");
        return kfc.ReadContent(&res[tableAt + 32ull * i]);
    }
    u32 TileSize(u32 i) const { return R32(&res[tableAt + 32ull * i]); }
};

// ------------------------------------------------------------------ voxel codec (exact port of voxdec.py)

struct Payload { u32 off, len; };
struct BRun { u32 pos, c; bool nonUniform; u8 mat; i32 den; u32 firstPayload, payloads; };

struct BlockDec
{
    u32 a = 0;
    bool ok = false;
    bool error = false;      // python would raise (IndexError on a uniform literal)
    std::vector<BRun> runs;
    std::vector<Payload> pl;
    const u8* lit = nullptr;
    u32 litLen = 0;
};

struct BitR
{
    const u8* d; u64 n; u64 p = 0;
    int bit()
    {
        if (p >= n) { ++p; return 0; }
        int v = (d[p >> 3] >> (p & 7)) & 1;
        ++p;
        return v;
    }
    u32 bits(int k) { u32 v = 0; for (int i = 0; i < k; ++i) v |= (u32)bit() << i; return v; }
    u64 gamma() { u64 v = 1; while (bit()) { v = 2 * v + (u64)bit(); if (v > (1ull << 40)) v = (1ull << 40); } return v; }
};

static void BlockRuns(const u8* block, size_t len, BlockDec& out)
{
    out.runs.clear(); out.pl.clear(); out.error = false;
    if (len < 4) { out.a = 0; out.ok = false; out.error = true; out.lit = block; out.litLen = 0; return; }
    const u32 a = R16(block), b = R16(block + 2);
    const size_t bsEnd = std::min<size_t>(4 + (size_t)b, len);
    BitR br{ block + 4, (u64)(bsEnd - 4) * 8 };
    const u8* lit = block + bsEnd;
    const u32 litLen = (u32)(len - bsEnd);
    u64 pos = 0, li = 0;
    u8 mat = 0; i32 den = -1;
    while (pos < a)
    {
        u64 c = br.gamma();
        BRun r{};
        r.pos = (u32)pos; r.c = (u32)std::min<u64>(c, 0xFFFFFFFFu);
        if (br.bit())
        {
            r.nonUniform = true;
            r.firstPayload = (u32)out.pl.size();
            u64 m = std::min<u64>(c, a - pos);
            for (u64 k = 0; k < m; ++k)
            {
                u32 s = br.bits(10);
                u64 o0 = std::min<u64>(li, litLen), o1 = std::min<u64>(li + s, litLen);
                out.pl.push_back({ (u32)o0, (u32)(o1 > o0 ? o1 - o0 : 0) });
                li += s;
            }
            r.payloads = (u32)m;
        }
        else
        {
            if (br.bit())
            {
                if (li >= litLen) { out.error = true; break; }
                mat = lit[li++];
                if (br.bit())
                {
                    if (li >= litLen) { out.error = true; break; }
                    den = lit[li++];
                }
                else den = -1;
            }
            r.nonUniform = false; r.mat = mat; r.den = den;
        }
        out.runs.push_back(r);
        pos += c;
    }
    out.a = a;
    out.ok = !out.error && br.p <= (u64)b * 8 && li == litLen;
    out.lit = lit; out.litLen = litLen;
}

// Returns 0 ok-decoded (okFlag = python's used==end), -1 = python would raise.
static int DecodeBrick(const u8* d, i64 len, u8* mat, u8* den, bool& okFlag)
{
    const int n = 512;
    i64 pos = 0, end = len;
    u64 buf = 0;
    i64 cnt = 0;
    auto at = [&](i64 idx, int& err) -> u8 {
        if (idx < 0) idx += len;                       // python negative index
        if (idx < 0 || idx >= len) { err = 1; return 0; }
        return d[idx];
    };
    auto refill = [&]() -> bool {
        while (cnt <= 24 && pos < end)
        {
            if (cnt < 0) return false;                 // python: negative shift count
            buf |= (u64)d[pos] << cnt;
            ++pos; cnt += 8;
        }
        return true;
    };
    auto take = [&]() -> int { int v = (int)(buf & 1); buf >>= 1; --cnt; return v; };
    int i = 0;
    u8 p13 = 0, p15 = 0;
    int err = 0;
    while (i < n)
    {
        if (!refill()) return -1;
        u8 v;
        if (take())
        {
            end -= 1;
            i64 sh = cnt >= 0 ? (cnt >> 3) : -(((-cnt) + 7) >> 3);   // python floor shift
            if (end < pos - sh - 1) return -1;          // literal underflow
            v = at(end, err);
            if (err) return -1;
        }
        else v = p15;
        p15 = p13; p13 = v;
        u64 c = 1;
        while (take()) { c = 2 * c + (u64)take(); if (c > 100000) c = 100000; }
        if (i + c > (u64)n) return -1;
        std::memset(mat + i, v, (size_t)c);
        i += (int)c;
    }
    i = 0;
    u8 prev = 0;
    while (i < n)
    {
        if (!refill()) return -1;
        u8 bl = mat[i];
        int f = take();
        u8 r;
        if (f)
        {
            end -= 1;
            r = at(end, err);
            if (err) return -1;
            if (bl >= 0x80) prev = r;
        }
        else r = bl == 0 ? 0 : (bl < 0x80 ? 0xFF : prev);
        u64 c = 1;
        if ((f || bl >= 0x80) && 1 <= r && r <= 254 && bl < 0x80) c = 1;
        else
        {
            c = 1;
            while (take()) { c = 2 * c + (u64)take(); if (c > 100000) c = 100000; }
        }
        if (i + c > (u64)n) return -1;
        std::memset(den + i, r, (size_t)c);
        i += (int)c;
    }
    i64 sh = cnt >= 0 ? (cnt >> 3) : -(((-cnt) + 7) >> 3);
    okFlag = (pos - sh) == end;
    return 0;
}

struct TileView
{
    const u8* d = nullptr;
    size_t len = 0;
    u32 base = 0;
    u32 offs[1025];
    bool valid = false;
    void Init(const u8* data, size_t n)
    {
        d = data; len = n; valid = false;
        if (!d || n < 2 || d[0] != 32 || d[1] != 32 || n < 2 + 3 * 1024) return;
        base = 2 + 3 * 1024;
        for (int i = 0; i < 1024; ++i) offs[i] = d[2 + 3 * i] | (d[3 + 3 * i] << 8) | (d[4 + 3 * i] << 16);
        offs[1024] = (u32)(n - base);
        valid = true;
    }
    // python slice semantics: d[base+o0 : base+o1]
    void Block(int i, const u8*& p, size_t& n) const
    {
        size_t s = std::min<size_t>(base + (size_t)offs[i], len), e = std::min<size_t>(base + (size_t)offs[i + 1], len);
        p = d + s;
        n = e > s ? e - s : 0;
    }
};

// ------------------------------------------------------------------ verify mode

static int RunVerify(const std::wstring& kfcDir, const std::wstring& game, const std::wstring& resDir, const std::wstring& tilesDir, const std::wstring& outPath)
{
    VoxelWorld vw;
    vw.Open(kfcDir, game, resDir, 6);
    std::printf("kfc version %s, L6 %u tiles (%ux%u), tile %u voxels\n", vw.kfc.version.c_str(), vw.tileCount, vw.tilesX, vw.tilesZ, vw.tileVoxels);
    std::vector<u32> tiles;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((tilesDir + L"\\tile_p0_l6_*.bin").c_str(), &fd);
    if (h != INVALID_HANDLE_VALUE)
    {
        do { tiles.push_back((u32)_wtoi(fd.cFileName + 11)); } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    std::sort(tiles.begin(), tiles.end());
    std::string out;
    BlockDec bd;
    u8 mat[512], den[512], ubuf[1024];
    u64 bricks = 0, nonUni = 0, bad = 0, errs = 0, sameBytes = 0;
    for (u32 t : tiles)
    {
        wchar_t nm[64];
        swprintf(nm, 64, L"\\tile_p0_l6_%u.bin", t);
        std::vector<u8> cached = ReadAll(tilesDir + nm);
        std::vector<u8> d = vw.ReadTile(t);
        if (d == cached) ++sameBytes;
        else std::printf("tile %u: kfc bytes differ from cached file (%zu vs %zu)\n", t, d.size(), cached.size());
        TileView tv;
        tv.Init(d.data(), d.size());
        if (!tv.valid) Fail("bad tile header");
        u32 tcrc = 0;
        for (int i = 0; i < 1024; ++i)
        {
            const u8* bp; size_t bn;
            tv.Block(i, bp, bn);
            BlockRuns(bp, bn, bd);
            u32 crc = 0, nn = 0, nbad = 0, nerr = 0;
            for (const BRun& r : bd.runs)
            {
                if (!r.nonUniform)
                {
                    u8 dd = r.den < 0 ? (r.mat ? 255 : 0) : (u8)r.den;
                    std::memset(ubuf, r.mat, 512);
                    std::memset(ubuf + 512, dd, 512);
                    for (u32 k = 0; k < r.c; ++k)
                    {
                        if ((u64)r.pos + k >= bd.a) break;
                        crc = Crc(crc, ubuf, 1024);
                        ++bricks;
                    }
                }
                else
                {
                    for (u32 k = 0; k < r.payloads; ++k)
                    {
                        const Payload& p = bd.pl[r.firstPayload + k];
                        ++nn; ++bricks; ++nonUni;
                        bool okf = false;
                        if (DecodeBrick(bd.lit + p.off, p.len, mat, den, okf) != 0) { ++nerr; crc = Crc(crc, "ERR", 3); continue; }
                        if (!okf) ++nbad;
                        crc = Crc(crc, mat, 512);
                        crc = Crc(crc, den, 512);
                    }
                }
            }
            bad += nbad; errs += nerr;
            char line[128];
            std::snprintf(line, sizeof line, "%u %d %u %08x %d %u %u %u\n", t, i, bd.a, crc, bd.ok ? 1 : 0, nn, nbad, nerr);
            out += line;
            u8 cb[4] = { (u8)crc, (u8)(crc >> 8), (u8)(crc >> 16), (u8)(crc >> 24) };
            tcrc = Crc(tcrc, cb, 4);
        }
        std::printf("%u %08x\n", t, tcrc);
    }
    WriteAll(outPath, out.data(), out.size());
    std::printf("tiles %zu (kfc bytes == cached file: %llu), bricks %llu (non-uniform %llu), not-ok bricks %llu, errors %llu\n", tiles.size(), (unsigned long long)sameBytes,
                (unsigned long long)bricks, (unsigned long long)nonUni, (unsigned long long)bad, (unsigned long long)errs);
    return 0;
}

// ------------------------------------------------------------------ world facts

struct HallBox { double mn[3], mx[3]; int hall; };
struct HallInfo { const char* name; u32 marker; double arrival[3], endp[3]; bool hollow; };

static const HallInfo kHallInfo[] = {
    { "Springlands", 0x3AD15149u, { 1396.5, 285.0, 8916.0 }, { 384.0, 189.0, 8916.0 }, true },
    { "Revelwood", 0x0356B963u, { 1146.5, 221.0, 9341.5 }, { 171.5, 136.0, 8781.0 }, true },
    { "NomadHighlands", 0x12F68CCFu, { 1789.5, 405.5, 9934.5 }, { 174.2, 206.0, 9934.5 }, true },
    { "VeilwaterBasin", 0x46EBE7A9u, { 1234.25, 706.5, 8311.5 }, { 1749.0, 821.8, 8775.0 }, true },
    { "AlbaneveSummits", 0x16A5184Du, { 493.5, 715.0, 9168.0 }, { 1042.0, 571.5, 8189.8 }, true },
    { "Kindlewastes", 0xB12CE8FCu, { 308.0, 555.0, 9604.5 }, { 1728.5, 114.0, 9522.0 }, true },
    { "EventHonorHall", 0x7991AF3Eu, { 0, 0, 0 }, { 0, 0, 0 }, false },
};
static const int kHallCount = 7;

// Boxes of src/rework/cave_halls_table.h (signed 32.32 fixed point), min <= p < max.
static std::vector<HallBox> g_boxes;

static void InitBoxes()
{
    for (const CaveHalls::Box& r : CaveHalls::kBoxes)
    {
        HallBox b{};
        for (int k = 0; k < 3; ++k) { b.mn[k] = (double)r.min[k] / 4294967296.0; b.mx[k] = (double)r.max[k] / 4294967296.0; }
        b.hall = -1;
        for (int h = 0; h < kHallCount; ++h) if (kHallInfo[h].marker == r.marker) b.hall = h;
        g_boxes.push_back(b);
    }
}

// Hall index of the box holding (x, y, z) with the floor height y, or -1. Cell centre x+0.5, z+0.5.
static int HallAt(double x, double y, double z)
{
    for (const HallBox& b : g_boxes)
        if (x >= b.mn[0] && x < b.mx[0] && y >= b.mn[1] && y < b.mx[1] && z >= b.mn[2] && z < b.mx[2]) return b.hall;
    return -1;
}
static bool NearHallXZ(double x0, double z0, double x1, double z1)   // any box overlapping the rect
{
    for (const HallBox& b : g_boxes)
        if (x1 >= b.mn[0] && x0 < b.mx[0] && z1 >= b.mn[2] && z0 < b.mx[2]) return true;
    return false;
}

struct HeightMap
{
    std::vector<u16> v;
    int n = 0;
    void Load(const std::wstring& p)
    {
        std::vector<u8> b = ReadAll(p);
        if (b.size() < 32 || std::memcmp(b.data(), "EMHGT001", 8) != 0) Fail("bad height.u16");
        n = (int)R32(&b[8]);
        if (b.size() != 32 + (size_t)n * n * 2) Fail("bad height.u16 size");
        v.resize((size_t)n * n);
        std::memcpy(v.data(), &b[32], v.size() * 2);
    }
    // metres; texel c = x/8, row r = (10240 - z)/8 (north first)
    double Texel(int c, int r) const
    {
        c = std::max(0, std::min(n - 1, c)); r = std::max(0, std::min(n - 1, r));
        return v[(size_t)r * n + c] / 16.0;
    }
    // max over the 3x3 texels around the cell centre (lenient surface)
    double MaxAround(double x, double z) const
    {
        int c = (int)std::floor(x / 8.0), r = (int)std::floor((10240.0 - z) / 8.0);
        double m = -1e9;
        for (int dr = -1; dr <= 1; ++dr) for (int dc = -1; dc <= 1; ++dc) m = std::max(m, Texel(c + dc, r + dr));
        return m;
    }
    double Bilinear(double x, double z) const
    {
        double fx = x / 8.0 - 0.5, fr = (10240.0 - z) / 8.0 - 0.5;
        int c = (int)std::floor(fx), r = (int)std::floor(fr);
        double ax = fx - c, ar = fr - r;
        return (Texel(c, r) * (1 - ax) + Texel(c + 1, r) * ax) * (1 - ar) + (Texel(c, r + 1) * (1 - ax) + Texel(c + 1, r + 1) * ax) * ar;
    }
};

// ------------------------------------------------------------------ floor rules

namespace Rule
{
    constexpr int kHeadroom = 4;        // voxels (2 m) of air above the floor voxel
    constexpr int kCeilMax = 384;       // ceiling at most 192 m above the floor (night-temple cavern: 101 m)
    constexpr u32 kHallMinArea = 50;    // m2: hall-only components smaller than this are dropped
    constexpr double kHallMaxEdge = 0.7; // hall-only components with more edge cells than this are slivers
    constexpr int kDropMinHead = 7;     // 3.5 m mean headroom: what else a cave behind a drop needs to be kept
    constexpr int kReach = 8;           // 4 m: step for the reachability graph (drops / small climbs), 8-neighbour
    constexpr int kMerge = 3;           // 1.5 m (0.5 m units): merge / step connectivity
    constexpr int kMinArea = 4;         // connected cells per floor band (drop < 4 m2)
    // Floors kept per cell. The reader and Fill have no limit, and 64 is far above what occurs (up to
    // 15 per cell before the reachability filter, 12 in the file). It used to be 6, keeping the lowest
    // 6, which cut holes into the upper hall levels (7,529 floors, 442 of them in the Nomad hall).
    constexpr int kMaxFloors = 64;
    constexpr int kMaxWalls = 6;
    constexpr double kBelowTerrain = 1.0;  // m below the lenient (3x3 max) heightmap surface
    // "Inside" (MarkInside): how far a floor is from the open sky, walked over floors.
    constexpr int kLowCeil = 24;        // 12 m: a higher roof at the height of the terrain is open land (a tree, an arch)
    constexpr u32 kDoorway = 4 * 5;     // 4 m from the open (fifths of a metre): the inside starts here ...
    constexpr u32 kDeepInside = 10 * 5; // ... in a place that reaches at least 10 m from the open
    constexpr u32 kInsideMinArea = 200; // m2 below the terrain in such a place; less is a house on uneven ground
}

// ------------------------------------------------------------------ generator

constexpr int kPad = 4;                 // cells (one 4 m block) of margin around a tile
constexpr int kReg = 128 + 2 * kPad;    // 136
constexpr u32 kTall = 0x40000000u;      // TileOut::walk: under a high roof at the height of the terrain
constexpr u32 kWalkKey = 0x3FFF1FFFu;   // its cell and height

struct Cand { u16 h; u16 flags; u16 top; };   // flags: 1 keep, 2 hall, 4 no ceiling; top: the ceiling's height
struct TileOut
{
    std::vector<u32> entries;           // (lz*128+lx) << 16 | yk, sorted
    std::vector<u16> tops;              // the ceilings of the entries, until ReachFilter
    // For MarkInside, cell << 16 | h | flags, sorted by cell and height: the floors above plus the covered
    // floors that are not below the terrain (0x2000). 0x4000: edge, 0x8000: next to the open sky, kTall.
    std::vector<u32> walk;
    u64 exits = 0, cand = 0, kept = 0, noise = 0, overflow = 0, walls = 0, terrainRejected = 0, hallNoCeil = 0, bricksNotOk = 0, decodeErr = 0;
    u32 maxA = 0, maxFloors = 0;
    bool done = false;
};

struct RawTile { std::vector<u8> d; TileView v; };

struct Gen
{
    VoxelWorld* vw = nullptr;
    HeightMap* hm = nullptr;
    std::vector<std::shared_ptr<RawTile>> rows;   // by tile index; only 3 rows loaded
    std::vector<TileOut> out;
};

struct Worker
{
    std::vector<u64> cells;     // kReg*kReg*W
    std::vector<u64> col;       // 64*W
    std::vector<u32> cStart;    // kReg*kReg+1
    std::vector<Cand> cand;
    std::vector<u32> oStart;    // open (no ceiling) floors per region cell
    std::vector<u16> open;
    std::vector<u32> aStart, uStart;    // per region cell: covered floors not below the terrain; the open
    std::vector<u16> above, outside;
    BlockDec bd;
    int W = 0;
};

// Can a player get from one floor to the other one in the neighbouring cell? By a step of up to 4 m, or
// by falling (climbing, gliding) into the lower one's shaft: its air reaches 2 m above the higher floor.
static inline bool Joined(int h1, int top1, int h2, int top2)
{
    return std::abs(h1 - h2) <= Rule::kReach || (h1 < h2 ? h2 + Rule::kHeadroom <= top1 : h1 + Rule::kHeadroom <= top2);
}

// Solid: material != 0 and density >= 128; materials >= 0x80 (built voxels, e.g. temple floors with
// density 119 that the player stands on) are solid whenever density != 0.
static inline bool SolidVoxel(u8 m, u8 d) { return m != 0 && (m >= 0x80 ? d != 0 : d >= 128); }

static inline bool AnySolid(const u64* s, int W, int y0, int y1)   // layers [y0,y1)
{
    if (y0 < 0) return true;                                      // below 0 is bedrock
    for (int y = y0; y < y1; ++y)
    {
        int w = y >> 6;
        if (w >= W) return false;
        if ((s[w] >> (y & 63)) & 1) return true;
    }
    return false;
}
static inline int NextClear(const u64* s, int W, int from)
{
    for (int w = from >> 6; w < W; ++w)
    {
        u64 x = ~s[w];
        if (w == (from >> 6)) x &= ~0ull << (from & 63);
        if (x) { unsigned long i; _BitScanForward64(&i, x); return w * 64 + (int)i; }
    }
    return W * 64;
}
static inline int NextSet(const u64* s, int W, int from)
{
    if (from >= W * 64) return -1;
    for (int w = from >> 6; w < W; ++w)
    {
        u64 x = s[w];
        if (w == (from >> 6)) x &= ~0ull << (from & 63);
        if (x) { unsigned long i; _BitScanForward64(&i, x); return w * 64 + (int)i; }
    }
    return -1;
}

static void ProcessTile(Gen& g, u32 tx, u32 tz, Worker& wk)
{
    TileOut& to = g.out[tz * 80 + tx];
    const int bx0 = (int)tx * 32 - 1, bz0 = (int)tz * 32 - 1;   // region blocks [bx0, bx0+34)
    // pass 0: block pointers and max a
    struct BP { const u8* p; size_t n; };
    static thread_local std::vector<BP> blocks;
    blocks.assign(34 * 34, BP{ nullptr, 0 });
    u32 maxA = 0;
    for (int j = 0; j < 34; ++j)
        for (int i = 0; i < 34; ++i)
        {
            int bx = bx0 + i, bz = bz0 + j;
            if (bx < 0 || bz < 0 || bx >= 80 * 32 || bz >= 80 * 32) continue;
            const RawTile* rt = g.rows[(bz / 32) * 80 + (bx / 32)].get();
            if (!rt || !rt->v.valid) continue;
            BP& b = blocks[j * 34 + i];
            rt->v.Block((bz % 32) * 32 + (bx % 32), b.p, b.n);
            if (b.n >= 2) maxA = std::max<u32>(maxA, R16(b.p));
        }
    to.maxA = maxA;
    const int W = (int)(maxA * 8 + 8) / 64 + 2;
    wk.W = W;
    wk.cells.assign((size_t)kReg * kReg * W, 0);
    wk.col.resize((size_t)64 * W);
    u8 mat[512], den[512];
    // pass 1: decode blocks into 1 m cell majority bitsets
    for (int j = 0; j < 34; ++j)
        for (int i = 0; i < 34; ++i)
        {
            const BP& b = blocks[j * 34 + i];
            if (!b.p) continue;   // outside world: air
            std::fill(wk.col.begin(), wk.col.end(), 0ull);
            BlockRuns(b.p, b.n, wk.bd);
            if (wk.bd.error) ++to.decodeErr;
            const bool own = i >= 1 && i <= 32 && j >= 1 && j <= 32;
            for (const BRun& r : wk.bd.runs)
            {
                if (!r.nonUniform)
                {
                    u8 dd = r.den < 0 ? (r.mat ? 255 : 0) : (u8)r.den;
                    if (!SolidVoxel(r.mat, dd)) continue;
                    for (u64 k = 0; k < r.c && r.pos + k < wk.bd.a; ++k)
                    {
                        u64 y = (r.pos + k) * 8;
                        int w = (int)(y >> 6); int sh = (int)(y & 63);
                        if (w >= W) break;
                        for (int c = 0; c < 64; ++c) wk.col[(size_t)c * W + w] |= 0xFFull << sh;
                    }
                }
                else
                {
                    for (u32 k = 0; k < r.payloads; ++k)
                    {
                        const Payload& p = wk.bd.pl[r.firstPayload + k];
                        bool okf = false;
                        if (DecodeBrick(wk.bd.lit + p.off, p.len, mat, den, okf) != 0) { if (own) ++to.decodeErr; continue; }
                        if (!okf && own) ++to.bricksNotOk;
                        u64 y = ((u64)r.pos + k) * 8;
                        int w = (int)(y >> 6); int sh = (int)(y & 63);
                        if (w >= W) continue;
                        for (int z = 0; z < 8; ++z)
                            for (int x = 0; x < 8; ++x)
                            {
                                u32 byte = 0;
                                for (int yy = 0; yy < 8; ++yy)
                                {
                                    int v = z * 64 + yy * 8 + x;
                                    if (SolidVoxel(mat[v], den[v])) byte |= 1u << yy;
                                }
                                if (byte) wk.col[(size_t)(z * 8 + x) * W + w] |= (u64)byte << sh;
                            }
                    }
                }
            }
            for (int cz = 0; cz < 4; ++cz)
                for (int cx = 0; cx < 4; ++cx)
                {
                    const u64* a = &wk.col[(size_t)((2 * cz) * 8 + 2 * cx) * W];
                    const u64* bb = &wk.col[(size_t)((2 * cz) * 8 + 2 * cx + 1) * W];
                    const u64* c = &wk.col[(size_t)((2 * cz + 1) * 8 + 2 * cx) * W];
                    const u64* d = &wk.col[(size_t)((2 * cz + 1) * 8 + 2 * cx + 1) * W];
                    u64* o = &wk.cells[((size_t)(j * 4 + cz) * kReg + (i * 4 + cx)) * W];
                    for (int w = 0; w < W; ++w) o[w] = (a[w] & bb[w]) | (c[w] & d[w]) | ((a[w] | bb[w]) & (c[w] | d[w]));
                }
        }
    // pass 2: candidate floors per region cell
    wk.cStart.assign((size_t)kReg * kReg + 1, 0);
    wk.cand.clear();
    wk.oStart.assign((size_t)kReg * kReg + 1, 0);
    wk.open.clear();
    wk.aStart.assign((size_t)kReg * kReg + 1, 0);
    wk.above.clear();
    wk.uStart.assign((size_t)kReg * kReg + 1, 0);
    wk.outside.clear();
    const double ox = (double)tx * 128 - kPad, oz = (double)tz * 128 - kPad;   // world coords of region cell 0
    const bool hallTile = NearHallXZ(ox - 1, oz - 1, ox + kReg + 1, oz + kReg + 1);
    for (int pz = 0; pz < kReg; ++pz)
        for (int px = 0; px < kReg; ++px)
        {
            const size_t ci = (size_t)pz * kReg + px;
            wk.cStart[ci] = (u32)wk.cand.size();
            wk.oStart[ci] = (u32)wk.open.size();
            wk.aStart[ci] = (u32)wk.above.size();
            wk.uStart[ci] = (u32)wk.outside.size();
            const u64* s = &wk.cells[ci * W];
            const double wx = ox + px, wz = oz + pz;
            if (wx < 0 || wz < 0 || wx >= 10240 || wz >= 10240) continue;
            double terr = -1;
            int pos = 0;
            for (;;)
            {
                int a0 = NextClear(s, W, pos);
                if (a0 >= W * 64) break;
                int c = NextSet(s, W, a0);
                int head = c < 0 ? 1 << 30 : c - a0;
                if (head >= Rule::kHeadroom)
                {
                    const double fy = a0 * 0.5;
                    int hall = hallTile ? HallAt(wx + 0.5, fy, wz + 0.5) : -1;
                    bool ceil = c >= 0 && head <= Rule::kCeilMax;
                    bool hallCeil = c >= 0;   // halls: any ceiling
                    bool accept = false;
                    u16 fl = 0;
                    if (hall >= 0)
                    {
                        if (hallCeil) { accept = true; fl |= 2; }
                        else if (px >= kPad && px < kPad + 128 && pz >= kPad && pz < kPad + 128) ++to.hallNoCeil;
                    }
                    else if (ceil)
                    {
                        if (terr < -0.5) terr = g.hm->MaxAround(wx + 0.5, wz + 0.5);
                        if (fy < terr - Rule::kBelowTerrain) accept = true;
                        else if (px >= kPad && px < kPad + 128 && pz >= kPad && pz < kPad + 128) ++to.terrainRejected;
                    }
                    if (accept && a0 < 8192) wk.cand.push_back({ (u16)a0, fl, (u16)std::min(c, 0xFFFF) });
                    else if (!accept && hall < 0 && a0 < 8192) wk.open.push_back((u16)a0);   // open sky / terrain-rejected
                    if (hall < 0 && a0 < 8192)
                    {
                        if (!ceil) wk.outside.push_back((u16)a0);
                        else if (!accept || (head > Rule::kLowCeil && fy >= g.hm->Texel((int)std::floor(wx / 8.0), (int)std::floor((10240.0 - wz - 0.5) / 8.0)) - 1.0))
                            wk.above.push_back((u16)(a0 | (accept ? 0x4000 : 0) | (head > Rule::kLowCeil ? 0x8000 : 0)));
                    }
                }
                if (c < 0) break;
                pos = c;
            }
        }
    wk.cStart[(size_t)kReg * kReg] = (u32)wk.cand.size();
    wk.oStart[(size_t)kReg * kReg] = (u32)wk.open.size();
    wk.aStart[(size_t)kReg * kReg] = (u32)wk.above.size();
    wk.uStart[(size_t)kReg * kReg] = (u32)wk.outside.size();
    // pass 3: noise filter (connected area >= 4 cells, 4-neighbour, step <= 1.5 m), bounded BFS
    auto candRange = [&](int px, int pz, u32& b, u32& e) {
        size_t ci = (size_t)pz * kReg + px;
        b = wk.cStart[ci]; e = wk.cStart[ci + 1];
    };
    for (int pz = kPad - 1; pz < kPad + 129; ++pz)
        for (int px = kPad - 1; px < kPad + 129; ++px)
        {
            u32 b, e;
            candRange(px, pz, b, e);
            for (u32 k = b; k < e; ++k)
            {
                struct N { int px, pz; u32 k; };
                N vis[Rule::kMinArea];
                int nv = 0, head = 0;
                vis[nv++] = { px, pz, k };
                while (head < nv && nv < Rule::kMinArea)
                {
                    N cur = vis[head++];
                    const int h = wk.cand[cur.k].h;
                    static const int dx[4] = { 1, -1, 0, 0 }, dz[4] = { 0, 0, 1, -1 };
                    for (int d = 0; d < 4 && nv < Rule::kMinArea; ++d)
                    {
                        int qx = cur.px + dx[d], qz = cur.pz + dz[d];
                        if (qx < 0 || qz < 0 || qx >= kReg || qz >= kReg) continue;
                        u32 qb, qe;
                        candRange(qx, qz, qb, qe);
                        for (u32 q = qb; q < qe && nv < Rule::kMinArea; ++q)
                        {
                            if (std::abs((int)wk.cand[q].h - h) > Rule::kMerge) continue;
                            bool seen = false;
                            for (int t = 0; t < nv; ++t) if (vis[t].k == q) seen = true;
                            if (!seen) vis[nv++] = { qx, qz, q };
                        }
                    }
                }
                if (nv >= Rule::kMinArea) wk.cand[k].flags |= 1;
            }
        }
    // pass 4: kept floors (capped) of the tile's own cells, with edge (rock wall next to it) and exit marks
    std::vector<u32>& ent = to.entries;
    ent.clear();
    to.tops.clear();
    to.walk.clear();
    auto nextToOpen = [&](int px, int pz, int h) {
        for (int dz = -1; dz <= 1; ++dz)
            for (int dx = -1; dx <= 1; ++dx)
            {
                const size_t ci = (size_t)(pz + dz) * kReg + (px + dx);
                for (u32 q = wk.uStart[ci]; q < wk.uStart[ci + 1]; ++q)
                    if (std::abs((int)wk.outside[q] - h) <= Rule::kReach) return true;
            }
        return false;
    };
    Cand fl[256];
    for (int lz = 0; lz < 128; ++lz)
        for (int lx = 0; lx < 128; ++lx)
        {
            const int px = lx + kPad, pz = lz + kPad;
            u32 b, e;
            candRange(px, pz, b, e);
            int nf = 0;
            for (u32 k = b; k < e; ++k)
            {
                ++to.cand;
                if (wk.cand[k].flags & 1) { if (nf < 256) fl[nf++] = wk.cand[k]; else ++to.overflow; }
                else ++to.noise;
            }
            std::sort(fl, fl + nf, [](const Cand& a, const Cand& b2) { return a.h < b2.h; });
            int nk = 0;
            for (int t = 0; t < nf; ++t)
            {
                if (nk > 0 && fl[t].h - fl[nk - 1].h <= Rule::kMerge) continue;   // merge (never happens with 2 m headroom)
                fl[nk++] = fl[t];
            }
            if (nk > Rule::kMaxFloors) { to.overflow += nk - Rule::kMaxFloors; nk = Rule::kMaxFloors; }
            to.maxFloors = std::max(to.maxFloors, (u32)nk);
            to.kept += nk;
            const u32 cell = (u32)(lz * 128 + lx) << 16;
            for (int t = 0; t < nk; ++t)
            {
                const int h = fl[t].h, top = fl[t].top;
                bool exit = false, edge = false;
                for (int dz = -1; dz <= 1; ++dz)
                    for (int dx = -1; dx <= 1; ++dx)
                    {
                        if (!dx && !dz) continue;
                        const size_t ci = (size_t)(pz + dz) * kReg + (px + dx);
                        // exit: an open (no ceiling) floor next to it, a step or a drop away
                        for (u32 q = wk.oStart[ci]; q < wk.oStart[ci + 1] && !exit; ++q)
                            if (Joined(h, top, wk.open[q], 0)) exit = true;
                        // edge: the neighbour is rock within 2 m above h and has no kept floor near h
                        if (!edge)
                        {
                            bool cont = false;
                            for (u32 q = wk.cStart[ci]; q < wk.cStart[ci + 1]; ++q)
                                if ((wk.cand[q].flags & 1) && std::abs((int)wk.cand[q].h - h) <= Rule::kMerge) { cont = true; break; }
                            if (!cont && AnySolid(&wk.cells[ci * W], W, h, h + Rule::kHeadroom)) edge = true;
                        }
                    }
                if (exit) ++to.exits;
                if (edge) ++to.walls;
                ent.push_back(cell | (u32)h | 0x2000u | (edge ? 0x4000u : 0u) | (exit ? 0x8000u : 0u));
                to.tops.push_back((u16)top);
                bool tall = false;
                for (u32 q = wk.aStart[(size_t)pz * kReg + px]; q < wk.aStart[(size_t)pz * kReg + px + 1]; ++q)
                    tall |= wk.above[q] == (h | 0xC000);
                to.walk.push_back(cell | (u32)h | (nextToOpen(px, pz, h) ? 0x8000u : 0u) | (tall ? kTall : 0u));
            }
            for (u32 k = wk.aStart[(size_t)pz * kReg + px]; k < wk.aStart[(size_t)pz * kReg + px + 1]; ++k)
            {
                if (wk.above[k] & 0x4000) continue;   // in the plan already
                const int h = wk.above[k] & 0x1FFF;
                bool edge = false;
                for (int dz = -1; dz <= 1 && !edge; ++dz)
                    for (int dx = -1; dx <= 1 && !edge; ++dx)
                    {
                        const size_t ci = (size_t)(pz + dz) * kReg + (px + dx);
                        bool cont = false;
                        for (u32 q = wk.cStart[ci]; q < wk.cStart[ci + 1]; ++q)
                            cont |= (wk.cand[q].flags & 1) && std::abs((int)wk.cand[q].h - h) <= Rule::kMerge;
                        for (u32 q = wk.aStart[ci]; q < wk.aStart[ci + 1]; ++q)
                            cont |= std::abs((int)(wk.above[q] & 0x1FFF) - h) <= Rule::kMerge;
                        edge = !cont && AnySolid(&wk.cells[ci * W], W, h, h + Rule::kHeadroom);
                    }
                to.walk.push_back(cell | (u32)h | 0x2000u | (edge ? 0x4000u : 0u) | (nextToOpen(px, pz, h) ? 0x8000u : 0u) | (wk.above[k] & 0x8000 ? kTall : 0u));
            }
        }
    // ent is in the order of cell and height
    std::sort(to.walk.begin(), to.walk.end(), [](u32 a, u32 b) { return (a & kWalkKey) < (b & kWalkKey); });
    to.done = true;
}

// ------------------------------------------------------------------ reachability filter (global)
// Floors are joined over 8-neighbours by steps of up to 4 m and by drops (Joined). A component is kept when it holds an exit mark
// (open floor next to it) or a floor inside a hall box (halls are entered by teleport). Sealed voids
// inside the terrain (thin layered gaps under whole valleys) have neither and are dropped. Walls are
// kept only next to a kept floor (|dh| <= 1.5 m).
struct UF2
{
    std::vector<u32> p;
    u32 Find(u32 x) { while (p[x] != x) { p[x] = p[p[x]]; x = p[x]; } return x; }
    void Union(u32 a, u32 b) { a = Find(a); b = Find(b); if (a != b) { if (a < b) std::swap(a, b); p[a] = b; } }
};

struct ReachStats { u64 floorsIn = 0, floorsKept = 0, compsKept = 0, compsDropped = 0, wallsIn = 0, wallsKept = 0, hallComps = 0, exitComps = 0, hallSlivers = 0; };

static bool g_listParts = false;
static void ReachFilter(std::vector<TileOut>& out, ReachStats& rs)
{
    std::vector<u64> base(6401, 0);
    for (u32 i = 0; i < 6400; ++i) base[i + 1] = base[i] + out[i].entries.size();
    const u64 N = base[6400];
    UF2 uf, steps;                      // joined by steps and drops; by steps only
    uf.p.resize((size_t)N);
    for (u64 i = 0; i < N; ++i) uf.p[(size_t)i] = (u32)i;
    steps.p = uf.p;
    auto range = [&](i32 x, i32 z, u32& ti, size_t& b, size_t& e) {
        b = e = 0; ti = 0;
        if (x < 0 || z < 0 || x >= 10240 || z >= 10240) return;
        ti = (u32)(z / 128) * 80 + (u32)(x / 128);
        u32 cell = (u32)((z % 128) * 128 + (x % 128));
        const auto& v = out[ti].entries;
        b = std::lower_bound(v.begin(), v.end(), cell << 16) - v.begin();
        e = std::lower_bound(v.begin() + b, v.end(), (cell + 1) << 16) - v.begin();
    };
    auto isFloor = [](u32) { return true; };
    for (u32 ti = 0; ti < 6400; ++ti)
    {
        const auto& v = out[ti].entries;
        for (size_t k = 0; k < v.size(); ++k)
        {
            if (!isFloor(v[k])) continue;
            u32 cell = v[k] >> 16;
            i32 x = (i32)((ti % 80) * 128 + cell % 128), z = (i32)((ti / 80) * 128 + cell / 128);
            int h = v[k] & 0x1FFF;
            const i32 dx[4] = { 1, 0, 1, -1 }, dz[4] = { 0, 1, 1, 1 };
            for (int d = 0; d < 4; ++d)
            {
                u32 tj; size_t b, e;
                range(x + dx[d], z + dz[d], tj, b, e);
                const auto& w = out[tj].entries;
                for (size_t q = b; q < e; ++q)
                {
                    const int h2 = (int)(w[q] & 0x1FFF);
                    if (!isFloor(w[q]) || !Joined(h, out[ti].tops[k], h2, out[tj].tops[q])) continue;
                    uf.Union((u32)(base[ti] + k), (u32)(base[tj] + q));
                    if (std::abs(h2 - h) <= Rule::kReach) steps.Union((u32)(base[ti] + k), (u32)(base[tj] + q));
                }
            }
        }
    }
    // Parts are joined by steps alone. Without an exit of its own a part is kept when it is a real room of a
    // hall, or a real cave behind a drop: thin cracks (nearly every cell is an edge cell), tiny pockets and
    // low gaps in the rock are dropped.
    struct Part
    {
        u32 area = 0, edges = 0, at = 0;
        u64 head = 0;
        bool exit = false, hall = false;
        bool Room() const { return area >= Rule::kHallMinArea && edges <= Rule::kHallMaxEdge * area; }
        bool Kept() const { return exit || (Room() && (hall || head >= (u64)Rule::kDropMinHead * area)); }
    };
    std::vector<Part> parts((size_t)N);
    for (u32 ti = 0; ti < 6400; ++ti)
        for (size_t k = 0; k < out[ti].entries.size(); ++k)
        {
            const u32 v = out[ti].entries[k], cell = v >> 16;
            const int h = v & 0x1FFF;
            const u32 x = (ti % 80) * 128 + cell % 128, z = (ti / 80) * 128 + cell / 128;
            Part& p = parts[steps.Find((u32)(base[ti] + k))];
            ++p.area;
            p.edges += (v & 0x4000u) != 0;
            p.head += out[ti].tops[k] - h;
            p.at = z * 10240 + x;
            p.exit |= (v & 0x8000u) != 0;
            p.hall |= x < 2700 && z > 7900 && HallAt(x + 0.5, h * 0.5, z + 0.5) >= 0;
        }
    std::vector<u8> flag((size_t)N, 0);   // per root of uf: 1 exit, 2 a room of a hall, 4 seen
    for (u64 i = 0; i < N; ++i)
    {
        const Part& p = parts[(size_t)i];
        if (p.area == 0) continue;        // not a root of steps
        u8& f = flag[uf.Find((u32)i)];
        f |= 4 | (p.exit ? 1 : 0) | (p.hall && p.Room() ? 2 : 0);
        rs.hallSlivers += p.hall && !p.exit && !p.Room();
    }
    for (u64 i = 0; i < N; ++i)
        if (flag[(size_t)i] & 4)
        {
            if (flag[(size_t)i] & 3) ++rs.compsKept; else ++rs.compsDropped;
            if (flag[(size_t)i] & 2) ++rs.hallComps;
            else if (flag[(size_t)i] & 1) ++rs.exitComps;
        }
    if (g_listParts)
        for (const Part& p : parts)
            if (!p.exit && p.area >= 300) std::printf("part %u m2 edge %.2f head %.1f %s at %u/%u\n", p.area, (double)p.edges / p.area, 0.5 * p.head / p.area, p.Kept() ? "kept" : "dropped", p.at % 10240, p.at / 10240);
    // keep reachable floors; strip the exit mark
    for (u32 ti = 0; ti < 6400; ++ti)
    {
        const auto& v = out[ti].entries;
        std::vector<u32> res;
        res.reserve(v.size());
        for (size_t k = 0; k < v.size(); ++k)
        {
            ++rs.floorsIn;
            const u32 i = (u32)(base[ti] + k);
            if ((flag[uf.Find(i)] & 3) && parts[steps.Find(i)].Kept())
            {
                res.push_back(v[k] & ~0x8000u);
                ++rs.floorsKept;
                if (v[k] & 0x4000u) ++rs.wallsKept;
            }
            if (v[k] & 0x4000u) ++rs.wallsIn;
        }
        std::sort(res.begin(), res.end());
        out[ti].entries.swap(res);
        std::vector<u16>().swap(out[ti].tops);
    }
}

// ------------------------------------------------------------------ inside (global, after ReachFilter)
// A cellar in a slope lies as high as the terrain around it, so its height alone does not tell it from
// open land. What does is the way out: a place is "inside" when it is at least 4 m from the open (walked
// over covered floors, 8-neighbours with |dh| <= 4 m) and part of a place that reaches 10 m or more from
// it and has at least 200 m2 below the terrain. Its floors get mark 0x8000; those that are not below the
// terrain (the upper rooms of the cellar) join the plan.
struct InsideStats { u64 marked = 0, added = 0, places = 0, houses = 0; };

static void MarkInside(std::vector<TileOut>& out, InsideStats& is, bool list)
{
    std::vector<u64> base(6401, 0);
    for (u32 i = 0; i < 6400; ++i)
    {
        // without the floors that ReachFilter dropped
        std::vector<u32> kept;
        kept.reserve(out[i].entries.size());
        for (u32 e : out[i].entries) kept.push_back(e & kWalkKey);
        std::sort(kept.begin(), kept.end());
        auto& w = out[i].walk;
        w.erase(std::remove_if(w.begin(), w.end(), [&](u32 v) { return !(v & 0x2000u) && !std::binary_search(kept.begin(), kept.end(), v & kWalkKey); }), w.end());
        base[i + 1] = base[i] + w.size();
    }
    const size_t N = (size_t)base[6400];
    std::vector<u16> tileOf(N);
    for (u32 i = 0; i < 6400; ++i) std::fill(tileOf.begin() + (size_t)base[i], tileOf.begin() + (size_t)base[i + 1], (u16)i);
    auto node = [&](size_t i) { return out[tileOf[i]].walk[i - (size_t)base[tileOf[i]]]; };
    auto place = [&](size_t i, i32& x, i32& z) {
        const u32 cell = (node(i) & kWalkKey) >> 16, t = tileOf[i];
        x = (i32)((t % 80) * 128 + cell % 128); z = (i32)((t / 80) * 128 + cell / 128);
    };
    auto neighbours = [&](size_t i, auto&& f) {
        i32 x, z;
        place(i, x, z);
        const int h = node(i) & 0x1FFF;
        for (int dz = -1; dz <= 1; ++dz)
            for (int dx = -1; dx <= 1; ++dx)
            {
                const i32 nx = x + dx, nz = z + dz;
                if ((!dx && !dz) || nx < 0 || nz < 0 || nx >= 10240 || nz >= 10240) continue;
                const u32 t = (u32)(nz / 128) * 80 + (u32)(nx / 128), cell = (u32)((nz % 128) * 128 + nx % 128);
                const auto& w = out[t].walk;
                for (auto it = std::lower_bound(w.begin(), w.end(), cell, [](u32 a, u32 c) { return ((a & kWalkKey) >> 16) < c; }); it != w.end() && ((*it & kWalkKey) >> 16) == cell; ++it)
                    if (std::abs((int)(*it & 0x1FFF) - h) <= Rule::kReach) f((size_t)base[t] + (size_t)(it - w.begin()), dx && dz ? 7u : 5u);
            }
    };
    std::vector<u8> seen(N, 0);
    std::vector<u32> part;
    // The way to the open in fifths of a metre, not told apart beyond kDeepInside; 0xFF: no way.
    std::vector<u8> dist(N);
    const auto measure = [&](auto&& isOpen) {
        std::fill(dist.begin(), dist.end(), (u8)0xFF);
        std::vector<std::vector<u32>> bucket(Rule::kDeepInside + 1);
        for (size_t i = 0; i < N; ++i)
            if ((node(i) & 0x8000u) || isOpen(i)) { dist[i] = 0; bucket[0].push_back((u32)i); }
        for (u32 d = 0; d <= Rule::kDeepInside; ++d)
            for (size_t q = 0; q < bucket[d].size(); ++q)
            {
                const u32 i = bucket[d][q];
                if (dist[i] != d) continue;
                neighbours(i, [&](size_t j, u32 step) {
                    const u32 nd = std::min(d + step, Rule::kDeepInside);
                    if (nd < dist[j]) { dist[j] = (u8)nd; bucket[nd].push_back((u32)j); }
                });
            }
    };
    // Spreads part over the neighbours that f accepts.
    const auto spread = [&](auto&& f) {
        for (size_t q = 0; q < part.size(); ++q)
            neighbours(part[q], [&](size_t j, u32) { if (!seen[j] && f(j)) { seen[j] = 1; part.push_back((u32)j); } });
    };

    // 1. The marks. Every floor under a high roof counts as open here: a tree, an arch, a bridge.
    measure([&](size_t i) { return (node(i) & kTall) != 0; });
    const auto farIn = [&](size_t k) { return dist[k] >= Rule::kDoorway; };
    std::vector<u32> marked;
    for (size_t i = 0; i < N; ++i)
    {
        if (seen[i] || !farIn(i)) continue;
        part.assign(1, (u32)i);
        seen[i] = 1;
        spread(farIn);
        u32 deep = 0, below = 0;
        for (u32 k : part)
        {
            deep += dist[k] >= Rule::kDeepInside;
            below += !(node(k) & 0x2000u);
        }
        if (!deep) continue;
        i32 x, z;
        place(i, x, z);
        if (list && part.size() - below >= 20)
            std::printf("place %d/%.1f/%d below %u above %u deep %u\n", x, (node(i) & 0x1FFF) * 0.5, z, below, (u32)part.size() - below, deep);
        if (below < Rule::kInsideMinArea) { ++is.houses; continue; }
        ++is.places;
        marked.insert(marked.end(), part.begin(), part.end());
    }
    is.marked = marked.size();

    // 2. The rest of such a building joins the plan without a mark: the high hall in the middle of a tower. A
    // high roof is open here only where the ground under it borders on the open sky.
    std::fill(seen.begin(), seen.end(), (u8)0);
    std::vector<bool> open(N, false);
    for (size_t i = 0; i < N; ++i)
    {
        if (seen[i] || !(node(i) & kTall)) continue;
        part.assign(1, (u32)i);
        seen[i] = 1;
        spread([&](size_t j) { return (node(j) & kTall) != 0; });
        if (std::any_of(part.begin(), part.end(), [&](u32 k) { return (node(k) & 0x8000u) != 0; }))
            for (u32 k : part) open[k] = true;
    }
    measure([&](size_t i) { return (bool)open[i]; });
    std::fill(seen.begin(), seen.end(), (u8)0);
    for (u32 k : marked) seen[k] = 1;
    part = marked;
    spread(farIn);
    for (size_t q = 0; q < part.size(); ++q)
    {
        const u32 k = part[q], v = node(k);
        const bool mark = q < marked.size();
        if (v & 0x2000u) { out[tileOf[k]].entries.push_back((v & (kWalkKey | 0x6000u)) | (mark ? 0x8000u : 0u)); ++is.added; }
        else if (mark) seen[k] = 2;
    }
    for (u32 t = 0; t < 6400; ++t)
    {
        const auto& w = out[t].walk;
        auto& ent = out[t].entries;
        for (u32& e : ent)
        {
            const auto it = std::lower_bound(w.begin(), w.end(), e & kWalkKey, [](u32 a, u32 b) { return (a & kWalkKey) < b; });
            if (seen[(size_t)base[t] + (size_t)(it - w.begin())] == 2) e |= 0x8000u;
        }
        std::sort(ent.begin(), ent.end());
    }
}

// ------------------------------------------------------------------ file writer

struct Built { std::vector<u8> file; u32 chunks = 0, runs = 0, entries = 0; u64 edgeBytes = 0, deltaBytes = 0; };

static void BuildFile(const std::vector<TileOut>& out, u32 dataVersion, Built& bo)
{
    const u32 CPA = 320;
    std::vector<u8>& f = bo.file;
    f.assign(64 + 4ull * CPA * CPA, 0);
    struct Cell { u16 h; u8 edge; bool inside; };
    std::vector<std::vector<Cell>> cells(32);
    struct Str { u32 x0; std::vector<u16> h; std::vector<u8> e; bool inside; bool used; };
    u32 chunkCount = 0, strandCount = 0, floorCount = 0;
    std::vector<u8> data;
    std::vector<Str> open, next, done;
    for (u32 cz = 0; cz < CPA; ++cz)
        for (u32 cx = 0; cx < CPA; ++cx)
        {
            const TileOut& to = out[(cz / 4) * 80 + cx / 4];
            if (to.entries.empty()) continue;
            const u32 lx0 = (cx % 4) * 32, lz0 = (cz % 4) * 32;
            data.clear();
            u16 rowStart[33];
            u32 ns = 0;
            u16 minH = 0xFFFF, maxH = 0;
            for (u32 r = 0; r < 32; ++r)
            {
                rowStart[r] = (u16)data.size();
                for (auto& v : cells) v.clear();
                const u32 lz = lz0 + r;
                for (auto it = std::lower_bound(to.entries.begin(), to.entries.end(), (lz * 128 + lx0) << 16); it != to.entries.end(); ++it)
                {
                    u32 cell = *it >> 16;
                    if (cell >= lz * 128 + lx0 + 32) break;
                    cells[cell - (lz * 128 + lx0)].push_back({ (u16)(*it & 0x1FFF), (u8)((*it >> 14) & 1), (*it & 0x8000u) != 0 });
                }
                for (auto& v : cells) std::sort(v.begin(), v.end(), [](const Cell& a, const Cell& b) { return a.h < b.h; });
                // greedy strands: extend the open strand with the closest height (|dh| <= 7 units)
                open.clear(); done.clear();
                for (u32 x = 0; x <= 32; ++x)
                {
                    next.clear();
                    for (auto& o : open) o.used = false;
                    if (x < 32)
                        for (const Cell& c : cells[x])
                        {
                            int best = -1, bd = 1 << 30;
                            for (size_t k = 0; k < open.size(); ++k)
                            {
                                if (open[k].used || open[k].inside != c.inside) continue;
                                int d = std::abs((int)open[k].h.back() - (int)c.h);
                                if (d <= 7 && d < bd) { bd = d; best = (int)k; }
                            }
                            if (best >= 0)
                            {
                                open[best].used = true;
                                Str s2 = std::move(open[best]);
                                s2.h.push_back(c.h); s2.e.push_back(c.edge);
                                s2.used = false;
                                next.push_back(std::move(s2));
                                open[best].h.clear();
                            }
                            else next.push_back({ x, { c.h }, { c.edge }, c.inside, false });
                        }
                    for (auto& o : open) if (!o.used && !o.h.empty()) done.push_back(std::move(o));
                    open.swap(next);
                }
                std::sort(done.begin(), done.end(), [](const Str& a, const Str& b) { return a.x0 != b.x0 ? a.x0 < b.x0 : a.h[0] < b.h[0]; });
                for (const Str& s2 : done)
                {
                    const u32 len = (u32)s2.h.size();
                    bool anyEdge = false;
                    for (u8 e : s2.e) anyEdge |= e != 0;
                    data.push_back((u8)(s2.x0 | (anyEdge ? 32 : 0) | (s2.inside ? 64 : 0)));
                    data.push_back((u8)len);
                    const u16 hk = (u16)(s2.h[0] | 0x2000);
                    data.push_back((u8)hk); data.push_back((u8)(hk >> 8));
                    const size_t d0 = data.size();
                    data.resize(d0 + len / 2, 0);
                    for (u32 k = 1; k < len; ++k)
                    {
                        int d = (int)s2.h[k] - (int)s2.h[k - 1];
                        data[d0 + (k - 1) / 2] |= (u8)((d & 15) << (((k - 1) & 1) * 4));
                    }
                    bo.deltaBytes += len / 2;
                    if (anyEdge)
                    {
                        const size_t e0 = data.size();
                        data.resize(e0 + (len + 7) / 8, 0);
                        for (u32 k = 0; k < len; ++k) if (s2.e[k]) data[e0 + k / 8] |= (u8)(1u << (k & 7));
                        bo.edgeBytes += (len + 7) / 8;
                    }
                    for (u16 h : s2.h) { minH = std::min(minH, h); maxH = std::max(maxH, h); }
                    ++ns;
                    floorCount += len;
                }
                if (data.size() > 0xFFFF) Fail("chunk data overflow");
            }
            if (ns == 0) continue;
            rowStart[32] = (u16)data.size();
            std::vector<u8> rec(EmCave::kChunkHeadBytes, 0);
            auto w16 = [&](size_t at, u16 v) { rec[at] = (u8)v; rec[at + 1] = (u8)(v >> 8); };
            w16(0, minH); w16(2, maxH); w16(4, (u16)ns); w16(6, (u16)data.size());
            for (int r = 0; r <= 32; ++r) w16(8 + 2 * r, rowStart[r]);
            rec.insert(rec.end(), data.begin(), data.end());
            while (rec.size() & 3) rec.push_back(0);
            const u32 off = (u32)f.size();
            u8* ix = &f[64 + 4ull * (cz * CPA + cx)];
            ix[0] = (u8)off; ix[1] = (u8)(off >> 8); ix[2] = (u8)(off >> 16); ix[3] = (u8)(off >> 24);
            f.insert(f.end(), rec.begin(), rec.end());
            ++chunkCount;
            strandCount += ns;
        }
    auto w32 = [&](size_t at, u32 v) { f[at] = (u8)v; f[at + 1] = (u8)(v >> 8); f[at + 2] = (u8)(v >> 16); f[at + 3] = (u8)(v >> 24); };
    auto w16 = [&](size_t at, u16 v) { f[at] = (u8)v; f[at + 1] = (u8)(v >> 8); };
    std::memcpy(&f[0], EmCave::kMagic, 8);
    w32(8, EmCave::kVersion); w32(12, 64); w32(16, EmCave::kExpectedBuild); w32(20, dataVersion);
    w32(24, 10240); w16(28, 32); w16(30, (u16)CPA); w16(32, 2); w16(34, 0);
    w32(36, 64); w32(40, chunkCount); w32(44, strandCount); w32(48, floorCount); w32(52, (u32)f.size()); w32(56, 0);
    w32(60, 0);
    w32(56, EmCave::FileCrc(f.data(), f.size()));
    bo.chunks = chunkCount; bo.runs = strandCount; bo.entries = floorCount;
}

// Expand a file back into per-tile sorted entry lists.
static void LoadEntries(const EmCave::Reader& rd, std::vector<std::vector<u32>>& tiles)
{
    tiles.assign(6400, {});
    for (i32 cz = 0; cz < 320; ++cz)
        for (i32 cx = 0; cx < 320; ++cx)
        {
            const u8* c = rd.Chunk(cx, cz);
            if (!c) continue;
            std::vector<u32>& t = tiles[(cz / 4) * 80 + cx / 4];
            for (u32 r = 0; r < 32; ++r)
                EmCave::Reader::ForRow(c, r, [&](u32 x, u32 h, bool edge, bool inside) {
                    u32 lx = (u32)(cx % 4) * 32 + x, lz = (u32)(cz % 4) * 32 + r;
                    t.push_back(((lz * 128 + lx) << 16) | h | 0x2000u | (edge ? 0x4000u : 0u) | (inside ? 0x8000u : 0u));
                });
        }
    for (auto& t : tiles) std::sort(t.begin(), t.end());
}

// ------------------------------------------------------------------ gen mode

static int RunGen(const std::wstring& kfcDir, const std::wstring& game, const std::wstring& resDir, const std::wstring& heightPath, const std::wstring& outPath,
                  int threads, std::vector<u32> only, double minutes, bool listPlaces)
{
    const double t0 = Now();
    AssertWritable(outPath);
    VoxelWorld vw;
    vw.Open(kfcDir, game, resDir, 6);
    if (vw.tilesX != 80 || vw.tilesZ != 80 || vw.tileVoxels != 256) Fail("unexpected L6 layout");
    HeightMap hm;
    hm.Load(heightPath);
    InitBoxes();
    std::printf("kfc %s | L6 80x80 tiles | threads %d\n", vw.kfc.version.c_str(), threads);
    Gen g;
    g.vw = &vw; g.hm = &hm;
    g.rows.assign(6400, nullptr);
    g.out.assign(6400, TileOut());
    std::vector<char> want(6400, only.empty() ? 1 : 0);
    for (u32 t : only) if (t < 6400) want[t] = 1;
    u64 bytesRead = 0;
    double ioTime = 0;
    bool timedOut = false;
    std::vector<std::unique_ptr<Worker>> workers;
    for (int i = 0; i < threads; ++i) workers.emplace_back(new Worker());
    for (u32 tz = 0; tz < 80; ++tz)
    {
        bool rowWanted = false;
        for (u32 tx = 0; tx < 80; ++tx) rowWanted |= want[tz * 80 + tx] != 0;
        // drop rows that are no longer needed
        if (tz >= 2) for (u32 tx = 0; tx < 80; ++tx) g.rows[(tz - 2) * 80 + tx].reset();
        if (!rowWanted) continue;
        if (minutes > 0 && Now() - t0 > minutes * 60) { timedOut = true; break; }
        // load needed raw tiles: neighbours of wanted tiles in rows tz-1..tz+1
        double ti = Now();
        for (int dz = -1; dz <= 1; ++dz)
        {
            int z = (int)tz + dz;
            if (z < 0 || z >= 80) continue;
            for (int x = 0; x < 80; ++x)
            {
                bool need = false;
                for (int ddx = -1; ddx <= 1; ++ddx)
                {
                    int wx = x + ddx;
                    if (wx >= 0 && wx < 80 && want[tz * 80 + wx]) need = true;
                }
                if (!need || g.rows[z * 80 + x]) continue;
                auto rt = std::make_shared<RawTile>();
                rt->d = vw.ReadTile((u32)(z * 80 + x));
                bytesRead += rt->d.size();
                rt->v.Init(rt->d.data(), rt->d.size());
                if (!rt->v.valid) Fail("bad tile " + std::to_string(z * 80 + x));
                g.rows[z * 80 + x] = rt;
            }
        }
        ioTime += Now() - ti;
        std::atomic<int> next{ 0 };
        std::vector<std::thread> th;
        std::mutex em;
        std::string err;
        for (int w = 0; w < threads; ++w)
            th.emplace_back([&, w]() {
                SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_IDLE);
                for (;;)
                {
                    int tx = next++;
                    if (tx >= 80) break;
                    if (!want[tz * 80 + tx]) continue;
                    try { ProcessTile(g, (u32)tx, tz, *workers[w]); }
                    catch (const std::exception& e) { std::lock_guard<std::mutex> l(em); err = e.what(); }
                }
            });
        for (auto& t : th) t.join();
        if (!err.empty()) Fail(err);
        u64 kept = 0;
        for (u32 tx = 0; tx < 80; ++tx) kept += g.out[tz * 80 + tx].kept;
        std::printf("row %2u done | %.1f s | read %.0f MB (io %.1f s) | floors this row %llu\n", tz, Now() - t0, bytesRead / 1048576.0, ioTime, (unsigned long long)kept);
        std::fflush(stdout);
    }
    const double tGen = Now() - t0;
    ReachStats rs;
    g_listParts = listPlaces;
    {
        double tr = Now();
        ReachFilter(g.out, rs);
        std::printf("reachability: floors %llu -> %llu | components kept %llu (exit %llu, hall %llu), dropped %llu (sealed; hall slivers %llu) | edge floors %llu -> %llu | %.1f s\n",
                    (unsigned long long)rs.floorsIn, (unsigned long long)rs.floorsKept, (unsigned long long)rs.compsKept, (unsigned long long)rs.exitComps,
                    (unsigned long long)rs.hallComps, (unsigned long long)rs.compsDropped, (unsigned long long)rs.hallSlivers, (unsigned long long)rs.wallsIn, (unsigned long long)rs.wallsKept, Now() - tr);
    }
    {
        double tr = Now();
        InsideStats is;
        MarkInside(g.out, is, listPlaces);
        std::printf("inside: %llu floors in %llu places, %llu of them not below the terrain (added) | left out: %llu houses | %.1f s\n",
                    (unsigned long long)is.marked, (unsigned long long)is.places, (unsigned long long)is.added, (unsigned long long)is.houses, Now() - tr);
    }
    // totals
    TileOut tot;
    u32 tilesDone = 0, tilesNonEmpty = 0, maxA = 0;
    for (auto& t : g.out)
    {
        if (!t.done) continue;
        ++tilesDone;
        if (!t.entries.empty()) ++tilesNonEmpty;
        tot.cand += t.cand; tot.kept += t.kept; tot.noise += t.noise; tot.overflow += t.overflow; tot.walls += t.walls;
        tot.terrainRejected += t.terrainRejected; tot.hallNoCeil += t.hallNoCeil; tot.bricksNotOk += t.bricksNotOk; tot.decodeErr += t.decodeErr;
        maxA = std::max(maxA, t.maxA);
        tot.maxFloors = std::max(tot.maxFloors, t.maxFloors);
    }
    std::printf("generated %u tiles (%u with entries) in %.1f s (%.1f min), %.0f MB read%s\n", tilesDone, tilesNonEmpty, tGen, tGen / 60, bytesRead / 1048576.0, timedOut ? " | TIME BOX HIT" : "");
    std::printf("candidates %llu | kept floors %llu | noise dropped %llu | overflow (>%d per cell) %llu | edge floors %llu | terrain-rejected %llu | hall floors without ceiling %llu | max a %u (%.0f m) | max floors per cell %u (before reachability)\n",
                (unsigned long long)tot.cand, (unsigned long long)tot.kept, (unsigned long long)tot.noise, Rule::kMaxFloors, (unsigned long long)tot.overflow, (unsigned long long)tot.walls,
                (unsigned long long)tot.terrainRejected, (unsigned long long)tot.hallNoCeil, maxA, maxA * 4.0, tot.maxFloors);
    std::printf("decode: bricks not ok %llu, block/brick errors %llu\n", (unsigned long long)tot.bricksNotOk, (unsigned long long)tot.decodeErr);
    // missing tiles list (time box)
    if (timedOut)
    {
        u32 missing = 0;
        for (u32 i = 0; i < 6400; ++i) if (want[i] && !g.out[i].done) ++missing;
        std::printf("tiles left: %u\n", missing);
    }
    // write
    const u32 dataVersion = (u32)std::strtoul(vw.kfc.version.c_str(), nullptr, 10);
    Built bo;
    BuildFile(g.out, dataVersion, bo);
    WriteAll(outPath, bo.file.data(), bo.file.size());
    std::printf("wrote %zu bytes (%.2f MB) | chunks %u | strands %u | floor cells %u | delta bytes %llu | edge-mask bytes %llu\n", bo.file.size(), bo.file.size() / 1048576.0, bo.chunks, bo.runs, bo.entries, (unsigned long long)bo.deltaBytes, (unsigned long long)bo.edgeBytes);
    // self-test: read back from disk, compare every entry with the in-memory result
    std::vector<u8> back = ReadAll(outPath);
    EmCave::Reader rd;
    const char* e = nullptr;
    if (!rd.Open(back.data(), back.size(), &e)) Fail(std::string("self-test: reader rejected the file: ") + e);
    std::vector<std::vector<u32>> tiles;
    LoadEntries(rd, tiles);
    u64 mism = 0, total = 0;
    for (u32 i = 0; i < 6400; ++i)
    {
        total += g.out[i].entries.size();
        if (tiles[i] != g.out[i].entries) ++mism;
    }
    // CellEntries spot check on every kept floor of up to 200 tiles
    u64 cellChecks = 0, cellBad = 0;
    int tilesChecked = 0;
    for (u32 i = 0; i < 6400 && tilesChecked < 200; ++i)
    {
        const auto& en = g.out[i].entries;
        if (en.empty()) continue;
        ++tilesChecked;
        size_t k = 0;
        while (k < en.size())
        {
            u32 cell = en[k] >> 16;
            size_t k2 = k;
            while (k2 < en.size() && (en[k2] >> 16) == cell) ++k2;
            u16 buf[32];
            i32 x = (i32)((i % 80) * 128 + (cell % 128)), z = (i32)((i / 80) * 128 + (cell / 128));
            u32 n = rd.CellEntries(x, z, buf, 32);
            std::sort(buf, buf + std::min<u32>(n, 32));
            bool ok = n == k2 - k;
            for (size_t t = 0; ok && t < n; ++t) ok = buf[t] == (u16)(en[k + t] & 0xFFFF);
            ++cellChecks;
            if (!ok) ++cellBad;
            k = k2;
        }
    }
    // corruption checks: one flipped byte -> crc mismatch; truncated -> size mismatch; bad magic; bad strand
    int corrupt = 0;
    {
        std::vector<u8> bad = back;
        bad[bad.size() / 2] ^= 0x10;
        EmCave::Reader r2; const char* e2 = "";
        if (!r2.Open(bad.data(), bad.size(), &e2) && std::strcmp(e2, "crc mismatch") == 0) ++corrupt;
        if (!r2.Open(back.data(), back.size() - 4, &e2) && std::strcmp(e2, "size mismatch") == 0) ++corrupt;
        bad = back; bad[0] = 'X';
        if (!r2.Open(bad.data(), bad.size(), &e2) && std::strcmp(e2, "bad magic") == 0) ++corrupt;
        bad = back;
        u32 off = 0;
        for (u32 i = 0; i < 320 * 320 && !off; ++i) off = R32(&bad[64 + 4ull * i]);
        bad[off + EmCave::kChunkHeadBytes + 1] = 0;   // strand len 0, crc check off
        if (!r2.Open(bad.data(), bad.size(), &e2, false)) ++corrupt;
        std::printf("corruption checks: %d of 4 rejected\n", corrupt);
    }
    if (corrupt != 4) mism++;
    std::printf("self-test: %s | tiles mismatching %llu of 6400 | entries %llu | CellEntries checks %llu bad %llu\n",
                (mism == 0 && cellBad == 0) ? "PASS" : "FAIL", (unsigned long long)mism, (unsigned long long)total, (unsigned long long)cellChecks, (unsigned long long)cellBad);
    std::printf("total %.1f s\n", Now() - t0);
    return (mism == 0 && cellBad == 0) ? 0 : 3;
}

// ------------------------------------------------------------------ report mode

struct Img
{
    int w = 0, h = 0;
    std::vector<u8> px;
    void Init(int W_, int H_, u8 r, u8 g, u8 b) { w = W_; h = H_; px.resize((size_t)w * h * 3); for (size_t i = 0; i < px.size(); i += 3) { px[i] = r; px[i + 1] = g; px[i + 2] = b; } }
    void Set(int x, int y, u8 r, u8 g, u8 b) { if (x < 0 || y < 0 || x >= w || y >= h) return; u8* p = &px[((size_t)y * w + x) * 3]; p[0] = r; p[1] = g; p[2] = b; }
    void Save(const std::wstring& path) const
    {
        std::string hdr = "P6\n" + std::to_string(w) + " " + std::to_string(h) + "\n255\n";
        std::vector<u8> all(hdr.begin(), hdr.end());
        all.insert(all.end(), px.begin(), px.end());
        WriteAll(path, all.data(), all.size());
    }
    void Cross(int x, int y, int r, u8 R, u8 G, u8 B)
    {
        for (int k = -r; k <= r; ++k) { Set(x + k, y, R, G, B); Set(x, y + k, R, G, B); Set(x + k, y + 1, R, G, B); Set(x + 1, y + k, R, G, B); }
    }
    void Ring(int x, int y, int r, u8 R, u8 G, u8 B)
    {
        for (int a = 0; a < 360; ++a)
            for (int t = 0; t < 2; ++t)
            {
                double rr = r + t;
                Set(x + (int)std::lround(rr * std::cos(a * 3.14159265 / 180)), y + (int)std::lround(rr * std::sin(a * 3.14159265 / 180)), R, G, B);
            }
    }
};

static void Ramp(double t, u8& r, u8& g, u8& b)   // 0 blue -> cyan -> green -> yellow -> red
{
    t = std::max(0.0, std::min(1.0, t));
    const double s[5][3] = { { 40, 70, 200 }, { 30, 190, 210 }, { 60, 200, 70 }, { 240, 220, 50 }, { 230, 60, 40 } };
    double f = t * 4; int i = std::min(3, (int)f); double a = f - i;
    r = (u8)(s[i][0] + (s[i + 1][0] - s[i][0]) * a);
    g = (u8)(s[i][1] + (s[i + 1][1] - s[i][1]) * a);
    b = (u8)(s[i][2] + (s[i + 1][2] - s[i][2]) * a);
}

// Plan view: x [x0,x1), z [z0,z1), 1 px per m, north up. Only floors with y in [y0, y1]; the top-most
// floor wins (colour = height); empty pixels next to an edge floor are drawn as dark rock walls.
static int HallAt(double x, double y, double z);
static void Plan(const EmCave::Reader& rd, int x0, int z0, int x1, int z1, double y0, double y1, Img& im, int hallOnly = -1)
{
    im.Init(x1 - x0, z1 - z0, 18, 18, 22);
    const int w = x1 - x0, hgt = z1 - z0;
    std::vector<int> top((size_t)w * hgt, -1);
    std::vector<u8> edge((size_t)w * hgt, 0);
    u16 buf[64];
    for (int z = z0; z < z1; ++z)
        for (int x = x0; x < x1; ++x)
        {
            u32 n = std::min<u32>(64, rd.CellEntries(x, z, buf, 64));
            size_t i = (size_t)(z1 - 1 - z) * w + (x - x0);
            for (u32 k = 0; k < n; ++k)
            {
                double y = EmCave::EntryHeight(buf[k]) * 0.5;
                if (y < y0 || y > y1) continue;
                if (hallOnly >= 0 && HallAt(x + 0.5, y, z + 0.5) != hallOnly) continue;
                if ((int)EmCave::EntryHeight(buf[k]) > top[i]) { top[i] = (int)EmCave::EntryHeight(buf[k]); edge[i] = EmCave::EntryEdge(buf[k]); }
            }
        }
    for (int r = 0; r < hgt; ++r)
        for (int c = 0; c < w; ++c)
        {
            size_t i = (size_t)r * w + c;
            u8 R, G, B;
            if (top[i] >= 0) { Ramp((top[i] * 0.5 - y0) / std::max(1.0, y1 - y0), R, G, B); im.Set(c, r, R, G, B); continue; }
            int nb = -1;
            for (int dr = -1; dr <= 1; ++dr)
                for (int dc = -1; dc <= 1; ++dc)
                {
                    int rr = r + dr, cc = c + dc;
                    if (rr < 0 || cc < 0 || rr >= hgt || cc >= w) continue;
                    size_t j = (size_t)rr * w + cc;
                    if (top[j] >= 0 && edge[j]) nb = std::max(nb, top[j]);
                }
            if (nb >= 0) { Ramp((nb * 0.5 - y0) / std::max(1.0, y1 - y0), R, G, B); im.Set(c, r, (u8)(R * 0.3), (u8)(G * 0.3), (u8)(B * 0.3)); }
        }
}

struct UF
{
    std::vector<u32> p;
    u32 Find(u32 x) { while (p[x] != x) { p[x] = p[p[x]]; x = p[x]; } return x; }
    void Union(u32 a, u32 b) { a = Find(a); b = Find(b); if (a != b) { if (a < b) std::swap(a, b); p[a] = b; } }
};

static int RunReport(const std::wstring& inPath, const std::wstring& heightPath, const std::wstring& poisPath, const std::wstring& logPath, const std::wstring& pngDir, bool bench)
{
    InitBoxes();
    std::vector<u8> data = ReadAll(inPath);
    EmCave::Reader rd;
    const char* e = nullptr;
    double t = Now();
    if (!rd.Open(data.data(), data.size(), &e)) Fail(std::string("reader: ") + e);
    std::printf("file %zu bytes | build %u | data %u | chunks %u | strands %u | floor cells %u | open+crc %.1f ms\n", data.size(), rd.Head().gameBuild, rd.Head().dataVersion,
                rd.Head().chunkCount, rd.Head().strandCount, rd.Head().floorCount, (Now() - t) * 1000);
    HeightMap hm;
    hm.Load(heightPath);
    // --- positions
    struct P { double x, y, z; std::string tag; };
    std::vector<P> pos;
    {
        std::vector<u8> lb = ReadAll(logPath);
        std::string s(lb.begin(), lb.end());
        size_t i = 0;
        while (i < s.size())
        {
            size_t j = s.find('\n', i);
            if (j == std::string::npos) j = s.size();
            std::string line = s.substr(i, j - i);
            i = j + 1;
            size_t sp = line.find(' ');
            if (sp == std::string::npos) continue;
            P p{};
            if (std::sscanf(line.c_str() + sp + 1, "%lf/%lf/%lf", &p.x, &p.y, &p.z) == 3) { p.tag = "temple"; pos.push_back(p); }
        }
        pos.push_back({ 5900.0, 760.0, 1495.0, "scavenger" });
    }
    int onCell = 0, on3 = 0;
    std::printf("\n== positions (on or within 1 m above a floor: floor-0.5 <= y <= floor+1.0)\n");
    for (auto& p : pos)
    {
        int cx = (int)std::floor(p.x), cz = (int)std::floor(p.z);
        auto best = [&](int dx, int dz, double& dy) {
            u16 buf[32];
            u32 n = std::min<u32>(32, rd.CellEntries(cx + dx, cz + dz, buf, 32));
            bool hit = false;
            dy = 1e9;
            for (u32 k = 0; k < n; ++k)
            {
                double d = p.y - EmCave::EntryHeight(buf[k]) * 0.5;
                if (std::fabs(d) < std::fabs(dy)) dy = d;
                if (d >= -0.5 && d <= 1.0) hit = true;
            }
            return hit;
        };
        double dy0;
        bool h0 = best(0, 0, dy0);
        bool h3 = h0;
        double dyb = dy0;
        for (int dz = -1; dz <= 1; ++dz) for (int dx = -1; dx <= 1; ++dx) { double d; if (best(dx, dz, d)) h3 = true; if (std::fabs(d) < std::fabs(dyb)) dyb = d; }
        onCell += h0; on3 += h3;
        if (!h0) std::printf("  miss %s %.1f/%.1f/%.1f nearest floor dy %.2f (3x3: %s, dy %.2f)\n", p.tag.c_str(), p.x, p.y, p.z, dy0, h3 ? "hit" : "miss", dyb);
    }
    std::printf("positions %zu: on own cell %d, within 3x3 cells %d\n", pos.size(), onCell, on3);
    {
        int open = 0, tol2 = 0;
        for (auto& p : pos)
        {
            bool anyFloor = false, hit2 = false;
            for (int dz = -1; dz <= 1; ++dz) for (int dx = -1; dx <= 1; ++dx)
            {
                u16 buf[32]; u32 n = std::min<u32>(32, rd.CellEntries((int)std::floor(p.x) + dx, (int)std::floor(p.z) + dz, buf, 32));
                for (u32 k = 0; k < n; ++k)
                {
                    double d = p.y - EmCave::EntryHeight(buf[k]) * 0.5;
                    if (std::fabs(d) < 20) anyFloor = true;
                    if (d >= -2.0 && d <= 2.0) hit2 = true;
                }
            }
            if (!anyFloor) ++open;
            if (hit2) ++tol2;
        }
        std::printf("positions with no floor within 20 m in 3x3 (open sky, not under rock): %d | within -2..+2 m in 3x3: %d\n", open, tol2);
    }
    // --- components over all floor entries
    std::vector<std::vector<u32>> tiles;
    LoadEntries(rd, tiles);
    std::vector<u64> base(6401, 0);
    for (u32 i = 0; i < 6400; ++i) base[i + 1] = base[i] + tiles[i].size();
    const u64 N = base[6400];
    UF uf;
    uf.p.resize((size_t)N);
    for (u64 i = 0; i < N; ++i) uf.p[(size_t)i] = (u32)i;
    auto findCell = [&](i32 x, i32 z, u64& b, u64& e2) {
        b = e2 = 0;
        if (x < 0 || z < 0 || x >= 10240 || z >= 10240) return;
        u32 ti = (u32)(z / 128) * 80 + (u32)(x / 128);
        u32 cell = (u32)((z % 128) * 128 + (x % 128));
        const auto& v = tiles[ti];
        auto lo = std::lower_bound(v.begin(), v.end(), cell << 16);
        auto hi = std::lower_bound(lo, v.end(), (cell + 1) << 16);
        b = base[ti] + (lo - v.begin()); e2 = base[ti] + (hi - v.begin());
    };
    auto entryAt = [&](u64 g2) -> u32 {
        u32 ti = (u32)(std::upper_bound(base.begin(), base.end(), g2) - base.begin()) - 1;
        return tiles[ti][(size_t)(g2 - base[ti])];
    };
    for (u32 ti = 0; ti < 6400; ++ti)
    {
        const auto& v = tiles[ti];
        for (size_t k = 0; k < v.size(); ++k)
        {
            u32 cell = v[k] >> 16;
            i32 x = (i32)((ti % 80) * 128 + cell % 128), z = (i32)((ti / 80) * 128 + cell / 128);
            int h = v[k] & 0x1FFF;
            const i32 nx[2] = { x + 1, x }, nz[2] = { z, z + 1 };
            for (int d = 0; d < 2; ++d)
            {
                u64 b, e2;
                findCell(nx[d], nz[d], b, e2);
                for (u64 q = b; q < e2; ++q)
                {
                    u32 en = entryAt(q);
                    if (std::abs((int)(en & 0x1FFF) - h) <= Rule::kMerge) uf.Union((u32)(base[ti] + k), (u32)q);
                }
            }
        }
    }
    struct Comp { u32 area = 0; i32 x0 = 1 << 30, z0 = 1 << 30, x1 = -1, z1 = -1; int h0 = 1 << 30, h1 = -1; u32 hallCells[8] = {}; double sx = 0, sz = 0; };
    std::map<u32, Comp> comps;
    u64 floorsTotal = 0, wallsTotal = 0;
    // per hall stats
    struct HS { u64 area = 0; std::map<int, u64> hist; i32 x0 = 1 << 30, z0 = 1 << 30, x1 = -1, z1 = -1; u64 entries = 0; };
    std::vector<HS> hs(kHallCount);
    for (u32 ti = 0; ti < 6400; ++ti)
    {
        const auto& v = tiles[ti];
        u32 lastCellHall[kHallCount];
        for (auto& l : lastCellHall) l = 0xFFFFFFFF;
        for (size_t k = 0; k < v.size(); ++k)
        {
            if (v[k] & 0x4000u) ++wallsTotal;
            ++floorsTotal;
            u32 cell = v[k] >> 16;
            i32 x = (i32)((ti % 80) * 128 + cell % 128), z = (i32)((ti / 80) * 128 + cell / 128);
            int h = v[k] & 0x1FFF;
            Comp& c = comps[uf.Find((u32)(base[ti] + k))];
            ++c.area;
            c.x0 = std::min(c.x0, x); c.x1 = std::max(c.x1, x); c.z0 = std::min(c.z0, z); c.z1 = std::max(c.z1, z);
            c.h0 = std::min(c.h0, h); c.h1 = std::max(c.h1, h);
            c.sx += x; c.sz += z;
            int hall = HallAt(x + 0.5, h * 0.5, z + 0.5);
            if (hall >= 0)
            {
                ++c.hallCells[hall];
                HS& s = hs[hall];
                ++s.entries;
                if (lastCellHall[hall] != cell) { ++s.area; lastCellHall[hall] = cell; }
                s.hist[h]++;
                s.x0 = std::min(s.x0, x); s.x1 = std::max(s.x1, x); s.z0 = std::min(s.z0, z); s.z1 = std::max(s.z1, z);
            }
        }
    }
    std::printf("\nfloor entries %llu, edge floors %llu, components %zu\n", (unsigned long long)floorsTotal, (unsigned long long)wallsTotal, comps.size());
    std::printf("\n== Hollow Halls (cells whose floor lies inside the hall's boxes)\n");
    for (int h = 0; h < kHallCount; ++h)
    {
        HS& s = hs[h];
        // levels: 1 m height bins with >= 100 floor entries, clustered when gaps < 6 m
        std::map<int, u64> m1;
        for (auto& kv : s.hist) m1[kv.first / 2] += kv.second;
        int levels = 0; int last = -1000;
        std::string lv;
        int clusterStart = -1; u64 clusterSum = 0;
        auto flush = [&]() { if (clusterStart >= 0 && clusterSum >= 200) { ++levels; char b[64]; std::snprintf(b, 64, "%s%d..%d", lv.empty() ? "" : ",", clusterStart, last); lv += b; } };
        for (auto& kv : m1)
        {
            if (kv.second < 20) continue;
            if (kv.first - last > 6) { flush(); clusterStart = kv.first; clusterSum = 0; }
            clusterSum += kv.second; last = kv.first;
        }
        flush();
        // largest component inside this hall
        u32 bestA = 0; const Comp* bc = nullptr;
        for (auto& kv : comps) if (kv.second.hallCells[h] > bestA) { bestA = kv.second.hallCells[h]; bc = &kv.second; }
        std::printf("%-16s area %7llu m2 | floor entries %7llu | distinct heights (0.5 m) %4zu | levels(>=200 m2, gap>6 m) %d [%s] | extent x %d..%d z %d..%d = %dx%d m",
                    kHallInfo[h].name, (unsigned long long)s.area, (unsigned long long)s.entries, s.hist.size(), levels, lv.c_str(), s.x0, s.x1, s.z0, s.z1,
                    s.x1 >= s.x0 ? s.x1 - s.x0 + 1 : 0, s.z1 >= s.z0 ? s.z1 - s.z0 + 1 : 0);
        if (bc) std::printf(" | largest region %u m2 (%dx%d m)", bestA, bc->x1 - bc->x0 + 1, bc->z1 - bc->z0 + 1);
        std::printf("\n");
        if (kHallInfo[h].hollow)
            for (int k = 0; k < 2; ++k)
            {
                const double* p = k == 0 ? kHallInfo[h].arrival : kHallInfo[h].endp;
                double best = 1e9;
                for (int dz = -2; dz <= 2; ++dz) for (int dx = -2; dx <= 2; ++dx)
                {
                    u16 buf[32]; u32 n = std::min<u32>(32, rd.CellEntries((int)std::floor(p[0]) + dx, (int)std::floor(p[2]) + dz, buf, 32));
                    for (u32 q = 0; q < n; ++q) { double d = p[1] - EmCave::EntryHeight(buf[q]) * 0.5; if (std::fabs(d) < std::fabs(best)) best = d; }
                }
                std::printf("    %s %.1f/%.1f/%.1f: nearest floor within 2 m radius dy %.2f\n", k == 0 ? "arrival" : "end    ", p[0], p[1], p[2], best);
            }
    }

    // --- regions elsewhere
    std::printf("\n== regions outside the hall boxes (connected floor, 4-neighbour, step <= 1.5 m)\n");
    const u32 th[5] = { 4, 25, 100, 1000, 10000 };
    u32 cnt[5] = {}; u64 areaSum[5] = {};
    std::vector<const Comp*> big;
    for (auto& kv : comps)
    {
        const Comp& c = kv.second;
        u32 inHall = 0; for (u32 v : c.hallCells) inHall += v;
        if (inHall * 2 > c.area) continue;
        for (int k = 0; k < 5; ++k) if (c.area >= th[k]) { ++cnt[k]; areaSum[k] += c.area; }
        if (c.area >= 1000) big.push_back(&c);
    }
    for (int k = 0; k < 5; ++k) std::printf("  regions >= %5u m2: %6u (area %llu m2)\n", th[k], cnt[k], (unsigned long long)areaSum[k]);
    std::sort(big.begin(), big.end(), [](const Comp* a, const Comp* b) { return a->area > b->area; });
    std::printf("  largest:\n");
    for (size_t k = 0; k < big.size() && k < 15; ++k)
        std::printf("   %7u m2 centre %.0f/%.0f x %d..%d z %d..%d y %.1f..%.1f\n", big[k]->area, big[k]->sx / big[k]->area, big[k]->sz / big[k]->area, big[k]->x0, big[k]->x1, big[k]->z0, big[k]->z1, big[k]->h0 * 0.5, big[k]->h1 * 0.5);
    // --- POI coverage
    {
        std::vector<u8> pb = ReadAll(poisPath);
        std::string s(pb.begin(), pb.end());
        std::map<std::string, std::pair<int, int>> cov;
        size_t i = 0;
        while (i < s.size())
        {
            size_t j = s.find('\n', i); if (j == std::string::npos) j = s.size();
            std::string line = s.substr(i, j - i); i = j + 1;
            char ty[16]; double x, y, z;
            if (std::sscanf(line.c_str(), "%15s %lf %lf %lf", ty, &x, &y, &z) != 4) continue;
            std::string t2 = ty;
            static const char* keep[] = { "db17bf33", "6df85109", "b824ea45", "7b4c9e16", "2756cf65", "689e3a29", "f455a765", "549e3dba", "4ece72cc" };
            bool k2 = false; for (auto* kk : keep) if (t2 == kk) k2 = true;
            if (!k2) continue;
            bool hit = false;
            for (int dz = -32; dz <= 32 && !hit; dz += 2) for (int dx = -32; dx <= 32 && !hit; dx += 2)
            {
                u16 buf[32]; u32 n = std::min<u32>(32, rd.CellEntries((int)x + dx, (int)z + dz, buf, 32));
                if (n) hit = true;
            }
            cov[t2].first++; if (hit) cov[t2].second++;
        }
        std::printf("\n== POIs with any cave floor within 32 m (xz)\n");
        for (auto& kv : cov) std::printf("  %s: %d of %d\n", kv.first.c_str(), kv.second.second, kv.second.first);
    }
    // --- Fill benchmark
    if (bench)
    {
        static u8 plane[256 * 256];
        double worst = 0, sum = 0; int n = 0; u64 nz = 0;
        std::vector<double> times, tw[2];
        std::vector<P> benchPos = pos;
        // dense spots: the largest overworld region and big hall rooms
        benchPos.push_back({ 6101, 720, 2074, "dense" }); benchPos.push_back({ 1600, 300, 9300, "dense" }); benchPos.push_back({ 1050, 330, 9900, "dense" });
        for (auto& p : benchPos)
            for (int rep = 0; rep < 20; ++rep)
            {
                for (int wv = 0; wv < 2; ++wv)
                {
                    double a = Now();
                    rd.Fill((i32)std::floor(p.x) - 128, (i32)std::floor(p.z) + 128, 256, (float)p.y, 3.5f, plane, 255, wv ? 96 : 0);
                    double d = Now() - a;
                    worst = std::max(worst, d); sum += d; ++n;
                    times.push_back(d); tw[wv].push_back(d);
                }
            }
        std::sort(times.begin(), times.end());
        for (int wv = 0; wv < 2; ++wv)
        {
            std::sort(tw[wv].begin(), tw[wv].end());
            std::printf("Fill %s: p50 %.3f ms, p90 %.3f ms, p99 %.3f ms, max %.3f ms\n", wv ? "with wall outline" : "floors only     ", tw[wv][tw[wv].size() / 2] * 1000, tw[wv][tw[wv].size() * 9 / 10] * 1000, tw[wv][tw[wv].size() * 99 / 100] * 1000, tw[wv].back() * 1000);
        }
        std::printf("Fill timing (idle priority): p50 %.3f ms, p99 %.3f ms, max %.3f ms over %zu calls\n", times[times.size() / 2] * 1000, times[times.size() * 99 / 100] * 1000, times.back() * 1000, times.size());
        // hall arrival points too, and a brute-force cross-check of Fill
        u64 diff = 0;
        for (int h = 0; h < 6; ++h)
        {
            const double* p = kHallInfo[h].arrival;
            for (int rep = 0; rep < 20; ++rep)
            {
                double a = Now();
                rd.Fill((i32)std::floor(p[0]) - 128, (i32)std::floor(p[2]) + 128, 256, (float)p[1], 3.5f, plane, 255, 96);   // with wall outline
                double d = Now() - a;
                worst = std::max(worst, d); sum += d; ++n;
            }
            rd.Fill((i32)std::floor(p[0]) - 128, (i32)std::floor(p[2]) + 128, 256, (float)p[1], 3.5f, plane, 255, 0);           // floors only, vs brute force
            for (int row = 0; row < 256; ++row)
                for (int c = 0; c < 256; ++c)
                {
                    int x = (int)std::floor(p[0]) - 128 + c, z = (int)std::floor(p[2]) + 128 - 1 - row;
                    u16 buf[32]; u32 m = std::min<u32>(32, rd.CellEntries(x, z, buf, 32));
                    u8 v = 0;
                    for (u32 q = 0; q < m; ++q)
                    {
                        double y = EmCave::EntryHeight(buf[q]) * 0.5;
                        if (std::fabs(y - p[1]) > 3.5) continue;
                        v = 255;
                    }
                    if (v != plane[row * 256 + c]) ++diff;
                    if (v) ++nz;
                }
        }
        std::printf("\n== Fill 256x256: %d calls, mean %.3f ms, worst %.3f ms | brute-force mismatches %llu (non-zero texels %llu)\n", n, sum / n * 1000, worst * 1000, (unsigned long long)diff, (unsigned long long)nz);
    }
    // --- PNG previews (PPM here; png.py converts with zlib)
    AssertWritable(pngDir);
    CreateDirectoryW(pngDir.c_str(), nullptr);
    for (int h = 0; h < 6; ++h)
    {
        double bx0 = 1e9, bz0 = 1e9, bx1 = -1e9, bz1 = -1e9, by0 = 1e9, by1 = -1e9;
        for (auto& b : g_boxes) if (b.hall == h) { bx0 = std::min(bx0, b.mn[0]); bz0 = std::min(bz0, b.mn[2]); bx1 = std::max(bx1, b.mx[0]); bz1 = std::max(bz1, b.mx[2]); by0 = std::min(by0, b.mn[1]); by1 = std::max(by1, b.mx[1]); }
        int x0 = (int)bx0 - 16, z0 = (int)bz0 - 16, x1 = (int)bx1 + 16, z1 = (int)bz1 + 16;
        Img im;
        Plan(rd, x0, z0, x1, z1, by0, by1, im, h);
        // box outlines (grey)
        for (auto& b : g_boxes) if (b.hall == h)
        {
            for (int x = (int)b.mn[0]; x <= (int)b.mx[0]; ++x) { im.Set(x - x0, z1 - 1 - (int)b.mn[2], 90, 90, 90); im.Set(x - x0, z1 - 1 - (int)b.mx[2], 90, 90, 90); }
            for (int z = (int)b.mn[2]; z <= (int)b.mx[2]; ++z) { im.Set((int)b.mn[0] - x0, z1 - 1 - z, 90, 90, 90); im.Set((int)b.mx[0] - x0, z1 - 1 - z, 90, 90, 90); }
        }
        const double* a = kHallInfo[h].arrival; const double* en = kHallInfo[h].endp;
        im.Ring((int)a[0] - x0, z1 - 1 - (int)a[2], 7, 255, 255, 255);
        im.Cross((int)a[0] - x0, z1 - 1 - (int)a[2], 4, 255, 255, 255);
        im.Ring((int)en[0] - x0, z1 - 1 - (int)en[2], 7, 255, 60, 255);
        std::wstring nm = pngDir + L"\\hall_" + std::wstring(kHallInfo[h].name, kHallInfo[h].name + std::strlen(kHallInfo[h].name)) + L".ppm";
        im.Save(nm);
        std::printf("png %s %dx%d y %.0f..%.0f\n", kHallInfo[h].name, im.w, im.h, by0, by1);
    }
    {
        Img im;
        Plan(rd, 5180, 2240, 5560, 2920, 840, 1010, im);
        for (auto& p : pos) if (p.tag == "temple") im.Cross((int)p.x - 5180, 2920 - 1 - (int)p.z, 2, 255, 40, 40);
        im.Save(pngDir + L"\\night_temple.ppm");
        Img im2;
        Plan(rd, 5780, 1375, 6020, 1615, 730, 800, im2);
        im2.Ring(5900 - 5780, 1615 - 1 - 1495, 5, 255, 40, 40);
        im2.Cross((int)6030.8 - 5780, 1615 - 1 - (int)2255.4, 3, 255, 255, 255);   // false-alarm cliff (outside frame unless near)
        im2.Save(pngDir + L"\\scavenger_camp.ppm");
    }
    {
        // world overview: 4 m per px, heightmap shaded background, cave floor density in orange, halls in cyan
        const int S = 2560;
        Img im;
        im.Init(S, S, 0, 0, 0);
        std::vector<u16> fc((size_t)S * S, 0), hc((size_t)S * S, 0);
        for (u32 ti = 0; ti < 6400; ++ti)
            for (u32 en2 : tiles[ti])
            {
                u32 cell = en2 >> 16;
                int x = (int)((ti % 80) * 128 + cell % 128), z = (int)((ti / 80) * 128 + cell / 128);
                size_t pi = (size_t)(S - 1 - z / 4) * S + x / 4;
                if (HallAt(x + 0.5, (en2 & 0x1FFF) * 0.5, z + 0.5) >= 0) { if (hc[pi] < 65535) ++hc[pi]; }
                else if (fc[pi] < 65535) ++fc[pi];
            }
        for (int r = 0; r < S; ++r)
            for (int c = 0; c < S; ++c)
            {
                double hgt = hm.Texel(c / 2, r / 2);
                double sh = hm.Texel(c / 2, r / 2) - hm.Texel(c / 2 + 1, r / 2 + 1);
                double g0 = std::max(0.0, std::min(1.0, (hgt - 500) / 1200.0)) * 70 + 20 + std::max(-15.0, std::min(15.0, sh * 2));
                u8 R = (u8)g0, G = (u8)g0, B = (u8)(g0 + 6);
                size_t pi = (size_t)r * S + c;
                if (hc[pi]) { double a = std::min(1.0, 0.35 + hc[pi] / 16.0); R = (u8)(R * (1 - a) + 40 * a); G = (u8)(G * (1 - a) + 220 * a); B = (u8)(B * (1 - a) + 255 * a); }
                else if (fc[pi]) { double a = std::min(1.0, 0.45 + fc[pi] / 16.0); R = (u8)(R * (1 - a) + 255 * a); G = (u8)(G * (1 - a) + 150 * a); B = (u8)(B * (1 - a) + 30 * a); }
                im.Set(c, r, R, G, B);
            }
        im.Save(pngDir + L"\\world_overview.ppm");
    }
    std::printf("report done\n");
    return 0;
}


// ------------------------------------------------------------------ column debug: cavegen column <kfcDir> <gameDir> <resDir> x z
static int RunColumn(const std::wstring& kfcDir, const std::wstring& game, const std::wstring& resDir, double x, double z)
{
    VoxelWorld vw;
    vw.Open(kfcDir, game, resDir, 6);
    int vx = (int)std::floor(x * 2), vz = (int)std::floor(z * 2);
    int bx = vx / 8, bz = vz / 8;
    std::vector<u8> d = vw.ReadTile((u32)((bz / 32) * 80 + bx / 32));
    TileView tv; tv.Init(d.data(), d.size());
    const u8* bp; size_t bn; tv.Block((bz % 32) * 32 + (bx % 32), bp, bn);
    BlockDec bd; BlockRuns(bp, bn, bd);
    int lx = vx % 8, lz = vz % 8;
    std::vector<std::pair<u8,u8>> col((size_t)bd.a * 8);
    u8 mat[512], den[512];
    for (const BRun& r : bd.runs)
    {
        if (!r.nonUniform) { u8 dd = r.den < 0 ? (r.mat ? 255 : 0) : (u8)r.den; for (u32 k = 0; k < r.c && r.pos + k < bd.a; ++k) for (int y = 0; y < 8; ++y) col[(r.pos + k) * 8 + y] = { r.mat, dd }; }
        else for (u32 k = 0; k < r.payloads; ++k) { const Payload& p = bd.pl[r.firstPayload + k]; bool ok; if (DecodeBrick(bd.lit + p.off, p.len, mat, den, ok) != 0) continue; for (int y = 0; y < 8; ++y) col[(r.pos + k) * 8 + y] = { mat[lz * 64 + y * 8 + lx], den[lz * 64 + y * 8 + lx] }; }
    }
    std::printf("column %.1f/%.1f a=%u (top %.1f m)\n", x, z, bd.a, bd.a * 4.0);
    size_t i = 0;
    while (i < col.size()) { size_t j = i; while (j < col.size() && col[j] == col[i]) ++j; std::printf("  y %7.1f .. %7.1f  mat %3u den %3u\n", i * 0.5, j * 0.5, col[i].first, col[i].second); i = j; }
    return 0;
}

// ------------------------------------------------------------------ guard test
// cavegen guardtest <scratch>: the output guard against a pretend game folder in <scratch> (a game
// installed outside Steam), Steam folders, UNC and device paths, prefixes, other spellings and a
// junction. Writes only <scratch>\cavegen_guardtest (folders, one junction).
static int RunGuardTest(const std::wstring& scratch)
{
    std::wstring base;
    if (!FullPath(scratch + L"\\cavegen_guardtest", base)) Fail("bad scratch folder");
    AssertWritable(base);
    const std::wstring game = base + L"\\Game Folder", res = base + L"\\Game Folder\\res", other = base + L"\\Game Folder2", out = base + L"\\out",
                       link = base + L"\\link";
    for (const std::wstring& d : { base, game, res, other, out })
        if (!CreateDirectoryW(d.c_str(), nullptr) && GetLastError() != ERROR_ALREADY_EXISTS) Fail("cannot create " + Narrow(d));
    g_protected.clear();
    ProtectFolder(game);
    ProtectFolder(L"D:\\Games\\Enshrouded");                // a game outside Steam (need not exist)
    int checks = 0, failures = 0;
    const auto expect = [&](const std::wstring& path, bool refused, const char* what) {
        const std::string why = GuardRefusal(path);
        ++checks;
        const bool ok = refused == !why.empty();
        if (!ok) ++failures;
        std::printf("%s %s: %s -> %s\n", ok ? "  [ok]" : "FAIL:", what, Narrow(path).c_str(), why.empty() ? "writable" : why.c_str());
    };
    expect(out + L"\\embervale_caves.bin", false, "a scratch folder is writable");
    expect(other + L"\\embervale_caves.bin", false, "a sibling whose name starts like the game folder is writable");
    expect(L"D:\\Games\\Enshrouded2\\embervale_caves.bin", false, "D:\\Games\\Enshrouded2 is not D:\\Games\\Enshrouded");
    expect(game + L"\\embervale_caves.bin", true, "the game folder");
    expect(game, true, "the game folder itself");
    expect(game + L"\\", true, "the game folder with a trailing backslash");
    expect(res + L"\\x.bin", true, "a folder inside the game folder");
    expect(game + L"\\new\\deeper\\x.bin", true, "a path below the game folder that does not exist yet");
    expect(Lower(game) + L"\\x.bin", true, "the game folder in lower case");
    {
        std::wstring up = game;
        for (auto& c : up) c = (wchar_t)towupper(c);
        expect(up + L"\\x.bin", true, "the game folder in upper case");
        std::wstring fwd = game + L"\\x.bin";
        for (auto& c : fwd) if (c == L'\\') c = L'/';
        expect(fwd, true, "the game folder with forward slashes");
    }
    expect(out + L"\\..\\Game Folder\\x.bin", true, "the game folder through ..");
    expect(L"\\\\?\\" + game + L"\\x.bin", true, "the game folder behind \\\\?\\");
    expect(L"D:\\Games\\Enshrouded\\embervale_caves.bin", true, "a game installed in D:\\Games (not Steam)");
    expect(L"d:/games/enshrouded/sub/x.bin", true, "the same in lower case with forward slashes");
    {
        wchar_t shortName[MAX_PATH * 2] = {};
        const DWORD n = GetShortPathNameW(game.c_str(), shortName, MAX_PATH * 2);
        if (n > 0 && n < MAX_PATH * 2 && Lower(shortName) != Lower(game))
            expect(std::wstring(shortName) + L"\\x.bin", true, "the game folder by its 8.3 short name");
        else
            std::printf("  (no 8.3 short name for the game folder on this volume)\n");
    }
    {
        wchar_t cwd[MAX_PATH * 2] = {};
        GetCurrentDirectoryW(MAX_PATH * 2, cwd);
        SetCurrentDirectoryW(game.c_str());
        expect(L"x.bin", true, "a relative path while the current folder is the game folder");
        expect(L"..\\out\\x.bin", false, "a relative path out of it");
        SetCurrentDirectoryW(cwd);
    }
    {
        RemoveDirectoryW(link.c_str());                       // a junction left by an earlier run
        const std::wstring cmd = L"mklink /J \"" + link + L"\" \"" + game + L"\" >nul 2>nul";
        if (_wsystem(cmd.c_str()) == 0 && (GetFileAttributesW(link.c_str()) & FILE_ATTRIBUTE_REPARSE_POINT) != 0)
        {
            expect(link + L"\\x.bin", true, "a junction that points into the game folder");
            expect(link + L"\\new\\x.bin", true, "a path below that junction");
            RemoveDirectoryW(link.c_str());                   // removes the junction, not its target
        }
        else
            std::printf("  (mklink /J failed: no junction check)\n");
    }
    expect(L"\\\\.\\" + game + L"\\x.bin", true, "the game folder behind \\\\.\\");
    expect(L"\\\\.\\" + out + L"\\x.bin", false, "a scratch folder behind \\\\.\\ is writable");
    expect(L"\\\\localhost\\C$\\embervale_caves.bin", true, "the administrative share \\\\localhost\\C$");
    expect(L"\\\\?\\UNC\\localhost\\c$\\x.bin", true, "the same behind \\\\?\\UNC\\");
    expect(L"\\\\127.0.0.1\\c$\\temp\\x.bin", true, "any UNC path");
    expect(L"\\\\?\\GLOBALROOT\\Device\\HarddiskVolume1\\x.bin", true, "a device path");
    expect(L"C:\\Program Files (x86)\\Steam\\steamapps\\common\\Enshrouded\\x.bin", true, "a Steam library");
    expect(L"", true, "an empty path");
    g_protected.clear();
    std::printf("guard test: %d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}

// ------------------------------------------------------------------ main

int wmain(int argc, wchar_t** argv)
{
    SetPriorityClass(GetCurrentProcess(), IDLE_PRIORITY_CLASS);
    try
    {
        if (argc < 2) { std::printf("usage: see header\n"); return 2; }
        std::wstring mode = argv[1];
        if (mode == L"guardtest" && argc >= 3) return RunGuardTest(argv[2]);
        // verify and gen read the game folders: they are never written, wherever they are
        if ((mode == L"verify" || mode == L"gen") && argc >= 7) { ProtectFolder(argv[2]); ProtectFolder(argv[3]); }
        if (mode == L"verify" && argc >= 7) return RunVerify(argv[2], argv[3], argv[4], argv[5], argv[6]);
        if (mode == L"gen" && argc >= 7)
        {
            int threads = 4; double minutes = 0; bool listPlaces = false;
            std::vector<u32> only;
            for (int i = 7; i < argc; ++i)
            {
                std::wstring a = argv[i];
                if (a == L"--threads" && i + 1 < argc) threads = std::max(1, _wtoi(argv[++i]));
                else if (a == L"--places") listPlaces = true;
                else if (a == L"--minutes" && i + 1 < argc) minutes = _wtof(argv[++i]);
                else if (a == L"--tiles" && i + 1 < argc)
                {
                    std::wstring l = argv[++i];
                    size_t p = 0;
                    while (p < l.size()) { size_t q = l.find(L',', p); if (q == std::wstring::npos) q = l.size(); only.push_back((u32)_wtoi(l.substr(p, q - p).c_str())); p = q + 1; }
                }
                else if (a == L"--rect" && i + 1 < argc)
                {
                    int r[4] = {};
                    if (swscanf(argv[++i], L"%d,%d,%d,%d", &r[0], &r[1], &r[2], &r[3]) != 4) Fail("bad --rect");
                    for (int z = r[1]; z <= r[3]; ++z) for (int x = r[0]; x <= r[2]; ++x) only.push_back((u32)(z * 80 + x));
                }
            }
            return RunGen(argv[2], argv[3], argv[4], argv[5], argv[6], threads, only, minutes, listPlaces);
        }
        if (mode == L"column" && argc >= 7) return RunColumn(argv[2], argv[3], argv[4], _wtof(argv[5]), _wtof(argv[6]));
        if (mode == L"report" && argc >= 7)
        {
            bool bench = false;
            for (int i = 7; i < argc; ++i) if (std::wstring(argv[i]) == L"--fill-bench") bench = true;
            return RunReport(argv[2], argv[3], argv[4], argv[5], argv[6], bench);
        }
        std::printf("bad arguments\n");
        return 2;
    }
    catch (const std::exception& e)
    {
        std::printf("ERROR: %s\n", e.what());
        return 1;
    }
}
