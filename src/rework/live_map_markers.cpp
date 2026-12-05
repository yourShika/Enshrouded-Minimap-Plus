#include "pch.h"
#include "live_map_markers.h"
#include "camera_iterators.h"
#include "map_coords.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <mutex>

namespace MinimapMarkers
{
    namespace
    {
        using MinimapImage::ImageView;
        using IterInitFn = void(__fastcall*)(void* ctx, void* record, std::uint32_t size);

        constexpr std::uint32_t kIterRecordSize = 0x10;          // clear passes r8d = 10h
        constexpr std::size_t kIterRecordSlack = 32;             // u64 slots; iterInit sizes the record itself
        constexpr std::size_t kReplicateScanBytes = 0xA00;
        constexpr std::size_t kAllocatorScanBytes = 0x100;
        constexpr std::size_t kCustomScanBytes = 0x200;
        constexpr std::size_t kMaxScanMatches = 256;
        constexpr std::size_t kMaxMainSelectBytes = 0x40;        // 0x19 and 0x16 on the checked builds
        constexpr std::size_t kTypeCompareBytes = 0x17;          // load/xor/or of a GUID, before its jne
        constexpr std::size_t kMaxTypeOperands = 8;
        constexpr std::uint32_t kTombstoneKey = 0x1AD8F96E;      // icon key of the death list's marker type
        constexpr std::uint32_t kBigDungeonKey = 0x4ECE72CC;     // icon key of the extra list's marker type
        constexpr std::uint32_t kMinStateOffset = 0x1000;
        constexpr std::uint32_t kMaxStateOffset = 0x1000000;
        constexpr std::uint32_t kMinStride = 0x40;
        constexpr std::uint32_t kMaxStride = 0x200;
        constexpr float kMinMapCoord = 0.0f;
        constexpr float kMaxMapCoord = MinimapCoords::kWorldSize + 64.0f;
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

        std::string CountText(std::size_t count)
        {
            return count == SIZE_MAX ? std::string("overflow") : std::to_string(count);
        }

        void AddNote(std::string& notes, const std::string& note)
        {
            notes += (notes.empty() ? "" : "; ") + note;
        }

        // Matches of pattern in [startRva, +length) that belong to function `root`
        // (fragments of a hot/cold split system share the root). SIZE_MAX = too many.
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

        bool ReadImageU32(const ImageView& image, std::uint64_t rva, std::uint32_t& value)
        {
            return image.ReadRva(rva, value);
        }

        bool IsPlausibleStateOffset(std::uint64_t offset)
        {
            return offset >= kMinStateOffset && offset <= kMaxStateOffset && (offset % 8) == 0;
        }

        // `lea reg,[rax+rax*4]` followed within 8 bytes by `shl reg,imm8` -> 5 << imm8.
        bool DecodeFiveShiftStride(const ImageView& image, std::uint64_t startRva, std::size_t length,
            const char* leaPattern, const char* shlPattern, std::uint32_t& stride)
        {
            stride = 0;
            std::uint64_t leas[16];
            const std::size_t leaCount = MinimapImage::FindPatternRvas(image, startRva, length, leaPattern, leas, 16);
            for (std::size_t i = 0; i < leaCount && i < 16; ++i)
            {
                std::uint64_t shl = 0;
                if (MinimapImage::FindPatternRvas(image, leas[i] + 4, 8 + 3, shlPattern, &shl, 1) == 0)
                    continue;
                std::uint8_t shift = 0;
                if (!image.ReadRva(shl + 3, shift) || shift > 12)
                    continue;
                const std::uint32_t found = 5u << shift;
                if (stride != 0 && stride != found)
                    return false;                                // two different strides: do not guess
                stride = found;
            }
            return stride != 0;
        }

        // True when [startRva, +length) compares with a marker-type GUID whose FNV-1a hash is `key`
        // (the hash the game stores as the icon key, entry +0x30): two RIP-relative 64-bit loads or
        // xors of its halves. Other bytes that look like such an instruction cannot give that hash.
        bool ComparesMarkerType(const ImageView& image, std::uint64_t startRva, std::size_t length, std::uint32_t key)
        {
            std::uint64_t operands[kMaxTypeOperands] = {};
            std::size_t count = 0;
            for (std::size_t offset = 0; offset + 7 <= length; ++offset)
            {
                const std::uint8_t* code = image.At(startRva + offset, 7);
                if (code == nullptr || count == kMaxTypeOperands)
                    return false;
                // REX.W(R) mov/xor reg,[rip+rel32]
                if ((code[0] & 0xFB) != 0x48 || (code[1] != 0x8B && code[1] != 0x33) || (code[2] & 0xC7) != 0x05)
                    continue;
                std::int32_t rel = 0;
                std::memcpy(&rel, code + 3, sizeof(rel));
                operands[count++] = startRva + offset + 7 + static_cast<std::int64_t>(rel);
            }
            for (std::size_t low = 0; low < count; ++low)
            {
                const std::uint8_t* guid = image.At(operands[low], 16);
                if (guid == nullptr || std::find(operands, operands + count, operands[low] + 8) == operands + count)
                    continue;
                std::uint32_t hash = 0x811C9DC5u;
                for (int i = 0; i < 16; ++i)
                    hash = (hash ^ guid[i]) * 0x01000193u;
                if (hash == key)
                    return true;
            }
            return false;
        }

