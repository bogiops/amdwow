#include "Item.h"
#include "ItemTemplate.h"
#include "Player.h"
#include "ScriptMgr.h"
#include "Spell.h"
#include "SpellHistory.h"
#include "SpellInfo.h"
#include "WorldPacket.h"

namespace
{
    constexpr uint32 SPELL_RACIAL = 59752, SPELL_TRINKET = 42292;
    constexpr uint32 SHARED_MS = 2 * MINUTE * IN_MILLISECONDS;

    bool IsPvpTrinket(Item const* it)
    {
        for (_Spell const& s : it->GetTemplate()->Spells)
            if (s.SpellId == int32(SPELL_TRINKET) && s.SpellTrigger == ITEM_SPELLTRIGGER_ON_USE)
                return true;
        return false;
    }

    // a cooldown that is longer already stays; item: the trinket the cooldown is kept for (0 for the racial, or when none is worn)
    void Hold(Player* p, uint32 spell, uint32 item, uint32 ms)
    {
        if (p->GetSpellHistory()->GetRemainingCooldown(spell) >= ms)
            return;
        p->GetSpellHistory()->AddCooldown(spell, item, Milliseconds(ms));
        WorldPacket data;
        p->BuildCooldownPacket(data, SPELL_COOLDOWN_FLAG_NONE, spell, ms);
        p->SendDirectMessage(&data);
    }
}

class amdwow_sharedcooldown_player : public PlayerScript
{
public:
    amdwow_sharedcooldown_player() : PlayerScript("amdwow_sharedcooldown_player", { PLAYERHOOK_ON_SPELL_CAST, PLAYERHOOK_ON_EQUIP }) { }

    void OnPlayerSpellCast(Player* p, Spell* spell, bool /*skipCheck*/) override
    {
        uint32 id = spell->GetSpellInfo()->Id;
        if (id == SPELL_TRINKET && p->HasSpell(SPELL_RACIAL))
            Hold(p, SPELL_RACIAL, 0, SHARED_MS);
        else if (id == SPELL_RACIAL)
        {
            uint32 worn = 0;
            for (uint8 slot : { EQUIPMENT_SLOT_TRINKET1, EQUIPMENT_SLOT_TRINKET2 })
                if (Item* it = p->GetItemByPos(INVENTORY_SLOT_BAG_0, slot); it && IsPvpTrinket(it))
                    worn = it->GetEntry();
            Hold(p, SPELL_TRINKET, worn, SHARED_MS);
        }
    }

    // The core gives a trinket that is put on a 30 s cooldown, also in place of a longer one that came from another trinket or from the racial.
    void OnPlayerEquip(Player* p, Item* it, uint8 /*bag*/, uint8 /*slot*/, bool /*update*/) override
    {
        if (!p->HasSpell(SPELL_RACIAL) || !IsPvpTrinket(it))
            return;
        if (uint32 left = p->GetSpellHistory()->GetRemainingCooldown(SPELL_RACIAL))
            Hold(p, SPELL_TRINKET, it->GetEntry(), left);
    }
};

void AddAmdwowSharedCooldownScripts()
{
    new amdwow_sharedcooldown_player();
}
