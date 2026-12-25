#include "amdwow_botsetup.h"
#include "amdwow_talentspells.h"
#include "amdwow_talentvariants.h"
#include "amdwow_vip.h"
#include "Chat.h"
#include "ChatCommand.h"
#include "CommandScript.h"
#include "DBCStores.h"
#include "Item.h"
#include "ObjectMgr.h"
#include "Player.h"
#include "PlayerbotAIConfig.h"
#include "PlayerbotFactory.h"
#include "Playerbots.h"
#include "RandomPlayerbotMgr.h"
#include "QuestDef.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "Trainer.h"
#include <algorithm>

using namespace Acore::ChatCommands;

namespace WowHelper   // amdwow_loader.cpp
{
    void LearnMountAndMaxSkills(Player* player);
    void LearnWeaponSkills(Player* player);
}

namespace
{
    // The two loops of the core's ".learn all my trainer" and ".learn all my quest" (cs_learn.cpp), which only work on oneself. Not
    // playerbots' InitAvailableSpells: for anyone but a random bot it also teaches from the profession trainers.
    void TeachClassSpells(Player* p)
    {
        bool learnt;
        do
        {
            learnt = false;
            for (Trainer::Trainer const* trainer : sObjectMgr->GetClassTrainers(p->getClass()))
            {
                if (!trainer->IsTrainerValidForPlayer(p))
                    continue;
                for (Trainer::Spell const& spell : trainer->GetSpells())
                {
                    if (!trainer->CanTeachSpell(p, &spell))
                        continue;
                    if (spell.IsCastable())
                        p->CastSpell(p, spell.SpellId, true);
                    else
                        p->learnSpell(spell.SpellId, false);
                    learnt |= !trainer->CanTeachSpell(p, &spell);
                }
            }
        } while (learnt);
        for (auto const& [id, quest] : sObjectMgr->GetQuestTemplates())
            if (quest->GetRequiredClasses() && p->SatisfyQuestClass(quest, false) && p->SatisfyQuestRace(quest, false))
                p->learnQuestRewardedSpells(quest);
    }

    uint32 PlaceGlyphs(Player* p, uint8 build)
    {
        static constexpr uint8 SLOT_ORDER[6] = { 0, 1, 3, 2, 4, 5 };   // PlayerbotFactory::InitGlyphs
        for (uint8 g = 0; g < MAX_GLYPH_SLOT_INDEX; ++g)
            if (uint32 const old = p->GetGlyph(g))
            {
                if (GlyphPropertiesEntry const* ge = sGlyphPropertiesStore.LookupEntry(old))
                    p->RemoveAurasDueToSpell(ge->SpellId);
                p->SetGlyph(g, 0, true);
            }
        p->InitGlyphsForLevel();
        std::vector<uint32> const& row = sPlayerbotAIConfig.ParsedSpecGlyph[p->getClass()][build];
        uint32 placed = 0;
        for (uint32 i = 0; i < 6 && i < row.size(); ++i)
        {
            ItemTemplate const* proto = sObjectMgr->GetItemTemplate(row[i]);
            if (!proto || proto->Class != ITEM_CLASS_GLYPH || !(proto->AllowableClass & p->getClassMask()))
                continue;
            uint32 glyph = 0;
            for (auto const& spell : proto->Spells)
                if (SpellInfo const* si = sSpellMgr->GetSpellInfo(spell.SpellId))
                    for (auto const& effect : si->Effects)
                        if (effect.Effect == SPELL_EFFECT_APPLY_GLYPH)
                            glyph = effect.MiscValue;
            GlyphPropertiesEntry const* ge = glyph ? sGlyphPropertiesStore.LookupEntry(glyph) : nullptr;
            GlyphSlotEntry const* slot = sGlyphSlotStore.LookupEntry(p->GetGlyphSlot(SLOT_ORDER[i]));
            if (!ge || !slot || ge->TypeFlags != slot->TypeFlags)
                continue;
            p->CastSpell(p, ge->SpellId, TriggerCastFlags(TRIGGERED_FULL_MASK & ~(TRIGGERED_IGNORE_SHAPESHIFT | TRIGGERED_IGNORE_CASTER_AURASTATE)));
            p->SetGlyph(SLOT_ORDER[i], glyph, true);
            ++placed;
        }
        return placed;
    }