        // What all four lists share: the entry fields, the allocator replicate calls at `join`
        // (add rcx,<UI state>; call) and the entry stride. No list is usable without them.
        bool DecodeEntries(const ImageView& image, Layout& layout, std::uint64_t& join, std::string& failure)
        {
            const std::uint64_t replicate = MinimapImage::FindNamedSystemFunctionRva(image, "replicate_map_markers_for_ui");
            if (replicate == 0)
                return Fail(failure, "replicate_map_markers_for_ui not found");
            if (!MinimapImage::IsFunctionStartRva(image, replicate))
                return Fail(failure, "replicate_map_markers_for_ui " + Hex(replicate) + " is not a function start");
            layout.replicateRva = replicate;

            std::uint64_t match[kMaxScanMatches];
            std::size_t count = FindInFunction(image, replicate, replicate, kReplicateScanBytes,
                "0F 10 07 0F 11 46 ?? F2 0F 10 4F 10 F2 0F 11 4E ??", match, kMaxScanMatches);
            if (count != 1)
                return Fail(failure, "replicate position write count " + CountText(count));
            std::uint8_t positionXY = 0, positionZ = 0;
            if (!image.ReadRva(match[0] + 6, positionXY) || !image.ReadRva(match[0] + 16, positionZ) || positionZ != positionXY + 0x10)
                return Fail(failure, "replicate position offsets inconsistent");

            // The key is stored right after the last FNV-1a step, the visibility right after its load.
            count = FindInFunction(image, replicate, replicate, kReplicateScanBytes, "69 C2 93 01 00 01 89 46 30", match, kMaxScanMatches);
            if (count != 1)
                return Fail(failure, "replicate key write count " + CountText(count));
            count = FindInFunction(image, replicate, replicate, kReplicateScanBytes, "0F B6 08 88 4E 34", match, kMaxScanMatches);
            if (count != 1)
                return Fail(failure, "replicate visibility write count " + CountText(count));

            count = FindInFunction(image, replicate, replicate, kReplicateScanBytes, "49 0F 44 C9 48 03 4D ?? E8", match, kMaxScanMatches);
            if (count != 1)
                return Fail(failure, "replicate list join count " + CountText(count));
            join = match[0] + 4;
            std::uint64_t allocator = 0;
            if (!MinimapImage::DecodeRel32Call(image, join + 4, allocator) || !MinimapImage::IsFunctionStartRva(image, allocator))
                return Fail(failure, "replicate allocator call invalid");

            // Grow-if-full prologue, then entry = data + count * (5 << n).
            MinimapImage::BytePattern allocatorPattern;
            if (!MinimapImage::ParsePattern("40 53 48 83 EC 20 48 8B 51 08 48 8B D9 48 FF C2 48 3B 51 10", allocatorPattern) ||
                !MinimapImage::MatchPatternAt(image, allocator, allocatorPattern))
                return Fail(failure, "marker allocator code changed");
            std::uint32_t stride = 0;
            if (!DecodeFiveShiftStride(image, allocator, kAllocatorScanBytes, "48 8D 0C 80", "48 C1 E1", stride))
                return Fail(failure, "marker entry stride not found");
            if (stride < kMinStride || stride > kMaxStride || positionXY + 24u > stride || layout.keyOffset + 4 > stride ||
                layout.visibilityOffset + 1 > stride || layout.extentOffset + 8 > stride)
                return Fail(failure, "marker entry stride " + Hex(stride) + " implausible");
            layout.positionOffset = positionXY;
            layout.allocatorRva = allocator;
            layout.stride = stride;
            return true;
        }

