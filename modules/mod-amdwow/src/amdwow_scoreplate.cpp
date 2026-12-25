
#include "Chat.h"
#include "Creature.h"
#include "DatabaseEnv.h"
#include "Item.h"
#include "Log.h"
#include "Player.h"
#include "ScriptMgr.h"
#include "StringFormat.h"
#include "WorldSession.h"
#include <unordered_map>

namespace
{
    std::unordered_map<uint32, uint32> s_plates;   // item entry -> WP per plate

    void LoadPlates()
    {
        s_plates.clear();
        if (QueryResult r = WorldDatabase.Query("SELECT entry, wp FROM amdwow_score_plate"))
        {
            do
            {
                Field* f = r->Fetch();
                s_plates[f[0].Get<uint32>()] = f[1].Get<uint32>();
            } while (r->NextRow());
        }
        LOG_INFO("server.loading", ">> AMDWoW: loaded {} Score plates", s_plates.size());
    }
}

class amdwow_scoreplate_world : public WorldScript
{
public:
    amdwow_scoreplate_world() : WorldScript("amdwow_scoreplate_world", { WORLDHOOK_ON_STARTUP }) { }

    void OnStartup() override { LoadPlates(); }
};

class amdwow_scoreplate_player : public PlayerScript
{
public:
    amdwow_scoreplate_player() : PlayerScript("amdwow_scoreplate_player", { PLAYERHOOK_CAN_SELL_ITEM }) { }

    bool OnPlayerCanSellItem(Player* player, Item* item, Creature* /*vendor*/) override
    {
        auto it = s_plates.find(item->GetEntry());
        if (it == s_plates.end())
            return true;
        // leave the core's own refusals alone (not the owner, still being looted)
        if (player->GetGUID() != item->GetOwnerGUID() || player->GetLootGUID() == item->GetGUID())
            return true;

        uint32 count = item->GetCount();
        uint32 wp = it->second * count;
        std::string name = item->GetTemplate()->Name1;
        player->DestroyItem(item->GetBagSlot(), item->GetSlot(), true);   // the whole stack, like a normal sale of the stack
        uint32 guid = player->GetGUID().GetCounter();
        CharacterDatabase.DirectExecute("INSERT INTO amdwow_wp_point (guid, points) VALUES ({}, {}) ON DUPLICATE KEY UPDATE points = points + {}", guid, wp, wp);
        uint32 total = wp;
        if (QueryResult r = CharacterDatabase.Query("SELECT points FROM amdwow_wp_point WHERE guid = {}", guid))
            total = r->Fetch()[0].Get<uint32>();
        ChatHandler(player->GetSession()).PSendSysMessage("|cffff2020[Integral Add]|r|cffffff00You obtain |r|cffff2020{}|r|cffffff00 integrals from {}{}. You have {} WP.point.|r",
            wp, name, count > 1 ? Acore::StringFormat(" x{}", count) : std::string(), total);
        return false;   // handled: the core sends no money and no buyback (no WP farming through buyback)
    }
};

void AddAmdwowScorePlateScripts()
{
    new amdwow_scoreplate_world();
    new amdwow_scoreplate_player();
}
