// Empty stand-ins for developer tools that are not part of this release.
#include "Define.h"
#include <string>
#include <vector>

class Engine;
class Player;
class SpellInfo;
class Unit;

void AddAmdwowTestBotScripts() { }
void AddAmdwowDuelLabScripts() { }
void AddAmdwowLabCrowdScripts() { }
void AddAmdwowBotVerifyScripts() { }
void AddAmdwowWorldWatchScripts() { }
void AddAmdwowWorldWatchDamageScripts() { }

bool AmdwowIsTestBot(Player const* /*p*/) { return false; }

namespace DuelLab
{
    bool Used(uint64 /*g*/) { return false; }
    bool AuraList() { return false; }
    bool AtGo(Player* /*p1*/, Player* /*p2*/) { return true; }   // true = an ordinary duel, it may be logged
}
bool AmdwowDuelLabBusy(Player* /*p*/) { return false; }
bool AmdwowDuelLabNeutral(Player* /*p*/) { return false; }
std::vector<uint32> const* AmdwowLabRoster() { return nullptr; }   // nullptr = playerbots logs in its own bots
std::string AmdwowDuelLabBuild(Player* /*p*/) { return ""; }
void AmdwowDuelLabTrim(Player* /*bot*/, Engine* /*nonCombat*/) { }

uint32 AmdwowDuelLabPresence(Player* /*p*/) { return 0; }
void AmdwowDuelLabPresenceHeld(Player* /*p*/, uint32 /*refused*/) { }
bool AmdwowDuelLabBuffsKit(Player* /*p*/) { return false; }
void AmdwowDuelLabBuffHeld(Player* /*p*/, uint32 /*refused*/) { }
bool AmdwowDuelLabForcedSpells(Player* /*p*/) { return false; }
uint32 AmdwowLabHealPct(Player* /*p*/, SpellInfo const* /*si*/) { return 0; }
void AmdwowLabHealNote(Player* /*p*/, SpellInfo const* /*si*/, uint32 /*stock*/, uint32 /*scaled*/, bool /*tick*/) { }
uint32 AmdwowLabAbsorbPct(Player* /*p*/) { return 0; }
float AmdwowLabDodgeAgi(Player const* /*p*/) { return 0.f; }
bool AmdwowLabParryLin(Player const* /*p*/) { return false; }
int32 AmdwowLabKap(Player* /*p*/) { return -1; }
bool AmdwowLabWeaponP1(Player* /*p*/) { return false; }
bool AmdwowLabWeaponP1Peek(Player* /*p*/) { return false; }
void AmdwowLabWeaponLine(Player* /*p*/, Unit* /*attacker*/, Unit* /*victim*/, SpellInfo const* /*si*/, int64 /*in*/) { }

bool AmdwowInLabCrowd(Player const* /*p*/) { return false; }
void AmdwowLabCrowdNote(Player* /*p*/, std::string const& /*text*/) { }

// bot run logging
bool AmdwowBotVerifyActive() { return false; }
void AmdwowBotVerifyMark(std::string const& /*line*/) { }
void AmdwowBotVerifyDmgSrc(Unit* /*attacker*/, Unit* /*victim*/, char const* /*src*/) { }