        // Which of the lists clear empties is which. Raw "B9 imm32" bytes also occur inside operands
        // (build 27054636: call E8 F1 49 B9 00), so every select is tied to replicate's control flow:
        //   type == tombstone?  jne main; mov ecx,death; jmp join
        //   main: type == big dungeon?  mov ecx,main; cmove rcx,r9   (r9 = extra, set twice)
        //   join: add rcx,<UI state>; call <allocator>
        // Every problem turns off the lists it concerns; none is replaced by a guess.
        void DecodeReplicateLists(const ImageView& image, std::uint64_t join, Layout& layout, std::string& notes)
        {
            const std::uint64_t replicate = layout.replicateRva, cmove = join - 4;
            const auto isCleared = [&layout](std::uint32_t header)
            {
                return std::find(std::begin(layout.clearHeaders), std::end(layout.clearHeaders), header) != std::end(layout.clearHeaders);
            };

            std::uint64_t match[kMaxScanMatches];
            std::size_t count = FindInFunction(image, replicate, replicate, kReplicateScanBytes, "75 07 B9 ?? ?? ?? ?? EB ??",
                match, kMaxScanMatches);
            std::uint64_t deathSelect = 0;
            std::uint32_t death = 0, deathSelects = 0;
            for (std::size_t i = 0; count != SIZE_MAX && i < count; ++i)
            {
                std::uint32_t imm = 0;
                std::int8_t rel = 0;
                if (!ReadImageU32(image, match[i] + 3, imm) || !image.ReadRva(match[i] + 8, rel) || !isCleared(imm) ||
                    match[i] + 9 + static_cast<std::int64_t>(rel) != join)
                    continue;
                ++deathSelects;
                deathSelect = match[i];
                death = imm;
            }
            const std::uint64_t mainStart = deathSelect + 9;       // where the jne goes
            if (deathSelects != 1)
                return AddNote(notes, "main, death and extra lists unavailable: death select count " + std::to_string(deathSelects));
            if (mainStart >= cmove || cmove - mainStart > kMaxMainSelectBytes)
                return AddNote(notes, "main, death and extra lists unavailable: main select block implausible");
            if (!ComparesMarkerType(image, deathSelect - kTypeCompareBytes, kTypeCompareBytes, kTombstoneKey))
                return AddNote(notes, "main, death and extra lists unavailable: the death select is not for tombstones");
            const std::size_t mainBytes = static_cast<std::size_t>(cmove - mainStart);

            count = FindInFunction(image, replicate, mainStart, mainBytes, "B9 ?? ?? ?? ??", match, kMaxScanMatches);
            std::uint32_t main = 0, mainSelects = 0;
            for (std::size_t i = 0; count != SIZE_MAX && i < count; ++i)
            {
                std::uint8_t before = 0;
                std::uint32_t imm = 0;
                if (!image.ReadRva(match[i] - 1, before) || before == 0x41 || !ReadImageU32(image, match[i] + 1, imm) || !isCleared(imm))
                    continue;                                     // mov r9d, or operand bytes
                ++mainSelects;
                main = imm;
            }
            if (mainSelects != 1)
            {
                AddNote(notes, "main list unavailable: select count " + std::to_string(mainSelects));
                main = 0;
            }

            count = FindInFunction(image, replicate, replicate, kReplicateScanBytes, "41 B9 ?? ?? ?? ??", match, kMaxScanMatches);
            std::uint32_t extra = 0, extraBefore = 0, extraAfter = 0;
            bool extraAgrees = true;
            for (std::size_t i = 0; count != SIZE_MAX && i < count; ++i)
            {
                std::uint32_t imm = 0;
                if (!ReadImageU32(image, match[i] + 2, imm) || !isCleared(imm))
                    continue;
                extraAgrees = extraAgrees && (extra == 0 || extra == imm);
                extra = imm;
                ++(match[i] < join ? extraBefore : extraAfter);
            }
            if (extraBefore != 1 || extraAfter != 1 || !extraAgrees)
            {
                AddNote(notes, "extra list unavailable: select count " + std::to_string(extraBefore) + "+" +
                    std::to_string(extraAfter) + (extraAgrees ? "" : ", different lists"));
                extra = 0;
            }
            else if (!ComparesMarkerType(image, mainStart, mainBytes, kBigDungeonKey))
            {
                AddNote(notes, "extra list unavailable: its select is not for big dungeons");
                extra = 0;
            }

            // One list for two types: neither is certain.
            const bool mainDeath = main != 0 && main == death, mainExtra = main != 0 && main == extra, deathExtra = death == extra;
            if (mainDeath || mainExtra || deathExtra)
                AddNote(notes, std::string(mainDeath ? "main and death" : mainExtra ? "main and extra" : "death and extra") +
                    " lists unavailable: same offset");
            layout.mainHeader = mainDeath || mainExtra ? 0 : main;
            layout.deathHeader = mainDeath || deathExtra ? 0 : death;
            layout.extraHeader = mainExtra || deathExtra ? 0 : extra;
        }

        // custom_map_markers_ui fills its own list, rebuilt on a version change. clear never empties it.
        // The function also takes the address of another object (lea rbx), so the one in rsi must be
        // the list that the same code empties, checks for space and adds the entries to.
        bool DecodeCustomList(const ImageView& image, Layout& layout, std::string& failure)
        {
            const std::uint64_t custom = MinimapImage::FindNamedSystemFunctionRva(image, "custom_map_markers_ui");
            if (custom == 0)
                return Fail(failure, "custom_map_markers_ui not found");
            if (!MinimapImage::IsFunctionStartRva(image, custom))
                return Fail(failure, "custom_map_markers_ui is not a function start");
            MinimapImage::BytePattern recordPattern;
            if (!MinimapImage::ParsePattern("41 B8 18 00 00 00", recordPattern) || !MinimapImage::MatchPatternAt(image, custom + 8, recordPattern))
                return Fail(failure, "custom_map_markers_ui record size changed");
            std::uint64_t match[kMaxScanMatches];
            std::size_t count = FindInFunction(image, custom, custom, kCustomScanBytes, "48 8D B7 ?? ?? ?? ??", match, kMaxScanMatches);
            if (count != 1)
                return Fail(failure, "custom list lea count " + CountText(count));
            std::uint32_t header = 0;
            if (!ReadImageU32(image, match[0] + 3, header) || !IsPlausibleStateOffset(header) ||
                std::find(std::begin(layout.clearHeaders), std::end(layout.clearHeaders), header) != std::end(layout.clearHeaders))
                return Fail(failure, "custom list offset " + Hex(header) + " implausible");

            const struct { const char* name; const char* pattern; std::uint32_t offset; } uses[] = {
                { "count reset", "4C 89 BF ?? ?? ?? ??", header + 8 },              // mov [rdi+X],r15
                { "count load", "48 8B 97 ?? ?? ?? ??", header + 8 },               // mov rdx,[rdi+X]
                { "capacity compare", "48 3B 97 ?? ?? ?? ??", header + 0x10 } };    // cmp rdx,[rdi+X]
            for (const auto& use : uses)
            {
                count = FindInFunction(image, custom, custom, kCustomScanBytes, use.pattern, match, kMaxScanMatches);
                std::uint32_t found = 0, offset = 0;
                for (std::size_t i = 0; count != SIZE_MAX && i < count; ++i)
                    found += ReadImageU32(image, match[i] + 3, offset) && offset == use.offset ? 1 : 0;
                if (found != 1)
                    return Fail(failure, "custom list " + Hex(header) + " " + use.name + " count " + std::to_string(found));
            }

            // mov rax,[rsi+8]; lea r8,[rax+rax*4]; (2 bytes); shl r8,imm8; add r8,[rsi]
            count = FindInFunction(image, custom, custom, kCustomScanBytes, "48 8B 46 08 4C 8D 04 80 ?? ?? 49 C1 E0 ?? 4C 03 06",
                match, kMaxScanMatches);
            if (count != 1)
                return Fail(failure, "custom list entry address count " + CountText(count));
            std::uint8_t shift = 0;
            if (!image.ReadRva(match[0] + 13, shift) || shift > 12 || (5u << shift) != layout.stride)
                return Fail(failure, "custom list stride differs (shift " + std::to_string(shift) + ")");
            layout.customRva = custom;
            layout.customHeader = header;
            layout.customAvailable = true;
            return true;
        }

