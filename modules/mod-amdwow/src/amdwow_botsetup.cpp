#include "amdwow_botsetup.h"
#include "amdwow_botsetup_rule.h"
#include "amdwow_bots.h"
#include "DatabaseEnv.h"
#include "DBCStores.h"
#include "Item.h"
#include "Log.h"
#include "ObjectMgr.h"
#include "Player.h"
#include "PlayerbotFactory.h"
#include "StringConvert.h"
#include "Tokenize.h"
#include <map>

namespace
{
    using namespace Amdwow::BotSetup;

    struct PieceRow { uint32 item, horde, notHuman; };
    std::map<uint32, PieceRow> pieces;     // Key(class, tree, kit, slot)
    std::map<uint32, GemRule> gemRules;    // Key(class, tree, kit, 0)
    std::map<uint32, uint32> enchants;     // Key(class, tree, vip, slot) * 8 + kind

    uint32 Key(uint8 cls, uint8 tree, uint8 kit, uint8 slot) { return ((uint32(cls) * 4 + tree) * 8 + kit) * 32 + slot; }

    enum Kind : uint8 { KIND_ARMOR, KIND_MISC, KIND_WEAPON, KIND_STAFF, KIND_SHIELD, KIND_SHOOTER };   // numbers as stored in the setup tables
    uint8 KindOf(ItemTemplate const* t)
    {
        if (t->Class == ITEM_CLASS_WEAPON)
            return t->IsRangedWeapon() && t->SubClass != ITEM_SUBCLASS_WEAPON_WAND && t->SubClass != ITEM_SUBCLASS_WEAPON_THROWN ? KIND_SHOOTER
                : t->SubClass == ITEM_SUBCLASS_WEAPON_STAFF ? KIND_STAFF : KIND_WEAPON;
        if (t->InventoryType == INVTYPE_SHIELD)
            return KIND_SHIELD;
        return t->SubClass == ITEM_SUBCLASS_ARMOR_MISC ? KIND_MISC : KIND_ARMOR;
    }

    std::vector<uint32> Ids(std::string const& s)
    {
        std::vector<uint32> v;
        for (std::string_view t : Acore::Tokenize(s, ' ', false))
            if (Optional<uint32> id = Acore::StringTo<uint32>(t))
                v.push_back(*id);
        return v;
    }

    GemPropertiesEntry const* Gem(uint32 item)
    {
        ItemTemplate const* t = sObjectMgr->GetItemTemplate(item);
        return t ? sGemPropertiesStore.LookupEntry(t->GemProperties) : nullptr;
    }

    // Does the meta gem work with these gems? The comparisons of Player::EnchantmentFitsRequirements.
    bool MetaWorks(uint32 meta, Counts const& gems)
    {
        GemPropertiesEntry const* m = Gem(meta);
        SpellItemEnchantmentEntry const* e = m ? sSpellItemEnchantmentStore.LookupEntry(m->spellitemenchantement) : nullptr;
        SpellItemEnchantmentConditionEntry const* cond = e ? sSpellItemEnchantmentConditionStore.LookupEntry(e->EnchantmentCondition) : nullptr;
        if (!cond)
            return true;
        std::array<uint32, 4> have{};   // meta, red, yellow, blue
        for (auto const& [gem, count] : gems)
            if (GemPropertiesEntry const* g = Gem(gem))
                for (uint8 b = 0; b < 4; ++b)
                    if (g->color & (1 << b))
                        have[b] += count;
        for (uint8 i = 0; i < 5; ++i)
        {
            if (!cond->Color[i])
                continue;
            uint32 const a = have[cond->Color[i] - 1], b = cond->CompareColor[i] ? have[cond->CompareColor[i] - 1] : cond->Value[i];
            if ((cond->Comparator[i] == 2 && a >= b) || (cond->Comparator[i] == 3 && a <= b) || (cond->Comparator[i] == 5 && a < b))
                return false;
        }
        return true;
    }

    constexpr uint8 ORDER[] = { EQUIPMENT_SLOT_HEAD, EQUIPMENT_SLOT_NECK, EQUIPMENT_SLOT_SHOULDERS, EQUIPMENT_SLOT_BACK, EQUIPMENT_SLOT_CHEST, EQUIPMENT_SLOT_WRISTS,
                                EQUIPMENT_SLOT_HANDS, EQUIPMENT_SLOT_WAIST, EQUIPMENT_SLOT_LEGS, EQUIPMENT_SLOT_FEET, EQUIPMENT_SLOT_FINGER1, EQUIPMENT_SLOT_FINGER2,
                                EQUIPMENT_SLOT_TRINKET1, EQUIPMENT_SLOT_TRINKET2, EQUIPMENT_SLOT_MAINHAND, EQUIPMENT_SLOT_OFFHAND, EQUIPMENT_SLOT_RANGED };

