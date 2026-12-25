
#include "Battleground.h"
#include "Chat.h"
#include "Creature.h"
#include "Group.h"
#include "Player.h"
#include "ScriptMgr.h"
#include "StringFormat.h"
#include "amdwow_worldtext.h"
#include "amdwow_botlife.h"

namespace
{
    void KillFeed(Player* killer, Creature* killed)
    {
        if (!killer || !killed || killed->GetEntry() < 900000 || killed->GetCreatureTemplate()->rank < 1)
            return;
        uint32 n = 1, away = 0;
        if (Group* g = killer->GetGroup())
        {
            n = g->GetMembersCount();          // offline members count too
            uint32 nearOne = 0;
            for (GroupReference* ref = g->GetFirstMember(); ref; ref = ref->next())   // online members only
                if (Player* m = ref->GetSource())
                    if (m->IsInMap(killed) && m->IsWithinDistInMap(killed, 100.0f))
                        ++nearOne;
            away = n - std::min(n, std::max<uint32>(nearOne, 1));
        }
        Amdwow::WorldText(Acore::StringFormat("|cffff780a[ {}]team (with amount<{}>,and<{}>did not join fight) killed [{} ]|r",
            killer->GetName(), n, away, killed->GetName()));
        Amdwow::BotLife::OnBossKill(killer, killed->GetName());   // bots say gz (amdwow_botlife.cpp)
    }
}

class amdwow_announce_player : public PlayerScript
{
public:
    amdwow_announce_player() : PlayerScript("amdwow_announce_player", {
        PLAYERHOOK_ON_CREATURE_KILL, PLAYERHOOK_ON_CREATURE_KILLED_BY_PET, PLAYERHOOK_ON_ADD_TO_BATTLEGROUND }) { }

    void OnPlayerCreatureKill(Player* killer, Creature* killed) override { KillFeed(killer, killed); }
    void OnPlayerCreatureKilledByPet(Player* owner, Creature* killed) override { KillFeed(owner, killed); }

    void OnPlayerAddToBattleground(Player* player, Battleground* bg) override
    {
        if (!player || !bg)
            return;
        std::string line;
        if (bg->isArena())
            line = Acore::StringFormat("ArenaHegemony?[{}] Join The [Arena {}v{} ]Arena", player->GetName(), uint32(bg->GetArenaType()), uint32(bg->GetArenaType()));
        else
            line = Acore::StringFormat("BattleHegemony?[{}] Join The [{} Battleground ]Battle", player->GetName(), bg->GetName());   // filmed "[Warsong Gulch Battleground ]"
        Amdwow::WorldText(line);
    }
};

void AddAmdwowAnnounceScripts()
{
    new amdwow_announce_player();
}
