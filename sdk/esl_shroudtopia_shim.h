#pragma once
// esl_shroudtopia_shim.h - runs a mod class written for shroudtopia.h under the ESL loader.
// SPDX-License-Identifier: MIT
//
// The ModContext is made inside the mod's own DLL, so no C++ type crosses a DLL border. One DLL has
// both entries: CreateModInstance (Shroudtopia 0.1.1) and EslModOpen (ESL). Include it in exactly one
// .cpp file per DLL, then:
//
//   static Mod* Make() { static MyMod mod; return &mod; }
//   extern "C" __declspec(dllexport) int32_t EslModOpen(const EslHost* host, EslMod* out)
//   { return EslShim::Open(host, out, ESL_SIDE_CLIENT, &Make, 500); }
//
// Differences to Shroudtopia the mod must know:
//  - shroudtopia.config_file = <config_dir>\settings.json, one flat object (no "mods" block).
//    The file may be missing. EslShim::Host()->legacy_config_file is the old shroudtopia.json.
//  - shroudtopia.mod_folder = the parent of mod_dir. The package folder is named like the mod id, so
//    mod_folder + "\\" + id stays right.
//  - config.Get* return the default; memory.* are empty. A mod that needs them cannot use this shim.
//  - Unload is never called. stop = Deactivate.

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "esl_sdk.h"
#include "shroudtopia.h"

namespace EslShim
{
    struct State
    {
        const EslHost* host = nullptr;
        ModContext context{};
        Mod* mod = nullptr;
        bool duplicate = false;   // MarkDuplicate was called in Load
        bool failed = false;      // a C++ exception came out of Update: never call it again
    };

    // Never destroyed: worker threads may log until the process ends.
    inline State& GetState()
    {
        static State* state = new State();
        return *state;
    }

    // nullptr when Shroudtopia started the DLL.
    inline const EslHost* Host() { return GetState().host; }

    // Any thread. Does nothing under Shroudtopia.
    inline void SetStatus(int32_t status, const char* utf8German)
    {
        if (const EslHost* host = Host())
            host->set_status(host->ctx, status, utf8German);
    }

    // In Load, when EslClaimMod returned 0: start then reports ESL_E_DUPLICATE (state "conflict").
    inline void MarkDuplicate() { GetState().duplicate = true; }

    inline void LogError(const State& state, const char* text)
    {
        state.host->log(state.host->ctx, ESL_LOG_ERROR, text);
    }

    // A path for the ANSI file functions without any lossy character, else "" (short name tried too).
    inline std::string AnsiPath(const wchar_t* wide)
    {
        const auto convert = [](const wchar_t* text, std::string& out) {
            const bool utf8 = GetACP() == CP_UTF8;
            const DWORD flags = utf8 ? WC_ERR_INVALID_CHARS : WC_NO_BEST_FIT_CHARS;
            BOOL lossy = FALSE;
            BOOL* lossyOut = utf8 ? nullptr : &lossy;
            const int size = WideCharToMultiByte(CP_ACP, flags, text, -1, nullptr, 0, nullptr, lossyOut);
            if (size <= 1 || lossy)
                return false;
            out.resize(static_cast<std::size_t>(size));
            if (WideCharToMultiByte(CP_ACP, flags, text, -1, &out[0], size, nullptr, lossyOut) != size || lossy)
                return false;
            out.resize(static_cast<std::size_t>(size) - 1);
            return true;
        };
        std::string text;
        if (wide == nullptr || wide[0] == 0)
            return {};
        if (convert(wide, text))
            return text;
        wchar_t shortName[MAX_PATH] = {};
        const DWORD length = GetShortPathNameW(wide, shortName, MAX_PATH);
        if (length != 0 && length < MAX_PATH && convert(shortName, text))
            return text;
        return {};
    }

    inline int32_t ESL_CALL Start(void* self)
    {
        State& state = *static_cast<State*>(self);
        try
        {
            state.mod->Load(&state.context);
            if (state.duplicate)
                return ESL_E_DUPLICATE;
            if (!state.mod->loaded)
                return ESL_E_FAILED;
            state.mod->Activate(&state.context);
            return state.mod->active ? ESL_OK : ESL_E_FAILED;
        }
        catch (...)
        {
            LogError(state, "C++ exception in Load or Activate");
            return ESL_E_FAILED;
        }
    }

    // The host cannot see an exception that is caught here, so the shim reports it and stops.
    inline void ESL_CALL Tick(void* self)
    {
        State& state = *static_cast<State*>(self);
        if (state.failed)
            return;
        try { state.mod->Update(&state.context); }
        catch (...)
        {
            state.failed = true;
            LogError(state, "C++ exception in Update, mod stopped");
            SetStatus(ESL_STATUS_FAILED, "Interner Fehler, der Mod wurde angehalten.");
        }
    }

    inline void ESL_CALL Stop(void* self)
    {
        State& state = *static_cast<State*>(self);
        try { state.mod->Deactivate(&state.context); }
        catch (...) { LogError(state, "C++ exception in Deactivate"); }
    }

    inline int32_t Open(const EslHost* host, EslMod* out, std::uint32_t side, Mod* (*make)(), std::uint32_t tickMs)
    {
        if (host == nullptr || out == nullptr || host->abi_major != ESL_ABI_MAJOR ||
            !ESL_HAS_FIELD(host, EslHost, set_status) || !ESL_HAS_FIELD(out, EslMod, stop))
            return ESL_E_ABI;
        if (host->side != side)
            return ESL_E_SIDE;
        try
        {
            State& state = GetState();
            if (state.host != nullptr)
                return ESL_E_DUPLICATE;
            const std::wstring modDir = host->mod_dir;
            const std::size_t slash = modDir.find_last_of(L"\\/");
            if (slash == std::wstring::npos)
                return ESL_E_PATH;
            const std::string folder = AnsiPath(modDir.substr(0, slash).c_str());
            const std::string config = AnsiPath(host->config_dir);
            if (folder.empty() || config.empty())
                return ESL_E_PATH;
            ModContext& context = state.context;
            context.shroudtopia.version = "0.1.1";
            context.shroudtopia.config_file = config + "\\settings.json";
            context.shroudtopia.log_file = "";
            context.shroudtopia.mod_folder = folder;
            context.game.version = host->game_build;
            context.game.isClient = host->side == ESL_SIDE_CLIENT;
            context.game.isServer = host->side == ESL_SIDE_SERVER;
            context.config.GetBool = [](const char*, const char*, bool value) { return value; };
            context.config.GetString = [](const char*, const char*, std::string value) { return value; };
            context.config.GetInt = [](const char*, const char*, int value) { return value; };
            context.config.GetFloat = [](const char*, const char*, float value) { return value; };
            context.Log = [host](const char* text) {
                if (text != nullptr)
                    host->log(host->ctx, ESL_LOG_INFO, text);
            };
            state.mod = make();
            if (state.mod == nullptr)
                return ESL_E_FAILED;
            state.host = host;
            out->struct_size = sizeof(EslMod);
            out->tick_ms = tickMs;
            out->self = &state;
            out->start = &Start;
            out->tick = &Tick;
            out->stop = &Stop;
            return ESL_OK;
        }
        catch (...)
        {
            return ESL_E_FAILED;
        }
    }
}
