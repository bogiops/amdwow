#include "Chat.h"
#include "ChatCommand.h"
#include "CommandScript.h"
#include "Corpse.h"
#include "DatabaseEnv.h"
#include "GameTime.h"
#include "GridDefines.h"
#include "Map.h"
#include "Player.h"
#include "ScriptMgr.h"
#include <atomic>
#include <vector>

using namespace Acore::ChatCommands;

namespace
{
    constexpr uint32 PASS_MS = 5000;
    std::atomic<uint32> gBonesS{ 120 };

    void LoadSetting()
    {
        QueryResult r = WorldDatabase.Query("SELECT value FROM amdwow_setting WHERE name='bones_s'");
        gBonesS = r ? r->Fetch()[0].Get<uint32>() : 120;
    }

    template <class F>
    void ForEachCorpse(Map const* map, F&& f)
    {
        for (uint32 grid = 0; grid < MAX_NUMBER_OF_GRIDS * MAX_NUMBER_OF_GRIDS; ++grid)
            if (auto const* corpses = map->GetCorpsesInGrid(grid))
                for (Corpse* c : *corpses)
                    f(c);
    }
}

class amdwow_bones_map : public AllMapScript
{
public:
    amdwow_bones_map() : AllMapScript("amdwow_bones_map", { ALLMAPHOOK_ON_MAP_UPDATE }) { }

    // the core removes its own expired corpses in the same place, one call earlier (Map::UpdateExpiredCorpses)
    void OnMapUpdate(Map* map, uint32 diff) override
    {
        uint32 const lies = gBonesS;
        // once per PASS_MS without a timer per map: this update crossed a boundary of the game clock
        if (!lies || !map->HavePlayers() || GameTime::GetGameTimeMS().count() % PASS_MS >= diff)
            return;
        time_t const oldest = GameTime::GetGameTime().count() - time_t(lies);
        std::vector<Corpse*> gone;
        ForEachCorpse(map, [&](Corpse* c)
        {
            if (c->GetType() == CORPSE_BONES && c->GetGhostTime() <= oldest && !c->HasFlag(CORPSE_FIELD_DYNAMIC_FLAGS, CORPSE_DYNFLAG_LOOTABLE))
                gone.push_back(c);
        });
        for (Corpse* c : gone)
        {
            map->RemoveCorpse(c);
            delete c;
        }
    }
};

class amdwow_bones_world : public WorldScript
{
public:
    amdwow_bones_world() : WorldScript("amdwow_bones_world", { WORLDHOOK_ON_STARTUP }) { }

    void OnStartup() override { LoadSetting(); }
};

class amdwow_bones_commandscript : public CommandScript
{
public:
    amdwow_bones_commandscript() : CommandScript("amdwow_bones_commandscript") { }

    ChatCommandTable GetCommands() const override
    {
        static ChatCommandTable sub = {
            { "reload", HandleReload, SEC_GAMEMASTER, Console::Yes },
            { "",       HandleCount,  SEC_GAMEMASTER, Console::No },
        };
        static ChatCommandTable root = { { "bones", sub } };
        return root;
    }

    static bool HandleReload(ChatHandler* handler)
    {
        LoadSetting();
        handler->PSendSysMessage("bones: skeletons lie {} s (0 = the core's own time).", gBonesS.load());
        return true;
    }

    static bool HandleCount(ChatHandler* handler)
    {
        Player* me = handler->GetPlayer();
        uint32 bones[2] = {}, bodies[2] = {};   // within 100 yd, on the whole map
        ForEachCorpse(me->GetMap(), [&](Corpse* c)
        {
            uint32* count = c->GetType() == CORPSE_BONES ? bones : bodies;
            ++count[1];
            count[0] += me->GetExactDist(c) < 100.0f;
        });
        handler->PSendSysMessage("bones: {} skeletons and {} bodies within 100 yd, {} and {} on this map; a skeleton lies {} s.",
                                 bones[0], bodies[0], bones[1], bodies[1], gBonesS.load());
        return true;
    }
};

void AddAmdwowBonesScripts()
{
    new amdwow_bones_map();
    new amdwow_bones_world();
    new amdwow_bones_commandscript();
}