    // May this game master change this character now? Says why not. The addon stops on "gmready: refused".
    bool Allowed(ChatHandler* handler, Player* p)
    {
        if (handler->HasLowerSecurity(p))   // says so itself
        {
            handler->SendSysMessage("gmready: refused, that character has a higher rank than yours.");
            return false;
        }
        // the world's own passes would put a world bot's talents, glyphs and gear back within minutes
        if (sRandomPlayerbotMgr.IsRandomBot(p))
        {
            handler->PSendSysMessage("gmready: refused, {} is a world bot and keeps its own build.", p->GetName());
            return false;
        }
        if (p->GetLevel() != 80 || !p->IsAlive() || p->IsInCombat() || p->duel || p->InBattleground() || p->InArena())
        {
            handler->PSendSysMessage("gmready: refused, {} must be level 80, alive and out of combat, duels, battlegrounds and arenas.", p->GetName());
            return false;
        }
        return true;
    }

    // Puts what is worn in that slot into the bags. False if there is no room.
    bool Unequip(Player* p, uint8 slot)
    {
        Item* item = p->GetItemByPos(INVENTORY_SLOT_BAG_0, slot);
        if (!item)
            return true;
        ItemPosCountVec dest;
        if (p->CanStoreItem(NULL_BAG, NULL_SLOT, dest, item, false) != EQUIP_ERR_OK)
            return false;
        p->RemoveItem(INVENTORY_SLOT_BAG_0, slot, true);
        p->StoreItem(dest, item, true);
        return true;
    }

    // Puts one piece on: the copy in the bags if there is one, else a new one. False if the character can't wear it.
    bool Wear(Player* p, uint32 id, uint8 slot)
    {
        uint16 dest = 0;
        if (Item* have = p->GetItemByEntry(id))
        {
            if (p->CanEquipItem(slot, dest, have, false) != EQUIP_ERR_OK)
                return false;
            p->RemoveItem(have->GetBagSlot(), have->GetSlot(), true);
            p->EquipItem(dest, have, true);
            return true;
        }
        if (p->CanEquipNewItem(slot, dest, id, false) != EQUIP_ERR_OK)
            return false;
        return p->EquipNewItem(dest, id, true) != nullptr;
    }
}

class amdwow_gmtools_commandscript : public CommandScript
{
public:
    amdwow_gmtools_commandscript() : CommandScript("amdwow_gmtools_commandscript") { }

    ChatCommandTable GetCommands() const override
    {
        static ChatCommandTable sub = {
            { "gems", HandleGems,  SEC_GAMEMASTER, Console::No },
            { "weapons", HandleWeapons, SEC_GAMEMASTER, Console::No },
            { "state", HandleState, SEC_GAMEMASTER, Console::No },
            { "",     HandleReady, SEC_GAMEMASTER, Console::No },
        };
        static ChatCommandTable root = { { "gmready", sub } };
        return root;
    }

    // ".gmready gems [0-6]": only the gems and enchants, for gear that was put on after ".gmready <build>"
    static bool HandleGems(ChatHandler* handler, Optional<uint8> vip)
    {
        Player* p = handler->getSelectedPlayerOrSelf();
        if (!p || (vip && *vip > 6))
        {
            handler->SendSysMessage("gmready: .gmready gems [0-6], on a level 80 player or yourself.");
            return true;
        }
        if (!Allowed(handler, p))
            return true;
        Optional<uint32> const changed = Amdwow::BotSetup::GemAndEnchant(p, vip ? *vip : std::min<uint8>(Amdwow::GetVipLevel(p), 6));
        if (changed)
            p->SaveToDB(false, false);
        handler->PSendSysMessage("gmready: {}: {}.", p->GetName(),
                                 changed ? Acore::StringFormat("{} gems, enchants and socket bonuses changed", *changed) : std::string("no gem setup for this talent tree"));
        return true;
    }

