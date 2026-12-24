#pragma once

// World profiles of the cave map (setting cave_world_profiles, off by default; docs/cave-map.md 2.8).
// Without them every server shares the trail "online" and a new world in an old save slot inherits
// the trail of the old one. With them the trail follows the world: a server is known again by its id
// from the game log or, because that id changes, by the player's flame altars (live_altars).
//
// worlds.json in the cave_trails folder keeps per profile the altar positions and salted hashes of
// the server ids, never an id, an address or a name; the log has none of them either.
// When unsure the profiles are split: two files can be merged later, a wrong mix cannot be undone.
// Update thread only; the file work is small and rare (a new profile, a new altar).

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "cave_map.h"

namespace MinimapCaveWorlds
{
    constexpr std::size_t kMaxServers = 32, kMaxAltars = 64, kMaxProfiles = 200;
    constexpr float kSameAltar = 0.5f;                      // m, in x, y and z
    constexpr std::uint32_t kWaitMs = 60000;                // for altars, or for altars that match
    constexpr std::uint32_t kSettleMs = 5000;               // the altar list may still be filling

    struct Altar { float x = 0.0f, y = 0.0f, z = 0.0f; };

    struct Profile
    {
        std::string key;                                    // "online-1", or a save slot "local-0"
        std::vector<std::string> servers;                   // salted hashes, the newest last
        std::vector<Altar> altars;
        bool provisional = false;                           // made without altars: merged when they match another profile
    };

    struct WorldList
    {
        std::string salt;                                   // 32 hex digits, made with the list
        bool legacyAdopted = false;                         // the trail "online" of older versions has its profile
        std::vector<Profile> profiles;

        Profile* Find(const std::string& key);
    };
    std::string WriteList(const WorldList& list);           // worlds.json
    bool ReadList(const std::string& text, WorldList& list);

    std::size_t CountMatches(const std::vector<Altar>& a, const std::vector<Altar>& b);
    // At least one altar at the same place, and at least half of the shorter list.
    bool SameWorld(const std::vector<Altar>& a, const std::vector<Altar>& b);

    // The id of the server in the newest join of the game log ("[online] Added peer 0(1) (<id>)"), "" without.
    std::string ServerIdFromLog(const char* text, std::size_t size);
    std::string HashServer(const std::string& salt, const std::string& id);   // 16 hex digits of a SHA-256

    // One session: which trail belongs to the world.
    class Tracker
    {
    public:
        struct Result
        {
            enum Kind : std::uint8_t { Wait, Use, MergeInto } kind = Wait;
            std::string key;                                // Use: this trail. MergeInto: the current trail goes into this one
            std::string line;                               // for the log, may be empty
        };

        // Every poll of the game log while the session is online. key: the automatic one (local-<n> or
        // online), server: the id from the log or "", altars: the player's altars now (empty: none seen).
        // folder: cave_trails. now: GetTickCount.
        Result Service(const std::wstring& folder, const std::string& key, const std::string& server, const std::vector<Altar>& altars,
            std::uint32_t now);
        void EndSession();
        bool Chosen() const { return !m_key.empty(); }
        const WorldList& List() const { return m_list; }

    private:
        Result Online(const std::vector<Altar>& altars, std::uint32_t now);
        Result Local(const std::string& key, const std::vector<Altar>& altars, std::uint32_t now);
        Result Later(const std::vector<Altar>& altars);     // the trail is chosen: new altars, a provisional profile
        Result Use(Profile& profile, const char* reason);
        Profile* Matching(const std::vector<Altar>& altars, const Profile* except);
        Profile* NewProfile();                              // nullptr when the list is full
        bool AdoptLegacy(const std::string& key);
        bool PutAside(const std::string& key, std::string& name) const;
        bool Load(const std::wstring& folder, std::string& line);
        void Save(std::string& line);
        bool Waited(std::uint32_t now, std::uint32_t ms) const { return static_cast<std::int32_t>(now - m_waitTick) >= static_cast<std::int32_t>(ms); }

        std::wstring m_folder;
        WorldList m_list;
        bool m_loaded = false, m_saveFailed = false;
        std::string m_key;                                  // the chosen trail of this session
        std::string m_server;                               // the hash of this session's server
        bool m_waiting = false, m_sawAltars = false;
        std::uint32_t m_waitTick = 0;                       // the first Service, again when the first altars were seen
    };
}
