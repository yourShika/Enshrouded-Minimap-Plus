#include "pch.h"
#include "live_fog.h"

#include <atomic>
#include <cmath>
#include <cstring>
#include <mutex>
#include <new>
#include <sstream>
#include <utility>

namespace MinimapFog
{
    namespace
    {
        constexpr std::size_t kTileBytes = kTileSize * kTileSize;
        constexpr std::size_t kTileCount = kTilesPerAxis * kTilesPerAxis;
        constexpr std::size_t kTileBufferBytes = kTileCount * kTileBytes;
        constexpr std::size_t kMaskBytes = static_cast<std::size_t>(kMaskSize) * kMaskSize;
        static_assert(kTileBufferBytes == kMaskBytes, "40x40 tiles of 32x32 cover the 1280 mask");
        constexpr std::size_t kTileRowBytes = kTilesPerAxis * kTileBytes; // one tile row, in both layouts
        constexpr std::uint32_t kMinWorkerWaitMs = 16;                    // one GetTickCount step

        constexpr std::uint32_t kLiveWindowMs = 2000;
        constexpr std::uint32_t kPlayerFreshMs = 2000;       // == MinimapLive::PlayerStaleMs
        constexpr std::uint32_t kFailuresBeforeReject = 3;
        constexpr std::uint32_t kDebugIntervalMs = 15000;
        constexpr float kMinRevealCoordinate = -64.0f;
        constexpr float kMaxRevealCoordinate = 10304.0f;
        constexpr std::uint32_t kMinFrameSize = 0x20;
        constexpr std::uint32_t kMaxFrameSize = 0x1000;
        constexpr std::size_t kFrameSizeOffset = 11;          // imm32 of "48 81 EC" in the prologue

        const char* const kRevealCallPattern = "F3 0F 10 10 E8 ?? ?? ?? ??";
        const char* const kRevealProloguePattern = "40 53 56 57 41 56 41 57 48 81 EC ?? ?? ?? ?? 48 8B 79 08 4C 8B F1";
        const char* const kRevealGatePattern = "48 8B 44 24 ?? F7 40 ?? ?? ?? ?? ?? 75 ??";
        constexpr std::size_t kRevealGateSize = 14;

        struct Candidate
        {
            std::uint64_t object;
            float x, z;
            std::uint32_t tick, hits;
        };

        std::atomic<MinimapImage::LogSink> s_log{ nullptr };
        std::atomic<bool> s_enabled{ false };
        std::atomic<bool> s_debugLogging{ false };
        std::atomic<std::uint32_t> s_handlerCalls{ 0 };
        std::atomic<std::uint64_t> s_rejectedObject{ 0 };

        // Written by the hook handlers with TryAcquire (they skip on contention).
        SRWLOCK s_candidateLock = SRWLOCK_INIT;
        Candidate s_candidates[kMaxCandidates] = {};

        // Camera position from integration, both floats packed so x and z never tear.
        std::atomic<std::uint64_t> s_playerXZ{ 0 };
        std::atomic<std::uint32_t> s_playerTick{ 0 };
        std::atomic<bool> s_playerValid{ false };

        std::atomic_flag s_tickBusy = ATOMIC_FLAG_INIT;
        std::atomic<std::uint32_t> s_sessionGeneration{ 0 };
        std::atomic<std::uint32_t> s_lastAttemptTick{ 0 };
        std::atomic<bool> s_hasAttempted{ false };
        std::atomic<std::uint32_t> s_candidateCount{ 0 };
        std::atomic<std::uint32_t> s_consecutiveFailures{ 0 };
        std::atomic<bool> s_unavailableLogged{ false };
        std::atomic<bool> s_ambiguousLogged{ false };
        std::atomic<bool> s_allocationLogged{ false };

        // Owned by the thread that holds s_tickBusy.
        std::vector<std::uint8_t> s_tileScratch;
        std::vector<std::uint8_t> s_previousTiles;              // raw tiles behind the published mask
        std::uint64_t s_previousVersion = 0;                    // published version they produced; 0 = none
        std::vector<std::uint8_t> s_nextMask;
        std::uint32_t s_lastDebugTick = 0;
        std::uint32_t s_lastDebugCalls = 0;
        bool s_debugStarted = false;

        // Published state. Lock order: dllmain g_rendererMutex -> s_maskMutex. The present
        // thread takes this lock, so every other thread holds it only to swap buffers and set
        // a few fields: no copy, no comparison, no memset.
        std::mutex s_maskMutex;
        std::vector<std::uint8_t> s_publishedMask;              // kMaskBytes whenever s_maskZero is false
        bool s_maskZero = true;                                 // all smoke, whatever s_publishedMask holds
        std::uint64_t s_version = 1;                            // integration starts at 0, so frame 1 copies
        std::uint64_t s_rowVersion[kTilesPerAxis] = {};         // version that last changed each tile row; 0 = never
        std::uint32_t s_revealedPixels = 0;
        std::uint64_t s_publishedObject = 0;
        std::uint32_t s_lastGoodReadTick = 0;
        bool s_hasGoodRead = false;

