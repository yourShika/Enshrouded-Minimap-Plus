/* esl_sdk.h - Enshrouded Modloader (ESL), native mod interface, ABI 1.0
 * SPDX-License-Identifier: MIT
 *
 * Plain C. No C++ types, no exceptions and no memory ownership cross this border.
 *
 * Rules (binding, analysis/CONTRACTS.md section 3):
 *  - x64 only. All text is UTF-8 (char) or UTF-16 (wchar_t), zero terminated.
 *  - Structs only grow at the end. struct_size is set by the side that fills the struct; a reader
 *    uses a field only if struct_size covers it (ESL_HAS_FIELD).
 *  - Another ESL_ABI_MAJOR: the mod is not started.
 *  - EslHost and every string in it stay valid and unchanged until the process ends.
 *  - EslModOpen, start, tick and stop run on ONE host thread, never at the same time and never
 *    under the loader lock. The first call comes after the game has loaded winmm.dll (or 3 s after
 *    the process start).
 *  - stop is not called when the process ends and not after a fault. The host calls it only when it
 *    finds a second copy or a conflicting mod later. Save when something changes, not in stop.
 *  - A mod reports its own fatal fault with set_status(ESL_STATUS_FAILED). The host then calls
 *    neither tick nor stop again.
 *  - A mod DLL is never unloaded. After stop it must be passive (its hooks pass through).
 *  - DllMain may only do what is safe under the loader lock (for example set
 *    VK_ADD_IMPLICIT_LAYER_PATH). No thread, no patch, no file access.
 */
#ifndef ESL_SDK_H
#define ESL_SDK_H

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define ESL_ABI_MAJOR 1
#define ESL_ABI_MINOR 0
#define ESL_CALL __cdecl
#define ESL_ENTRY_NAME "EslModOpen"
#define ESL_HAS_FIELD(ptr, type, field) \
    ((ptr)->struct_size >= (uint32_t)(offsetof(type, field) + sizeof((ptr)->field)))

enum { ESL_SIDE_CLIENT = 1, ESL_SIDE_SERVER = 2 };

enum { ESL_LOG_DEBUG = 0, ESL_LOG_INFO = 1, ESL_LOG_WARN = 2, ESL_LOG_ERROR = 3 };

/* What a running mod says about itself. The numbers are part of the ABI and of status.json. */
enum
{
    ESL_STATUS_STARTING = 0,           /* loaded, not ready yet */
    ESL_STATUS_ACTIVE = 1,             /* does its work */
    ESL_STATUS_WAITING = 2,            /* fine, but nothing to do now (menu, loading screen) */
    ESL_STATUS_INACTIVE_ON_SERVER = 3, /* connected to a server where the mod may not act */
    ESL_STATUS_LIMITED = 4,            /* a part is off, the text says which */
    ESL_STATUS_CONFLICT = 5,           /* another mod does the same, all functions are off */
    ESL_STATUS_UNSUPPORTED = 6,        /* the game build does not fit, all functions are off */
    ESL_STATUS_FAILED = 7
};

/* Results of EslModOpen and EslMod.start. */
enum
{
    ESL_OK = 0,
    ESL_E_ABI = 1,          /* major version or struct size does not fit */
    ESL_E_SIDE = 2,         /* wrong side (client / server) */
    ESL_E_DUPLICATE = 3,    /* another copy of this mod already runs in the process */
    ESL_E_PATH = 4,         /* a path cannot be used */
    ESL_E_FAILED = 5
};

typedef struct EslHost
{
    uint32_t struct_size;
    uint16_t abi_major;
    uint16_t abi_minor;
    uint32_t side;                      /* ESL_SIDE_* */
    uint32_t reserved0;
    const char* loader_version;         /* "0.9.0" */
    const char* game_build;             /* Steam build id "27410447", or "unknown" */
    const char* mod_id;                 /* id from esl.mod.json */
    const wchar_t* install_dir;         /* folder of the exe, no trailing backslash (all four) */
    const wchar_t* mod_dir;             /* package files, read only for the mod */
    const wchar_t* config_dir;          /* settings of the active profile, exists, writable */
    const wchar_t* data_dir;            /* user data shared by all profiles, exists, writable */
    const wchar_t* legacy_config_file;  /* <install>\shroudtopia.json if it exists, else NULL.
                                           Read only: a mod never writes to it. */
    void* ctx;                          /* pass it back to the two functions below */
    /* Both functions: any thread except under the loader lock, copy their text, never fail. */
    void (ESL_CALL* log)(void* ctx, int32_t level, const char* utf8);
    void (ESL_CALL* set_status)(void* ctx, int32_t status, const char* utf8_german);
} EslHost;

typedef struct EslMod
{
    uint32_t struct_size;               /* in: room, set by the host before EslModOpen. The mod never
                                           writes behind it. out: what the mod filled (<= room) */
    uint32_t tick_ms;                   /* wanted period of tick, 50..5000; 0 = 500 */
    void* self;
    int32_t (ESL_CALL* start)(void* self);  /* required; ESL_OK or ESL_E_* */
    void (ESL_CALL* tick)(void* self);      /* may be NULL */
    void (ESL_CALL* stop)(void* self);      /* may be NULL */
} EslMod;

/* The only export the loader needs: extern "C" __declspec(dllexport) int32_t EslModOpen(...).
 * It checks the host and fills out; it does not start anything. */
typedef int32_t (ESL_CALL* EslModOpenFn)(const EslHost* host, EslMod* out);

/* One running copy per mod id and process, whatever loader started it. Call it once at the start
 * of the mod's work, also when Shroudtopia loaded the DLL. Returns 1 = go on, 0 = another copy runs
 * (or no object could be made): stay passive and let start return ESL_E_DUPLICATE (with the shim:
 * EslShim::MarkDuplicate), so that nobody shows the copy as active. The object is kept until the
 * process ends. */
static __inline int EslClaimMod(const wchar_t* mod_id)
{
    wchar_t name[128];
    wchar_t digits[12];
    size_t n = 0, d = 0, i;
    DWORD pid = GetCurrentProcessId();
    static const wchar_t prefix[] = L"Local\\EslMod-";
    HANDLE object;
    for (i = 0; prefix[i] != 0; ++i)
        name[n++] = prefix[i];
    for (i = 0; mod_id[i] != 0 && n < 100; ++i)
        name[n++] = mod_id[i];
    name[n++] = L'-';
    do { digits[d++] = (wchar_t)(L'0' + pid % 10); pid /= 10; } while (pid != 0);
    while (d != 0)
        name[n++] = digits[--d];
    name[n] = 0;
    object = CreateMutexW(NULL, FALSE, name);
    if (object == NULL)
        return 0;
    if (GetLastError() == ERROR_ALREADY_EXISTS)
    {
        CloseHandle(object);
        return 0;
    }
    return 1; /* handle kept on purpose */
}

#ifdef __cplusplus
}
#endif
#endif
