#pragma once

#include "ObjectGuid.h"

class Player;

namespace Amdwow::TalentVariants
{
    // Takes away every spell of a class talent the player doesn't have in the active spec: the talent's own and the ones it teaches, with
    // their auras. Call it right after Player::resetTalents, while there is no talent at all: a spell also known as a talent would hide behind it.
    // Trainer ranks of a talent's ability stay in the book in no spec, as the core leaves them, and come back with the talent.
    void DropTalentLeftovers(Player* player);

    // The off hand before a change of talents, and what the core leaves behind after it: Player::resetTalents puts an off hand that needs a lost
    // talent (Dual Wield, Titan's Grip) into the bags, where it would pile up beside the new one, and a shaman who had Spirit Weapons goes on
    // parrying until the next login (nothing takes SetCanParry back).
    ObjectGuid OffHandGuid(Player* player);
    void AfterTalentChange(Player* player, ObjectGuid offHand);
}