        // Fog worker. The handles belong to the host thread (StartWorker/StopWorker).
        std::atomic<std::uint32_t> s_wantedTick{ 0 };
        std::atomic<bool> s_wanted{ false };                    // RequestRefresh ran at least once
        HANDLE s_worker = nullptr;
        HANDLE s_workerStop = nullptr;
        bool s_workerStopping = false;                          // told to stop, not known to have exited
        void (*s_workerTick)(std::uint32_t) = nullptr;          // set before the thread starts

        std::string Hex(std::uint64_t value)
        {
            std::ostringstream oss;
            oss << "0x" << std::hex << std::uppercase << value;
            return oss.str();
        }

        void LogLine(const std::string& message)
        {
            const MinimapImage::LogSink sink = s_log.load();
            if (sink != nullptr)
                sink(message.c_str());
        }

        // Ticks come from several threads, so a stamp can be a few ms newer than the
        // caller's now; treat that as age 0 instead of an unsigned wrap to ~49 days.
        std::uint32_t AgeMs(std::uint32_t now, std::uint32_t tick)
        {
            const auto age = static_cast<std::int32_t>(now - tick);
            return age > 0 ? static_cast<std::uint32_t>(age) : 0u;
        }

        bool IsRevealCoordinate(float value)
        {
            return std::isfinite(value) && value >= kMinRevealCoordinate && value <= kMaxRevealCoordinate;
        }

        std::uint64_t PackPosition(float x, float z)
        {
            std::uint32_t bits[2] = {};
            std::memcpy(&bits[0], &x, sizeof(float));
            std::memcpy(&bits[1], &z, sizeof(float));
            return static_cast<std::uint64_t>(bits[0]) | (static_cast<std::uint64_t>(bits[1]) << 32);
        }

        void UnpackPosition(std::uint64_t packed, float& x, float& z)
        {
            const std::uint32_t bits[2] = { static_cast<std::uint32_t>(packed), static_cast<std::uint32_t>(packed >> 32) };
            std::memcpy(&x, &bits[0], sizeof(float));
            std::memcpy(&z, &bits[1], sizeof(float));
        }

        // Caller holds s_candidateLock exclusively. No allocation (game thread).
        void UpsertCandidateLocked(std::uint64_t object, float x, float z, std::uint32_t now)
        {
            Candidate* slot = nullptr;
            for (Candidate& candidate : s_candidates)
            {
                if (candidate.object == object)
                {
                    slot = &candidate;
                    break;
                }
            }
            if (slot == nullptr)
            {
                for (Candidate& candidate : s_candidates)
                {
                    if (candidate.object == 0)
                    {
                        slot = &candidate;
                        break;
                    }
                }
            }
            if (slot == nullptr)
            {
                // Evict the candidate that has been silent the longest (wrap-safe age).
                slot = &s_candidates[0];
                for (Candidate& candidate : s_candidates)
                {
                    if (AgeMs(now, candidate.tick) > AgeMs(now, slot->tick))
                        slot = &candidate;
                }
            }
            if (slot->object != object)
            {
                slot->object = object;
                slot->hits = 0;
            }
            slot->x = x;
            slot->z = z;
            slot->tick = now;
            if (slot->hits != 0xFFFFFFFFu)
                ++slot->hits;
        }

        void RemoveCandidate(std::uint64_t object)
        {
            AcquireSRWLockExclusive(&s_candidateLock);
            for (Candidate& candidate : s_candidates)
            {
                if (candidate.object == object)
                    candidate = Candidate{};
            }
            ReleaseSRWLockExclusive(&s_candidateLock);
        }

        // VirtualQuery first, so a stale pointer is normally rejected without taking
        // an access violation; SafeRead still guards the copy itself.
        bool IsReadableRange(std::uint64_t address, std::size_t size)
        {
            if (!MinimapImage::IsPlausibleUserPointer(address, 1) || size == 0)
                return false;
            const std::uint64_t end = address + size;
            if (end < address)
                return false;
            for (std::uint64_t cursor = address; cursor < end;)
            {
                MEMORY_BASIC_INFORMATION info{};
                if (VirtualQuery(reinterpret_cast<LPCVOID>(cursor), &info, sizeof(info)) != sizeof(info))
                    return false;
                const DWORD protect = info.Protect & 0xFF;
                const bool readable = protect == PAGE_READONLY || protect == PAGE_READWRITE || protect == PAGE_WRITECOPY ||
                    protect == PAGE_EXECUTE_READ || protect == PAGE_EXECUTE_READWRITE || protect == PAGE_EXECUTE_WRITECOPY;
                if (info.State != MEM_COMMIT || !readable || (info.Protect & PAGE_GUARD) != 0)
                    return false;
                const std::uint64_t regionEnd = reinterpret_cast<std::uint64_t>(info.BaseAddress) + info.RegionSize;
                if (regionEnd <= cursor)
                    return false;
                cursor = regionEnd;
            }
            return true;
        }

        bool ReadHeader(std::uint64_t object, FogObjectHeader& header)
        {
            return IsReadableRange(object, sizeof(header)) &&
                MinimapImage::SafeRead(static_cast<std::uintptr_t>(object), &header, sizeof(header));
        }