    // ".gmready weapons [0-6]": the main hand, off hand and ranged piece or relic that the world bots of this talent tree wear with that
    // VIP kit (".vip kit" puts the class's first weapon on, whatever the tree). What was worn there goes to the bags.
    static bool HandleWeapons(ChatHandler* handler, Optional<uint8> vip)
    {
        Player* p = handler->getSelectedPlayerOrSelf();
        if (!p || (vip && *vip > 6))
        {
            handler->SendSysMessage("gmready: .gmready weapons [0-6], on a level 80 player or yourself.");
            return true;
        }
        if (!Allowed(handler, p))
            return true;
        uint8 const kit = vip ? *vip : std::min<uint8>(Amdwow::GetVipLevel(p), 6);
        static constexpr uint8 SLOTS[3] = { EQUIPMENT_SLOT_MAINHAND, EQUIPMENT_SLOT_OFFHAND, EQUIPMENT_SLOT_RANGED };
        uint32 piece[3];
        for (uint8 i = 0; i < 3; ++i)
            piece[i] = Amdwow::BotSetup::Piece(p, kit, SLOTS[i]);
        if (!piece[0])
        {
            handler->PSendSysMessage("gmready: {}: no weapons known for this talent tree.", p->GetName());
            return true;
        }
        // first make room in the hands (a two-hander wants the off hand empty), then put the pieces on, main hand first
        for (uint8 i : { 1, 0, 2 })
        {
            Item* worn = p->GetItemByPos(INVENTORY_SLOT_BAG_0, SLOTS[i]);
            if (!worn || worn->GetEntry() == piece[i] || (!piece[i] && SLOTS[i] != EQUIPMENT_SLOT_OFFHAND))
                continue;
            if (!Unequip(p, SLOTS[i]))
            {
                handler->PSendSysMessage("gmready: {}: the bags are full, not all weapons are on.", p->GetName());
                return true;
            }
        }
        std::string missing;
        for (uint8 i = 0; i < 3; ++i)
        {
            if (!piece[i])
                continue;
            Item* worn = p->GetItemByPos(INVENTORY_SLOT_BAG_0, SLOTS[i]);
            if ((worn && worn->GetEntry() == piece[i]) || Wear(p, piece[i], SLOTS[i]))
                continue;
            ItemTemplate const* proto = sObjectMgr->GetItemTemplate(piece[i]);
            missing += (missing.empty() ? "" : ", ") + (proto ? proto->Name1 : std::to_string(piece[i]));
        }
        p->UpdateTitansGrip();   // EquipItem leaves it to its caller
        p->SaveToDB(false, false);
        handler->PSendSysMessage("gmready: {}: {}.", p->GetName(),
                                 missing.empty() ? std::string("weapons are on") : "could not put on " + missing);
        return true;
    }

    // ".gmready state": how your own switches stand, for the addon (gm mode, visible, flying, god, no cooldowns, run speed). Reads only.
    static bool HandleState(ChatHandler* handler)
    {
        Player* p = handler->GetSession()->GetPlayer();
        handler->PSendSysMessage("gmstate: {};{};{};{};{};{:.2f}", p->IsGameMaster() ? 1 : 0, p->isGMVisible() ? 1 : 0, p->CanFly() ? 1 : 0,
                                 p->GetCommandStatus(CHEAT_GOD) ? 1 : 0, p->GetCommandStatus(CHEAT_COOLDOWN) ? 1 : 0, p->GetSpeedRate(MOVE_RUN));
        return true;
    }

    static bool HandleReady(ChatHandler* handler, Optional<uint8> build, Optional<uint8> vip)
    {
        Player* p = handler->getSelectedPlayerOrSelf();
        // the addon looks for the word "gmready" in this line to see that the server has the command
        if (!build || !p || (vip && *vip > 6))
        {
            handler->SendSysMessage("gmready: .gmready <build number> [0-6], .gmready gems [0-6] or .gmready weapons [0-6], on the selected player or yourself.");
            return true;
        }
        if (!Allowed(handler, p))
            return true;
        uint8 const cls = p->getClass();
        if (*build >= MAX_SPECNO || sPlayerbotAIConfig.PremadeSpecLink[cls][*build][80].empty())
        {
            handler->PSendSysMessage("gmready: {}'s class has no build {}.", p->GetName(), *build);
            return true;
        }

        TeachClassSpells(p);
        WowHelper::LearnWeaponSkills(p);

        ObjectGuid const offHand = Amdwow::TalentVariants::OffHandGuid(p);
        p->resetTalents(true);
        Amdwow::TalentVariants::DropTalentLeftovers(p);   // while it has no talent at all
        PlayerbotFactory::InitTalentsByParsedSpecLink(p, sPlayerbotAIConfig.ParsedSpecLinkOrder[cls][*build][80], false);
        Amdwow::TalentVariants::AfterTalentChange(p, offHand);
        Amdwow::TalentVariants::SpendExtraTalents(p, *build);
        TeachClassSpells(p);   // trainer ranks that need a talent
        p->SendTalentsInfoData(false);
        WowHelper::LearnMountAndMaxSkills(p);
        if (PlayerbotAI* ai = GET_PLAYERBOT_AI(p))   // a party bot must fight as the new build
            ai->ResetStrategies(false);

        uint32 const glyphs = PlaceGlyphs(p, *build);
        uint8 const kit = vip ? *vip : std::min<uint8>(Amdwow::GetVipLevel(p), 6);
        Optional<uint32> const gems = Amdwow::BotSetup::GemAndEnchant(p, kit);
        p->SaveToDB(false, false);
        handler->PSendSysMessage("gmready: {} is {} with {} glyphs, {} talent points left, {}.", p->GetName(),
                                 sPlayerbotAIConfig.PremadeSpecName[cls][*build], glyphs, p->GetFreeTalentPoints(),
                                 gems ? Acore::StringFormat("{} gems and enchants changed", *gems) : std::string("no gem setup for this build"));
        return true;
    }
};

void AddAmdwowGmToolsScripts() { new amdwow_gmtools_commandscript(); }
