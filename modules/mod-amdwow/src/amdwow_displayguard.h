// Creature displays the 3.3.5 client cannot draw: a CreatureDisplayInfoExtra row with an empty
// BakeName crashes Wow.exe (ACCESS_VIOLATION 0x0082C7C9 reading 0x10) as soon as it renders the look, e.g. in the target portrait.
// Stock 3.3.5 has four: 15331 Male Ghost, 15332 Female Ghost, 15444 Ironforge Brigade Mortarman, 17116.
// The core does not load BakeName (CreatureDisplayInfoExtrafmt skips it), so the list is read once from the server's own
// dbc/CreatureDisplayInfoExtra.dbc and dbc/CreatureDisplayInfo.dbc. The four known IDs stay listed explicitly too, in case the
// files cannot be read. Used by every random-look pool (VIP Gem "Change Display", VIP bot morphs).
#pragma once
#include "Log.h"
#include "World.h"
#include <cstdint>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <unordered_set>
#include <vector>

namespace Amdwow
{
    namespace DisplayGuardDetail
    {
        // rows of a WDBC file as raw bytes (nullptr data on any error)
        struct Dbc { uint32_t rows = 0, fields = 0, rowSize = 0; std::vector<char> data; char const* recs = nullptr; char const* strings = nullptr; uint32_t stringSize = 0; };

        inline bool Load(std::string const& path, Dbc& d)
        {
            std::ifstream f(path, std::ios::binary);
            if (!f)
                return false;
            d.data.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
            if (d.data.size() < 20 || std::memcmp(d.data.data(), "WDBC", 4) != 0)
                return false;
            uint32_t h[4];
            std::memcpy(h, d.data.data() + 4, sizeof(h));
            d.rows = h[0]; d.fields = h[1]; d.rowSize = h[2]; d.stringSize = h[3];
            if (d.data.size() < 20ull + uint64_t(d.rows) * d.rowSize + d.stringSize)
                return false;
            d.recs = d.data.data() + 20;
            d.strings = d.recs + uint64_t(d.rows) * d.rowSize;
            return true;
        }

        inline uint32_t Field(Dbc const& d, uint32_t row, uint32_t field)
        {
            uint32_t v;
            std::memcpy(&v, d.recs + uint64_t(row) * d.rowSize + field * 4, 4);
            return v;
        }

        inline std::unordered_set<uint32_t> Build()
        {
            std::unordered_set<uint32_t> bad = { 15331, 15332, 15444, 17116 };   // known crashers (found by scanning the client DBC)
            std::string dir = sWorld->GetDataPath() + "dbc/";
            Dbc extra, info;
            if (!Load(dir + "CreatureDisplayInfoExtra.dbc", extra) || extra.fields < 21 || !Load(dir + "CreatureDisplayInfo.dbc", info) || info.fields < 4)
            {
                LOG_ERROR("module", "AMDWoW display guard: could not read {}CreatureDisplayInfo(Extra).dbc, only the {} known crash displays are blocked", dir, bad.size());
                return bad;
            }
            std::unordered_set<uint32_t> emptyBake;
            for (uint32_t r = 0; r < extra.rows; ++r)
            {
                uint32_t off = Field(extra, r, 20);   // BakeName
                if (off >= extra.stringSize || extra.strings[off] == '\0')
                    emptyBake.insert(Field(extra, r, 0));
            }
            size_t known = bad.size();
            for (uint32_t r = 0; r < info.rows; ++r)
                if (uint32_t ext = Field(info, r, 3); ext && emptyBake.count(ext))
                    bad.insert(Field(info, r, 0));
            LOG_INFO("module", "AMDWoW display guard: {} extras with an empty BakeName, {} creature displays blocked from random looks ({} found in the DBC beyond the {} known)",
                emptyBake.size(), bad.size(), bad.size() - known, known);
            return bad;
        }
    }

    // true when the client can draw this creature display; thread-safe (built once, on first use)
    inline bool IsSafeCreatureDisplay(uint32_t displayId)
    {
        static std::unordered_set<uint32_t> const bad = DisplayGuardDetail::Build();
        return !bad.count(displayId);
    }
}