        // Reads and validates the object (header checked before and after) into s_tileScratch.
        bool ReadObjectTiles(std::uint64_t object, std::string& failure)
        {
            FogObjectHeader header{};
            if (!ReadHeader(object, header))
            {
                failure = "header unreadable at " + Hex(object);
                return false;
            }
            if (!ValidateHeader(header, failure))
            {
                failure += " at " + Hex(object);
                return false;
            }
            if (!IsReadableRange(header.tiles, kTileBufferBytes) ||
                !MinimapImage::SafeRead(static_cast<std::uintptr_t>(header.tiles), s_tileScratch.data(), kTileBufferBytes))
            {
                failure = "tiles unreadable at " + Hex(header.tiles);
                return false;
            }

            // The object may have been freed and reused while the 1.6 MB were copied.
            FogObjectHeader again{};
            if (!ReadHeader(object, again) || again.tiles != header.tiles || again.tilesX != header.tilesX ||
                again.tilesY != header.tilesY)
            {
                failure = "object changed during the read at " + Hex(object);
                return false;
            }
            return true;
        }

        // Pixels > 0. Most of the map is unexplored, so whole zero words are skipped.
        std::uint32_t CountRevealed(const std::vector<std::uint8_t>& mask)
        {
            std::uint32_t revealed = 0;
            for (std::size_t offset = 0; offset + 8 <= mask.size(); offset += 8)
            {
                std::uint64_t word = 0;
                std::memcpy(&word, mask.data() + offset, sizeof(word));
                if (word == 0)
                    continue;
                for (int byte = 0; byte < 8; ++byte)
                    revealed += ((word >> (byte * 8)) & 0xFF) != 0 ? 1u : 0u;
            }
            return revealed;
        }

        // Liveness for a validated read; caller holds s_maskMutex and checked the generation.
        void MarkGoodReadLocked(std::uint64_t object, std::uint32_t now)
        {
            s_consecutiveFailures.store(0);
            s_lastGoodReadTick = now;
            s_hasGoodRead = true;
            s_publishedObject = object;
        }

        // Smoke everywhere, without touching the 1.6 MB mask under the lock.
        void PublishZeroLocked()
        {
            s_maskZero = true;
            ++s_version;
            for (std::uint64_t& rowVersion : s_rowVersion)
                rowVersion = s_version;
            s_revealedPixels = 0;
            s_publishedObject = 0;
            s_hasGoodRead = false;
        }

        // Fail closed: show smoke (skipped when a session reset already did it).
        void PublishZeroMask(std::uint32_t generation)
        {
            std::lock_guard<std::mutex> lock(s_maskMutex);
            if (s_sessionGeneration.load() != generation)
                return;
            PublishZeroLocked();
        }

        void HandleReadFailure(std::uint64_t object, const std::string& failure, std::uint32_t generation)
        {
            const std::uint32_t failures = s_consecutiveFailures.fetch_add(1) + 1;
            if (failures < kFailuresBeforeReject)
                return;

            // Not (or no longer) a FogOfWar we understand: ignore this object for the session.
            s_rejectedObject.store(object);
            RemoveCandidate(object);
            s_consecutiveFailures.store(0);
            PublishZeroMask(generation);
            if (!s_unavailableLogged.exchange(true))
                LogLine("[Minimap] live fog unavailable: " + failure + "; showing unexplored");
        }

        // Picks the local player's FogOfWar among the objects the handler has seen.
        std::uint64_t ChooseObject(std::uint32_t now, std::uint32_t& freshCount)
        {
            Candidate candidates[kMaxCandidates] = {};
            AcquireSRWLockShared(&s_candidateLock);
            std::memcpy(candidates, s_candidates, sizeof(candidates));
            ReleaseSRWLockShared(&s_candidateLock);

            const std::uint64_t rejected = s_rejectedObject.load();
            freshCount = 0;
            const Candidate* single = nullptr;
            for (const Candidate& candidate : candidates)
            {
                if (candidate.object == 0 || candidate.object == rejected || AgeMs(now, candidate.tick) > kCandidateStaleMs)
                    continue;
                ++freshCount;
                single = &candidate;
            }
            if (freshCount == 0)
                return 0;

            if (s_playerValid.load() && AgeMs(now, s_playerTick.load()) <= kPlayerFreshMs)
            {
                float playerX = 0.0f, playerZ = 0.0f;
                UnpackPosition(s_playerXZ.load(), playerX, playerZ);
                const Candidate* nearest = nullptr;
                float nearestDistance = kLocalMatchDistance;
                for (const Candidate& candidate : candidates)
                {
                    if (candidate.object == 0 || candidate.object == rejected || AgeMs(now, candidate.tick) > kCandidateStaleMs)
                        continue;
                    const float distance = std::hypot(candidate.x - playerX, candidate.z - playerZ);
                    if (distance <= nearestDistance)
                    {
                        nearestDistance = distance;
                        nearest = &candidate;
                    }
                }
                if (nearest != nullptr)
                    return nearest->object;
            }

            // Solo play has exactly one FogOfWar; it is also used while the camera is
            // detached from the player (photo mode, cut scenes).
            if (freshCount == 1)
                return single->object;

            // Several players and no position match: keep the object chosen earlier this
            // session (object identity does not change within a session).
            std::uint64_t previous = 0;
            {
                std::lock_guard<std::mutex> lock(s_maskMutex);
                previous = s_publishedObject;
            }
            for (const Candidate& candidate : candidates)
            {
                if (previous != 0 && candidate.object == previous && AgeMs(now, candidate.tick) <= kCandidateStaleMs)
                    return previous;
            }
            return 0;
        }

