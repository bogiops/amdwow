#pragma once
#include "Define.h"
#include <string>

class Player;

// AMDWoW VIP status (account-wide, VIP0..VIP6) = the highest VIP ever bought on the account, never lowered by a purchase. Stored in
// characters.amdwow_vip, cached per account. Purchases are per character (amdwow_vip_char: which character gets which package).
// Any script that gates something on VIP reads it through GetVipLevel().
namespace Amdwow
{
    uint8 GetVipLevel(Player const* player);
    float VipDropFactor(uint8 vipLevel);                // the VIP's drop bonus, x1 to x5 (news 6 Nov 2009; used by amdwow_lootbonus.cpp)
    float VipDropFactor(Player const* player);
    void SetVipLevel(uint32 accountId, uint8 level);   // writes the DB and the cache
    std::string VipColour(uint8 level);                 // chat text colour, "rrggbb"
    uint8 ItemNeedVip(uint32 entry);                    // VIP level a player needs to equip the item (world.amdwow_vip_item need_vip), 0 = none
    // The random-look pool shared by the Gem's Change Display and the Walkman's Transformers row (humanoid/undead, normal rank,
    // client-crashing displays left out: amdwow_displayguard.h). Bots use their own guarded morph pool. 0 if the pool is empty.
    uint32 RandomMorphDisplay();
}

// VIP armor set index per class (armor 920000 + tier*100 + set*10 + slot); defined in amdwow_vip.cpp
namespace Package
{
    uint32 SetIndex(uint8 cls);
    uint32 OffSetIndex(uint8 cls, uint8 spec = 3);   // spec: talent tab, 3 = not known
    uint32 OffSetIndex(Player* p);
    uint32 ArmorTier(uint8 vipLevel);   // VIP1 -> 8 ... VIP5 -> 12, VIP6 -> 14 (armor id = 920000 + tier*100 + set*10 + slot)
}

void AddAmdwowVipScripts();
