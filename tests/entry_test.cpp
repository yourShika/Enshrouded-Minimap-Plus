// The entry points of the built minimap_mod.dll, called the way both loaders call them. The game is
// not needed: outside of it every hook is refused, which is a case of its own.
//
//   entry_test <minimap_mod.dll> <scratch folder> <version>
//
// Every scenario runs in a child process of its own (no window), because the claim, the pin and the
// environment variable belong to the process.
#include <shroudtopia.h>
#include "../sdk/esl_sdk.h"

#include <cstdio>
#include <cstdlib>
#include <cwchar>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace
{
    namespace fs = std::filesystem;

    constexpr const wchar_t* kLayerVariable = L"VK_ADD_IMPLICIT_LAYER_PATH";
    std::wstring dllPath;
    fs::path scratch;
    std::string version;
    std::vector<std::string> logLines;
    std::vector<std::pair<int, std::string>> statuses;

    void Check(bool ok, const char* text)
    {
        std::printf("%s: %s\n", ok ? "PASS" : "FAIL", text);
        std::fflush(stdout);
        if (!ok)
            std::exit(1);
    }

    std::wstring Variable()
    {
        std::wstring value(32767, L'\0');
        value.resize(GetEnvironmentVariableW(kLayerVariable, &value[0], 32767));
        return value;
    }

    int LogCount(const char* text)
    {
        int count = 0;
        for (const std::string& line : logLines)
            count += line.find(text) != std::string::npos ? 1 : 0;
        return count;
    }

    struct Copy
    {
        fs::path folder;
        HMODULE module = nullptr;

        template <typename T>
        T Export(const char* name) const { return reinterpret_cast<T>(GetProcAddress(module, name)); }
    };

    // A copy of the DLL in <scratch>\<name>\mods\minimap_mod.
    Copy LoadCopy(const wchar_t* name)
    {
        Copy copy;
        copy.folder = scratch / name / L"mods" / L"minimap_mod";
        fs::create_directories(copy.folder);
        fs::copy_file(dllPath, copy.folder / L"minimap_mod.dll", fs::copy_options::overwrite_existing);
        copy.module = LoadLibraryW((copy.folder / L"minimap_mod.dll").c_str());
        Check(copy.module != nullptr, "the DLL loads");
        return copy;
    }

    struct Host
    {
        std::wstring install, modDir, configDir, dataDir;
        EslHost host{};

        Host(const Copy& copy, const wchar_t* name)
        {
            install = (scratch / name).wstring();
            modDir = copy.folder.wstring();
            configDir = (scratch / name / L"config").wstring();
            dataDir = (scratch / name / L"data").wstring();
            fs::create_directories(configDir);
            fs::create_directories(dataDir);
            host.struct_size = sizeof(host);
            host.abi_major = ESL_ABI_MAJOR;
            host.side = ESL_SIDE_CLIENT;
            host.loader_version = "0.9.0";
            host.game_build = "unknown";
            host.mod_id = "minimap_mod";
            host.install_dir = install.c_str();
            host.mod_dir = modDir.c_str();
            host.config_dir = configDir.c_str();
            host.data_dir = dataDir.c_str();
            host.log = [](void*, int32_t, const char* text) { logLines.emplace_back(text); };
            host.set_status = [](void*, int32_t status, const char* text) { statuses.emplace_back(status, text); };
        }
    };

    int32_t Open(const Copy& copy, const EslHost& host, EslMod& mod)
    {
        mod = {};
        mod.struct_size = sizeof(mod);
        return copy.Export<EslModOpenFn>(ESL_ENTRY_NAME)(&host, &mod);
    }

    ModContext ShroudtopiaContext(const Copy& copy)
    {
        ModContext context;
        context.game.isClient = true;
        context.game.isServer = false;
        context.shroudtopia.config_file = (copy.folder / L"shroudtopia.json").string();
        context.shroudtopia.mod_folder = copy.folder.parent_path().string();
        context.config.GetString = [](const char*, const char*, std::string value) { return value; };
        context.Log = [](const char* text) { logLines.emplace_back(text); };
        return context;
    }

    using CreateModInstanceFn = Mod* (*)();

    void OwnLoader()
    {
        const std::wstring before(9000, L'x');                                    // longer than the 4096 of 1.0.0
        SetEnvironmentVariableW(kLayerVariable, (L"C:\\one;" + before).c_str());
        const Copy copy = LoadCopy(L"esl");
        Check(Variable() == L"C:\\one;" + before + L";" + copy.folder.wstring(), "the layer path is appended, a long list stays whole");
        for (const char* name : { "EslModOpen", "CreateModInstance", "EmbervaleMinimap_OnPresent", "EmbervaleMinimap_OnSwapchain",
            "EmbervaleMinimap_OnSwapchainImages", "EmbervaleMinimap_OnDevice", "EmbervaleMinimap_OnDeviceDestroyed" })
            Check(GetProcAddress(copy.module, name) != nullptr, name);

        Host host(copy, L"esl");
        std::ofstream(fs::path(host.configDir) / L"settings.json", std::ios::binary) <<
            "\xEF\xBB\xBF{ \"position\": \"top-right\", \"map_light\": 41, \"loot_menu_key\": \"F7\" }";
        EslMod mod{};
        host.host.abi_major = ESL_ABI_MAJOR + 1;
        Check(Open(copy, host.host, mod) == ESL_E_ABI, "another ABI is refused");
        host.host.abi_major = ESL_ABI_MAJOR;
        host.host.side = ESL_SIDE_SERVER;
        Check(Open(copy, host.host, mod) == ESL_E_SIDE, "the server side is refused");
        host.host.side = ESL_SIDE_CLIENT;
        Check(Open(copy, host.host, mod) == ESL_OK && mod.struct_size == sizeof(EslMod) && mod.tick_ms == 500 && mod.start != nullptr &&
            mod.tick != nullptr && mod.stop != nullptr && logLines.empty() && statuses.empty(), "EslModOpen fills the interface and starts nothing");
        EslMod second{};
        Check(Open(copy, host.host, second) == ESL_E_DUPLICATE, "a second EslModOpen is refused");

        Check(mod.start(mod.self) == ESL_OK, "start");
        Check(LogCount("[Minimap] config | position=top-right | raw=top-right | position_source=settings.json | toggle_key=F10 | toggle_raw=F10 | "
            "toggle_source=default") >= 1 && LogCount(" | map_light=41 | ") >= 1, "the flat settings.json is read; a missing key has its default");
        Check(LogCount("loot") == 0, "the old loot_menu_key is not mentioned");
        Check(LogCount(scratch.string().c_str()) == 0, "no log line holds a full path");
        for (int i = 0; i < 4; ++i)
            mod.tick(mod.self);
        Check(statuses.size() == 1 && statuses[0].first == ESL_STATUS_UNSUPPORTED && !statuses[0].second.empty(),
            "outside of the game: one status, 'unsupported', sent once");

        char claim[64];
        std::snprintf(claim, sizeof(claim), "Local\\EslMod-minimap_mod-%lu", GetCurrentProcessId());
        const HANDLE object = OpenMutexA(SYNCHRONIZE, FALSE, claim);
        Check(object != nullptr, "the running copy holds the claim");
        CloseHandle(object);
        mod.stop(mod.self);
        for (int i = 0; i < 3; ++i)
            FreeLibrary(copy.module);
        Check(GetModuleHandleW(L"minimap_mod.dll") == copy.module, "the module pins itself");

        std::size_t files = 0;
        for (const fs::directory_entry& entry : fs::recursive_directory_iterator(copy.folder))
            files += entry.is_regular_file() ? 1 : 0;
        Check(files == 1, "nothing is written into the package folder");
    }

    void Shroudtopia()
    {
        SetEnvironmentVariableW(kLayerVariable, nullptr);
        const Copy copy = LoadCopy(L"shroudtopia");
        Check(Variable() == copy.folder.wstring(), "an empty layer path becomes the mod folder");
        std::ofstream(copy.folder / L"shroudtopia.json", std::ios::binary) <<
            "{ \"active\": true, \"mods\": { \"other\": { \"position\": \"top-right\" }, \"minimap_mod\": { \"position\": \"middle-right\" } } }";
        ModContext context = ShroudtopiaContext(copy);
        Mod* mod = copy.Export<CreateModInstanceFn>("CreateModInstance")();
        Check(mod->GetMetaData().version == version && mod->GetMetaData().name == "minimap_mod", "GetMetaData has the version of mod.json");
        mod->Load(&context);
        Check(mod->loaded && !mod->active, "Load sets loaded");
        mod->Activate(&context);
        Check(mod->active && LogCount("[Minimap] config | position=middle-right | raw=middle-right | position_source=shroudtopia.json") >= 1,
            "Activate sets active; the block in shroudtopia.json is read");
        mod->Update(&context);
        mod->Deactivate(&context);
        Check(!mod->active, "Deactivate");
        mod->Unload(&context);
        mod->Load(&context);
        Check(mod->loaded && LogCount("another copy") == 0, "the same copy may load again");
    }

    void Claimed()
    {
        const Copy copy = LoadCopy(L"claimed");
        Check(EslClaimMod(L"minimap_mod") == 1, "another DLL holds the claim");
        Host host(copy, L"claimed");
        EslMod mod{};
        Check(Open(copy, host.host, mod) == ESL_OK && mod.start(mod.self) == ESL_E_DUPLICATE, "own loader: start reports the duplicate");
        Check(logLines.size() == 1 && LogCount("another copy of this mod is already loaded") == 1, "one log line, nothing else");
    }

    void ClaimedShroudtopia()
    {
        const Copy copy = LoadCopy(L"claimed2");
        Check(EslClaimMod(L"minimap_mod") == 1, "another DLL holds the claim");
        ModContext context = ShroudtopiaContext(copy);
        Mod* mod = copy.Export<CreateModInstanceFn>("CreateModInstance")();
        mod->Load(&context);
        Check(mod->loaded, "Shroudtopia: a passive copy still sets loaded");
        mod->Activate(&context);
        mod->Update(&context);
        mod->Deactivate(&context);
        mod->Unload(&context);
        Check(logLines.size() == 1 && !mod->loaded && !mod->active, "and does nothing afterwards");
    }

    void TwoCopies()
    {
        const Copy first = LoadCopy(L"first"), second = LoadCopy(L"second");
        Check(first.module != second.module && GetModuleHandleW(L"minimap_mod.dll") == first.module, "two copies; the name belongs to the first");
        ModContext context = ShroudtopiaContext(second);
        Mod* late = second.Export<CreateModInstanceFn>("CreateModInstance")();
        late->Load(&context);
        Check(late->loaded && LogCount("another copy") == 1 && logLines.size() == 1, "the copy that was loaded later stays off, also when it starts first");
        Host host(first, L"first");
        EslMod mod{};
        Check(Open(first, host.host, mod) == ESL_OK && mod.start(mod.self) == ESL_OK, "the first copy runs");
    }

    void KnownLayerPath()
    {
        std::wstring folder = (scratch / L"known" / L"mods" / L"minimap_mod").wstring();
        for (wchar_t& c : folder)
            c = static_cast<wchar_t>(towupper(c));
        const std::wstring list = L"C:\\one;" + folder + L"\\;D:\\two";
        SetEnvironmentVariableW(kLayerVariable, list.c_str());
        LoadCopy(L"known");
        Check(Variable() == list, "a folder that is already listed is not added again");
    }

    std::string ResourceVersion()
    {
        DWORD ignored = 0;
        std::vector<char> block(GetFileVersionInfoSizeW(dllPath.c_str(), &ignored));
        VS_FIXEDFILEINFO* info = nullptr;
        UINT size = 0;
        if (block.empty() || !GetFileVersionInfoW(dllPath.c_str(), 0, static_cast<DWORD>(block.size()), block.data()) ||
            !VerQueryValueW(block.data(), L"\\", reinterpret_cast<void**>(&info), &size))
            return {};
        return std::to_string(HIWORD(info->dwFileVersionMS)) + "." + std::to_string(LOWORD(info->dwFileVersionMS)) + "." +
            std::to_string(HIWORD(info->dwFileVersionLS));
    }

    struct Scenario { const wchar_t* name; void (*run)(); };
    const Scenario kScenarios[] = { { L"own-loader", &OwnLoader }, { L"shroudtopia", &Shroudtopia }, { L"claimed", &Claimed },
        { L"claimed-shroudtopia", &ClaimedShroudtopia }, { L"two-copies", &TwoCopies }, { L"known-layer-path", &KnownLayerPath } };

    int RunChild(const wchar_t* self, const wchar_t* versionText, const wchar_t* scenario)
    {
        std::wstring command = std::wstring(L"\"") + self + L"\" \"" + dllPath + L"\" \"" + scratch.wstring() + L"\" " + versionText + L" " + scenario;
        STARTUPINFOW startup{};
        startup.cb = sizeof(startup);
        startup.dwFlags = STARTF_USESTDHANDLES;
        startup.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
        startup.hStdOutput = GetStdHandle(STD_OUTPUT_HANDLE);
        startup.hStdError = GetStdHandle(STD_ERROR_HANDLE);
        PROCESS_INFORMATION process{};
        if (!CreateProcessW(self, &command[0], nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &startup, &process))
            return -1;
        DWORD code = 1;
        if (WaitForSingleObject(process.hProcess, 60000) != WAIT_OBJECT_0)
            TerminateProcess(process.hProcess, 1);
        else
            GetExitCodeProcess(process.hProcess, &code);
        CloseHandle(process.hThread);
        CloseHandle(process.hProcess);
        return static_cast<int>(code);
    }
}

int wmain(int argc, wchar_t** argv)
{
    if (argc < 4)
    {
        std::printf("usage: entry_test <minimap_mod.dll> <scratch folder> <version>\n");
        return 1;
    }
    dllPath = fs::absolute(argv[1]).wstring();
    scratch = fs::absolute(argv[2]);
    for (const wchar_t* c = argv[3]; *c != 0; ++c)
        version += static_cast<char>(*c);
    if (argc >= 5)
    {
        for (const Scenario& scenario : kScenarios)
            if (std::wcscmp(scenario.name, argv[4]) == 0)
            {
                scenario.run();
                return 0;
            }
        return 1;
    }

    fs::remove_all(scratch);
    fs::create_directories(scratch);
    Check(ResourceVersion() == version, "the version resource has the version of mod.json");
    wchar_t self[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, self, MAX_PATH);
    for (const Scenario& scenario : kScenarios)
    {
        std::printf("-- %ls\n", scenario.name);
        std::fflush(stdout);
        if (const int code = RunChild(self, argv[3], scenario.name))
        {
            std::printf("FAILED: %ls (exit %d)\n", scenario.name, code);
            return 1;
        }
    }
    return 0;
}