    uint32 FixGems(Player* p, GemRule const& rule)
    {
        std::vector<Worn> worn;
        Ratings have;
        uint32 sockets = 0;
        bool meta = false;
        for (uint8 slot : ORDER)
            if (Item* it = p->GetItemByPos(INVENTORY_SLOT_BAG_0, slot))
            {
                ItemTemplate const* t = it->GetTemplate();
                for (uint32 i = 0; i < t->StatsCount && i < MAX_ITEM_PROTO_STATS; ++i)
                    switch (t->ItemStat[i].ItemStatType)
                    {
                        case ITEM_MOD_HASTE_RATING: have.haste += t->ItemStat[i].ItemStatValue; break;
                        case ITEM_MOD_EXPERTISE_RATING: have.expertise += t->ItemStat[i].ItemStatValue; break;
                        case ITEM_MOD_RESILIENCE_RATING: have.resilience += t->ItemStat[i].ItemStatValue; break;
                        default: break;
                    }
                Worn w{ slot, {} };
                for (uint8 i = 0; i < 3; ++i)
                {
                    w.colors[i] = uint8(t->Socket[i].Color);
                    meta |= w.colors[i] == SOCKET_COLOR_META;
                    sockets += w.colors[i] && w.colors[i] != SOCKET_COLOR_META;
                }
                worn.push_back(w);
            }
        Counts const count = Count(rule, have, sockets, meta, [&](Counts const& c) { return MetaWorks(rule.meta, c); });
        Placed const placed = Place(count, worn, [](uint32 gem) { GemPropertiesEntry const* g = Gem(gem); return g ? g->color : 0u; });
        uint32 changed = 0;
        for (Worn const& w : worn)
        {
            Item* it = p->GetItemByPos(INVENTORY_SLOT_BAG_0, w.slot);
            auto set = [&](EnchantmentSlot slot, uint32 enchant)
            {
                if (it->GetEnchantmentId(slot) == enchant)
                    return;
                Amdwow::Bots::SetItemEnchant(p, it, slot, enchant);
                ++changed;
            };
            set(PRISMATIC_ENCHANTMENT_SLOT, 0);
            for (uint8 i = 0; i < 3; ++i)
            {
                auto const gem = placed.find({ w.slot, i });
                GemPropertiesEntry const* g = gem == placed.end() ? nullptr : Gem(gem->second);
                set(EnchantmentSlot(SOCK_ENCHANTMENT_SLOT + i), g ? g->spellitemenchantement : 0);
            }
            changed += Amdwow::Bots::SetSocketBonus(p, it);   // a piece gemmed before the bots got socket bonuses
        }
        return changed;
    }

    uint32 FixEnchants(Player* p, uint8 tree, uint8 kit)
    {
        uint32 changed = 0;
        for (uint8 slot : ORDER)
        {
            Item* it = p->GetItemByPos(INVENTORY_SLOT_BAG_0, slot);
            if (!it)
                continue;
            auto const e = enchants.find(Key(p->getClass(), tree, kit ? 1 : 0, slot) * 8 + KindOf(it->GetTemplate()));
            uint32 const want = e == enchants.end() ? 0 : e->second, have = it->GetEnchantmentId(PERM_ENCHANTMENT_SLOT);
            if (have == want || (have >= 60000 && have < 60100 && p->getClass() != CLASS_DEATH_KNIGHT))
                continue;
            Amdwow::Bots::SetItemEnchant(p, it, PERM_ENCHANTMENT_SLOT, want);
            ++changed;
        }
        return changed;
    }

    void Supplies(Player* p)
    {
        auto keep = [p](uint32 item, uint32 low, uint32 full)
        {
            if (uint32 const n = p->GetItemCount(item); n < low)
                p->AddItem(item, full - n);
        };
        switch (p->getClass())
        {
            case CLASS_ROGUE:
                keep(43231, 10, 20);   // Instant Poison IX
                keep(43233, 10, 20);   // Deadly Poison IX
                break;
            case CLASS_WARLOCK:
            {
                keep(6265, 5, 10);     // Soul Shard
                uint32 const stone = p->HasAura(18693) ? 36894 : p->HasAura(18692) ? 36893 : 36892;   // Fel Healthstone by the ranks of Improved Healthstone
                for (uint32 other : { 36892u, 36893u, 36894u })                                       // only one of them fits in the bags
                    if (uint32 const n = other == stone ? 0 : p->GetItemCount(other))
                        p->DestroyItemCount(other, n, true);
                keep(stone, 1, 1);
                break;
            }
            default:
                break;
        }
        Item* bow = p->GetItemByPos(INVENTORY_SLOT_BAG_0, EQUIPMENT_SLOT_RANGED);
        if (!bow || KindOf(bow->GetTemplate()) != KIND_SHOOTER)
            return;
        ItemTemplate const* ammo = sObjectMgr->GetItemTemplate(p->GetUInt32Value(PLAYER_AMMO_ID));
        uint32 const fits = bow->GetTemplate()->SubClass == ITEM_SUBCLASS_WEAPON_GUN ? ITEM_SUBCLASS_BULLET : ITEM_SUBCLASS_ARROW;
        if (!ammo || ammo->SubClass != fits || p->GetItemCount(ammo->ItemId) < 500)
        {
            PlayerbotFactory factory(p, p->GetLevel());
            factory.InitAmmo();
        }
    }
}

