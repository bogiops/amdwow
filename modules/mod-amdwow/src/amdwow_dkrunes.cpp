#include "DBCStores.h"
#include "Player.h"
#include "ScriptMgr.h"
#include "Spell.h"
#include "SpellInfo.h"
#include "World.h"
#include <algorithm>
#include <atomic>

std::atomic<bool> gAmdwowDkAvoidedStrikePays{ false };   // set in amdwow_damage.cpp

namespace
{
    char const* const KEY = "amdwow_dkrunes";

    struct RunesBefore : DataMap::Base
    {
        uint8 ready = 0;   // the runes that were ready just before the last rune spell was paid
    };

    // Not the off-hand strike of Threat of Thassarian: it is of the same kind, but pays nothing, and it comes in the middle of the main hand's strike.
    bool PaysRunes(Player const* p, Spell* spell)
    {
        return p->getClass() == CLASS_DEATH_KNIGHT && spell->GetSpellInfo()->PowerType == POWER_RUNE && !spell->m_CastItem
            && !spell->IsTriggered() && !spell->HasTriggeredCastFlag(TRIGGERED_IGNORE_POWER_AND_REAGENT_COST);
    }

    bool Avoided(Spell* spell)
    {
        ObjectGuid target = spell->m_targets.GetUnitTargetGUID();
        auto const* hits = spell->GetUniqueTargetInfo();
        auto it = std::find_if(hits->begin(), hits->end(), [target](TargetInfo const& t) { return t.targetGUID == target; });
        return target && it != hits->end() && (it->missCondition == SPELL_MISS_DODGE || it->missCondition == SPELL_MISS_PARRY);
    }
}

class amdwow_dkrunes_player : public PlayerScript
{
public:
    amdwow_dkrunes_player() : PlayerScript("amdwow_dkrunes_player", { PLAYERHOOK_ON_SPELL_CAST }) { }

    // before the spell is paid
    void OnPlayerSpellCast(Player* p, Spell* spell, bool /*skipCheck*/) override
    {
        if (gAmdwowDkAvoidedStrikePays && PaysRunes(p, spell))
            p->CustomData.GetDefault<RunesBefore>(KEY)->ready = p->GetRunesState();
    }
};

class amdwow_dkrunes_spell : public AllSpellScript
{
public:
    amdwow_dkrunes_spell() : AllSpellScript("amdwow_dkrunes_spell", { ALLSPELLHOOK_ON_CAST }) { }

    // after the spell was paid (Spell::TakeRunePower, the side for "didn't hit") and sent: the rest of what a landed strike pays and gets
    void OnSpellCast(Spell* spell, Unit* caster, SpellInfo const* si, bool /*skipCheck*/) override
    {
        Player* p = caster ? caster->ToPlayer() : nullptr;
        if (!gAmdwowDkAvoidedStrikePays || !p || !PaysRunes(p, spell) || !Avoided(spell))
            return;
        RunesBefore const* before = p->CustomData.Get<RunesBefore>(KEY);
        SpellRuneCostEntry const* cost = sSpellRuneCostStore.LookupEntry(si->RuneCostID);
        if (!before || !cost)
            return;
        bool paid = false;
        for (uint8 i = 0; i < MAX_RUNES; ++i)
        {
            if (!(before->ready & (1 << i)) || p->GetRuneCooldown(i) != RUNE_MISS_COOLDOWN)
                continue;
            p->SetRuneCooldown(i, p->GetRuneBaseCooldown(i, false));
            if (p->GetCurrentRune(i) == RUNE_DEATH)
                p->RestoreBaseRune(i);
            paid = true;
        }
        if (!paid)   // a free cast
            return;
        p->ModifyPower(POWER_RUNIC_POWER, int32(cost->runePowerGain * sWorld->getRate(RATE_POWER_RUNICPOWER_INCOME)));
        p->ResyncRunes(MAX_RUNES);
    }
};

void AddAmdwowDkRunesScripts()
{
    new amdwow_dkrunes_player();
    new amdwow_dkrunes_spell();
}
