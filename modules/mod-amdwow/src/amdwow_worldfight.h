#ifndef AMDWOW_WORLDFIGHT_H
#define AMDWOW_WORLDFIGHT_H

#include "Define.h"
#include <string>

class Player;

// Where the open-world fights are, how a dead bot came back, and the record of both (amdwow_worldfight.cpp).
namespace Amdwow::WorldFight
{
    // a place people fight over: the City Battle flag while the battle runs, else the world-PvP spots. focus = where the fight belongs
    struct Place
    {
        char const* name = "other";
        float x = 0.f, y = 0.f, z = 0.f;
        bool known = false;
        bool battle = false;   // the City Battle
    };
    Place PlaceOf(Player const* p, float x, float y);   // the place whose fight covers x, y on the player's map

    // called by whoever brings a bot back, before ResurrectPlayer; the record reads it in OnPlayerResurrect
    void ComesBackBy(char const* way);

    // it came back less than botdeath_spare_s ago, stands near the spot and hasn't started a fight again
    bool JustBack(Player const* p);

    // it was killed at its landing in a fight right after it arrived there, in the last minutes: like a player it doesn't take the teleporter again yet
    bool LandingKilled(Player const* p);
}

#endif
