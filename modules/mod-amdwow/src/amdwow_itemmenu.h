// AMDWoW: rules for picking a row in an item's gossip menu (Gem 900001, Walkman stone 900002).
#ifndef AMDWOW_ITEMMENU_H
#define AMDWOW_ITEMMENU_H

#include "Player.h"

namespace Amdwow
{
    // When a row is picked the core only checks that the item is still in the bags (MiscHandler.cpp, HandleGossipSelectOptionOpcode).
    // The menu stored on the server outlives combat, death, teleports and BG/arena entry, and an edited client can pick a row of it
    // at any time. So every row re-checks the rules that applied when the menu was opened.

    // Opening either stone is refused in combat (OnUse); picking a row is refused the same way.
    inline bool ItemMenuUsable(Player const* p) { return p && !p->IsInCombat(); }

    // Leaving the spot by the stone (teleport rows, .st): never in combat, a battleground or an arena.
    inline bool ItemMenuCanLeave(Player const* p) { return ItemMenuUsable(p) && !p->InBattleground() && !p->InArena(); }

    inline bool ItemMenuCanRevive(Player const* p) { return p && !p->IsAlive() && !p->InBattleground() && !p->InArena(); }
}

#endif
