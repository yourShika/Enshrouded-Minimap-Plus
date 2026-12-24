#include "pch.h"
#include "cave_worlds.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string_view>

#include <windows.h>
#include <bcrypt.h>

#pragma comment(lib, "bcrypt.lib")

namespace MinimapCaveWorlds
{
    namespace
    {
        namespace fs = std::filesystem;
        namespace CM = MinimapCaveMap;

        constexpr char kLegacyKey[] = "online";

        std::string Hex(const std::uint8_t* bytes, std::size_t count)
        {
            std::string out;
            char text[3];
            for (std::size_t i = 0; i < count; ++i)
            {
                std::snprintf(text, sizeof(text), "%02x", bytes[i]);
                out += text;
            }
            return out;
        }

        bool IsHex(const std::string& text, std::size_t length)
        {
            return text.size() == length && std::all_of(text.begin(), text.end(), [](unsigned char c) { return std::isxdigit(c) != 0; });
        }

        bool SafeKey(const std::string& key)                // becomes a file name
        {
            return !key.empty() && key.size() <= 32 && std::all_of(key.begin(), key.end(), [](char c) {
                return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_';
            });
        }

        std::string NewSalt()
        {
            std::uint8_t bytes[16] = {};
            BCryptGenRandom(nullptr, bytes, sizeof(bytes), BCRYPT_USE_SYSTEM_PREFERRED_RNG);
            return Hex(bytes, sizeof(bytes));
        }

        fs::path TrailFile(const fs::path& folder, const std::string& key, const char* extension) { return folder / (key + extension); }

        // The few forms worlds.json has: objects, arrays, strings without escapes, numbers, true and false.
        class Reader
        {
        public:
            explicit Reader(const std::string& text) : m_p(text.c_str()), m_end(m_p + text.size()) {}

            bool Is(char c)
            {
                Space();
                if (m_p == m_end || *m_p != c)
                    return false;
                ++m_p;
                return true;
            }
            bool String(std::string& out)
            {
                if (!Is('"'))
                    return false;
                const char* const from = m_p;
                while (m_p != m_end && *m_p != '"' && *m_p != '\\')
                    ++m_p;
                if (m_p == m_end || *m_p != '"')
                    return false;
                out.assign(from, m_p++);
                return true;
            }
            bool Number(float& out)
            {
                Space();
                char* end = nullptr;                        // the text ends with a zero
                out = std::strtof(m_p, &end);
                const bool ok = end != m_p && std::isfinite(out);
                m_p = end;
                return ok;
            }
            bool Bool(bool& out)
            {
                Space();
                const std::string_view rest(m_p, static_cast<std::size_t>(m_end - m_p));
                out = rest.substr(0, 4) == "true";
                if (!out && rest.substr(0, 5) != "false")
                    return false;
                m_p += out ? 4 : 5;
                return true;
            }
            // { "key": value, ... } or [ value, ... ]; f reads one value.
            template <class F> bool Object(F&& f)
            {
                if (!Is('{'))
                    return false;
                if (Is('}'))
                    return true;
                do
                {
                    std::string key;
                    if (!String(key) || !Is(':') || !f(key))
                        return false;
                } while (Is(','));
                return Is('}');
            }
            template <class F> bool Array(F&& f)
            {
                if (!Is('['))
                    return false;
                if (Is(']'))
                    return true;
                do
                {
                    if (!f())
                        return false;
                } while (Is(','));
                return Is(']');
            }
            bool AtEnd()
            {
                Space();
                return m_p == m_end;
            }

        private:
            void Space()
            {
                while (m_p != m_end && std::isspace(static_cast<unsigned char>(*m_p)) != 0)
                    ++m_p;
            }

            const char* m_p;
            const char* m_end;
        };

        bool AddServer(Profile& profile, const std::string& hash)
        {
            if (hash.empty() || std::find(profile.servers.begin(), profile.servers.end(), hash) != profile.servers.end())
                return false;
            if (profile.servers.size() >= kMaxServers)
                profile.servers.erase(profile.servers.begin());
            profile.servers.push_back(hash);
            return true;
        }

