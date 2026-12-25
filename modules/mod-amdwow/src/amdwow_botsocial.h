#pragma once
#include <string>

class Player;

namespace Amdwow::BotSocial
{
    // Whisper hook (amdwow_botlife.cpp, any thread): a real player asks a bot about its WTS offer ("how much", "price", "buy", "cod").
    // Returns true when queued (the bot answers a moment later); the whisper is then not passed on.
    bool OnTradeWhisper(Player* bot, Player* from, std::string const& msg);
    // Bot raid kill (amdwow_botplay.cpp, world thread): a raid member may brag with what it looted there.
    void OnBotRaidKill(Player* leader, std::string const& bossName);
}

void AddAmdwowBotSocialScripts();