        bool EnsureScratch()
        {
            try
            {
                if (s_tileScratch.size() != kTileBufferBytes)
                    s_tileScratch.assign(kTileBufferBytes, 0);
                if (s_previousTiles.size() != kTileBufferBytes)
                    s_previousTiles.assign(kTileBufferBytes, 0);
                if (s_nextMask.size() != kMaskBytes)
                    s_nextMask.assign(kMaskBytes, 0);
                return true;
            }
            catch (const std::bad_alloc&)
            {
                s_tileScratch.clear();
                s_previousTiles.clear();
                s_nextMask.clear();
                s_previousVersion = 0;
                return false;
            }
        }

        // False: disabled or rate-limited.
        bool TickSerialized(std::uint32_t now)
        {
            if (!s_enabled.load())
                return false;
            if (s_hasAttempted.load() && AgeMs(now, s_lastAttemptTick.load()) < kRefreshIntervalMs)
                return false;
            s_lastAttemptTick.store(now);
            s_hasAttempted.store(true);

            const std::uint32_t generation = s_sessionGeneration.load();
            std::uint32_t freshCount = 0;
            const std::uint64_t object = ChooseObject(now, freshCount);
            s_candidateCount.store(freshCount);
            if (object == 0)
            {
                if (freshCount > 1 && !s_ambiguousLogged.exchange(true))
                {
                    PublishZeroMask(generation);
                    LogLine("[Minimap] live fog ambiguous: " + std::to_string(freshCount) +
                        " FogOfWar objects; showing unexplored");
                }
                // No reveal call seen recently (menu, loading): keep the last mask of this session.
                return true;
            }

            if (!EnsureScratch())
            {
                if (!s_allocationLogged.exchange(true))
                    LogLine("[Minimap] live fog unavailable: out of memory for the 1.6 MB read buffers; showing unexplored");
                return true;
            }

            std::string failure;
            if (!ReadObjectTiles(object, failure))
            {
                HandleReadFailure(object, failure, generation);
                return true;
            }

            // Compared outside the lock. De-tiling moves bytes only within their tile row, so
            // a tile row changes in the mask exactly when its raw bytes change.
            const bool havePrevious = s_previousVersion != 0;
            const std::uint64_t changedRows = havePrevious ? ChangedTileRows(s_tileScratch.data(), s_previousTiles.data()) : 0;
            if (havePrevious && changedRows == 0)
            {
                // Common case (standing still, walking explored land): the published mask
                // already shows these tiles, so skip de-tiling and publishing.
                std::lock_guard<std::mutex> lock(s_maskMutex);
                if (s_sessionGeneration.load() != generation)
                    return true; // a session reset ran during the read; this data may be the old world's
                if (s_version == s_previousVersion)
                {
                    MarkGoodReadLocked(object, now);
                    return true;
                }
                // Zeroed since (failure, ambiguity, reset): publish again below.
            }

            DetileMask(s_tileScratch.data(), kTilesPerAxis, kTilesPerAxis, s_nextMask.data());
            const std::uint32_t revealedPixels = CountRevealed(s_nextMask);
            {
                std::lock_guard<std::mutex> lock(s_maskMutex);
                if (s_sessionGeneration.load() != generation)
                    return true;
                MarkGoodReadLocked(object, now);
                if (!s_maskZero || revealedPixels != 0)         // zeros over a zero mask: nothing new
                {
                    // changedRows is relative to s_previousTiles, so it describes the published
                    // mask only while that is still the one those tiles produced.
                    const bool relative = havePrevious && s_version == s_previousVersion;
                    s_publishedMask.swap(s_nextMask);
                    s_maskZero = false;
                    ++s_version;
                    for (std::uint32_t row = 0; row < kTilesPerAxis; ++row)
                    {
                        if (!relative || ((changedRows >> row) & 1u) != 0)
                            s_rowVersion[row] = s_version;
                    }
                    s_revealedPixels = revealedPixels;
                }
                s_previousVersion = s_version;
            }
            s_tileScratch.swap(s_previousTiles);
            return true;
        }

