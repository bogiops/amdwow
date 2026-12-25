#include "amdwow_talentspells.h"
#include "DBCStores.h"
#include "Item.h"
#include "Log.h"
#include "Player.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include <algorithm>

namespace
{
    // Player::resetTalents takes only a temporary spell of a talent away, and one that was ever saved with the character is not temporary (a
    // removed entry that is learned again before the next save isn't either).
    void DropTaught(Player* p, TalentEntry const* t)
    {
        for (uint32 id : t->RankID)
            if (SpellInfo const* si = id ? sSpellMgr->GetSpellInfo(id) : nullptr)
                for (SpellEffectInfo const& e : si->GetEffects())
                    if (e.Effect == SPELL_EFFECT_LEARN_SPELL && e.TriggerSpell)
                    {
                        p->removeSpell(e.TriggerSpell, SPEC_MASK_ALL, false);
                        p->RemoveAurasDueToSpell(e.TriggerSpell, p->GetGUID());
                    }
    }

    // The core keeps such a spell in the book, in no spec, and Player::ApplyItemDependentAuras puts its passive back on with the next weapon or
    // shield all the same (e.g. Precision on rogues).
    void DropFromBook(Player* p, uint32 id)
    {
        PlayerSpellMap& book = p->GetSpellMap();
        auto it = book.find(id);
        if (it == book.end() || it->second->State == PLAYERSPELL_REMOVED || (it->second->specMask & SPEC_MASK_ALL))
            return;
        if (it->second->State == PLAYERSPELL_NEW || it->second->State == PLAYERSPELL_TEMPORARY)
        {
            delete it->second;
            book.erase(it);
        }
        else
            it->second->State = PLAYERSPELL_REMOVED;
    }
}

void Amdwow::TalentVariants::DropTalentLeftovers(Player* p)
{
    for (uint32 i = 0; i < sTalentStore.GetNumRows(); ++i)
    {
        TalentEntry const* t = sTalentStore.LookupEntry(i);
        TalentTabEntry const* tab = t ? sTalentTabStore.LookupEntry(t->TalentTab) : nullptr;
        if (!tab || !(tab->ClassMask & p->getClassMask()))
            continue;
        if (std::none_of(t->RankID.begin(), t->RankID.end(), [p](uint32 id) { return id && p->HasTalent(id, p->GetActiveSpec()); }))
            DropTaught(p, t);
        for (uint32 id : t->RankID)
        {
            if (!id || p->HasTalent(id, p->GetActiveSpec()))
                continue;
            if (p->HasSpell(id) || p->HasAura(id, p->GetGUID()))
            {
                p->removeSpell(id, SPEC_MASK_ALL, false);
                p->RemoveAurasDueToSpell(id, p->GetGUID());
                LOG_INFO("module", "AMDWoW talents: {} had spell {} of a talent it doesn't have, taken off", p->GetName(), id);
            }
            DropFromBook(p, id);
        }
    }
}

ObjectGuid Amdwow::TalentVariants::OffHandGuid(Player* p)
{
    Item* it = p->GetItemByPos(INVENTORY_SLOT_BAG_0, EQUIPMENT_SLOT_OFFHAND);
    return it ? it->GetGUID() : ObjectGuid::Empty;
}

void Amdwow::TalentVariants::AfterTalentChange(Player* p, ObjectGuid offHand)
{
    if (Item* it = p->GetItemByGuid(offHand); it && !it->IsEquipped())
        p->DestroyItem(it->GetBagSlot(), it->GetSlot(), true);
    if (p->getClass() == CLASS_SHAMAN && !p->HasTalent(16268, p->GetActiveSpec()))
        p->SetCanParry(false);
}