        // ---- runtime state ----

        MinimapImage::LogSink s_log = nullptr;
        Layout s_layout{};
        IterInitFn s_iterInit = nullptr;
        std::atomic<bool> s_initialized{ false };
        std::atomic<bool> s_captureEnabled{ false };
        std::atomic<bool> s_disabled{ false };
        std::atomic<bool> s_debugLogging{ false };
        std::atomic<std::uint32_t> s_lastCaptureTick{ 0 };
        std::atomic_flag s_captureBusy = ATOMIC_FLAG_INIT;
        std::atomic<std::uint32_t> s_captures{ 0 };
        std::atomic<std::uint32_t> s_failures{ 0 };
        std::atomic<std::uint32_t> s_consecutiveFailures{ 0 };
        std::atomic<std::uint32_t> s_generation{ 0 };             // ResetSession bumps; stale captures are dropped
        std::atomic<std::uint32_t> s_loggedListFailures{ 0 };     // bit per Category, once per session
        std::atomic<bool> s_disableLogged{ false };
        // Last state whose main list validated, with its capture tick. Guarded by s_uiStateMutex, which
        // ResetSession also holds while it bumps s_generation: a capture that passed its generation check
        // can then never republish an old-session pointer after the reset (check and store are atomic).
        std::mutex s_uiStateMutex;
        std::uint64_t s_uiState = 0;
        std::uint32_t s_uiStateTick = 0;

        std::mutex s_snapshotMutex;
        Snapshot s_snapshot;                                      // guarded by s_snapshotMutex

        // Capture scratch: only touched while s_captureBusy is held, so it is reused without locking.
        std::vector<std::uint8_t> s_entryBytes;
        std::vector<MapMarker> s_building;
        std::uint32_t s_lastDebugTick = 0;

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