        void MaybeLogDebug(std::uint32_t now)
        {
            if (!s_debugLogging.load())
            {
                s_debugStarted = false;
                return;
            }
            const std::uint32_t calls = s_handlerCalls.load();
            if (!s_debugStarted)
            {
                s_debugStarted = true;
                s_lastDebugTick = now;
                s_lastDebugCalls = calls;
                return;
            }
            const std::uint32_t elapsed = AgeMs(now, s_lastDebugTick);
            if (elapsed < kDebugIntervalMs)
                return;

            const Status status = GetStatus();
            const double callsPerSecond = static_cast<double>(calls - s_lastDebugCalls) * 1000.0 / elapsed;
            s_lastDebugTick = now;
            s_lastDebugCalls = calls;
            std::ostringstream message;
            message.setf(std::ios::fixed);
            message.precision(1);
            message << "[Minimap] live fog | enabled=" << status.enabled << " | live=" << status.live
                << " | object=" << Hex(status.object) << " | handler_calls_per_s=" << callsPerSecond
                << " | candidates=" << status.candidates << " | revealed_px=" << status.revealedPixels
                << " | version=" << status.version << " | failures=" << status.consecutiveFailures;
            LogLine(message.str());
        }

        // The event is the thread's own: a later StartWorker never reuses it.
        DWORD WINAPI WorkerMain(void* stopEvent)
        {
            for (;;)
            {
                const std::uint32_t now = GetTickCount();
                const bool wanted = s_enabled.load() && s_wanted.load(std::memory_order_acquire) &&
                    AgeMs(now, s_wantedTick.load(std::memory_order_relaxed)) <= kWantedMs;
                if (wanted)
                    s_workerTick(now);
                const std::uint32_t age = s_hasAttempted.load() ? AgeMs(GetTickCount(), s_lastAttemptTick.load()) : kRefreshIntervalMs;
                if (WaitForSingleObject(stopEvent, WorkerWaitMs(wanted, age)) != WAIT_TIMEOUT)
                    return 0;
            }
        }

        void ReleaseExitedWorker()
        {
            CloseHandle(s_worker);
            CloseHandle(s_workerStop);
            s_worker = nullptr;
            s_workerStop = nullptr;
            s_workerStopping = false;
        }
    }

    // ---- pure ----------------------------------------------------------------------

    bool ResolveHookPlan(const MinimapImage::ImageView& image, HookPlan& plan, std::string& failure)
    {
        plan = HookPlan{};
        failure.clear();
        if (!image.Valid())
        {
            failure = "game image unavailable";
            return false;
        }

        const std::uint64_t systemRva = MinimapImage::FindNamedSystemFunctionRva(image, "fog_of_war");
        if (systemRva == 0)
        {
            failure = "named system fog_of_war not found";
            return false;
        }
        if (!MinimapImage::IsFunctionStartRva(image, systemRva))
        {
            failure = "fog_of_war " + Hex(systemRva) + " is not a function start";
            return false;
        }

        std::uint64_t matches[4] = {};
        const std::size_t matchCount = MinimapImage::FindPatternRvas(image, systemRva, kSystemScanBytes,
            kRevealCallPattern, matches, 4);
        if (matchCount != 1)
        {
            failure = "reveal call pattern matched " + std::to_string(matchCount) + " times in fog_of_war (expected 1)";
            return false;
        }
        const std::uint64_t root = MinimapImage::FunctionRootRva(image, matches[0]);
        if (root != systemRva)
        {
            failure = "reveal call at " + Hex(matches[0]) + " belongs to " + Hex(root) + ", not fog_of_war";
            return false;
        }

        const std::uint64_t callRva = matches[0] + 4;
        std::uint64_t revealRva = 0;
        if (!MinimapImage::DecodeRel32Call(image, callRva, revealRva))
        {
            failure = "reveal call at " + Hex(callRva) + " does not decode";
            return false;
        }
        if (!MinimapImage::IsFunctionStartRva(image, revealRva))
        {
            failure = "reveal target " + Hex(revealRva) + " is not a function start";
            return false;
        }

        MinimapImage::BytePattern prologue;
        if (!MinimapImage::ParsePattern(kRevealProloguePattern, prologue) ||
            !MinimapImage::MatchPatternAt(image, revealRva, prologue))
        {
            failure = "reveal prologue at " + Hex(revealRva) + " does not match";
            return false;
        }

        const std::uint8_t* code = image.At(revealRva, kPrologueSize);
        if (code == nullptr)
        {
            failure = "reveal prologue at " + Hex(revealRva) + " unreadable";
            return false;
        }
        std::uint32_t frameSize = 0;
        std::memcpy(&frameSize, code + kFrameSizeOffset, sizeof(frameSize));
        if (frameSize < kMinFrameSize || frameSize > kMaxFrameSize)
        {
            failure = "reveal frame size " + Hex(frameSize) + " outside [0x20, 0x1000]";
            return false;
        }

        plan.systemRva = systemRva;
        plan.callRva = callRva;
        plan.revealRva = revealRva;
        std::memcpy(plan.prologue, code, kPrologueSize);
        return true;
    }

