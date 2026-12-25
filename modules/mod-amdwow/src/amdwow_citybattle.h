#ifndef AMDWOW_CITYBATTLE_H
#define AMDWOW_CITYBATTLE_H

#include "SharedDefines.h"

class Player;

namespace Amdwow::CityBattle
{
    // the bot walking to / opening the City Battle flag right now: botpvp and the hit-retarget hook leave it alone
    bool IsClaimer(Player const* player);
    // the flag's place; false while no battle runs
    bool Flag(float& x, float& y, float& z);
    // where the teleporter puts a side down
    void Landing(TeamId team, float& x, float& y, float* z = nullptr);
    // the last winners' loot bonus (Loot +5 % until the next battle ends; losers: Loot -0 % = nothing); used by amdwow_lootbonus.cpp
    float LootFactor();                       // the size of the bonus
    float LootFactor(Player const* player);   // 1 unless the player's side won
}

#endif
