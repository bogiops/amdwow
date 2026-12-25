// AMDWoW: shared spell-kind tests for module hooks.
#ifndef AMDWOW_SPELLKIND_H
#define AMDWOW_SPELLKIND_H

#include "SpellInfo.h"

namespace Amdwow
{
    // The core calls UnitScript::ModifyPeriodicDamageAurasTick for heal-over-time ticks too, with the HEAL amount in `damage`
    // (AuraEffect::HandlePeriodicHealAurasTick, SpellAuraEffects.cpp: the hook, then ModifyHealReceived on the same value).
    // Every module listener of that hook that means "harm" must skip these ticks.
    // True for the spells HandlePeriodicHealAurasTick runs for (periodic heal, percent-of-health regeneration) with no damage tick.
    inline bool IsHealTickSpell(SpellInfo const* si)
    {
        return si && (si->HasAura(SPELL_AURA_PERIODIC_HEAL) || si->HasAura(SPELL_AURA_OBS_MOD_HEALTH))
            && !si->HasAura(SPELL_AURA_PERIODIC_DAMAGE) && !si->HasAura(SPELL_AURA_PERIODIC_DAMAGE_PERCENT)
            && !si->HasAura(SPELL_AURA_PERIODIC_LEECH);
    }
}

#endif
