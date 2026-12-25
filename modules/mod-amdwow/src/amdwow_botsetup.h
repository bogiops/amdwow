#pragma once
#include "Define.h"
#include "Optional.h"
#include <utility>
#include <vector>

class Player;
struct ItemTemplate;

namespace Amdwow::BotSetup
{
    constexpr uint8 NO_PACKAGE = 0;   // kit of a bot without a VIP package; 1-6 = the VIP package

    void Load();
    // The piece of the bot's build (class and the tree with most points) in that slot, 0 = none. Already the one its race and faction can use.
    uint32 Piece(Player* bot, uint8 kit, uint8 slot);
    // Gems and enchants for what a level-80 bot wears, ammunition for its ranged weapon, and what its class uses up. Changes only what differs, so it can be
    // asked at any time. Returns the number of gems and enchants changed.
    uint32 Finish(Player* bot);
    // Only the gems and enchants, by the kit given (NO_PACKAGE or 1-6) and the tree with most points: also for a player (".gmready").
    // No value = the database has no setup for that build and kit.
    Optional<uint32> GemAndEnchant(Player* player, uint8 kit);
}