    bool DecodeRevealGate(const MinimapImage::ImageView& image, const HookPlan& plan, RevealGate& gate, std::string& failure)
    {
        gate = RevealGate{};
        failure.clear();
        if (!image.Valid() || plan.systemRva == 0 || plan.callRva <= plan.systemRva)
        {
            failure = "no fog hook plan";
            return false;
        }
        const std::size_t length = static_cast<std::size_t>(plan.callRva - plan.systemRva);
        std::uint64_t matches[4] = {};
        const std::size_t found = MinimapImage::FindPatternRvas(image, plan.systemRva, length, kRevealGatePattern, matches, 4);
        std::size_t count = 0;
        std::uint64_t match = 0;
        for (std::size_t i = 0; i < found && i < 4; ++i)
        {
            if (matches[i] + kRevealGateSize <= plan.callRva)
            {
                ++count;
                match = matches[i];
            }
        }
        if (found > 4)
            count = found;
        if (count != 1)
        {
            failure = "gate pattern matched " + std::to_string(count) + " times before the reveal call (expected 1)";
            return false;
        }
        const std::uint8_t* code = image.At(match, kRevealGateSize);
        if (code == nullptr)
        {
            failure = "gate at " + Hex(match) + " unreadable";
            return false;
        }
        std::uint32_t mask = 0;
        std::memcpy(&mask, code + 8, sizeof(mask));
        if (mask == 0 || (mask & (mask - 1)) != 0)
        {
            failure = "gate mask " + Hex(mask) + " at " + Hex(match) + " is not a single bit";
            return false;
        }
        const std::uint64_t target = match + kRevealGateSize + static_cast<std::int64_t>(static_cast<std::int8_t>(code[13]));
        if (target != plan.callRva + 5)
        {
            failure = "gate jump at " + Hex(match + 12) + " lands on " + Hex(target) + ", not after the reveal call";
            return false;
        }
        gate.rva = match;
        gate.recordSlot = code[4];
        gate.flagOffset = code[7];
        gate.mask = mask;
        return true;
    }

    bool ValidateHeader(const FogObjectHeader& header, std::string& failure)
    {
        failure.clear();
        if (!std::isfinite(header.sizeX) || std::fabs(header.sizeX - kExpectedWorldSize) > 0.5f)
            failure = "sizeX is not 10240";
        else if (!std::isfinite(header.sizeZ) || std::fabs(header.sizeZ - kExpectedWorldSize) > 0.5f)
            failure = "sizeZ is not 10240";
        else if (header.tilesX != kTilesPerAxis)
            failure = "tilesX " + std::to_string(header.tilesX) + " is not 40";
        else if (header.tilesY != kTilesPerAxis)
            failure = "tilesY " + std::to_string(header.tilesY) + " is not 40";
        else if (header.tileCount != kTileCount)
            failure = "tileCount " + std::to_string(header.tileCount) + " is not 1600";
        else if (header.dirtyBitCount != header.tileCount)
            failure = "dirty bit count " + std::to_string(header.dirtyBitCount) + " differs from tileCount";
        else if (!MinimapImage::IsPlausibleUserPointer(header.tiles))
            failure = "tiles pointer " + Hex(header.tiles) + " implausible";
        else if (!MinimapImage::IsPlausibleUserPointer(header.dirtyBits))
            failure = "dirty bits pointer " + Hex(header.dirtyBits) + " implausible";
        return failure.empty();
    }

    void DetileMask(const std::uint8_t* tiles, std::uint32_t tilesX, std::uint32_t tilesY, std::uint8_t* outLinear)
    {
        if (tiles == nullptr || outLinear == nullptr)
            return;
        // Tiles are row-major, 32x32 bytes each; the game's tile row 0 is north, like the map.
        const std::size_t width = static_cast<std::size_t>(tilesX) * kTileSize;
        for (std::uint32_t tileY = 0; tileY < tilesY; ++tileY)
        {
            for (std::uint32_t tileX = 0; tileX < tilesX; ++tileX)
            {
                const std::uint8_t* tile = tiles + (static_cast<std::size_t>(tileY) * tilesX + tileX) * kTileBytes;
                std::uint8_t* target = outLinear + static_cast<std::size_t>(tileY) * kTileSize * width +
                    static_cast<std::size_t>(tileX) * kTileSize;
                for (std::uint32_t row = 0; row < kTileSize; ++row)
                    std::memcpy(target + row * width, tile + row * kTileSize, kTileSize);
            }
        }
    }

    std::uint64_t ChangedTileRows(const std::uint8_t* tiles, const std::uint8_t* previous)
    {
        static_assert(kTilesPerAxis <= 64, "one bit per tile row");
        std::uint64_t changed = 0;
        for (std::uint32_t row = 0; row < kTilesPerAxis; ++row)
        {
            if (std::memcmp(tiles + row * kTileRowBytes, previous + row * kTileRowBytes, kTileRowBytes) != 0)
                changed |= 1ull << row;
        }
        return changed;
    }

    std::uint32_t WorkerWaitMs(bool wanted, std::uint32_t attemptAgeMs)
    {
        if (!wanted)
            return kRefreshIntervalMs;
        const std::uint32_t left = attemptAgeMs < kRefreshIntervalMs ? kRefreshIntervalMs - attemptAgeMs : 0;
        return left < kMinWorkerWaitMs ? kMinWorkerWaitMs : left;
    }

    // ---- runtime -------------------------------------------------------------------

    void Initialize(MinimapImage::LogSink log)
    {
        s_log.store(log);
    }

