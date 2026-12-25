// AMDWoW custom bosses: stock boss spells that need a different target rule when one of our bosses casts them.
//
// 57407 "Surge of Power" (Malygos phase 3, 10-man). FOOTAGE: VoA NO.x BOSS casts it on its tank (0MupWsjy0nA 0:36-0:43, Oct 2010:
// "<Surge of Power>", white-blue beams, fixed -9169 ticks; iZcW_-0s3uc 12:06-12:30, Nov 2011) and ICC NO.3 BOSS shows its 3.0 s cast bar
// (xfire 2a4ada 4:52, 8:57). The core turns 57407 into an area spell (SpellInfoCorrections) and its stock script
// spell_eoe_ph3_surge_of_power keeps only the drake whose GUID Malygos' AI stored. For any other caster that GUID is empty, so the
// spell hit nobody. This script replaces the stock one in spell_script_names: Malygos keeps the stock rule unchanged,
// every other creature hits its current victim only.
#include "Creature.h"
#include "CreatureAI.h"
#include "ScriptMgr.h"
#include "SpellScript.h"

namespace
{
    constexpr uint32 NPC_MALYGOS_ENTRY = 28859;
    constexpr int32 MALYGOS_DATA_FIRST_SURGE_TARGET_GUID = 14; // boss_malygos.cpp DATA_FIRST_SURGE_TARGET_GUID
}

class spell_amdwow_surge_of_power : public SpellScript
{
    PrepareSpellScript(spell_amdwow_surge_of_power);

    bool Load() override
    {
        return GetCaster()->IsCreature();
    }

    void FilterTargets(std::list<WorldObject*>& targets)
    {
        Creature* caster = GetCaster()->ToCreature();
        ObjectGuid keep;
        if (caster->GetEntry() == NPC_MALYGOS_ENTRY)
        {
            if (caster->AI())
                keep = caster->AI()->GetGUID(MALYGOS_DATA_FIRST_SURGE_TARGET_GUID);
        }
        else if (Unit* victim = caster->GetVictim())
            keep = victim->GetGUID();

        targets.remove_if([keep](WorldObject* target)
        {
            return target->GetGUID() != keep;
        });
    }

    void Register() override
    {
        OnObjectAreaTargetSelect += SpellObjectAreaTargetSelectFn(spell_amdwow_surge_of_power::FilterTargets, EFFECT_0, TARGET_UNIT_SRC_AREA_ENEMY);
    }
};

void AddAmdwowBossSpellScripts()
{
    RegisterSpellScript(spell_amdwow_surge_of_power);
}