        // No C++ objects in this frame so __try is allowed. iterInit only reads ctx[0]
        // and writes the record, so a copy of the context is enough and the game's stays untouched.
        bool CallIterInitGuarded(IterInitFn iterInit, void* ctx, std::uint64_t* record)
        {
            __try
            {
                iterInit(ctx, record, kIterRecordSize);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        bool ResolveUiState(void* ctx, std::uint64_t& state, std::string& reason)
        {
            state = 0;
            std::uint64_t ctxCopy[2] = {};
            // The record is oversized on purpose: iterInit derives its length from the system, not r8.
            std::uint64_t record[kIterRecordSlack] = {};
            if (s_iterInit == nullptr || !MinimapImage::SafeRead(reinterpret_cast<std::uintptr_t>(ctx), ctxCopy, sizeof(ctxCopy)))
                return Fail(reason, "system context unreadable");
            if (!MinimapImage::IsPlausibleUserPointer(ctxCopy[0]))
                return Fail(reason, "system context implausible");
            if (!CallIterInitGuarded(s_iterInit, ctxCopy, record))
                return Fail(reason, "iterator init faulted");
            state = record[1];
            if (!MinimapImage::IsPlausibleUserPointer(state))
                return Fail(reason, "ui state pointer implausible " + Hex(state));
            return true;
        }

        bool ReadList(std::uint64_t state, Category category, std::vector<MapMarker>& out, std::string& reason)
        {
            const std::uint32_t offset = ListOffset(s_layout, category);
            if (offset == 0)
                return Fail(reason, "list not available");
            const std::uint64_t headerAddress = state + offset;
            ListHeader header{};
            if (!MinimapImage::SafeReadValue(static_cast<std::uintptr_t>(headerAddress), header))
                return Fail(reason, "list header unreadable");
            if (!ValidateListHeader(header, headerAddress, reason))
                return false;
            if (header.count == 0)
                return true;                                      // a valid empty list removes old markers

            const std::size_t stride = s_layout.stride;
            const std::size_t bytes = static_cast<std::size_t>(header.count) * stride;
            if (s_entryBytes.size() < bytes)
                s_entryBytes.resize(bytes);
            if (!MinimapImage::SafeRead(static_cast<std::uintptr_t>(header.data), s_entryBytes.data(), bytes))
                return Fail(reason, "list entries unreadable");

            std::size_t rejected = 0;
            for (std::size_t i = 0; i < header.count; ++i)
            {
                MapMarker marker{};
                if (ParseEntry(s_entryBytes.data() + i * stride, s_layout, category, marker))
                    out.push_back(marker);
                else
                    ++rejected;
            }
            // Real lists have no off-map entries and never vis 0; mostly garbage means a wrong layout.
            if (header.count >= 8 && rejected * 2 > header.count)
            {
                return Fail(reason, "most entries implausible (" + std::to_string(rejected) + "/" +
                    std::to_string(header.count) + ")");
            }
            return true;
        }

        // Without the main list, the three lists clear empties still prove the UI state.
        bool CheckClearedLists(std::uint64_t state, std::string& reason)
        {
            for (const std::uint32_t offset : s_layout.clearHeaders)
            {
                ListHeader header{};
                if (!MinimapImage::SafeReadValue(static_cast<std::uintptr_t>(state + offset), header))
                    return Fail(reason, "list header unreadable");
                if (!ValidateListHeader(header, state + offset, reason))
                    return false;
            }
            return true;
        }

        void PublishInvalid(std::uint32_t generation, std::uint32_t now)
        {
            std::lock_guard<std::mutex> lock(s_snapshotMutex);
            if (generation != s_generation.load())
                return;
            s_snapshot.markers.clear();
            std::memset(s_snapshot.counts, 0, sizeof(s_snapshot.counts));
            s_snapshot.captureTick = now;
            s_snapshot.valid = false;
            ++s_snapshot.sequence;
        }

        void PublishValid(std::uint32_t generation, std::uint32_t now, const std::uint32_t (&counts)[kCategoryCount])
        {
            std::lock_guard<std::mutex> lock(s_snapshotMutex);
            if (generation != s_generation.load())
                return;                                           // session was reset during the capture
            s_snapshot.markers.swap(s_building);
            std::memcpy(s_snapshot.counts, counts, sizeof(s_snapshot.counts));
            s_snapshot.captureTick = now;
            s_snapshot.valid = true;
            ++s_snapshot.sequence;
        }

        void LogDebugSummary(std::uint32_t now)
        {
            if (!s_debugLogging.load() || now - s_lastDebugTick < kDebugLogIntervalMs)
                return;
            s_lastDebugTick = now;
            Snapshot copy;
            {
                std::lock_guard<std::mutex> lock(s_snapshotMutex);
                copy = s_snapshot;
            }
            std::uint32_t visibility[4] = {};
            std::vector<std::uint32_t> keys;
            for (const MapMarker& marker : copy.markers)
            {
                ++visibility[marker.visibility & 3];
                if (std::find(keys.begin(), keys.end(), marker.key) == keys.end())
                    keys.push_back(marker.key);
            }
            char text[320];
            std::snprintf(text, sizeof(text),
                "[Minimap] world-map markers | valid=%d | seq=%llu | main=%u | custom=%u | death=%u | extra=%u"
                " | hint=%u | visible=%u | completed=%u | keys=%zu | captures=%u | failures=%u",
                copy.valid ? 1 : 0, static_cast<unsigned long long>(copy.sequence), copy.counts[0], copy.counts[1],
                copy.counts[2], copy.counts[3], visibility[Hint], visibility[Visible], visibility[Completed], keys.size(),
                s_captures.load(), s_failures.load());
            Emit(text);
        }

        // Body of the handler. Runs with s_captureBusy held; may allocate (vectors keep their capacity).
        void CaptureNow(void* ctx, std::uint32_t now)
        {
            const std::uint32_t generation = s_generation.load();
            s_captures.fetch_add(1);
            s_building.clear();

            std::string reason;
            std::uint64_t state = 0;
            const bool stateOk = ResolveUiState(ctx, state, reason) && (s_layout.mainHeader != 0 ?
                ReadList(state, Category::Main, s_building, reason) : CheckClearedLists(state, reason));
            if (!stateOk)
            {
                s_failures.fetch_add(1);
                PublishInvalid(generation, now);
                if (s_consecutiveFailures.fetch_add(1) + 1 >= kDisableAfterFailures)
                {
                    s_disabled.store(true);
                    if (!s_disableLogged.exchange(true))
                        Emit("[Minimap] world-map marker capture disabled: " + reason);
                }
                return;
            }
            s_consecutiveFailures.store(0);
            {
                std::lock_guard<std::mutex> lock(s_uiStateMutex);
                if (generation == s_generation.load())
                {
                    s_uiState = state;
                    s_uiStateTick = now;
                }
            }

            if (!HasLists(s_layout))
                return;                                           // only the waypoint feed uses the UI state

            std::uint32_t counts[kCategoryCount] = {};
            counts[static_cast<int>(Category::Main)] = static_cast<std::uint32_t>(s_building.size());
            const Category secondary[] = { Category::Custom, Category::Death, Category::Extra };
            for (const Category category : secondary)
            {
                if (ListOffset(s_layout, category) == 0)
                    continue;
                const std::size_t before = s_building.size();
                std::string listReason;
                if (!ReadList(state, category, s_building, listReason))
                {
                    // A broken secondary list never hides the main markers.
                    s_building.resize(before);
                    const std::uint32_t bit = 1u << static_cast<int>(category);
                    if ((s_loggedListFailures.fetch_or(bit) & bit) == 0)
                    {
                        Emit(std::string("[Minimap] world-map ") + CategoryName(category) + " list skipped: " + listReason);
                    }
                    continue;
                }
                counts[static_cast<int>(category)] = static_cast<std::uint32_t>(s_building.size() - before);
            }
            PublishValid(generation, now, counts);
            LogDebugSummary(now);
        }

        void CaptureGuarded(void* ctx, std::uint32_t now)
        {
            // An exception (bad_alloc) must never unwind into game code.
            try
            {
                CaptureNow(ctx, now);
            }
            catch (...)
            {
                s_failures.fetch_add(1);
                s_building.clear();
            }
        }
    }

    // ---- pure ----

    std::uint32_t ListOffset(const Layout& layout, Category category)
    {
        switch (category)
        {
        case Category::Main: return layout.mainHeader;
        case Category::Custom: return layout.customAvailable ? layout.customHeader : 0;
        case Category::Death: return layout.deathHeader;
        case Category::Extra: return layout.extraHeader;
        }
        return 0;
    }

    bool HasLists(const Layout& layout)
    {
        return layout.mainHeader != 0 || layout.deathHeader != 0 || layout.extraHeader != 0 || layout.customAvailable;
    }

    const char* CategoryName(Category category)
    {
        switch (category)
        {
        case Category::Main: return "main";
        case Category::Custom: return "custom";
        case Category::Death: return "death";
        case Category::Extra: return "extra";
        }
        return "?";
    }

    std::string DescribeLayout(const Layout& layout)
    {
        char text[400];
        std::snprintf(text, sizeof(text),
            "clear=0x%llX | replicate=0x%llX | custom=0x%llX | iter_init=0x%llX | allocator=0x%llX"
            " | main=0x%X | custom_list=0x%X | death=0x%X | extra=0x%X | stride=0x%X | custom_available=%d",
            static_cast<unsigned long long>(layout.clearRva), static_cast<unsigned long long>(layout.replicateRva),
            static_cast<unsigned long long>(layout.customRva), static_cast<unsigned long long>(layout.iterInitRva),
            static_cast<unsigned long long>(layout.allocatorRva), layout.mainHeader, layout.customHeader,
            layout.deathHeader, layout.extraHeader, layout.stride, layout.customAvailable ? 1 : 0);
        return text;
    }

    bool DecodeLayout(const ImageView& image, Layout& layout, std::string& failure)
    {
        layout = Layout{};
        failure.clear();
        if (!image.Valid())
            return Fail(failure, "image unavailable");

        // 1. clear_map_markers_for_ui: iterInit(ctx, rec, 10h), three count stores into the UI state.
        const std::uint64_t clear = MinimapImage::FindNamedSystemFunctionRva(image, "clear_map_markers_for_ui");
        if (clear == 0)
            return Fail(failure, "clear_map_markers_for_ui not found");
        if (!MinimapImage::IsFunctionStartRva(image, clear))
            return Fail(failure, "clear_map_markers_for_ui " + Hex(clear) + " is not a function start");
        MinimapImage::BytePattern clearPattern;
        if (!MinimapImage::ParsePattern("48 83 EC 38 41 B8 10 00 00 00 48 8D 54 24 20 E8 ?? ?? ?? ?? 48 8B 44 24 28 33 C9 "
            "48 89 88 ?? ?? ?? ?? 48 89 88 ?? ?? ?? ?? 48 89 88 ?? ?? ?? ??", clearPattern) ||
            !MinimapImage::MatchPatternAt(image, clear, clearPattern))
            return Fail(failure, "clear_map_markers_for_ui code changed");
        const std::uint8_t* prologue = image.At(clear, kPrologueSize);
        if (prologue == nullptr)
            return Fail(failure, "clear prologue unreadable");
        std::memcpy(layout.clearPrologue, prologue, kPrologueSize);
        layout.clearRva = clear;

        // 2. iterInit must be the same function player_camera_transform initialises its iterator with.
        std::uint64_t iterInit = 0;
        if (!MinimapImage::DecodeRel32Call(image, clear + 0x0F, iterInit) || !MinimapImage::IsFunctionStartRva(image, iterInit))
            return Fail(failure, "clear iterator init call invalid");
        const std::uint64_t camera = MinimapImage::FindNamedSystemFunctionRva(image, "player_camera_transform");
        if (camera == 0)
            return Fail(failure, "player_camera_transform not found");
        CameraIterators::Targets cameraCalls;
        if (!CameraIterators::Decode(image, camera, cameraCalls))
            return Fail(failure, "player_camera_transform iterator calls changed");
        if (cameraCalls.init != iterInit)
            return Fail(failure, "iterator init mismatch (clear " + Hex(iterInit) + ", camera " + Hex(cameraCalls.init) + ")");
        layout.iterInitRva = iterInit;

        // 3. The stores zero the count field (+8), so header = disp - 8.
        const std::uint64_t dispRvas[3] = { clear + 0x1E, clear + 0x25, clear + 0x2C };
        for (int i = 0; i < 3; ++i)
        {
            std::uint32_t disp = 0;
            if (!ReadImageU32(image, dispRvas[i], disp) || disp < 8 || !IsPlausibleStateOffset(disp - 8ull))
                return Fail(failure, "clear count displacement " + Hex(disp) + " implausible");
            layout.clearHeaders[i] = disp - 8;
        }
        if (layout.clearHeaders[0] == layout.clearHeaders[1] || layout.clearHeaders[0] == layout.clearHeaders[2] ||
            layout.clearHeaders[1] == layout.clearHeaders[2])
            return Fail(failure, "clear count displacements not distinct");

        // The UI state is known from here on. Each list is optional.
        std::string notes, reason;
        std::uint64_t join = 0;
        if (!DecodeEntries(image, layout, join, reason))
            AddNote(notes, "no marker lists: " + reason);
        else
        {
            DecodeReplicateLists(image, join, layout, notes);
            if (!DecodeCustomList(image, layout, reason))
                AddNote(notes, "custom list unavailable: " + reason);
        }

        // Info: the lists are laid out back to back (header + 1024 inline entries).
        if (layout.mainHeader != 0 && layout.deathHeader != 0 && layout.extraHeader != 0 && layout.customAvailable)
        {
            std::uint32_t headers[kCategoryCount] = { layout.mainHeader, layout.deathHeader, layout.extraHeader, layout.customHeader };
            std::sort(std::begin(headers), std::end(headers));
            const std::uint64_t spacing = kInlineDataOffset + static_cast<std::uint64_t>(kInlineEntries) * layout.stride;
            for (std::uint32_t i = 1; i < kCategoryCount; ++i)
            {
                if (headers[i] - headers[i - 1] != spacing)
                {
                    AddNote(notes, "list header spacing " + Hex(headers[i] - headers[i - 1]) + " != " + Hex(spacing));
                    break;
                }
            }
        }
        failure = notes;
        return true;
    }

    bool ValidateListHeader(const ListHeader& header, std::uint64_t headerAddress, std::string& failure)
    {
        if (header.capacity < 1 || header.capacity > kMaxEntriesPerList)
            return Fail(failure, "list capacity " + std::to_string(header.capacity) + " implausible");
        if (header.count > header.capacity)
            return Fail(failure, "list count " + std::to_string(header.count) + " exceeds capacity " + std::to_string(header.capacity));
        if (header.count > 0)
        {
            if (!MinimapImage::IsPlausibleUserPointer(header.data))
                return Fail(failure, "list data pointer implausible " + Hex(header.data));
            // Small lists live in the inline buffer; only a grown list may point elsewhere.
            if (header.data != headerAddress + kInlineDataOffset && header.capacity <= kInlineEntries)
                return Fail(failure, "list data " + Hex(header.data) + " is neither inline nor grown");
        }
        return true;
    }

    bool ParseEntry(const std::uint8_t* entry, const Layout& layout, Category category, MapMarker& out)
    {
        if (entry == nullptr || layout.stride == 0 || layout.positionOffset + 24 > layout.stride ||
            layout.keyOffset + 4 > layout.stride || layout.visibilityOffset + 1 > layout.stride ||
            layout.extentOffset + 8 > layout.stride || layout.markerIdOffset + 4 > layout.stride ||
            layout.entityOffset + 4 > layout.stride)
            return false;

        std::int64_t fixed[3] = {};
        std::memcpy(fixed, entry + layout.positionOffset, sizeof(fixed));
        const float x = MinimapCoords::FixedToWorld(fixed[0]);
        const float y = MinimapCoords::FixedToWorld(fixed[1]);
        const float z = MinimapCoords::FixedToWorld(fixed[2]);
        if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z) || x < kMinMapCoord || x > kMaxMapCoord ||
            z < kMinMapCoord || z > kMaxMapCoord || std::fabs(y) > kMaxAbsHeight)
            return false;

