#pragma once
#include "Define.h"
#include "Item.h"
#include "SharedDefines.h"
#include <string>

class Player;

// AMDWoW living world: mod-playerbots random bots wear AMDWoW gear tiers and are kept at "bot spots"
// (faction hubs, Arathi Basin entrances, City Battle while it runs). Spots: world.amdwow_bot_spot.
namespace Amdwow::Bots
{
    // Any account made by mod-playerbots (random and addclass bots). Thread-safe, usable from map threads.
    bool IsBotAccount(uint32 accountId);
    bool IsBot(Player const* player);
    // VIP rank a level-80 random bot shows (chat colour, Gem), 0 = none. Bots have no real VIP status. Safe from map threads, as the next
    // one (both read only the bot's own equipment).
    uint8 ChatVipLevel(Player const* player);
    // The VIP kit it wears: the same, but 0 for a second character without a VIP package (bot_vip_alt_pct). For everything about gear.
    uint8 KitVipLevel(Player const* player);
    // The VIP kit (0-7) fixed for a random bot character by its guid (bot_vip0..7 weights, bot_vip_alt_pct), whether or not it is on yet.
    uint8 KitTier(uint32 guidLow);
    // A VIP bot without a VIP package: non-VIP armor and weapons, VIP rank, the vip3 pieces anyone with VIP status can farm.
    bool VipAlt(uint32 guidLow);
    uint8 TalentVipLevel(Player const* player);
    void SetLabTalentBonus(Player* player, int32 vipLevel);
    bool IsShowItem(uint32 entry);

    uint32 ShirtFor(Player const* player);
    // The Gold % weapon of a kind ("Sword", "Dagger", "War Edge", "Scepter", "Wand", "God bow") with that many '$'; 0 = none.
    uint32 GoldWeapon(char const* kind, uint32 dollars);
    // playerbots' own gear and ammunition for the bot; every use of PlayerbotFactory::InitEquipment in this module goes through here.
    // incremental: fills empty slots, and changes a worn piece only for one that scores 1.2 times as much; that can be a piece of the
    // bot's stage, so amdwow_botprogress.cpp dresses it again (DressAgain) in one of its next passes. World thread only.
    void GiveStockGear(Player* p, bool incremental);
    void DressAgain(Player* p);
    // After a change of talents: the bot gets the gear, gems and enchants of its new build in the next passes. World thread only.
    void SpecChanged(Player* p);
    // False while the core refuses every new piece (Player::CanEquipItem): dead, in combat, casting, stunned. Changing gear then only loses the old
    // pieces: dead bots would come back without rings, trinkets and weapons.
    bool CanChangeGear(Player const* p);
    void FinishGear(Player* p);
    bool HasGoldBow(Player const* p);

    // Sets one enchantment slot (enchant or gem) of a worn piece, with its stats. The one place where bot code changes gems.
    bool SetSocketBonus(Player* player, Item* item);
    void SetItemEnchant(Player* player, Item* item, EnchantmentSlot slot, uint32 enchant);

    constexpr float APPEAR_YD = 90.f;   // our choice: about as far as the client draws other players
    bool RealPlayerNear(uint32 mapId, float x, float y, Group const* except = nullptr, float range = APPEAR_YD);

    // Turns a spot of world.amdwow_bot_spot on or off at runtime, e.g. "city_battle" while the battle runs.
    // Returns false if no spot has that name.
    bool SetSpotEnabled(std::string const& name, bool enabled);
    // Teleports up to `count` idle random bots of `team` (level >= minLevel) to random points within `radius` of (x, y, z).
    // pvp = flag them for PvP on arrival. Returns how many were sent.
    uint32 SendBots(uint32 mapId, float x, float y, float z, float radius, TeamId team, uint32 count, uint8 minLevel = 80, bool pvp = false);
    // Most bots wait in the random battleground queue all the time, like players who queue and play on meanwhile; only an arena team's queue or a
    // call that has come keeps a bot from being sent somewhere.
    bool WaitsForMatch(Player const* p);
    // Out of every battleground and arena queue: a bot that joins a boss group or answers for its arena team would be called away in the middle of it.
    void LeaveQueues(Player* p);
    // True for a world bot whose place is decided by world.amdwow_bot_spot.
    bool KeepsPlaces(Player* p);
    // This bot, to a place (false: a real player can see it leave) or to its hub like .st (always).
    bool SendBot(Player* p, uint32 mapId, float x, float y, float z, float radius, bool pvp);
    void SendHub(Player* p);
    // to an open place that lacks bots of its side, also while a player looks on; false when none does
    bool SendWhereNeeded(Player* p);
    // Ends a bot visit: random bots (not in a group) within `range` of (x, y, z) are revived, un-flagged and sent to their faction hub,
    // even if a player sees it (used when the City Battle ends). Returns how many went.
    uint32 SendHome(uint32 mapId, float x, float y, float z, float range);
    bool HubWander(Player* p);
    // World thread only. The side (TeamId) of the hub whose standing places reach to where `p` stands, in front of its gate too; -1 = at no hub.
    int HubAt(Player const* p);
    // World thread only. Clearly more bots at this side's hub than its number while another place lacks some: nobody is taken away before a real
    // player's eyes, so they leave by the teleporter.
    bool HubFull(TeamId team);
}

void AddAmdwowBotScripts();
