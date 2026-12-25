#pragma once

#include "Define.h"
#include <string>

class Player;
struct ItemTemplate;

// AMDWoW talent variants (amdwow_talentvariants.cpp)
namespace Amdwow::TalentVariants
{
    uint32 SpendExtraTalents(Player* player, int32 buildIdx = -1);

    // Resets the talents and learns the premade build. A warrior's points in Poleaxe Specialization (the guides' axe build) go to the
    // specialization of the weapon in hand where that is a sword or a mace; on the builds without those points nothing changes.
    void LearnBuild(Player* player, uint8 idx, ItemTemplate const* mainHand);

    int32 PvpIndexFor(uint8 cls, uint8 tree);
    // playerbots' name of a premade build ("fire pvp"), "" if there is none
    std::string BuildName(uint8 cls, int32 idx);
    // the premade number the talent pass recorded for this bot (-1 = none)
    int32 SavedIndex(Player* player);

    bool CanHeal(Player const* player);     // class has a healing spec
    bool IsHealerSpec(Player* player);      // talents are in a healing tree now
    bool IsIdle(Player* player);
    // Turns the bot into a healer of its class for good (value "amdwowHealer": its build is picked among the healing ones). A bot without a VIP kit
    // (VIP0, playerbots' own gear) also gets playerbots' gear for the new spec (InitEquipment), same quality rules.
    bool MakeHealer(Player* player);
    // VIP0 healer still in gear made for another spec (main hand without Intellect): playerbots gear for its spec. True if regeared.
    bool FixHealerGear(Player* player);
}