        const std::uint8_t visibility = entry[layout.visibilityOffset];
        if (visibility < Hint || visibility > Completed)
            return false;                                         // Hidden is never drawn

        MapMarker marker{};
        marker.x = x;
        marker.y = y;
        marker.z = z;
        marker.visibility = visibility;
        marker.category = category;
        std::memcpy(&marker.key, entry + layout.keyOffset, sizeof(marker.key));
        std::memcpy(&marker.entityId, entry + layout.entityOffset, sizeof(marker.entityId));
        std::memcpy(&marker.markerIdHash, entry + layout.markerIdOffset, sizeof(marker.markerIdHash));
        std::memcpy(&marker.extentA, entry + layout.extentOffset, sizeof(marker.extentA));
        std::memcpy(&marker.extentB, entry + layout.extentOffset + 4, sizeof(marker.extentB));
        // Extents are not validated by the game layout gates; keep NaN/garbage out of the renderer.
        if (!std::isfinite(marker.extentA) || marker.extentA < 0.0f || marker.extentA > MinimapCoords::kWorldSize)
            marker.extentA = 0.0f;
        if (!std::isfinite(marker.extentB) || marker.extentB < 0.0f || marker.extentB > MinimapCoords::kWorldSize)
            marker.extentB = 0.0f;
        out = marker;
        return true;
    }