    void SetCaptureEnabled(bool enabled)
    {
        s_enabled.store(enabled);
    }

    void SetDebugLogging(bool enabled)
    {
        s_debugLogging.store(enabled);
    }

    void __fastcall RevealEntryHandler(void* fogOfWar, void* positionXZ, void*, void*)
    {
        // Game ECS thread, every frame: no allocation, no logging, never blocks.
        if (!s_enabled.load(std::memory_order_relaxed))
            return;
        s_handlerCalls.fetch_add(1, std::memory_order_relaxed);

        const auto object = reinterpret_cast<std::uint64_t>(fogOfWar);
        if (!MinimapImage::IsPlausibleUserPointer(object) || object == s_rejectedObject.load(std::memory_order_relaxed))
            return;
        float position[2] = {};
        if (!MinimapImage::SafeRead(reinterpret_cast<std::uintptr_t>(positionXZ), position, sizeof(position)) ||
            !IsRevealCoordinate(position[0]) || !IsRevealCoordinate(position[1]))
            return;

        const std::uint32_t now = GetTickCount();
        if (!TryAcquireSRWLockExclusive(&s_candidateLock))
            return; // the call repeats next frame
        UpsertCandidateLocked(object, position[0], position[1], now);
        ReleaseSRWLockExclusive(&s_candidateLock);
    }

    void SetLocalPlayerPosition(float worldX, float worldZ, std::uint32_t tick)
    {
        if (!std::isfinite(worldX) || !std::isfinite(worldZ))
            return;
        s_playerXZ.store(PackPosition(worldX, worldZ));
        s_playerTick.store(tick);
        s_playerValid.store(true);
    }

    bool Tick(std::uint32_t nowMs)
    {
        if (s_tickBusy.test_and_set(std::memory_order_acquire))
            return false; // another driver (worker, Update or present) is already reading
        bool attempted = false;
        try
        {
            attempted = TickSerialized(nowMs);
            MaybeLogDebug(nowMs);
        }
        catch (...)
        {
            // std::string/ostringstream allocation only; never let it reach a game thread.
        }
        s_tickBusy.clear(std::memory_order_release);
        return attempted;
    }

    bool TickIfOverdue(std::uint32_t nowMs)
    {
        return s_enabled.load(std::memory_order_relaxed) &&
            AgeMs(nowMs, s_lastAttemptTick.load(std::memory_order_relaxed)) > kReadOverdueMs && Tick(nowMs);
    }

    void RequestRefresh(std::uint32_t nowMs)
    {
        s_wantedTick.store(nowMs, std::memory_order_relaxed);
        s_wanted.store(true, std::memory_order_release);
    }

