#pragma once

// Debug trace of the cave view (setting cave_trace, docs/cave-map.md 5.3): what the view decided, one
// line per position sample (10 per second), to replay a wrong switch offline. The file holds no
// name, id or real place: every position is relative to the first sample. At most kMaxMs per
// session. Update thread only.

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>

#include "cave_map.h"

namespace MinimapCaveMap
{
    class ViewTrace
    {
    public:
        static constexpr std::uint32_t kMaxMs = 20u * 60u * 1000u;
        static constexpr int kMaxFiles = 99, kFlushLines = 50;

        // Opens cave_trace-<n>.csv in folder with the first sample; returns a log line then and when the
        // trace ends by itself, else nullptr.
        const char* Add(const std::filesystem::path& folder, const Sample& s, const PlanEvidence& plan, bool cave)
        {
            if (m_ended)
                return nullptr;
            if (!m_file.is_open())
            {
                if (!Open(folder))
                {
                    m_ended = true;
                    return "[Minimap] cave trace off | reason=no file in the data folder";
                }
                m_first = s;
            }
            const std::uint32_t t = s.tick - m_first.tick;
            if (t > kMaxMs)
            {
                m_file.close();
                m_ended = true;
                return "[Minimap] cave trace ended | reason=20 minutes";
            }
            char line[160];
            std::snprintf(line, sizeof(line), "%u,%.2f,%.2f,%.2f,%.2f,%.2f,%d,%u,%d%d%d,%d\n", t, s.x - m_first.x, s.y - m_first.y, s.z - m_first.z,
                s.depth, s.y - s.ground, static_cast<int>(s.state), static_cast<unsigned>(s.flags), plan.known, plan.mapped, plan.nearRock, cave);
            m_file << line;
            if (++m_lines % kFlushLines == 0)
                m_file.flush();
            return m_lines == 1 ? m_started : nullptr;
        }

        // Session end or cave_trace off: the next sample starts a new file.
        void Stop()
        {
            m_file.close();
            m_lines = 0;
            m_ended = false;
        }

    private:
        bool Open(const std::filesystem::path& folder)
        {
            std::error_code error;
            for (int n = 1; n <= kMaxFiles; ++n)
            {
                const std::filesystem::path path = folder / ("cave_trace-" + std::to_string(n) + ".csv");
                if (std::filesystem::exists(path, error))
                    continue;
                m_file.open(path, std::ios::binary);
                if (!m_file)
                    return false;
                std::snprintf(m_started, sizeof(m_started), "[Minimap] cave trace started | file=cave_trace-%d.csv | at most 20 minutes", n);
                m_file << "t_ms,dx,dy,dz,depth,above_ground,state,flags,plan_known_mapped_rock,cave_view\n";
                return true;
            }
            return false;
        }

        std::ofstream m_file;
        Sample m_first;
        std::uint32_t m_lines = 0;
        bool m_ended = false;
        char m_started[96] = {};
    };
}
