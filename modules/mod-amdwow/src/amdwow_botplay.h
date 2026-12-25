#pragma once
#include <string>

class Player;

// AMDWoW bot life (amdwow_botplay.cpp): bot raids on the custom bosses, bot duels at the hubs, City Battle tactics switch.
namespace Amdwow::BotPlay
{
    // Whisper hook (amdwow_botlife.cpp, any thread): a real player whispers a bot raid leader that is recruiting ("inv", "me", "+").
    // Returns true when the request is queued (the leader answers and invites a moment later); the whisper is then not passed on.
    bool OfferJoin(Player* leader, Player* from, std::string const& msg);
    // City Battle bot tactics on/off ('botcb_tactics', amdwow_citybattle.cpp). World thread.
    bool CbTactics();
    bool InHubDuel(Player const* p);
}

// mod-playerbots patch (PossibleTargetsValue.cpp): a bot in a bot raid may pick custom creatures (entry >= 900000). Thread-safe.
bool AmdwowInBotRaid(Player const* bot);

void AddAmdwowBotPlayScripts();