        bool Same(const Altar& a, const Altar& b)
        {
            return std::fabs(a.x - b.x) <= kSameAltar && std::fabs(a.y - b.y) <= kSameAltar && std::fabs(a.z - b.z) <= kSameAltar;
        }

        // Altars that are gone stay in the list: whether the game always lists all of them is not known
        // yet, and SameWorld counts against the shorter list.
        bool AddAltars(Profile& profile, const std::vector<Altar>& altars)
        {
            bool added = false;
            for (const Altar& altar : altars)
            {
                if (std::any_of(profile.altars.begin(), profile.altars.end(), [&](const Altar& known) { return Same(known, altar); }))
                    continue;
                if (profile.altars.size() >= kMaxAltars)
                    profile.altars.erase(profile.altars.begin());
                profile.altars.push_back(altar);
                added = true;
            }
            return added;
        }
    }

    Profile* WorldList::Find(const std::string& key)
    {
        for (Profile& profile : profiles)
            if (profile.key == key)
                return &profile;
        return nullptr;
    }

    std::string WriteList(const WorldList& list)
    {
        std::string out = "{\n  \"version\": 1,\n  \"salt\": \"" + list.salt + "\",\n  \"legacy_adopted\": " + (list.legacyAdopted ? "true" : "false") +
            ",\n  \"profiles\": [";
        for (std::size_t i = 0; i < list.profiles.size(); ++i)
        {
            const Profile& p = list.profiles[i];
            out += std::string(i != 0 ? "," : "") + "\n    { \"key\": \"" + p.key + "\", \"provisional\": " + (p.provisional ? "true" : "false") + ",\n      \"servers\": [";
            for (std::size_t k = 0; k < p.servers.size(); ++k)
                out += std::string(k != 0 ? ", " : "") + "\"" + p.servers[k] + "\"";
            out += "],\n      \"altars\": [";
            for (std::size_t k = 0; k < p.altars.size(); ++k)
            {
                char text[96];
                std::snprintf(text, sizeof(text), "%s[%.2f, %.2f, %.2f]", k != 0 ? ", " : "", p.altars[k].x, p.altars[k].y, p.altars[k].z);
                out += text;
            }
            out += "] }";
        }
        return out + "\n  ]\n}\n";
    }

    bool ReadList(const std::string& text, WorldList& list)
    {
        WorldList read;
        float version = 0.0f;
        Reader in(text);
        const auto profile = [&]() {
            Profile p;
            const bool ok = in.Object([&](const std::string& key) {
                if (key == "key")
                    return in.String(p.key);
                if (key == "provisional")
                    return in.Bool(p.provisional);
                if (key == "servers")
                    return in.Array([&]() {
                        std::string hash;
                        return in.String(hash) && IsHex(hash, 16) && AddServer(p, hash);
                    });
                return key == "altars" && in.Array([&]() {
                    Altar a;
                    p.altars.push_back(a);
                    Altar& out = p.altars.back();
                    return p.altars.size() <= kMaxAltars && in.Is('[') && in.Number(out.x) && in.Is(',') && in.Number(out.y) && in.Is(',') &&
                        in.Number(out.z) && in.Is(']');
                });
            });
            if (!ok || !SafeKey(p.key) || read.Find(p.key) != nullptr || read.profiles.size() >= kMaxProfiles)
                return false;
            read.profiles.push_back(std::move(p));
            return true;
        };
        const bool ok = in.Object([&](const std::string& key) {
            if (key == "version")
                return in.Number(version);
            if (key == "salt")
                return in.String(read.salt);
            if (key == "legacy_adopted")
                return in.Bool(read.legacyAdopted);
            return key == "profiles" && in.Array(profile);
        });
        if (!ok || !in.AtEnd() || version != 1.0f || !IsHex(read.salt, 32))
            return false;
        list = std::move(read);
        return true;
    }