void Amdwow::BotSetup::Load()
{
    pieces.clear();
    gemRules.clear();
    enchants.clear();
    if (QueryResult r = WorldDatabase.Query("SELECT class, tree, kit, slot, item, item_horde, item_not_human FROM amdwow_bot_setup"))
        do
        {
            Field* f = r->Fetch();
            pieces[Key(f[0].Get<uint8>(), f[1].Get<uint8>(), f[2].Get<uint8>(), f[3].Get<uint8>())] = { f[4].Get<uint32>(), f[5].Get<uint32>(), f[6].Get<uint32>() };
        } while (r->NextRow());
    if (QueryResult r = WorldDatabase.Query("SELECT class, tree, kit, fill, penetration, expertise, resilience, haste_limit, over_gem, meta, helpers, more_helpers FROM amdwow_bot_setup_gem"))
        do
        {
            Field* f = r->Fetch();
            GemRule& g = gemRules[Key(f[0].Get<uint8>(), f[1].Get<uint8>(), f[2].Get<uint8>(), 0)];
            g.fill = f[3].Get<uint32>();
            g.penetration = f[4].Get<uint8>();
            g.expertise = f[5].Get<int32>();
            g.resilience = f[6].Get<int32>();
            g.hasteLimit = f[7].Get<int32>();
            g.over = f[8].Get<uint32>();
            g.meta = f[9].Get<uint32>();
            g.helpers = Ids(f[10].Get<std::string>());
            g.moreHelpers = Ids(f[11].Get<std::string>());
        } while (r->NextRow());
    if (QueryResult r = WorldDatabase.Query("SELECT class, tree, vip, slot, kind, enchant FROM amdwow_bot_setup_enchant"))
        do
        {
            Field* f = r->Fetch();
            enchants[Key(f[0].Get<uint8>(), f[1].Get<uint8>(), f[2].Get<uint8>(), f[3].Get<uint8>()) * 8 + f[4].Get<uint8>()] = f[5].Get<uint32>();
        } while (r->NextRow());
    if (gemRules.size() != 210)   // 30 builds, 7 kits
        LOG_ERROR("module", "AMDWoW bot setups: {} of 210 gem rules in world.amdwow_bot_setup_gem; bots without one keep their gear as it is", gemRules.size());
    LOG_INFO("module", "AMDWoW bot setups: {} pieces, {} gem rules, {} enchants", pieces.size(), gemRules.size(), enchants.size());
}

uint32 Amdwow::BotSetup::Piece(Player* bot, uint8 kit, uint8 slot)
{
    auto const it = pieces.find(Key(bot->getClass(), bot->GetMostPointsTalentTree(), std::min<uint8>(kit, 6), slot));
    if (it == pieces.end())
        return 0;
    PieceRow const& r = it->second;
    if (r.notHuman && bot->getRace() != RACE_HUMAN)
        return r.notHuman;
    return r.horde && bot->GetTeamId() == TEAM_HORDE ? r.horde : r.item;
}

Optional<uint32> Amdwow::BotSetup::GemAndEnchant(Player* player, uint8 kit)
{
    uint8 const tree = player->GetMostPointsTalentTree();
    auto const rule = gemRules.find(Key(player->getClass(), tree, kit, 0));
    if (rule == gemRules.end())
        return {};
    uint32 const changed = FixEnchants(player, tree, kit) + FixGems(player, rule->second);
    if (changed)
        player->UpdateAllStats();
    return changed;
}

uint32 Amdwow::BotSetup::Finish(Player* bot)
{
    Optional<uint32> const changed = GemAndEnchant(bot, std::min<uint8>(Amdwow::Bots::KitTier(bot->GetGUID().GetCounter()), 6));
    if (!changed)
        return 0;
    Supplies(bot);
    return *changed;
}
