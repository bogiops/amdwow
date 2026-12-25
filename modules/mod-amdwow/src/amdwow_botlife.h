#pragma once
#include "Define.h"
#include "SharedDefines.h"
#include <string>

class Player;

namespace Amdwow::BotLife
{
    enum Personality : uint8
    {
        PERS_PVP = 0,        // PvP-hungry: hostile mood more often, CB talk
        PERS_COLLECTOR = 1,  // gear talk, WTS/WTB
        PERS_HELPER = 2,     // answers whispers, peaceful more often
        PERS_CHATTY = 3,     // talks 3x as much
        PERS_SILENT = 4,     // never chats
        PERS_COUNT = 5
    };

    // Stable per character (guid hash, weights 'botlife_p0'..'botlife_p4'), or the GM override in characters.amdwow_bot_profile.
    // Thread-safe (called from map threads by amdwow_worldpvp's mood check).
    uint8 PersonalityOf(Player const* bot);
    uint8 PersonalityOfGuid(uint32 guidLow);
    char const* PersonalityName(uint8 p);

    // Event hooks. Thread-safe: they only queue; the world thread reacts a few seconds later.
    void OnBossKill(Player* killer, std::string const& bossName);   // amdwow_announce.cpp kill feed
    enum CbEvent : uint8 { CB_SOON = 0, CB_START, CB_CLAIM, CB_TAKEN, CB_END };
    void OnCityBattle(CbEvent e, TeamId team);                       // amdwow_citybattle.cpp (team = claimer/holder/winner, NEUTRAL if none)

    // For the other bot modules (amdwow_botplay.cpp), world thread only: one line of `key` from world.amdwow_bot_text.
    // %target = target, %boss = boss. Returns false when no line fits, bot life or its chat is off, or the bot is silent.
    enum SayChan : uint8 { SAY_OFFICER = 0, SAY_GUILD = 1, SAY_NEAR = 2, SAY_GENERAL = 3, SAY_PARTY = 4 };
    // %item = item (a link), %price = price text, %killer = killer name.
    bool SayKey(Player* bot, uint8 chan, std::string const& key, Player* target = nullptr, std::string const& boss = "",
                std::string const& item = "", std::string const& price = "", std::string const& killer = "");
    bool WhisperKey(Player* bot, Player* to, std::string const& key, std::string const& boss = "",
                    std::string const& item = "", std::string const& price = "");
}

void AddAmdwowBotLifeScripts();