    std::size_t CountMatches(const std::vector<Altar>& a, const std::vector<Altar>& b)
    {
        return static_cast<std::size_t>(std::count_if(a.begin(), a.end(), [&](const Altar& one) {
            return std::any_of(b.begin(), b.end(), [&](const Altar& other) { return Same(one, other); });
        }));
    }

    bool SameWorld(const std::vector<Altar>& a, const std::vector<Altar>& b)
    {
        const std::size_t matches = CountMatches(a, b);
        return matches != 0 && matches * 2 >= (std::min)(a.size(), b.size());
    }

    std::string ServerIdFromLog(const char* text, std::size_t size)
    {
        static constexpr std::string_view kJoin = "[Session] finished transition from 'Lobby' to 'Client_Online'";
        static constexpr std::string_view kLeft = "[Session] finished transition from 'Client_Online' to 'Lobby'";
        static constexpr std::string_view kPeer = "[online] Added peer 0(1) (";
        const std::string_view log(text, size);
        const std::size_t join = log.rfind(kJoin);
        const std::size_t peer = join == std::string_view::npos ? join : log.rfind(kPeer, join);
        if (peer == std::string_view::npos)
            return {};
        const std::size_t left = log.rfind(kLeft, join);
        const std::size_t from = peer + kPeer.size(), to = log.find(')', from);
        if ((left != std::string_view::npos && left > peer) || to == std::string_view::npos || to == from || to - from > 64)
            return {};                                      // the line belongs to an earlier session, or is cut
        return std::string(log.substr(from, to - from));
    }

