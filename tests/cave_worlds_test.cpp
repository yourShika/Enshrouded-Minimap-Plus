// cave_worlds_test: the world profiles of the cave map (src\rework\cave_worlds.*, docs/cave-map.md 2.8)
// without the game: the list file, the matching of flame altars, the server id in a game log, whole
// sessions of the tracker with the files they leave, and a merge through the runtime of cave_map.
// Usage: cave_worlds_test.exe <temp folder>
// All ids and places are made up.

#include "rework/cave_worlds.h"

#include <windows.h>

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace
{
    namespace CM = MinimapCaveMap;
    namespace CW = MinimapCaveWorlds;
    namespace fs = std::filesystem;
    using Altars = std::vector<CW::Altar>;
    using Result = CW::Tracker::Result;

    int g_checks = 0, g_failures = 0;
    fs::path g_folder;
    std::vector<std::string> g_lines;                      // everything that would be in the log

    void Check(bool condition, const std::string& what)
    {
        ++g_checks;
        if (!condition)
        {
            ++g_failures;
            std::printf("FAIL: %s\n", what.c_str());
        }
    }

    const Altars kBase = { { 100, 50, 200 }, { 300, 60, 400 }, { 500, 70, 600 } };
    const Altars kOther = { { 1100, 50, 1200 }, { 1300, 60, 1400 } };

    std::string ReadText(const fs::path& path)
    {
        std::ifstream in(path, std::ios::binary);
        return { std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>() };
    }

    void WriteTrail(const fs::path& folder, const std::string& key, int x)
    {
        CM::TrailStore store;
        store.MarkCell(x, 1000, 100);
        std::vector<std::uint8_t> bytes;
        std::string error;
        CM::Serialize(store, key, bytes);
        Check(CM::SaveWorld(folder.wstring(), key, bytes, error), "trail file written: " + error);
    }

    bool HasTrail(const fs::path& path, const std::string& key, int x)
    {
        const std::string text = ReadText(path);
        CM::TrailStore store;
        std::string error;
        return CM::Parse(reinterpret_cast<const std::uint8_t*>(text.data()), text.size(), key, store, error) == CM::ParseStatus::Ok &&
            store.TestCell(x, 1000, 100);
    }

    void Clean()
    {
        fs::remove_all(g_folder);
        fs::create_directories(g_folder);
    }

    // One session: polls once per second for `seconds`; returns the last result that was not Wait.
    struct Session
    {
        CW::Tracker& tracker;
        std::string key, server;
        std::uint32_t now = 1000, usedAfter = 0;
        Result result;

        Result Run(const Altars& altars, int seconds)
        {
            Result last;
            for (int i = 0; i < seconds; ++i, now += 1000)
            {
                const Result r = tracker.Service(g_folder.wstring(), key, server, altars, now);
                if (!r.line.empty())
                    g_lines.push_back(r.line);
                if (r.kind != Result::Wait)
                {
                    last = r;
                    usedAfter = now - 1000;
                }
            }
            return last;
        }
        ~Session() { tracker.EndSession(); }
    };

    void TestList()
    {
        std::printf("list\n");
        CW::WorldList list;
        list.salt = "00112233445566778899aabbccddeeff";
        list.profiles.push_back({ "online-1", { "0123456789abcdef", "fedcba9876543210" }, kBase, false });
        list.profiles.push_back({ "online-2", {}, {}, true });
        const std::string text = CW::WriteList(list);
        std::printf("%s", text.c_str());
        CW::WorldList read;
        Check(CW::ReadList(text, read) && CW::WriteList(read) == text && read.profiles.size() == 2 && read.profiles[1].provisional, "list: written and read");
        for (const std::string& bad : { std::string(), text.substr(0, text.size() / 2), text + "x", std::string("{}"), std::string("[1]") })
            Check(!CW::ReadList(bad, read), "list: a damaged one is refused");
        std::string path = text;
        path.replace(path.find("online-1"), 8, "..\\\\evil");
        Check(!CW::ReadList(path, read), "list: a key that is no plain name is refused");
    }

    void TestMatching()
    {
        std::printf("matching\n");
        Check(CW::SameWorld(kBase, kBase) && !CW::SameWorld(kBase, kOther) && !CW::SameWorld(kBase, {}) && !CW::SameWorld({}, {}), "match: same, other, none");
        Check(CW::SameWorld({ { 100.4f, 50.4f, 200.4f } }, kBase) && !CW::SameWorld({ { 100, 50.6f, 200 } }, kBase), "match: within 0.5 m, the height counts");
        Check(CW::SameWorld({ kBase[0], kOther[0] }, kBase), "match: half of the shorter list is enough");
        Check(!CW::SameWorld({ kBase[0], kOther[0], kOther[1] }, kBase), "match: less than half is not");
    }

    void TestLog()
    {
        std::printf("game log\n");
        const std::string join = "I 00:01 [Session] finished transition from 'Lobby' to 'Client_Online' (current='Client_Online')!\n";
        const std::string left = "I 00:09 [Session] finished transition from 'Client_Online' to 'Lobby' (current='Lobby')!\n";
        const auto peer = [](const char* id) { return std::string("I 00:01 [online] Added peer 0(1) (") + id + ")\n"; };
        const auto id = [](const std::string& log) { return CW::ServerIdFromLog(log.data(), log.size()); };
        Check(id(peer("111") + join) == "111", "log: the id before the join");
        Check(id(peer("111") + join + left + peer("222") + join) == "222", "log: the newest join");
        Check(id(peer("111") + join + left + join).empty(), "log: not the id of an earlier session");
        Check(id(join).empty() && id("").empty() && id(peer("111")).empty() && id(peer("") + join).empty(), "log: none");
        const std::string hash = CW::HashServer("salt", "111");
        Check(hash.size() == 16 && hash == CW::HashServer("salt", "111") && hash != CW::HashServer("salt", "222") && hash != CW::HashServer("other", "111"),
            "hash: 16 digits, depends on the id and the salt");
    }

    void TestOnline()
    {
        std::printf("servers\n");
        Clean();
        WriteTrail(g_folder, "online", 1);
        WriteTrail(g_folder, "online", 2);                  // now there is an online.bak too
        const std::string original = ReadText(g_folder / "online.bin"), backup = ReadText(g_folder / "online.bak");
        CW::Tracker tracker;
        {
            Session s{ tracker, "online", "server-a" };
            const Result r = s.Run(kBase, 10);
            Check(r.kind == Result::Use && r.key == "online-1" && s.usedAfter == 5000, "a first server gets the profile online-1, 5 s after the altars");
        }
        Check(HasTrail(g_folder / "online-1.bin", "online-1", 2), "migration: the first profile takes over the old trail");
        Check(ReadText(g_folder / "online.bin") == original && ReadText(g_folder / "legacy" / "online.bin") == original &&
            ReadText(g_folder / "legacy" / "online.bak") == backup, "migration: the old files stay, copies are in legacy");
        {
            Session s{ tracker, "online", "server-a" };
            const Result r = s.Run({}, 1);
            Check(r.kind == Result::Use && r.key == "online-1", "a known id: its trail at once, without altars");
        }
        {
            Session s{ tracker, "online", "server-b" };
            Check(s.Run({}, 20).kind == Result::Wait, "an unknown id waits for the altars");
            const Result r = s.Run({ kBase[0], kBase[1] }, 1);
            Check(r.kind == Result::Use && r.key == "online-1", "the same altars under another id: the same trail at once");
        }
        {
            CW::Tracker restarted;
            Session s{ restarted, "online", "server-b" };
            Check(s.Run({}, 1).key == "online-1", "the second id is known too, also after a new start");
        }
        {
            Session s{ tracker, "online", "server-c" };
            const Result r = s.Run(kOther, 10);
            Check(r.key == "online-2" && tracker.List().profiles.size() == 2, "other altars: a profile of its own");
        }
        Check(!fs::exists(g_folder / "online-2.bin"), "migration: only the first profile gets the old trail");
        {
            Session s{ tracker, "online", "server-c" };
            s.Run({ kOther[0], { 1500, 50, 1600 } }, 3);
            Check(tracker.List().profiles[1].altars.size() == 3, "a new altar is added to the profile");
            s.Run(kBase, 3);
            Check(tracker.List().profiles[1].altars.size() == 3, "altars that do not fit are not");
        }
        const std::string saved = ReadText(g_folder / "worlds.json");
        Check(saved.find("server-") == std::string::npos, "worlds.json has no server id");
        for (const std::string& line : g_lines)
            Check(line.find("server-") == std::string::npos && line.find("1100") == std::string::npos, "the log has no server id and no place");
    }

    void TestProvisional()
    {
        std::printf("a server without altars\n");
        Clean();
        CW::Tracker tracker;
        { Session s{ tracker, "online", "server-a" }; s.Run(kBase, 10); }
        {
            Session s{ tracker, "online", "server-b" };
            const Result r = s.Run({}, 70);
            Check(r.key == "online-2" && s.usedAfter == 60000 && tracker.List().profiles[1].provisional, "no altars for 60 s: a provisional profile");
            const Result later = s.Run(kOther, 2);
            Check(later.kind == Result::Wait && !tracker.List().profiles[1].provisional, "its first altars fit no other profile: it stays");
        }
        {
            Session s{ tracker, "online", "server-c" };
            Check(s.Run({}, 70).key == "online-3", "another one");
        }
        {
            Session s{ tracker, "online", "server-c" };
            Check(s.Run({}, 1).key == "online-3", "found again by its id");
            const Result r = s.Run(kBase, 1);
            Check(r.kind == Result::MergeInto && r.key == "online-1" && tracker.List().profiles.size() == 2, "its altars are those of online-1: merged");
        }
        { Session s{ tracker, "online", "server-c" }; Check(s.Run({}, 1).key == "online-1", "and its id leads there from now on"); }
        {
            // two profiles with the same altars (from hand-copied files): unsure, so a third one
            CW::WorldList list = tracker.List();
            list.profiles.push_back(list.profiles[0]);
            list.profiles.back().key = "online-9";
            list.profiles.back().servers.clear();
            std::ofstream(g_folder / "worlds.json", std::ios::binary) << CW::WriteList(list);
            CW::Tracker again;
            Session s{ again, "online", "server-x" };
            const std::string key = s.Run(kBase, 10).key;
            Check(!key.empty() && key != "online-1" && key != "online-9", "two profiles fit: split instead of guessing");
        }
    }

    void TestSaveSlots()
    {
        std::printf("save slots\n");
        Clean();
        WriteTrail(g_folder, "local-0", 1);
        WriteTrail(g_folder, "local-0", 2);
        CW::Tracker tracker;
        { Session s{ tracker, "local-0", "" }; Check(s.Run({}, 1).key == "local-0", "a slot keeps its name, at once when no altars are stored"); s.Run(kBase, 2); }
        Check(tracker.List().profiles.size() == 1 && tracker.List().profiles[0].altars.size() == 3, "its altars are stored");
        {
            Session s{ tracker, "local-0", "" };
            Check(s.Run({}, 3).kind == Result::Wait && s.Run({ kBase[2] }, 1).key == "local-0", "one known altar is enough");
        }
        { Session s{ tracker, "local-0", "" }; Check(s.Run({}, 70).key == "local-0" && fs::exists(g_folder / "local-0.bin"), "no altars at all prove nothing: the trail stays"); }
        {
            Session s{ tracker, "local-0", "" };
            const Result r = s.Run(kOther, 70);
            Check(r.key == "local-0" && s.usedAfter == 60000, "a new world in the slot: after 60 s with other altars");
        }
        std::size_t old = 0;
        for (const auto& entry : fs::directory_iterator(g_folder))
        {
            const std::string name = entry.path().filename().string();
            if (name.compare(0, 12, "local-0-old-") == 0)
                old += HasTrail(entry.path(), "local-0", name.find(".bin") != std::string::npos ? 2 : 1);
        }
        Check(old == 2 && !fs::exists(g_folder / "local-0.bin") && !fs::exists(g_folder / "local-0.bak"), "the old trail and its backup are kept under another name");
        { Session s{ tracker, "local-0", "" }; Check(s.Run(kOther, 1).key == "local-0", "and the new world is known"); }
        { Session s{ tracker, "online", "server-z" }; Check(s.Run(kOther, 10).key == "online-1", "a server never gets the trail of a save slot"); }
    }

    void TestDamagedList()
    {
        std::printf("damaged list\n");
        Clean();
        WriteTrail(g_folder, "online-1", 7);
        std::ofstream(g_folder / "worlds.json", std::ios::binary) << "{ \"version\": 1, \"salt\"";
        CW::Tracker tracker;
        Session s{ tracker, "online", "server-a" };
        const Result r = s.Run(kBase, 10);
        Check(r.key == "online-2" && fs::exists(g_folder / "worlds.json.bad") && HasTrail(g_folder / "online-1.bin", "online-1", 7),
            "a damaged list is kept, new profiles do not touch the trails that are there");
        CW::WorldList list;
        Check(CW::ReadList(ReadText(g_folder / "worlds.json"), list) && list.profiles.size() == 1, "and a new list is written");
    }

    void Sink(const char* line) { g_lines.push_back(line); }

    void TestRuntimeMerge()
    {
        std::printf("merge in the runtime\n");
        Clean();
        WriteTrail(g_folder, "online-1", 11);
        WriteTrail(g_folder, "online-2", 22);
        CM::SetStorageDirectory(g_folder.wstring());
        CM::SetConfig(CM::Config{});
        CM::UpdateContext ctx;
        ctx.renderer = "cave";
        std::uint32_t t = 1000;
        const auto update = [&](int count) {
            for (int i = 0; i < count; ++i)
            {
                CM::Update(t += 500, ctx, &Sink);
                CM::WaitIdleForTest(2000);
            }
        };
        CM::NoteWorldKey("online-2", CM::KeySource::Online);
        CM::MergeIntoWorld("online-1");                     // before online-2 is even read
        update(6);
        CM::ResetSession(2000, &Sink);
        CM::Shutdown(2000);
        Check(HasTrail(g_folder / "online-1.bin", "online-1", 11) && HasTrail(g_folder / "online-1.bin", "online-1", 22), "merge: online-1 has both trails");
        Check(HasTrail(g_folder / "online-2.bin", "online-2", 22), "merge: the file of online-2 stays");
    }
}

int main(int argc, char** argv)
{
    if (argc != 2)
    {
        std::printf("usage: cave_worlds_test.exe <temp folder>\n");
        return 2;
    }
    g_folder = argv[1];
    TestList();
    TestMatching();
    TestLog();
    TestOnline();
    TestProvisional();
    TestSaveSlots();
    TestDamagedList();
    TestRuntimeMerge();
    for (const std::string& line : g_lines)
        std::printf("  %s\n", line.c_str());
    fs::remove_all(g_folder);
    std::printf("cave_worlds_test: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