    // ---- runtime ----

    void Initialize(MinimapImage::LogSink log, const Layout& layout, std::uint64_t exeBase)
    {
        s_initialized.store(false);
        s_log = log;
        if (exeBase == 0 || layout.iterInitRva == 0 || (layout.stride == 0 && HasLists(layout)) ||
            std::find(std::begin(layout.clearHeaders), std::end(layout.clearHeaders), 0u) != std::end(layout.clearHeaders))
        {
            Emit("[Minimap] world-map marker capture not initialised: layout incomplete");
            return;
        }
        // iterInit is called directly from the handler; it must be a real function start in process.
        if (!MinimapImage::IsFunctionStartInProcess(layout.iterInitRva))
        {
            Emit("[Minimap] world-map marker capture not initialised: iterator init " + Hex(layout.iterInitRva) +
                " is not a function start");
            return;
        }
        s_layout = layout;
        s_iterInit = reinterpret_cast<IterInitFn>(static_cast<std::uintptr_t>(exeBase + layout.iterInitRva));
        s_disabled.store(false);
        s_consecutiveFailures.store(0);
        s_initialized.store(true);
    }

    void SetCaptureEnabled(bool enabled)
    {
        s_captureEnabled.store(enabled);
    }

    void SetDebugLogging(bool enabled)
    {
        s_debugLogging.store(enabled);
    }