    bool StartWorker(void (*tick)(std::uint32_t nowMs))
    {
        if (s_worker != nullptr)
        {
            if (!s_workerStopping)
                return true;
            if (WaitForSingleObject(s_worker, 0) != WAIT_OBJECT_0)
                return false;
            ReleaseExitedWorker();
        }

        // The thread runs this module's code, so a FreeLibrary after Unload must not unmap it.
        HMODULE self = nullptr;
        if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                reinterpret_cast<LPCWSTR>(&WorkerMain), &self))
            return false;
        s_workerStop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (s_workerStop == nullptr)
            return false;
        s_workerTick = tick != nullptr ? tick : [](std::uint32_t nowMs) { Tick(nowMs); };
        // Normal priority: a lower one could starve while other programs use every core.
        s_worker = CreateThread(nullptr, 0, &WorkerMain, s_workerStop, 0, nullptr);
        if (s_worker == nullptr)
        {
            CloseHandle(s_workerStop);
            s_workerStop = nullptr;
            return false;
        }
        return true;
    }

    bool StopWorker(std::uint32_t timeoutMs)
    {
        if (s_worker == nullptr)
            return true;
        SetEvent(s_workerStop);
        s_workerStopping = true;
        if (WaitForSingleObject(s_worker, timeoutMs) != WAIT_OBJECT_0)
            return false;
        ReleaseExitedWorker();
        return true;
    }

    bool CopyMaskIfNewer(std::vector<std::uint8_t>& out, std::uint64_t& inOutVersion, RowRange* changed)
    {
        if (changed != nullptr)
            *changed = RowRange{};
        if (out.size() != kMaskBytes)
        {
            try { out.assign(kMaskBytes, 0); } // before the lock: it touches 1.6 MB
            catch (const std::bad_alloc&) { return false; }
            inOutVersion = 0;
        }

        std::lock_guard<std::mutex> lock(s_maskMutex);
        if (inOutVersion == s_version)
            return false;
        const std::uint64_t known = inOutVersion < s_version ? inOutVersion : 0; // 0: copy every row
        std::uint32_t first = kTilesPerAxis, end = 0;
        for (std::uint32_t row = 0; row < kTilesPerAxis; ++row)
        {
            if (known != 0 && s_rowVersion[row] <= known)
                continue;
            std::uint8_t* target = out.data() + row * kTileRowBytes;
            if (s_maskZero)
                std::memset(target, 0, kTileRowBytes);
            else
                std::memcpy(target, s_publishedMask.data() + row * kTileRowBytes, kTileRowBytes);
            first = row < first ? row : first;
            end = row + 1;
        }
        inOutVersion = s_version;
        if (changed != nullptr && first < end)
            *changed = RowRange{ first * kTileSize, end * kTileSize };
        return true;
    }

    float SampleRevealed(float worldX, float worldZ)
    {
        if (!IsLive() || !std::isfinite(worldX) || !std::isfinite(worldZ))
            return 0.0f;

        // North-up, texel centres at (i + 0.5) / N, clamp to edge (same as the GPU sampler).
        const float maxIndex = static_cast<float>(kMaskSize - 1);
        float fx = worldX / kExpectedWorldSize * kMaskSize - 0.5f;
        float fy = (kExpectedWorldSize - worldZ) / kExpectedWorldSize * kMaskSize - 0.5f;
        fx = fx < 0.0f ? 0.0f : (fx > maxIndex ? maxIndex : fx);
        fy = fy < 0.0f ? 0.0f : (fy > maxIndex ? maxIndex : fy);
        const auto x0 = static_cast<std::uint32_t>(fx);
        const auto y0 = static_cast<std::uint32_t>(fy);
        const std::uint32_t x1 = x0 + 1 < kMaskSize ? x0 + 1 : x0;
        const std::uint32_t y1 = y0 + 1 < kMaskSize ? y0 + 1 : y0;
        const float tx = fx - static_cast<float>(x0);
        const float ty = fy - static_cast<float>(y0);

        std::lock_guard<std::mutex> lock(s_maskMutex);
        if (s_maskZero || s_publishedMask.size() != kMaskBytes)
            return 0.0f;
        const std::uint8_t* mask = s_publishedMask.data();
        const float top = mask[y0 * kMaskSize + x0] * (1.0f - tx) + mask[y0 * kMaskSize + x1] * tx;
        const float bottom = mask[y1 * kMaskSize + x0] * (1.0f - tx) + mask[y1 * kMaskSize + x1] * tx;
        return (top * (1.0f - ty) + bottom * ty) / 255.0f;
    }

    bool IsLive()
    {
        const std::uint32_t now = GetTickCount();
        std::lock_guard<std::mutex> lock(s_maskMutex);
        return s_hasGoodRead && AgeMs(now, s_lastGoodReadTick) <= kLiveWindowMs;
    }

    void ResetSession()
    {
        // A Tick loads the generation and then the candidates. Cleared before the bump, under
        // their lock: a Tick with the old generation discards its data, and one with the new
        // generation cannot find the old world's object any more.
        AcquireSRWLockExclusive(&s_candidateLock);
        for (Candidate& candidate : s_candidates)
            candidate = Candidate{};
        s_sessionGeneration.fetch_add(1);
        ReleaseSRWLockExclusive(&s_candidateLock);

        s_rejectedObject.store(0);
        s_consecutiveFailures.store(0);
        s_candidateCount.store(0);
        s_playerValid.store(false);
        s_lastAttemptTick.store(GetTickCount());                // not overdue yet: the next read is the worker's
        s_hasAttempted.store(false);
        s_unavailableLogged.store(false);
        s_ambiguousLogged.store(false);

        std::lock_guard<std::mutex> lock(s_maskMutex);
        PublishZeroLocked();
    }

    bool LocalRevealAge(std::uint32_t nowMs, std::uint32_t& ageMs)
    {
        ageMs = 0;
        if (!s_enabled.load())
            return false;
        std::uint64_t published = 0;
        {
            std::lock_guard<std::mutex> lock(s_maskMutex);
            published = s_publishedObject;
        }
        Candidate candidates[kMaxCandidates] = {};
        AcquireSRWLockShared(&s_candidateLock);
        std::memcpy(candidates, s_candidates, sizeof(candidates));
        ReleaseSRWLockShared(&s_candidateLock);

        const std::uint64_t rejected = s_rejectedObject.load();
        const Candidate* chosen = nullptr;
        std::uint32_t known = 0;
        for (const Candidate& candidate : candidates)
        {
            if (candidate.object == 0 || candidate.object == rejected)
                continue;
            if (published != 0)
            {
                if (candidate.object == published)
                    chosen = &candidate;
                continue;
            }
            ++known;
            chosen = &candidate;
        }
        if (chosen == nullptr || (published == 0 && known != 1))
            return false;
        ageMs = AgeMs(nowMs, chosen->tick);
        return true;
    }

    Status GetStatus()
    {
        Status status;
        status.enabled = s_enabled.load();
        status.handlerCalls = s_handlerCalls.load();
        status.candidates = s_candidateCount.load();
        status.consecutiveFailures = s_consecutiveFailures.load();
        const std::uint32_t now = GetTickCount();
        std::lock_guard<std::mutex> lock(s_maskMutex);
        status.live = s_hasGoodRead && AgeMs(now, s_lastGoodReadTick) <= kLiveWindowMs;
        status.object = s_publishedObject;
        status.lastReadTick = s_lastGoodReadTick;
        status.version = s_version;
        status.revealedPixels = s_revealedPixels;
        return status;
    }
}
