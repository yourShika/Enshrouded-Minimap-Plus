#pragma once
// Live state exchange between loot_mod.dll (owner of the loot hooks) and
// minimap_mod.dll (owner of the menu). docs/loot-menu.md section 1.4.
// Every field has exactly one writing DLL. All accesses use Interlocked* or the
// seqlock below. Readers validate every value: any process in the session can open
// a Local\ mapping.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstddef>
#include <cstdint>
#include <cwchar>

namespace EmbervaleLoot
{
    constexpr LONG kMagic = 0x54534C45;            // 'ELST'
    constexpr LONG kMagicInitializing = 1;
    constexpr LONG kLayout = 4;                    // 4: kReasonRestart; 3: localPlayerId, kReasonWaiting (docs/loot-menu.md 9.9)
    constexpr int kRowCount = 4;
    constexpr LONG kRowMask = 0xF;
    enum Row : int { kRowGround = 0, kRowMinedDrops = 1, kRowEnemyCorpses = 2, kRowWorldChests = 3 };
    enum Reason : LONG
    {
        kReasonOk = 0,
        kReasonClient = 1,          // remote client: looting runs on the server, not here
        kReasonSiteFailed = 2,      // pattern/layout/gate check failed (see log)
        kReasonConflict = 3,        // AutolootCoop.dll loaded or its patches present
        kReasonStarting = 4,        // not armed yet
        kReasonUnsafe = 5,          // disabled in code (section 2.x explains why)
        kReasonNoLocalPlayer = 6,   // server world, but the local player is not proven yet
        kReasonWaiting = 7,         // hint only: nothing is simulated here now (pause, menu, loading);
                                    // the row stays available
        kReasonRestart = 8,         // not armed, and a world was already loaded in this game session:
                                    // only a game restart arms the mod
    };
    constexpr LONG kReasonLast = kReasonRestart;
    // May the saved choice of a row be changed? Only hard failures lock a row: with any other
    // reason the choice is saved and works once the reason is gone. Both DLLs use this rule.
    inline bool ReasonAllowsEdit(Reason reason)
    {
        switch (reason)
        {
        case kReasonOk:
        case kReasonClient:
        case kReasonStarting:
        case kReasonNoLocalPlayer:
        case kReasonWaiting:
        case kReasonRestart:
            return true;
        default:
            return false;
        }
    }
    enum Mode : LONG { kModeUnknown = 0, kModeSolo = 1, kModeHost = 2, kModeClient = 3 };

    struct alignas(64) LootShared
    {
        // header: written once by whichever side creates the block
        volatile LONG magic;
        volatile LONG layout;
        volatile LONG size;
        volatile LONG reserved0;
        // written by loot_mod only
        volatile LONG lootHeartbeat;               // GetTickCount() every 250 ms
        volatile LONG enabledMask;                 // user intent per row (persisted)
        volatile LONG availableMask;               // row can run now
        volatile LONG effectiveMask;               // what the hooks currently do
        volatile LONG reasons;                     // 4 bits per row (Reason), row r at bits 4r..4r+3
        volatile LONG stateSeq;                    // ++ after any loot_mod field above changes
        volatile LONG ackedRequests[kRowCount];    // last toggleRequests[r] value processed
        volatile LONG mode;                        // Mode
        volatile LONG reserved1[3];
        // written by minimap_mod only
        volatile LONG toggleRequests[kRowCount];   // InterlockedIncrement per key press
        volatile LONG menuOpen;
        volatile LONG minimapHeartbeat;            // GetTickCount() at <= 10 Hz
        volatile LONG worldMapOrCursorUi;          // 1 while the world map or any cursor UI is open
        volatile LONG localPosSeq;                 // seqlock: odd while writing
        volatile LONG localPosTick;                // GetTickCount() when the game produced the sample (not the publish time)
        volatile LONG localPlayerId;               // entity id of the local player in that sample (LocalPlayerData)
        volatile LONG64 localPos[3];               // its raw int64 fixed-point position, as the minimap captures it
        volatile LONG minimapWorldSeen;            // 1 once the minimap had a player position in this process (never cleared)
        volatile LONG reserved3[29];
    };
    static_assert(sizeof(LootShared) == 256, "LootShared layout");
    static_assert(offsetof(LootShared, toggleRequests) == 72, "LootShared layout");
    static_assert(offsetof(LootShared, localPlayerId) == 108, "LootShared layout");
    static_assert(offsetof(LootShared, localPos) == 112, "LootShared layout");
    static_assert(offsetof(LootShared, minimapWorldSeen) == 136, "LootShared layout");

    inline void FormatMappingName(wchar_t (&name)[64])
    {
        swprintf_s(name, L"Local\\EmbervaleLootState-%lu", GetCurrentProcessId());
    }

    // Opens or creates the block. Returns nullptr on failure; call again later.
    // The creator initialises the header: CAS magic 0 -> kMagicInitializing, write layout
    // and size, then InterlockedExchange(magic, kMagic). A reader treats the block as
    // unusable until magic == kMagic && layout == kLayout && size == sizeof(LootShared).
    inline LootShared* OpenShared(HANDLE& mapping)
    {
        wchar_t name[64];
        FormatMappingName(name);
        mapping = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0,
            static_cast<DWORD>(4096), name);
        if (mapping == nullptr)
            return nullptr;
        void* view = MapViewOfFile(mapping, FILE_MAP_READ | FILE_MAP_WRITE, 0, 0, 4096);
        if (view == nullptr) { CloseHandle(mapping); mapping = nullptr; return nullptr; }
        auto* shared = static_cast<LootShared*>(view);
        if (InterlockedCompareExchange(&shared->magic, kMagicInitializing, 0) == 0)
        {
            InterlockedExchange(&shared->layout, kLayout);
            InterlockedExchange(&shared->size, static_cast<LONG>(sizeof(LootShared)));
            InterlockedExchange(&shared->magic, kMagic);
        }
        return shared;
    }
    inline bool IsReady(const LootShared* s)
    {
        return s != nullptr && s->magic == kMagic && s->layout == kLayout &&
            s->size == static_cast<LONG>(sizeof(LootShared));
    }
    inline void CloseShared(LootShared*& shared, HANDLE& mapping)
    {
        if (shared != nullptr) UnmapViewOfFile(shared);
        if (mapping != nullptr) CloseHandle(mapping);
        shared = nullptr; mapping = nullptr;
    }
    inline Reason RowReason(LONG reasons, int row) { return static_cast<Reason>((reasons >> (4 * row)) & 0xF); }
}