    void __fastcall ClearEntryHandler(void* ctx, void*, void*, void*)
    {
        if (!s_initialized.load(std::memory_order_acquire) || !s_captureEnabled.load(std::memory_order_relaxed) ||
            s_disabled.load(std::memory_order_relaxed) || ctx == nullptr)
            return;
        const std::uint32_t now = GetTickCount();
        std::uint32_t last = s_lastCaptureTick.load(std::memory_order_relaxed);
        // Unsigned subtraction is wrap-safe. Concurrent ECS workers lose the exchange and leave.
        if (now - last < kCaptureIntervalMs ||
            !s_lastCaptureTick.compare_exchange_strong(last, now, std::memory_order_relaxed))
            return;
        if (s_captureBusy.test_and_set(std::memory_order_acquire))
            return;                                               // a slow capture is still running
        CaptureGuarded(ctx, now);
        s_captureBusy.clear(std::memory_order_release);
    }

    bool CopySnapshot(Snapshot& out, std::uint32_t nowMs, std::uint32_t maxAgeMs)
    {
        std::lock_guard<std::mutex> lock(s_snapshotMutex);
        // Signed age: a game thread may publish a tick slightly newer than the caller's nowMs.
        const std::int32_t age = static_cast<std::int32_t>(nowMs - s_snapshot.captureTick);
        if (!s_snapshot.valid || age > static_cast<std::int32_t>(maxAgeMs))
        {
            out.markers.clear();
            std::memset(out.counts, 0, sizeof(out.counts));
            out.captureTick = s_snapshot.captureTick;
            out.sequence = s_snapshot.sequence;
            out.valid = false;
            return false;
        }
        out.markers.assign(s_snapshot.markers.begin(), s_snapshot.markers.end());
        std::memcpy(out.counts, s_snapshot.counts, sizeof(out.counts));
        out.captureTick = s_snapshot.captureTick;
        out.sequence = s_snapshot.sequence;
        out.valid = true;
        return true;
    }

    bool IsAvailable()
    {
        return s_initialized.load() && s_captureEnabled.load() && !s_disabled.load() && s_layout.mainHeader != 0;
    }

    void ResetSession()
    {
        {
            std::lock_guard<std::mutex> lock(s_uiStateMutex);
            s_uiState = 0;
            s_uiStateTick = 0;
            s_generation.fetch_add(1);
        }
        {
            std::lock_guard<std::mutex> lock(s_snapshotMutex);
            s_snapshot.markers.clear();
            std::memset(s_snapshot.counts, 0, sizeof(s_snapshot.counts));
            s_snapshot.captureTick = 0;
            s_snapshot.valid = false;
            ++s_snapshot.sequence;
        }
        // A new world gets a fresh failure budget and its own once-per-session log lines.
        s_consecutiveFailures.store(0);
        s_loggedListFailures.store(0);
        s_disableLogged.store(false);
        s_disabled.store(false);
    }

    bool GetUiState(std::uint64_t& state, std::uint32_t& generation, std::uint32_t nowMs, std::uint32_t maxAgeMs)
    {
        state = 0;
        std::uint64_t value = 0;
        std::uint32_t tick = 0;
        {
            // Generation and state are read as one pair, so a state is never paired with a later generation.
            std::lock_guard<std::mutex> lock(s_uiStateMutex);
            generation = s_generation.load();
            value = s_uiState;
            tick = s_uiStateTick;
        }
        if (s_disabled.load())
            return false;
        // Signed age, as in CopySnapshot: a game thread may publish a tick slightly newer than nowMs.
        const std::int32_t age = static_cast<std::int32_t>(nowMs - tick);
        if (value == 0 || age > static_cast<std::int32_t>(maxAgeMs))
            return false;
        state = value;
        return true;
    }

    Status GetStatus()
    {
        Status status{};
        status.initialized = s_initialized.load();
        status.enabled = s_captureEnabled.load();
        status.disabled = s_disabled.load();
        status.captures = s_captures.load();
        status.failures = s_failures.load();
        status.lastAttemptTick = s_lastCaptureTick.load();
        {
            std::lock_guard<std::mutex> uiLock(s_uiStateMutex);
            status.lastValidTick = s_uiStateTick;
        }
        std::lock_guard<std::mutex> lock(s_snapshotMutex);
        status.sequence = s_snapshot.sequence;
        std::memcpy(status.counts, s_snapshot.counts, sizeof(status.counts));
        return status;
    }
}