    std::string HashServer(const std::string& salt, const std::string& id)
    {
        std::string text = salt + ":" + id;
        std::uint8_t hash[32] = {};
        if (id.empty() || BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0, reinterpret_cast<PUCHAR>(&text[0]), static_cast<ULONG>(text.size()),
                hash, sizeof(hash)) != 0)
            return {};
        return Hex(hash, 8);
    }

    // ================================================================== the session

    void Tracker::EndSession()
    {
        m_key.clear();
        m_server.clear();
        m_waiting = m_sawAltars = false;
    }

    Tracker::Result Tracker::Service(const std::wstring& folder, const std::string& key, const std::string& server,
        const std::vector<Altar>& altars, std::uint32_t now)
    {
        std::string line;
        if (!Load(folder, line))
            return { Result::Wait, {}, line };
        if (m_server.empty())
            m_server = HashServer(m_list.salt, server);
        if (!m_waiting || (!m_sawAltars && !altars.empty()))
            m_waitTick = now;
        m_waiting = true;
        m_sawAltars = m_sawAltars || !altars.empty();
        Result result = !m_key.empty() ? Later(altars) : key == kLegacyKey ? Online(altars, now) : Local(key, altars, now);
        if (!line.empty())
            result.line = result.line.empty() ? line : line + "\n" + result.line;
        return result;
    }

    Tracker::Result Tracker::Online(const std::vector<Altar>& altars, std::uint32_t now)
    {
        for (Profile& profile : m_list.profiles)
            if (!m_server.empty() && std::find(profile.servers.begin(), profile.servers.end(), m_server) != profile.servers.end())
                return Use(profile, "known server");
        if (Profile* const same = Matching(altars, nullptr))
        {
            AddServer(*same, m_server);
            AddAltars(*same, altars);
            return Use(*same, "same altars");
        }
        if (!Waited(now, altars.empty() ? kWaitMs : kSettleMs))
            return {};
        Profile* const profile = NewProfile();
        if (profile == nullptr)
            return {};
        profile->provisional = altars.empty();
        AddServer(*profile, m_server);
        AddAltars(*profile, altars);
        return Use(*profile, altars.empty() ? "new, no altars yet" : "new, other altars");
    }

    Tracker::Result Tracker::Local(const std::string& key, const std::vector<Altar>& altars, std::uint32_t now)
    {
        Profile* profile = m_list.Find(key);
        if (profile == nullptr && SafeKey(key) && m_list.profiles.size() < kMaxProfiles)
        {
            m_list.profiles.push_back({});
            profile = &m_list.profiles.back();
            profile->key = key;
        }
        if (profile == nullptr)
            return { Result::Use, key, {} };
        const char* reason = "save slot";
        std::string put;
        if (profile->altars.size() >= 2 && CountMatches(altars, profile->altars) == 0)
        {
            // Another world in the slot? Without altars nothing can be said; with other ones wait and see.
            if (!Waited(now, kWaitMs))
                return {};
            if (!altars.empty())
            {
                if (!PutAside(key, put))
                    return {};
                profile->altars.clear();
                reason = "save slot with a new world";
            }
        }
        AddAltars(*profile, altars);
        Result result = Use(*profile, reason);
        if (!put.empty())
            result.line += " | old trail kept as " + put;
        return result;
    }

    Tracker::Result Tracker::Later(const std::vector<Altar>& altars)
    {
        Profile* const profile = m_list.Find(m_key);
        if (profile == nullptr || altars.empty())
            return {};
        Result result;
        if (profile->provisional)
        {
            if (Profile* const same = Matching(altars, profile))
            {
                for (const std::string& hash : profile->servers)
                    AddServer(*same, hash);
                AddAltars(*same, altars);
                result = { Result::MergeInto, same->key, "[Minimap] cave worlds | " + m_key + " is " + same->key + " (same altars), trails merged" };
                m_key = same->key;
                m_list.profiles.erase(m_list.profiles.begin() + (profile - m_list.profiles.data()));
                Save(result.line);
                return result;
            }
            profile->provisional = false;
            AddAltars(*profile, altars);
            Save(result.line);
        }
        else if ((profile->altars.size() < 2 || CountMatches(altars, profile->altars) != 0) && AddAltars(*profile, altars))
            Save(result.line);
        return result;
    }

    Tracker::Result Tracker::Use(Profile& profile, const char* reason)
    {
        m_key = profile.key;
        Result result{ Result::Use, m_key, "[Minimap] cave worlds | profile=" + m_key + " | reason=" + reason + " | altars=" +
            std::to_string(profile.altars.size()) };
        if (!m_list.legacyAdopted && m_key.compare(0, sizeof(kLegacyKey) - 1, kLegacyKey) == 0 && AdoptLegacy(m_key))
            result.line += " | took over the trail of the older version";
        Save(result.line);
        return result;
    }

    Profile* Tracker::Matching(const std::vector<Altar>& altars, const Profile* except)
    {
        Profile* found = nullptr;
        for (Profile& profile : m_list.profiles)
        {
            // save slots are worlds of their own
            if (&profile == except || profile.key.compare(0, sizeof(kLegacyKey) - 1, kLegacyKey) != 0 || !SameWorld(altars, profile.altars))
                continue;
            if (found != nullptr)
                return nullptr;                             // two of them: unsure, split
            found = &profile;
        }
        return found;
    }

    Profile* Tracker::NewProfile()
    {
        if (m_list.profiles.size() >= kMaxProfiles)
            return nullptr;
        std::error_code error;
        for (std::size_t n = 1;; ++n)
        {
            const std::string key = std::string(kLegacyKey) + "-" + std::to_string(n);
            if (m_list.Find(key) != nullptr || fs::exists(TrailFile(m_folder, key, ".bin"), error))
                continue;
            m_list.profiles.push_back({});
            m_list.profiles.back().key = key;
            return &m_list.profiles.back();
        }
    }

    // The trail "online" goes into the first online profile once. The originals stay where they are, a
    // copy of them goes to legacy\ first. Returns true when there was one.
    bool Tracker::AdoptLegacy(const std::string& key)
    {
        const fs::path folder(m_folder), legacy = folder / "legacy";
        std::error_code error;
        if (!fs::exists(TrailFile(folder, kLegacyKey, ".bin"), error))
        {
            m_list.legacyAdopted = !error;
            return false;
        }
        fs::create_directories(legacy, error);
        for (const char* extension : { ".bin", ".bak" })
            if (!fs::exists(TrailFile(legacy, kLegacyKey, extension), error) && fs::exists(TrailFile(folder, kLegacyKey, extension), error) &&
                !fs::copy_file(TrailFile(folder, kLegacyKey, extension), TrailFile(legacy, kLegacyKey, extension), error))
                return false;
        CM::LoadOutcome old, own;
        CM::LoadWorld(legacy.wstring(), kLegacyKey, old);
        CM::LoadWorld(m_folder, key, own);
        const bool readable = old.kind == CM::LoadOutcome::Kind::Loaded || old.usedBak;
        if (!readable || (own.kind != CM::LoadOutcome::Kind::Loaded && own.kind != CM::LoadOutcome::Kind::Missing))
            return false;
        own.store.Merge(old.store);
        std::vector<std::uint8_t> bytes;
        std::string reason;
        CM::Serialize(own.store, key, bytes);
        m_list.legacyAdopted = CM::SaveWorld(m_folder, key, bytes, reason);
        return m_list.legacyAdopted;
    }

    // Renames the trail of a save slot whose world is gone; nothing is deleted.
    bool Tracker::PutAside(const std::string& key, std::string& name) const
    {
        SYSTEMTIME now{};
        GetLocalTime(&now);
        char date[16];
        std::snprintf(date, sizeof(date), "%04u%02u%02u", now.wYear, now.wMonth, now.wDay);
        const fs::path folder(m_folder);
        std::error_code error;
        if (!fs::exists(TrailFile(folder, key, ".bin"), error))
            return !error;
        name = key + "-old-" + date;
        for (int n = 2; fs::exists(TrailFile(folder, name, ".bin"), error) || fs::exists(TrailFile(folder, name, ".bak"), error); ++n)
            name = key + "-old-" + date + "-" + std::to_string(n);
        fs::rename(TrailFile(folder, key, ".bin"), TrailFile(folder, name, ".bin"), error);
        if (error)
            return false;
        fs::rename(TrailFile(folder, key, ".bak"), TrailFile(folder, name, ".bak"), error);   // may be missing
        return true;
    }

    bool Tracker::Load(const std::wstring& folder, std::string& line)
    {
        if (m_loaded && folder == m_folder)
            return true;
        m_folder = folder;
        m_list = WorldList{};
        const fs::path path = fs::path(folder) / "worlds.json";
        std::error_code error;
        if (fs::exists(path, error))
        {
            std::string text;
            {
                std::ifstream in(path, std::ios::binary);
                text.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
                if (!in.good() && !in.eof())
                    return false;                           // tried again at the next poll
            }
            if (!ReadList(text, m_list))
            {
                fs::rename(path, fs::path(folder) / "worlds.json.bad", error);
                if (error)
                    return false;
                line = "[Minimap] cave worlds | worlds.json was damaged and is kept as worlds.json.bad, new profiles start";
                m_list = WorldList{};
                m_list.legacyAdopted = fs::exists(fs::path(folder) / "legacy", error);
            }
        }
        else if (error)
            return false;
        if (m_list.salt.empty())
            m_list.salt = NewSalt();
        m_loaded = true;
        return true;
    }

    void Tracker::Save(std::string& line)
    {
        const fs::path path = fs::path(m_folder) / "worlds.json", tmp = fs::path(m_folder) / "worlds.json.tmp";
        const std::string text = WriteList(m_list);
        std::error_code error;
        fs::create_directories(m_folder, error);
        bool ok = false;
        {
            std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
            out << text;
            out.close();
            ok = !out.fail();
        }
        ok = ok && MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
        if (!ok && !m_saveFailed)
            line += std::string(line.empty() ? "[Minimap] cave worlds" : "") + " | worlds.json could not be written";
        m_saveFailed = !ok;
    }
}
