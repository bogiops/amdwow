#include "amdwow_bots.h"
#include "amdwow_spellkind.h"
#include "Chat.h"
#include "ChatCommand.h"
#include "CommandScript.h"
#include "Config.h"
#include "DatabaseEnv.h"
#include "DBCStores.h"
#include "GameTime.h"
#include "ItemTemplate.h"
#include "ObjectMgr.h"
#include "Pet.h"
#include "Player.h"
#include "ScriptMgr.h"
#include "Spell.h"
#include "SpellAuraEffects.h"
#include "SpellAuras.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "SpellScript.h"
#include "StringFormat.h"
#include "Unit.h"
#include <algorithm>
#include <array>
#include <utility>
#include <atomic>
#include <chrono>
#include <cmath>
#include <map>
#include <memory>
#include <mutex>
#include <unordered_set>
#include <vector>
#include <unordered_map>

using namespace Acore::ChatCommands;

#include "AmdwowCoreHooks.h"
int32 AmdwowSpellDamageLast(Unit* attacker, Unit* victim, SpellInfo const* spellInfo, int32 damage);   // below
uint32 AmdwowLabHealPct(Player* p, SpellInfo const* si);
bool AmdwowHealScaled(SpellInfo const* si);
uint32 AmdwowLabAbsorbPct(Player* p);
bool AmdwowLabWeaponP1(Player* p);
bool AmdwowLabWeaponP1Peek(Player* p);
void AmdwowLabWeaponLine(Player* p, Unit* attacker, Unit* victim, SpellInfo const* si, int64 in);
float AmdwowLabDodgeAgi(Player const* p);
bool AmdwowLabParryLin(Player const* p);
void AmdwowLabHealNote(Player* p, SpellInfo const* si, uint32 stock, uint32 scaled, bool tick);
void AmdwowDuelLogHealStash(Unit* a, Unit* b, SpellInfo const* si, uint32 amount);

extern std::atomic<bool> gAmdwowDkAvoidedStrikePays;   // amdwow_dkrunes.cpp

namespace
{
    struct DamageRates
    {
        uint32 abilityPct = 800;   // direct spell / special-attack damage of players
        uint32 whitePct   = 100;   // auto-attack (melee + ranged autoshot)
        uint32 dotPct     = 100;   // periodic damage ticks
        uint32 pvpPct     = 100;   // extra factor when the victim is a player (applied on top), 100 = same rule in PvP
        uint32 pvpWhitePct = 100;
        uint32 pveWhitePct = 100;
        uint32 pvpCritResilCapPct = 33;
        uint32 pvpCritResilPets = 1;
        uint32 abilityLastStep = 1;
        uint32 dkSpellPctAdditive = 0;
        uint32 necrosisCanCrit = 1;
        uint32 dkSpellKApPermille = 0;
        uint32 dkTotOffhandPct = 3125;
        uint32 pvpCritResilFactorPct = 220;
        uint32 explosivePct = 33;
        uint32 intSpPct = 30;
        uint32 pvpResilCapPct = 75;
        uint32 dodgeAgiPerPct = 0;
        uint32 dodgeArcemuClass = 0;
        uint32 dodgeCapPct = 95, dodgeCapDkPct = 90;   // per-class dodge cap (see LoadRates)
        uint32 pvpExpertiseWhitePct = 25, pvpExpertiseStrikePct = 25;
        // dmg_dk_avoided_strike_pays: 0 = stock (see amdwow_dkrunes.cpp)
        bool dkAvoidedStrikePays = false;
        uint32 healXPct = 0;
        uint32 healClassMode = 0;
        uint32 healClassX[MAX_CLASSES] = { };
        uint32 intSpHidden = 1;
        uint32 petHpPct[4] = { 63, 63, 63, 63 };        // warlock demons, hunter pets, ghoul, Water Elemental
        uint32 petManaPerInt[2] = { 15, 15 };           // warlock demons, Water Elemental (hunter pets and the ghoul have no mana)
        uint32 parryLinear = 0;
        uint32 critCapPct = 1000, critCapDkPct = 1000;
        uint32 spellResistFixed = 2;
        // dmg_spell_binary_resist: 1 = as the core does it: resistance can stop a control spell, poison or the like (a "binary" spell) altogether;
        // 0 = as ArcEmu: resistance only takes its share of the damage, of these spells too. See BinaryResistRule.
        uint32 spellBinaryResist = 1;
        uint32 statPctAdditive = 0;   // 0 = stock AzerothCore (multiplies % stat auras), 1 = ArcEmu (adds them)
        uint32 pvpDotResilCapPct = 100;
        uint32 spellDotPct = 400;
        uint32 healthstonePct = 25;
    };
    // the heal spells of every Healthstone item (item_template spellid_2, 3.3.5 DB: Minor..Master, Improved Healthstone ranks,
    // Demonic and Fel)
    bool IsHealthstoneHeal(uint32 id)
    {
        switch (id)
        {
            case 6262: case 6263: case 5720: case 5723: case 11732:
            case 23468: case 23469: case 23470: case 23471: case 23472: case 23473: case 23474: case 23475: case 23476: case 23477:
            case 27235: case 27236: case 27237:
            case 47872: case 47873: case 47874: case 47875: case 47876: case 47877:
                return true;
            default:
                return false;
        }
    }
    DamageRates gRates;

    constexpr float ARC_BASE_DODGE[12] = { 0.f, 0.7580f, 0.6520f, -5.4500f, -0.5900f, 3.1830f, 0.6520f, 1.6750f, 3.4575f, 2.0350f, 0.f, -1.8720f };
    constexpr float ARC_DODGE_RATIO_80[12] = { 0.f, 32.0f, 27.0f, 27.0f, 22.2f, 27.0f, 27.0f, 27.0f, 27.0f, 27.0f, 0.f, 15.7059f };
    float ArcDodgeRatio(Player const* p)
    {
        uint8 c = p->getClass();
        if (!gRates.dodgeArcemuClass || p->GetLevel() < 80 || c >= 12 || AmdwowLabDodgeAgi(p) > 0.f)
            return 0.f;
        return ARC_DODGE_RATIO_80[c];
    }
    float DodgeByAgi(Player const* p, float n)
    {
        static const float base[MAX_CLASSES] = { 3.6640f, 3.4943f, -4.0873f, 2.0957f, 3.4178f, 3.6640f, 2.1080f, 3.6587f, 2.4211f, 0.f, 5.6097f };
        float const b = ArcDodgeRatio(p) > 0.f ? ARC_BASE_DODGE[p->getClass()] : base[(p->getClass() - 1) % MAX_CLASSES];
        float d = b + float(p->GetTotalAuraModifier(SPELL_AURA_MOD_DODGE_PERCENT))
            + (float(p->GetSkillValue(SKILL_DEFENSE)) - float(p->GetMaxSkillValueForLevel())) * 0.04f + p->GetRatingBonusValue(CR_DEFENSE_SKILL) * 0.04f
            + p->GetRatingBonusValue(CR_DODGE) + p->GetStat(STAT_AGILITY) / n;
        return std::max(d, 0.f);
    }
    float ParryLinear(Player const* p)
    {
        int32 str = 0;
        for (AuraEffect const* r : p->GetAuraEffectsByType(SPELL_AURA_MOD_RATING_FROM_STAT))
            if (r->GetMiscValue() & (1 << CR_PARRY))
                str += int32(CalculatePct(p->GetStat(Stats(r->GetMiscValueB())), r->GetAmount()));
        float rating = float(std::max<int32>(0, int32(p->GetUInt32Value(PLAYER_FIELD_COMBAT_RATING_1 + CR_PARRY)) - str));
        return std::max(0.f, 5.f + (float(p->GetSkillValue(SKILL_DEFENSE)) - float(p->GetMaxSkillValueForLevel())) * 0.04f
            + p->GetRatingBonusValue(CR_DEFENSE_SKILL) * 0.04f + float(p->GetTotalAuraModifier(SPELL_AURA_MOD_PARRY_PERCENT))
            + rating * p->GetRatingMultiplier(CR_PARRY));
    }
    // the core's parry roll asks here (Unit::GetUnitParryChance, for a player who can parry and holds a weapon)
    float ParryChance(Player const* p)
    {
        if (!p->CanParry())
            return p->GetRealParry();
        if ((gRates.parryLinear && p->getClass() == CLASS_DEATH_KNIGHT) || AmdwowLabParryLin(p))
            return ParryLinear(p);
        return p->GetRealParry();
    }
    float DodgeAgiFor(Player const* p)
    {
        float n = AmdwowLabDodgeAgi(p);
        if (n > 0.f)
            return n;
        if (float a = ArcDodgeRatio(p); a > 0.f)
            return a;
        return float(gRates.dodgeAgiPerPct);
    }
    // the core's dodge roll asks here (Unit::GetUnitDodgeChance); the core clamps the result at the class cap
    float DodgeChance(Player const* p)
    {
        float n = DodgeAgiFor(p);
        return n > 0.f ? DodgeByAgi(p, n) : p->GetRealDodge();
    }

    // what the attacker's expertise takes off dodge and off parry, in percent
    float ExpertisePct(Player const* attacker, Unit const* victim, WeaponAttackType attType, bool strike)
    {
        float stock = attacker->GetExpertiseDodgeOrParryReduction(attType);   // a quarter of a percent per point
        return victim->IsPlayer() ? stock * (strike ? gRates.pvpExpertiseStrikePct : gRates.pvpExpertiseWhitePct) / 25.0f : stock;
    }
    // the core's roll of a melee ability asks here (Unit::MeleeSpellHitResult)
    float StrikeExpertise(Player const* attacker, Unit const* victim, WeaponAttackType attType)
    {
        return ExpertisePct(attacker, victim, attType, true);
    }

    enum TuneKind : uint8 { TK_ALL = 0, TK_DAMAGE, TK_DIRECT, TK_DOT, TK_BLEED, TK_WHITE, TK_HEAL, TK_HOT, TK_ABSORB, TK_TAKEN, TK_PET, TK_INTSP, TK_COPY, TK_PVP_DIRECT, TK_PVP_WHITE, TK_PVP_DOT, TK_RATE, TK_MAX };
    bool DkSpellPctAdditive(Unit const* caster, SpellInfo const* spell, DamageEffectType type)
    {
        if (!caster || !spell || type != SPELL_DIRECT_DAMAGE || !caster->IsPlayer() || caster->getClass() != CLASS_DEATH_KNIGHT
            || spell->SpellFamilyName != SPELLFAMILY_DEATHKNIGHT)
            return false;
        if (spell->Id == 47632 || spell->Id == 51460)
            return true;
        uint32 first = spell->GetFirstRankSpell()->Id;
        return first == 45477 || first == 48721;
    }

    constexpr uint32 ITEM_PROC_CHANCE_PCT = 5;   // ArcEmu Player.cpp:4187
    enum ItemEffKind : uint8 { IEK_NONE, IEK_DAMAGE, IEK_DOT, IEK_HEAL, IEK_HOT, IEK_LEECH };
    struct ItemEff { ItemEffKind kind = IEK_NONE; float share = 0.0f; float tick = 1.0f; };
    std::unordered_map<uint32, std::array<ItemEff, MAX_SPELL_EFFECTS>> gItemSpells;
    inline bool ItemSpell(SpellInfo const* si) { return si && gItemSpells.count(si->Id); }

    inline bool ItemSpellDirect(SpellEffectInfo const& e) { return e.Effect == SPELL_EFFECT_SCHOOL_DAMAGE || e.Effect == SPELL_EFFECT_HEAL; }
    inline bool ItemSpellLeech(SpellEffectInfo const& e) { return e.Effect == SPELL_EFFECT_HEALTH_LEECH; }
    inline bool ItemSpellOverTime(SpellEffectInfo const& e)
    {
        return e.IsAura() && (e.ApplyAuraName == SPELL_AURA_PERIODIC_DAMAGE || e.ApplyAuraName == SPELL_AURA_PERIODIC_HEAL
            || e.ApplyAuraName == SPELL_AURA_PERIODIC_LEECH);
    }

    // ArcEmu's generic shares for one spell (HackFixes.cpp "SPELL COEFFICIENT SETTINGS"): direct = the share of a direct
    // damage / heal effect, overTime = the share of the whole over-time part (per tick = overTime x tick time / duration).
    // A negative value = ArcEmu sets none.
    void ArcemuGenericShare(SpellInfo const* si, float& direct, float& overTime, float& cast)
    {
        direct = overTime = -1.0f;
        cast = float(std::clamp<int32>(int32(si->CalcCastTime()), 1500, 7000)) / 3500.0f;   // :931-938
        bool dot = false, dd = false, aoe = false, extra = false;
        for (uint8 i = 0; i < MAX_SPELL_EFFECTS; ++i)
        {
            SpellEffectInfo const& e = si->Effects[i];
            if (ItemSpellOverTime(e))
                dot = true;                                                                    // :943-953
            if (ItemSpellDirect(e))
                dd = true;                                                                     // :956-975
            else if (e.IsAura() && e.ApplyAuraName == SPELL_AURA_PERIODIC_TRIGGER_SPELL && e.TriggerSpell)
                if (SpellInfo const* t = sSpellMgr->GetSpellInfo(e.TriggerSpell))
                    if (ItemSpellDirect(t->Effects[i]))
                        dd = true;
            for (uint32 t : { uint32(e.TargetA.GetTarget()), uint32(e.TargetB.GetTarget()) })  // :977-1028, ArcEmu Spell.h:1339-1391
                switch (t)
                {
                    case 8: case 15: case 16: case 20: case 22: case 24: case 28: case 29: case 30: case 31: case 37: case 55: case 65: case 75:
                        aoe = true;
                        break;
                    default:
                        break;
                }
            if (!e.Effect)
                continue;
            switch (e.Effect)                                                                  // :1036-1072
            {
                case SPELL_EFFECT_SCHOOL_DAMAGE: case SPELL_EFFECT_ENVIRONMENTAL_DAMAGE: case SPELL_EFFECT_HEALTH_LEECH:
                case SPELL_EFFECT_WEAPON_DAMAGE_NOSCHOOL: case SPELL_EFFECT_ADD_EXTRA_ATTACKS: case SPELL_EFFECT_WEAPON_PERCENT_DAMAGE:
                case SPELL_EFFECT_POWER_BURN: case SPELL_EFFECT_ATTACK: case SPELL_EFFECT_HEAL: case SPELL_EFFECT_HEAL_MAX_HEALTH:
                case SPELL_EFFECT_DUMMY:
                    continue;
                default:
                    break;
            }
            switch (e.ApplyAuraName)
            {
                case SPELL_AURA_PERIODIC_DAMAGE: case SPELL_AURA_PROC_TRIGGER_DAMAGE: case SPELL_AURA_PERIODIC_DAMAGE_PERCENT:
                case SPELL_AURA_POWER_BURN: case SPELL_AURA_PERIODIC_HEAL: case SPELL_AURA_MOD_INCREASE_HEALTH:
                case SPELL_AURA_PERIODIC_HEALTH_FUNNEL: case SPELL_AURA_DUMMY:
                    continue;
                default:
                    break;
            }
            extra = true;
        }
        float dur = float(std::max(si->GetDuration(), 0));
        if (si->ChannelInterruptFlags)                                                         // :1075-1090
            overTime = std::clamp(dur, 1500.0f, 7000.0f) / 3500.0f;
        else if (dd && !dot)                                                                   // :1092-1099
            direct = cast;
        else if (dot && !dd)                                                                   // :1102-1110
            overTime = dur / 15000.0f;
        else if (dd && dot)                                                                    // :1115-1132
        {
            float toOverTime = (dur / 15000.0f) / ((dur / 15000.0f) + cast);
            direct = cast * (1.0f - toOverTime);
            overTime = (dur / 15000.0f) * toOverTime;
        }
        float mod = (extra ? 0.95f : 1.0f) * (aoe ? 0.5f : 1.0f);
        if (direct >= 0.0f) direct *= mod;
        if (overTime >= 0.0f) overTime *= mod;
    }

    void ItemSpellWalk(uint32 id, uint8 depth, std::unordered_set<uint32>& seen)
    {
        if (!id || depth > 4 || !seen.insert(id).second)
            return;
        SpellInfo const* si = sSpellMgr->GetSpellInfo(id);
        if (!si)
            return;
        for (uint8 i = 0; i < MAX_SPELL_EFFECTS; ++i)
        {
            SpellEffectInfo const& e = si->Effects[i];
            if (si->SpellFamilyName == SPELLFAMILY_GENERIC && (ItemSpellDirect(e) || ItemSpellLeech(e) || ItemSpellOverTime(e)))
                gItemSpells[id];
            ItemSpellWalk(e.TriggerSpell, depth + 1, seen);
        }
    }

    inline bool ArcemuNoSpellPowerClass(Player const* p)   // ArcEmu Unit.cpp:5134-5146, Spell.cpp:5055-5057
    {
        switch (p->getClass())
        {
            case CLASS_WARRIOR: case CLASS_ROGUE: case CLASS_DEATH_KNIGHT: case CLASS_HUNTER:
                return true;
            default:
                return false;
        }
    }

    // A tick from the ground (Consecration, Flamestrike, Explosive Trap): the core adds attack power and spell power only AFTER its periodic hook, so
    // the module's part (taken rows, rates, resilience) waits for the whole tick. Otherwise it sees only the bare base.
    bool GroundTick(SpellInfo const* si)
    {
        if (!si || si->HasAttribute(SPELL_ATTR3_IGNORE_CASTER_MODIFIERS))   // no bonus comes after the hook
            return false;
        for (SpellEffectInfo const& e : si->Effects)
            if (e.Effect == SPELL_EFFECT_PERSISTENT_AREA_AURA && e.ApplyAuraName == SPELL_AURA_PERIODIC_DAMAGE)
                return true;
        return false;
    }
    void PeriodicTick(Unit* target, Unit* attacker, uint32& damage, SpellInfo const* spellInfo);
    bool ItemSpellBonusDone(Unit* caster, Unit* victim, SpellInfo const* si, uint8 effIndex, bool heal, bool dot, uint32 base, uint32 stack, uint32& result);

    // The core's question (gAmdwowSpellBonusDone)
    bool SpellBonusDone(Unit* caster, Unit* victim, SpellInfo const* si, uint8 effIndex, bool heal, bool dot, uint32 base, uint32 stack, uint32& result)
    {
        static thread_local bool inGroundTick = false;
        if (heal || !dot || inGroundTick || !GroundTick(si))
            return ItemSpellBonusDone(caster, victim, si, effIndex, heal, dot, base, stack, result);
        inGroundTick = true;
        result = caster->SpellDamageBonusDone(victim, si, base, DOT, effIndex, 0.0f, stack);   // the core's own bonus, as it asked for
        inGroundTick = false;
        PeriodicTick(victim, caster, result, si);
        return true;
    }

    // the "done" side of an item spell effect cast by a player
    bool ItemSpellBonusDone(Unit* caster, Unit* victim, SpellInfo const* si, uint8 effIndex, bool heal, bool /*dot*/, uint32 base, uint32 stack, uint32& result)
    {
        Player* p = caster ? caster->ToPlayer() : nullptr;
        if (!p || !si || effIndex >= MAX_SPELL_EFFECTS)
            return false;
        auto it = gItemSpells.find(si->Id);
        if (it == gItemSpells.end())
            return false;
        ItemEff const& e = it->second[effIndex];
        bool melee = ArcemuNoSpellPowerClass(p);
        float out = float(base);
        switch (e.kind)
        {
            case IEK_DAMAGE:
            case IEK_DOT:
            {
                if (heal)
                    return false;
                if (melee)
                    break;                                                       // the whole bonus is 0
                float plus = float(p->SpellBaseDamageBonusDone(si->GetSchoolMask()))
                    + float(base) * (p->SpellPctDamageModsDone(victim, si, e.kind == IEK_DOT ? DOT : SPELL_DIRECT_DAMAGE) - 1.0f);
                if (plus > 0.0f)
                    plus *= e.share;                                             // Unit.cpp:5162-5187
                if (e.kind == IEK_DOT)
                    plus *= e.tick * float(std::max<uint32>(stack, 1));          // SpellAuras.cpp:1820
                out += plus;
                break;
            }
            case IEK_HEAL:
            case IEK_HOT:
            {
                if (!heal)
                    return false;
                float bonus = (melee && e.kind == IEK_HEAL) ? 0.0f : float(p->SpellBaseHealingBonusDone(si->GetSchoolMask()));
                bonus *= e.share;
                if (e.kind == IEK_HOT)
                    bonus *= e.tick * float(std::max<uint32>(stack, 1));
                out = (out + bonus) * p->SpellPctHealingModsDone(victim, si, e.kind == IEK_HOT ? DOT : HEAL);
                break;
            }
            default:
                return false;                                                    // not an effect of the rule: stock
        }
        result = uint32(std::max(out, 0.0f));
        return true;
    }

    // The core's question (gAmdwowHealthLeech): an item spell's leech cast by a player, done the ArcEmu way
    // (SpellEffects.cpp:1196-1222). The damage and the heal are still shown to the client, as stock does
    // (ArcEmu sends neither).
    bool ItemSpellLeechHit(Unit* caster, Unit* target, SpellInfo const* si, int32 damage)
    {
        if (!caster || !caster->IsPlayer() || !target || !ItemSpell(si) || damage <= 0)
            return false;
        uint32 dmg = uint32(damage);
        uint32 gain = std::min(dmg, target->GetHealth());
        caster->SendSpellNonMeleeDamageLog(target, si, dmg, si->GetSchoolMask(), 0, 0, false, 0);
        Unit::DealDamage(caster, target, dmg, nullptr, SPELL_DIRECT_DAMAGE, si->GetSchoolMask(), si, true);
        if (caster->IsAlive() && gain)
        {
            HealInfo healInfo(caster, caster, gain, si, si->GetSchoolMask());
            caster->HealBySpell(healInfo);
        }
        return true;
    }

    // Builds the set and its shares. Called once from StartupSpellRules.
    void StartupItemSpellRule()
    {
        std::unordered_set<uint32> seen;
        uint32 procEntries = 0;
        for (auto const& [entry, proto] : *sObjectMgr->GetItemTemplateStore())
            for (_Spell const& sp : proto.Spells)
            {
                if (sp.SpellId <= 0)
                    continue;
                if (sp.SpellTrigger == ITEM_SPELLTRIGGER_ON_EQUIP || sp.SpellTrigger == ITEM_SPELLTRIGGER_CHANCE_ON_HIT)
                    ItemSpellWalk(uint32(sp.SpellId), 0, seen);
                if (sp.SpellTrigger == ITEM_SPELLTRIGGER_CHANCE_ON_HIT)
                {
                    // Proc RATE: the core's own roll for this entry is switched off (a negative rate gives chance 0,
                    // Player.cpp:7508-7512 + Unit.cpp:10409) and ItemHitProcs below rolls instead. Only the loaded item
                    // template is changed; no spell data, nothing the client sees.
                    const_cast<_Spell&>(sp).SpellPPMRate = -1.0f;
                    ++procEntries;
                }
            }
        for (uint32 i = 0; i < sSpellItemEnchantmentStore.GetNumRows(); ++i)
            if (SpellItemEnchantmentEntry const* en = sSpellItemEnchantmentStore.LookupEntry(i))
                for (uint8 k = 0; k < MAX_SPELL_ITEM_ENCHANTMENT_EFFECTS; ++k)
                    if (en->type[k] == ITEM_ENCHANTMENT_TYPE_COMBAT_SPELL || en->type[k] == ITEM_ENCHANTMENT_TYPE_EQUIP_SPELL)
                        ItemSpellWalk(en->spellid[k], 0, seen);
        uint32 leeches = 0, fixed = 0, fallback = 0, rows = 0, noBonusFlag = 0;
        for (auto& [id, effs] : gItemSpells)
        {
            SpellInfo const* w = sSpellMgr->GetSpellInfo(id);
            if (sSpellMgr->GetSpellBonusData(id))
                ++rows;
            if (w->HasAttribute(SPELL_ATTR3_IGNORE_CASTER_MODIFIERS))
                ++noBonusFlag;
            float direct, overTime, cast;
            ArcemuGenericShare(w, direct, overTime, cast);
            float dur = float(std::max(w->GetDuration(), 0));
            for (uint8 i = 0; i < MAX_SPELL_EFFECTS; ++i)
            {
                SpellEffectInfo const& e = w->Effects[i];
                ItemEff& o = effs[i];
                o = ItemEff();
                if (ItemSpellLeech(e))
                {
                    o.kind = IEK_LEECH;
                    ++leeches;
                    continue;
                }
                bool heal = e.Effect == SPELL_EFFECT_HEAL || (e.IsAura() && e.ApplyAuraName == SPELL_AURA_PERIODIC_HEAL);
                if (ItemSpellDirect(e))
                {
                    o.kind = heal ? IEK_HEAL : IEK_DAMAGE;
                    o.share = direct >= 0.0f ? direct : (heal ? 1.0f : cast);    // Spell.cpp:5075-5079 / Unit.cpp:5182-5186
                    ++(direct >= 0.0f ? fixed : fallback);
                }
                else if (ItemSpellOverTime(e))
                {
                    o.kind = heal ? IEK_HOT : IEK_DOT;
                    o.share = overTime >= 0.0f ? overTime : (heal ? 1.0f : cast);    // SpellAuras.cpp:2198 / Unit.cpp:5182-5186
                    ++(overTime >= 0.0f ? fixed : fallback);
                    if (heal)   // SpellAuras.cpp:2233-2248: / ticks; no duration = the full bonus each tick
                        o.tick = (dur > 0.0f && e.Amplitude && uint32(dur) / e.Amplitude) ? 1.0f / float(uint32(dur) / e.Amplitude) : (dur > 0.0f ? 0.0f : 1.0f);
                    else        // SpellAuras.cpp:1818-1820: x tick time / duration; no duration = no bonus
                        o.tick = dur > 0.0f ? float(e.Amplitude) / dur : 0.0f;
                }
            }
        }
        gAmdwowSpellBonusDone = &SpellBonusDone;
        gAmdwowHealthLeech = &ItemSpellLeechHit;
        LOG_INFO("module", "AMDWoW damage: item-triggered spells: {} generic spells from item equip / chance-on-hit spells and enchantments; no server rate; {} leech effects deal and heal their rolled value; {} effects on ArcEmu's fixed share, {} on its fallback (cast-time share for damage, full healing power for heals); {} spells had a spell_bonus_data row (unused for players), {} carry the no-caster-modifiers flag (stay without bonus); no bonus for warrior, rogue, death knight, hunter",
                 gItemSpells.size(), leeches, fixed, fallback, rows, noBonusFlag);
        LOG_INFO("module", "AMDWoW damage: item chance-on-hit spells: flat {} % on melee attacks, one roll per item and spell, none on ranged attacks ({} spell lines of items)",
                 ITEM_PROC_CHANCE_PCT, procEntries);
    }

    // Proc RATE, the roll (ArcEmu: a flat 5 % of melee attacks for every chance-on-hit spell of an equipped item, Player.cpp:
    // 4185-4187; a melee hit of either hand and a melee-class spell hit carry the melee flag, Unit.cpp:3559-3562, Object.cpp:
    // 1652-1656; a ranged hit does not). The core calls OnPlayerCanCastItemCombatSpell once per equipped item it would handle
    // for a hit, and each call rolls for that item's spells. The core's own roll for these spells is off (StartupItemSpellRule).
    // Item enchantment procs are not touched.
    void ItemHitProcs(Player* player, Unit* target, WeaponAttackType attType, uint32 procVictim, Item* calledFor)
    {
        if (attType == RANGED_ATTACK || !(procVictim & PROC_FLAG_TAKEN_DAMAGE) || !target || !calledFor || calledFor->IsBroken())
            return;
        // One roll per chance-on-hit spell of THIS item: the core calls this hook once per item it handles for the hit (a weapon
        // only for the hand that struck, Player.cpp:7441-7474), so two identical items roll twice (AzerothCore stock, ArcEmu 2010).
        for (_Spell const& sp : calledFor->GetTemplate()->Spells)
        {
            if (sp.SpellId <= 0 || sp.SpellTrigger != ITEM_SPELLTRIGGER_CHANCE_ON_HIT)
                continue;
            if (!roll_chance_i(ITEM_PROC_CHANCE_PCT))
                continue;
            if (!target->IsAlive() || !player->IsAlive())
                break;
            SpellInfo const* si = sSpellMgr->GetSpellInfo(uint32(sp.SpellId));
            if (si && sScriptMgr->OnCastItemCombatSpell(player, target, si, calledFor))
                player->CastSpell(target, uint32(sp.SpellId), TriggerCastFlags(TRIGGERED_FULL_MASK & ~TRIGGERED_IGNORE_SPELL_AND_CATEGORY_CD), calledFor);
        }
    }


    void StartupSpellRules()
    {
        static bool done = false;
        if (done)
            return;
        done = true;
        DamageRates const r = gRates;
        if (r.necrosisCanCrit)
            if (SpellInfo const* si = sSpellMgr->GetSpellInfo(51460))
            {
                SpellInfo* w = const_cast<SpellInfo*>(si);
                w->AttributesEx2 &= ~SPELL_ATTR2_CANT_CRIT;
                w->DmgClass = SPELL_DAMAGE_CLASS_MAGIC;
                w->SetCritCapable(true);
                gAmdwowPlainCritSpell = 51460;
            }
        LOG_INFO("module", "AMDWoW damage: Necrosis {} (dmg_necrosis_can_crit)", r.necrosisCanCrit ? "can crit, exactly x1.5" : "cannot crit (stock)");
        StartupItemSpellRule();
    }

    bool TotOffhandStrike(uint32 id)
    {
        return id == 66188 || (id >= 66950 && id <= 66953)     // Death Strike
            || id == 66196 || (id >= 66958 && id <= 66962)     // Frost Strike
            || id == 66198 || (id >= 66972 && id <= 66974)     // Obliterate
            || id == 66215 || (id >= 66975 && id <= 66979)     // Blood Strike
            || id == 66216 || (id >= 66988 && id <= 66992)     // Plague Strike
            || id == 66217;                                    // Rune Strike
    }

    bool WeaponDamageSpell(SpellInfo const* si)
    {
        for (uint8 i = 0; i < MAX_SPELL_EFFECTS; ++i)
            if (si->Effects[i].Effect == SPELL_EFFECT_WEAPON_DAMAGE || si->Effects[i].Effect == SPELL_EFFECT_WEAPON_DAMAGE_NOSCHOOL
                || si->Effects[i].Effect == SPELL_EFFECT_NORMALIZED_WEAPON_DMG || si->Effects[i].Effect == SPELL_EFFECT_WEAPON_PERCENT_DAMAGE)
                return true;
        return false;
    }

    char const* const TUNE_KIND_NAMES[TK_MAX] = { "all", "damage", "direct", "dot", "bleed", "white", "heal", "hot", "absorb", "taken", "pet", "intsp", "copy", "pdirect", "pwhite", "pdot", "rate" };
    struct TuneRow { uint8 cls = 0; uint8 spec = 3; uint32 spell = 0; uint8 kind = TK_ALL; uint32 pct = 100; std::string note; };
    struct TuneSet { std::vector<TuneRow> rows; bool needSpec = false; std::unordered_set<uint32> copied; };
    std::shared_ptr<TuneSet const> gTune = std::make_shared<TuneSet>();
    std::mutex gTuneLock;   // guards the pointer only; a reload builds a new set and swaps it in, readers keep their copy
    std::atomic<bool> gTuneAny{ false };   // fast path: no rows -> no lock on every hit

    std::shared_ptr<TuneSet const> CurrentTune()
    {
        std::lock_guard<std::mutex> l(gTuneLock);
        return gTune;
    }

    bool KindMatches(uint8 rowKind, uint8 hitKind)
    {
        if (rowKind == hitKind)
            return true;
        if (rowKind == TK_ALL)
            return hitKind != TK_TAKEN && hitKind != TK_INTSP && hitKind < TK_PVP_DIRECT;   // pvp kinds: only their own rows   // intsp rows only change the Intellect -> spell power share
        return rowKind == TK_DAMAGE && ((hitKind >= TK_DIRECT && hitKind <= TK_WHITE) || hitKind == TK_PET);
    }

    // The core marks these spells once, when it loads them, and reads the mark in three places: in the hit roll, where resistance adds a chance to
    // resist the whole spell (WorldObject::MagicSpellHitResult, with GetEffectiveResistChance), and in Unit::CalcAbsorbResist, which leaves the damage of a
    // marked spell whole. Without the mark the spell lands and its damage loses the resisted share like any other. Talents and items against a mechanic or a debuff type stay.
    // The mark belongs to the spell, so it counts for creatures too. Runs in the world thread at the start and at ".amdwow damage reload".
    void BinaryResistRule(bool stock)
    {
        static std::vector<SpellInfo*> const marked = []
        {
            std::vector<SpellInfo*> v;
            for (uint32 id = 0; id < sSpellMgr->GetSpellInfoStoreSize(); ++id)
                if (SpellInfo const* si = sSpellMgr->GetSpellInfo(id); si && si->HasAttribute(SPELL_ATTR0_CU_BINARY_SPELL))
                    v.push_back(const_cast<SpellInfo*>(si));
            return v;
        }();
        for (SpellInfo* si : marked)
            if (stock)
                si->AttributesCu |= SPELL_ATTR0_CU_BINARY_SPELL;
            else
                si->AttributesCu &= ~SPELL_ATTR0_CU_BINARY_SPELL;
        LOG_INFO("module", "AMDWoW damage: resistance {} (dmg_spell_binary_resist {})", stock
            ? "can stop a control spell altogether, stock" : "never stops a control spell, it only cuts damage", stock ? 1 : 0);
        LOG_INFO("module", "AMDWoW spells that count as control spells for resistance: {}", marked.size());
    }

    void LoadRates()
    {
        DamageRates r;
        if (QueryResult q = WorldDatabase.Query("SELECT name, value FROM amdwow_setting WHERE name LIKE 'dmg\\_%'"))
        {
            do
            {
                Field* f = q->Fetch();
                std::string n = f[0].Get<std::string>();
                uint32 v = uint32(std::max<int32>(0, f[1].Get<int32>()));
                if (n == "dmg_ability_pct") r.abilityPct = v;
                else if (n == "dmg_white_pct") r.whitePct = v;
                else if (n == "dmg_dot_pct") r.dotPct = v;
                else if (n == "dmg_pvp_pct") r.pvpPct = v;
                else if (n == "dmg_pvp_white_pct") r.pvpWhitePct = v;
                else if (n == "dmg_pve_white_pct") r.pveWhitePct = v;
                else if (n == "dmg_pvp_crit_resil_cap_pct") r.pvpCritResilCapPct = std::min<uint32>(v, 100);
                else if (n == "dmg_ability_last_step") r.abilityLastStep = v ? 1 : 0;
                else if (n == "dmg_dk_spell_pct_additive") r.dkSpellPctAdditive = v ? 1 : 0;
                else if (n == "dmg_necrosis_can_crit") r.necrosisCanCrit = v ? 1 : 0;
                else if (n == "dmg_dk_spell_k_ap_permille") r.dkSpellKApPermille = std::min<uint32>(v, 5000);
                else if (n == "dmg_dk_tot_offhand_pct") r.dkTotOffhandPct = std::min<uint32>(v, 10000);
                else if (n == "dmg_pvp_crit_resil_pets") r.pvpCritResilPets = v ? 1 : 0;
                else if (n == "dmg_pvp_crit_resil_factor_pct") r.pvpCritResilFactorPct = std::min<uint32>(v, 400);
                else if (n == "dmg_explosive_shot_pct") r.explosivePct = v;
                else if (n == "dmg_int_sp_pct") r.intSpPct = v;
                else if (n == "dmg_int_sp_hidden") r.intSpHidden = v ? 1 : 0;
                else if (n == "dmg_spell_dot_pct") r.spellDotPct = v;
                else if (n == "dmg_pvp_resil_cap_pct") r.pvpResilCapPct = std::min<uint32>(v, 100);
                else if (n == "dmg_dodge_cap_pct") r.dodgeCapPct = std::min<uint32>(v, 100);
                else if (n == "dmg_pvp_expertise_white_pct") r.pvpExpertiseWhitePct = std::min<uint32>(v, 400);
                else if (n == "dmg_pvp_expertise_strike_pct") r.pvpExpertiseStrikePct = std::min<uint32>(v, 400);
                else if (n == "dmg_dk_avoided_strike_pays") r.dkAvoidedStrikePays = v != 0;
                else if (n == "dmg_dodge_agi_per_pct") r.dodgeAgiPerPct = std::min<uint32>(v, 100000);
                else if (n == "dmg_dodge_arcemu_class") r.dodgeArcemuClass = v ? 1 : 0;
                else if (n == "dmg_heal_x_pct") r.healXPct = std::min<uint32>(v, 2000);
                else if (n == "dmg_heal_class_mode") r.healClassMode = v ? 1 : 0;
                else if (n.rfind("dmg_heal_class_x_", 0) == 0)
                {
                    uint32 cls = uint32(std::atoi(n.c_str() + 17));
                    if (cls > 0 && cls < MAX_CLASSES) r.healClassX[cls] = std::min<uint32>(v, 20);
                }
                else if (n == "dmg_pet_hp_pct_warlock") r.petHpPct[0] = std::min<uint32>(v, 1000);
                else if (n == "dmg_pet_hp_pct_hunter") r.petHpPct[1] = std::min<uint32>(v, 1000);
                else if (n == "dmg_pet_hp_pct_ghoul") r.petHpPct[2] = std::min<uint32>(v, 1000);
                else if (n == "dmg_pet_hp_pct_water") r.petHpPct[3] = std::min<uint32>(v, 1000);
                else if (n == "dmg_pet_mana_per_int_warlock") r.petManaPerInt[0] = std::min<uint32>(v, 1000);
                else if (n == "dmg_pet_mana_per_int_water") r.petManaPerInt[1] = std::min<uint32>(v, 1000);
                else if (n == "dmg_parry_linear") r.parryLinear = v ? 1 : 0;
                else if (n == "dmg_dodge_cap_dk_pct") r.dodgeCapDkPct = std::min<uint32>(v, 100);
                else if (n == "dmg_crit_cap_pct") r.critCapPct = v;
                else if (n == "dmg_crit_cap_dk_pct") r.critCapDkPct = v;
                else if (n == "dmg_spell_resist_fixed") r.spellResistFixed = std::min<uint32>(v, 2);
                else if (n == "dmg_spell_binary_resist") r.spellBinaryResist = v ? 1 : 0;
                else if (n == "dmg_healthstone_pct") r.healthstonePct = std::min<uint32>(v, 100);
                else if (n == "dmg_stat_pct_additive") r.statPctAdditive = v ? 1 : 0;
                else if (n == "dmg_pvp_dot_resil_cap_pct") r.pvpDotResilCapPct = std::min<uint32>(v, 100);
            } while (q->NextRow());
        }
        gRates = r;
        gAmdwowDodgeChance = &DodgeChance;
        gAmdwowParryChance = &ParryChance;
        gAmdwowStrikeExpertise = &StrikeExpertise;
        LOG_INFO("module", "AMDWoW damage: dodge per Agility {} (dmg_dodge_agi_per_pct; 0 = stock dodge)", r.dodgeAgiPerPct);
        LOG_INFO("module", "AMDWoW damage: dodge {} (dmg_dodge_arcemu_class)", r.dodgeArcemuClass
            ? "of level-80 players = ArcEmu 2010 per-class base + Agility / (warrior 32, rogue 22.2, druid 15.7059, others 27)" : "per class: off");
        LOG_INFO("module", "AMDWoW damage: one expertise between players takes {:.2f} % off dodge and parry of a white swing (dmg_pvp_expertise_white_pct), {:.2f} % of a melee ability (dmg_pvp_expertise_strike_pct); 25 = stock",
                 r.pvpExpertiseWhitePct / 100.0f, r.pvpExpertiseStrikePct / 100.0f);
        gAmdwowDkAvoidedStrikePays = r.dkAvoidedStrikePays;
        LOG_INFO("module", "AMDWoW damage: a dodged or parried death knight strike {} (dmg_dk_avoided_strike_pays {}); 0 = stock",
                 r.dkAvoidedStrikePays ? "costs its runes and gives its runic power" : "gives its runes back after 1.5 s", uint32(r.dkAvoidedStrikePays));
        LOG_INFO("module", "AMDWoW damage: player heals {} % (dmg_heal_x_pct; 0 or 100 = stock and tune rows)", r.healXPct);
        if (r.healClassMode)
            LOG_INFO("module", "AMDWoW damage: heals by class (dmg_heal_class_mode 1, replaces dmg_heal_x_pct): direct heals warrior x{}, paladin x{}, hunter x{}, rogue x{}, priest x{}, death knight x{}, shaman x{}, mage x{}, warlock x{}, druid x{}; heal-over-time ticks x1, percent heals and leeches x1 (0 or 1 = stock)",
                     r.healClassX[1], r.healClassX[2], r.healClassX[3], r.healClassX[4], r.healClassX[5], r.healClassX[6], r.healClassX[7], r.healClassX[8], r.healClassX[9], r.healClassX[11]);
        else
            LOG_INFO("module", "AMDWoW damage: heals by class off (dmg_heal_class_mode 0): dmg_heal_x_pct applies to direct heals and ticks");
        LOG_INFO("module", "AMDWoW damage: pet rule health {} / {} / {} / {} % (warlock, hunter, ghoul, Water Elemental; 0 or 100 = stock), mana per Intellect {} / {} (warlock, Water Elemental; 0 = stock)",
                 r.petHpPct[0], r.petHpPct[1], r.petHpPct[2], r.petHpPct[3], r.petManaPerInt[0], r.petManaPerInt[1]);
        LOG_INFO("module", "AMDWoW damage: death knight parry linear {} (dmg_parry_linear; 0 = stock parry)", r.parryLinear);
        gAmdwowPvpResilienceCap = float(r.pvpResilCapPct);
        gAmdwowPvpCritResilienceCap = float(r.pvpCritResilCapPct);
        gAmdwowPvpCritResilienceFactor = float(r.pvpCritResilFactorPct) / 100.0f;
        gAmdwowPvpCritResiliencePets = r.pvpCritResilPets != 0;
        gAmdwowSpellDamageLast = &AmdwowSpellDamageLast;   // checks dmg_ability_last_step itself (it has its own core call)
        gAmdwowSpellPctAdditive = r.dkSpellPctAdditive ? &DkSpellPctAdditive : nullptr;
        LOG_INFO("module", "AMDWoW damage: death knight Icy Touch / Death Coil / Blood Boil flat bonus K = {:.3f} x attack power "
                 "(dmg_dk_spell_k_ap_permille {}, 0 = off)", r.dkSpellKApPermille / 1000.0f, r.dkSpellKApPermille);
        LOG_INFO("module", "AMDWoW damage: death knight Icy Touch / Death Coil / Blood Boil / Necrosis percent damage auras {} (dmg_dk_spell_pct_additive)",
                 r.dkSpellPctAdditive ? "SUMMED into one percent" : "multiplied (stock)");
        LOG_INFO("module", "AMDWoW damage: ability / spell rate applied {} (dmg_ability_last_step)", r.abilityLastStep ? "as the LAST step (after crit, armor, resilience, absorb, resist)" : "at the stock place (first)");
        LOG_INFO("module", "AMDWoW damage: a crit from a player loses {:.2f} x the victim's resilience % (dmg_pvp_crit_resil_factor_pct; 220 = stock, 200 = ArcEmu), pets and totems {} (dmg_pvp_crit_resil_pets)", float(r.pvpCritResilFactorPct) / 100.0f, r.pvpCritResilPets ? "cut by their owner's" : "not cut");
        gAmdwowSpellResistFixed = uint8(r.spellResistFixed);
        LOG_INFO("module", "AMDWoW damage: spell resists of players {} (dmg_spell_resist_fixed; 0 = stock buckets, 1 = fixed share + full-resist roll, 2 = fixed share only)",
            r.spellResistFixed == 0 ? "in random buckets" : r.spellResistFixed == 1 ? "FIXED share + full-resist roll" : "FIXED share only");
        BinaryResistRule(r.spellBinaryResist != 0);
        gAmdwowStatPctAdditive = r.statPctAdditive != 0;
        LOG_INFO("module", "AMDWoW damage: stat % auras {} (dmg_stat_pct_additive; 0 = stock multiply, 1 = ArcEmu add)", r.statPctAdditive ? "ADD" : "multiply");
        LOG_INFO("module", "AMDWoW damage: resilience cuts periodic damage on players by its % up to {} % (dmg_pvp_dot_resil_cap_pct, 0 = off)",
            r.pvpDotResilCapPct);
        bool limits = sConfigMgr->GetOption<bool>("Stats.Limits.Enable", false);
        for (uint8 c = 0; c < MAX_CLASSES; ++c)
            gAmdwowDodgeCap[c] = !limits ? 1000.0f : float(c == CLASS_DEATH_KNIGHT ? r.dodgeCapDkPct : r.dodgeCapPct);
        LOG_INFO("module", "AMDWoW damage: player dodge cap {:.2f} % (sheet and hit rolls), death knights {:.2f} %",
            gAmdwowDodgeCap[CLASS_WARRIOR], gAmdwowDodgeCap[CLASS_DEATH_KNIGHT]);

        auto tune = std::make_shared<TuneSet>();
        if (QueryResult q = WorldDatabase.Query("SELECT class, spec, spell_id, kind, pct, note FROM amdwow_damage_tune ORDER BY id"))
        {
            do
            {
                Field* f = q->Fetch();
                TuneRow t;
                t.cls = f[0].Get<uint8>();
                t.spec = std::min<uint8>(f[1].Get<uint8>(), 3);
                t.spell = f[2].Get<uint32>();
                std::string k = f[3].Get<std::string>();
                t.kind = TK_MAX;
                for (uint8 i = 0; i < TK_MAX; ++i)
                    if (k == TUNE_KIND_NAMES[i])
                        t.kind = i;
                if (t.kind == TK_MAX)
                {
                    LOG_ERROR("module", "AMDWoW damage tune: unknown kind '{}' (class {} spec {} spell {}), row skipped", k, t.cls, t.spec, t.spell);
                    continue;
                }
                t.pct = uint32(std::max<int32>(0, f[4].Get<int32>()));
                t.note = f[5].Get<std::string>();
                if (t.kind == TK_COPY)
                {
                    if (t.spell)
                        tune->copied.insert(t.spell);
                    else
                        LOG_ERROR("module", "AMDWoW damage tune: a 'copy' row needs a spell_id, row skipped");
                    continue;
                }
                if (t.spec < 3)
                    tune->needSpec = true;
                tune->rows.push_back(std::move(t));
            } while (q->NextRow());
        }
        size_t tuneRows = tune->rows.size() + tune->copied.size();
        LOG_INFO("module", "AMDWoW damage: {} spells copy an already scaled hit and skip the ability rate (tune rows of kind 'copy')", tune->copied.size());
        {
            std::lock_guard<std::mutex> l(gTuneLock);
            gTune = std::move(tune);
        }
        gTuneAny = tuneRows > 0;
        LOG_INFO("module", "AMDWoW damage: melee / ranged crit cap {} %, death knights {} % (settings dmg_crit_cap_pct / dmg_crit_cap_dk_pct, 1000 = off; spell crit not covered)",
            r.critCapPct, r.critCapDkPct);
        LOG_INFO("module", "AMDWoW damage: white damage of players on creatures x{:.2f} (setting dmg_pve_white_pct, 100 = off)", r.pveWhitePct / 100.0f);
        LOG_INFO("module", "AMDWoW damage: white damage between players x{:.2f} (setting dmg_pvp_white_pct, 100 = off; melee: on top of dmg_white_pct; Auto Shot: this rate alone)", r.pvpWhitePct / 100.0f);
        LOG_INFO("module", "AMDWoW damage: resilience takes at most {} % off a crit on top of its plain cut (setting dmg_pvp_crit_resil_cap_pct, stock 33, 0 = full-size crits)",
            r.pvpCritResilCapPct);
        LOG_INFO("module", "AMDWoW damage rule: ability x{:.2f}, white x{:.2f}, dot x{:.2f}, pvp x{:.2f}, Explosive Shot tick {}% of ability, Intellect -> spell power {}%, resilience cap {}%, spell DoTs x{:.2f}, Healthstone {}% of max health, {} tuning rows",
            r.abilityPct / 100.0f, r.whitePct / 100.0f, r.dotPct / 100.0f, r.pvpPct / 100.0f, r.explosivePct, r.intSpPct, r.pvpResilCapPct,
            r.spellDotPct / 100.0f, r.healthstonePct, tuneRows);
    }

    constexpr uint32 SPELL_EXPLOSIVE_SHOT_TICK = 53352;
    constexpr uint32 SPELL_AUTO_SHOT = 75;
    constexpr uint32 SPELL_WILD_QUIVER_SHOT = 53254;

    // Intellect -> spell power: what each online player has been given so far (it lives only in memory, like item bonuses)
    struct PetApplied { float manaFlat = 0.0f; };   // what the pet rule has put on one pet so far
    struct IntSp { int32 applied = 0; int32 damageOnly = 0; int32 healingOnly = 0; int32 fromInt = 0; int32 healFromInt = 0; uint32 timer = 0; uint8 spec = 3; bool shownHidden = false; int8 bot = -1; std::map<ObjectGuid, PetApplied> pets; };   // applied = spell power given to both, damageOnly and healingOnly on top of it; fromInt, healFromInt = the Intellect rule's part of each, hidden on the sheet; spec: talent tab with most points (0-2), cached each second
    std::unordered_map<ObjectGuid::LowType, IntSp> gIntSp;
    std::mutex gIntSpLock;   // players update on several map threads

    uint32 TunePctFor(TuneSet const& tune, Player* p, uint8 spec, uint32 spell, uint8 kind);

    constexpr uint32 MAGIC_RISE_SHIRT = 910103;

    bool WearsMagicRiseShirt(Player* p)
    {
        Item const* shirt = p->GetItemByPos(INVENTORY_SLOT_BAG_0, EQUIPMENT_SLOT_BODY);
        return shirt && shirt->GetEntry() == MAGIC_RISE_SHIRT;
    }

    int64 ShirtSpellPower(Player* p)
    {
        float const mult = 1.0f + p->GetFloatValue(UNIT_FIELD_ATTACK_POWER_MULTIPLIER);
        float const coreBase = float(p->GetInt32Value(UNIT_FIELD_ATTACK_POWER));
        float base = coreBase;
        switch (p->getClass())
        {
            case CLASS_MAGE:
            case CLASS_PRIEST:
            case CLASS_WARLOCK: base = p->GetStat(STAT_AGILITY) - 10.0f; break;
            case CLASS_DRUID: base = p->GetStat(STAT_STRENGTH) * 2.0f - 20.0f; break;
            default: break;
        }
        float const ap = p->GetTotalAttackPowerValue(BASE_ATTACK) + (base - coreBase) * mult;
        float const apWithoutInt = ap - p->GetStat(STAT_INTELLECT) * mult;
        return std::max<int64>(0, int64(CalculatePct(ap, 30) + CalculatePct(apWithoutInt, 30)));
    }

    void UpdateIntSp(Player* p, IntSp& s)
    {
        uint32 share = gTuneAny ? TunePctFor(*CurrentTune(), p, s.spec, 0, TK_INTSP) : 100;
        int64 rule = std::clamp<int64>(int64(p->GetStat(STAT_INTELLECT)) * gRates.intSpPct / 100 * share / 100, 0, 1000000000);
        int64 const intellect = rule;
        int64 shirt = 0;
        bool const wearsShirt = WearsMagicRiseShirt(p);
        if (wearsShirt)
        {
            shirt = ShirtSpellPower(p);
            int64 const strengthLine = int64(CalculatePct(p->GetStat(STAT_STRENGTH), 60));
            if (shirt + strengthLine >= rule)
                rule = 0;
            else
            {
                rule -= strengthLine;
                shirt = 0;
            }
        }
        bool const healsByIntellect = wearsShirt && p->getClass() == CLASS_DRUID;
        int32 const damage = int32(std::clamp<int64>(rule + shirt, 0, 2000000000));
        int32 const healing = healsByIntellect ? int32(intellect) : damage;
        int32 const both = std::min(damage, healing);
        s.fromInt = int32(rule);
        s.healFromInt = healsByIntellect ? int32(intellect) : int32(rule);
        auto give = [p](int32& given, int32 want, void (Player::*apply)(int32, bool))
        {
            if (want != given)
                (p->*apply)(want - given, true);   // a negative amount takes away (_ModifyUInt32)
            given = want;
        };
        give(s.applied, both, &Player::ApplySpellPowerBonus);
        give(s.damageOnly, damage - both, &Player::ApplySpellDamageBonus);
        give(s.healingOnly, healing - both, &Player::ApplySpellHealingBonus);
    }

    int8 PetFamily(Unit* u)
    {
        switch (u->GetEntry())
        {
            case NPC_IMP: case NPC_VOIDWALKER: case NPC_SUCCUBUS: case NPC_FELHUNTER: case NPC_FELGUARD: return 0;
            case NPC_RISEN_GHOUL: return 2;
            case NPC_WATER_ELEMENTAL_TEMP: case NPC_WATER_ELEMENTAL_PERM: return 3;
            default: break;
        }
        if (u->IsPet() && u->ToPet()->getPetType() == HUNTER_PET)
            return 1;
        return -1;
    }

    // The health part. The core works the percent modifier out anew from the pet's auras whenever one that changes health goes or changes its
    // amount (HandleAuraModIncreaseHealthPercent; Great Stamina's 19581 does), and our share is gone until the pet is called again (Survival
    // hunter pets). So the modifier itself is looked at, never what was put on before.
    void PetHealthRule(Unit* c, int8 fam)
    {
        float const rule = gRates.petHpPct[fam] ? gRates.petHpPct[fam] / 100.0f : 1.0f;
        float const want = c->GetTotalAuraMultiplier(SPELL_AURA_MOD_INCREASE_HEALTH_PERCENT) * rule;
        if (std::fabs(c->GetPctModifierValue(UNIT_MOD_HEALTH, TOTAL_PCT) - want) <= 0.0005f * want)
            return;
        bool const full = c->IsFullHealth();
        float const share = c->GetHealthPct();
        c->SetStatPctModifier(UNIT_MOD_HEALTH, TOTAL_PCT, want);
        if (full)
            c->SetFullHealth();
        else
            c->SetHealth(std::max<uint32>(1, CalculatePct(c->GetMaxHealth(), share)));
    }

    int8 RuledPet(Unit* c)   // its family for the pet rule, -1 = none of it
    {
        return c && c->IsCreature() && c->IsInWorld() && c->IsAlive() && c->IsGuardian() ? PetFamily(c) : -1;
    }

    void PetHealth(Player* p)   // every update: the core can take our share away at any moment of a fight
    {
        for (Unit* c : p->m_Controlled)
            if (int8 const fam = RuledPet(c); fam >= 0)
                PetHealthRule(c, fam);
    }

    // Module only: the core's Guardian::UpdateMaxPower ends with "+ TOTAL_VALUE", so a flat modifier gives exactly "Intellect x (new - stock)
    // more mana", and the core never resets a flat one. Called once a second per player (the same pass as Intellect -> spell power), so a new
    // pet has its stock mana for up to one second.
    void PetManaRule(Player* p, IntSp& s)
    {
        for (auto it = s.pets.begin(); it != s.pets.end();)
        {
            bool here = false;
            for (Unit* c : p->m_Controlled)
                if (c && c->GetGUID() == it->first)
                    here = true;
            it = here ? std::next(it) : s.pets.erase(it);
        }
        for (Unit* c : p->m_Controlled)
        {
            int8 const fam = RuledPet(c);
            if (fam != 0 && fam != 3)
                continue;
            PetApplied& a = s.pets[c->GetGUID()];
            uint32 perInt = gRates.petManaPerInt[fam == 0 ? 0 : 1];
            float stock = (c->GetEntry() == NPC_IMP || fam == 3) ? 4.95f : 11.5f;   // Guardian::UpdateMaxPower
            float inherited = std::max<float>(c->GetStat(STAT_INTELLECT) - c->GetCreateStat(STAT_INTELLECT), 0.0f);
            float wantFlat = perInt ? inherited * (float(perInt) - stock) : 0.0f;
            if (float d = wantFlat - a.manaFlat; std::fabs(d) >= 1.0f)
            {
                bool full = c->GetPower(POWER_MANA) >= c->GetMaxPower(POWER_MANA);
                c->HandleStatFlatModifier(UNIT_MOD_MANA, TOTAL_VALUE, std::fabs(d), d > 0.0f);
                a.manaFlat = wantFlat;
                if (full)
                    c->SetPower(POWER_MANA, c->GetMaxPower(POWER_MANA));
            }
        }
    }

    // The player behind an attacker (the player, or the owner of a pet / guardian / totem), or nullptr.
    Player* SourcePlayer(Unit* attacker)
    {
        return attacker ? attacker->GetCharmerOrOwnerPlayerOrPlayerItself() : nullptr;
    }

    // Tuning multiplier (percent) for one hit or heal by player p. 100 when no row matches.
    uint32 TunePct(Player* p, SpellInfo const* spellInfo, uint8 kind)
    {
        if (!p || !gTuneAny)
            return 100;
        std::shared_ptr<TuneSet const> tune = CurrentTune();
        if (tune->rows.empty())
            return 100;
        uint8 spec = 3;
        if (tune->needSpec)
        {
            std::lock_guard<std::mutex> l(gIntSpLock);
            if (auto it = gIntSp.find(p->GetGUID().GetCounter()); it != gIntSp.end())
                spec = it->second.spec;
        }
        return TunePctFor(*tune, p, spec, spellInfo ? spellInfo->Id : 0, kind);
    }

    bool CopiedDamage(uint32 spell)
    {
        if (!gTuneAny)
            return false;
        std::shared_ptr<TuneSet const> tune = CurrentTune();
        return tune->copied.count(spell) != 0;
    }

    // the row search itself, for a known spec (UpdateIntSp calls it while holding gIntSpLock)
    uint32 TunePctFor(TuneSet const& tune, Player* p, uint8 spec, uint32 spell, uint8 kind)
    {
        int best = -1;
        uint32 pct = 100;
        for (TuneRow const& t : tune.rows)
        {
            if (t.cls && t.cls != p->getClass()) continue;
            if (t.spec < 3 && t.spec != spec) continue;
            if (t.spell && t.spell != spell) continue;
            if (!KindMatches(t.kind, kind)) continue;
            int score = (t.spell ? 8 : 0) + (t.spec < 3 ? 4 : 0) + (t.cls ? 2 : 0) + (t.kind == kind ? 1 : 0);
            if (score >= best) { best = score; pct = t.pct; }   // equal score: the later row (higher id) wins
        }
        return pct;
    }

    // Damage a player takes ("taken" rows, by the victim's class/spec), from players and creatures alike.
    template <typename T>
    void ScaleTaken(T& damage, Unit* target)
    {
        if (target && target->IsPlayer())
        {
            uint32 pct = TunePct(target->ToPlayer(), nullptr, TK_TAKEN);
            if (pct != 100 && damage > 0)
                damage = T(std::min<uint64>(uint64(damage) * pct / 100, 0x7FFFFFFF));
        }
    }

    // Absorb shields already scaled by an "absorb" row, so a re-apply of the same shield is not scaled twice.
    std::unordered_map<AuraEffect const*, int32> gScaledAbsorb;
    std::mutex gAbsorbLock;

    // Tuning multiplier for damage dealt: a pet / guardian / totem hit is kind "pet" (keyed by its owner), else the hit's own kind.
    uint32 DealtPct(Unit* attacker, SpellInfo const* spellInfo, uint8 kind)
    {
        Player* p = SourcePlayer(attacker);
        return TunePct(p, spellInfo, p && attacker != p ? uint8(TK_PET) : kind);
    }

    bool PlayerVsPlayer(Unit* attacker, Unit* target);   // below

    uint32 DealtPvpPct(Unit* attacker, Unit* target, SpellInfo const* spellInfo, uint8 kind)
    {
        Player* p = SourcePlayer(attacker);
        if (!p || attacker != p || !PlayerVsPlayer(attacker, target))
            return 100;
        uint8 pk = kind == TK_WHITE ? uint8(TK_PVP_WHITE) : kind == TK_DOT || kind == TK_BLEED ? uint8(TK_PVP_DOT) : uint8(TK_PVP_DIRECT);
        return TunePct(p, spellInfo, pk);
    }

    template <typename T>
    void ScaleTune(T& value, uint32 pct)
    {
        if (pct == 100 || value <= 0)
            return;
        value = T(std::min<uint64>(uint64(value) * pct / 100, 0x7FFFFFFF));
    }

    // both sides are a player or belong to one (pet, guardian, totem), and not the same player
    bool PlayerVsPlayer(Unit* attacker, Unit* target)
    {
        if (!attacker || !target)
            return false;
        Player* a = attacker->GetCharmerOrOwnerPlayerOrPlayerItself();
        Player* t = target->GetCharmerOrOwnerPlayerOrPlayerItself();
        return a && t && a != t;
    }

    // a player-side attacker (player, bot, or their pet / guardian / totem) on a target that is not player-side
    bool PlayerVsCreature(Unit* attacker, Unit* target)
    {
        if (!attacker || !target)
            return false;
        return attacker->GetCharmerOrOwnerPlayerOrPlayerItself() && !target->GetCharmerOrOwnerPlayerOrPlayerItself();
    }

    template <typename T>
    void Scale(T& damage, uint32 pct, Unit* target)
    {
        if (damage <= 0)
            return;
        uint64 d = uint64(damage) * pct / 100;
        if (target && target->IsPlayer() && gRates.pvpPct != 100)
            d = d * gRates.pvpPct / 100;
        d = std::min<uint64>(d, 0x7FFFFFFF);
        damage = T(d);
    }

    // ---- .dps meter: per player, damage dealt to anything since the first hit after the last reset ----
    struct Meter
    {
        uint64 total = 0;
        uint64 white = 0, ability = 0, dot = 0;   // pre-mitigation, after the multiplier
        uint32 hits = 0, maxHit = 0;
        uint32 firstMs = 0, lastMs = 0;
    };
    std::unordered_map<ObjectGuid::LowType, Meter> gMeters;
    // The damage hooks run on several map threads at once (MapUpdate.Threads): every access to gMeters holds this lock
    // (unlocked inserts from several threads could corrupt the map).
    std::mutex gMeterLock;

    struct MeterAccess
    {
        std::unique_lock<std::mutex> l;
        Meter* m = nullptr;
        explicit MeterAccess(Unit* attacker)
        {
            Player* p = SourcePlayer(attacker);
            if (!p || Amdwow::Bots::IsBot(p))
                return;
            l = std::unique_lock<std::mutex>(gMeterLock);
            m = &gMeters[p->GetGUID().GetCounter()];
        }
    };
}

uint32 AmdwowSpellTickPct(Player* p, SpellInfo const* si)
{
    return uint64(gRates.spellDotPct) * TunePct(p, si, TK_DOT) * TunePct(p, si, TK_PVP_DOT) / 10000;
}

// The same for a direct hit: the tuning table's own row only, without the class rate
uint32 AmdwowSpellHitPct(Player* p, SpellInfo const* si)
{
    return TunePct(p, si, TK_PVP_DIRECT);
}

bool AmdwowHealScaled(SpellInfo const* si)
{
    if (si->SpellFamilyName == SPELLFAMILY_GENERIC || si->SpellFamilyName == SPELLFAMILY_POTION)
        return false;
    if (si->HasEffect(SPELL_EFFECT_HEAL_MAX_HEALTH) || si->HasEffect(SPELL_EFFECT_HEAL_PCT) || si->HasEffect(SPELL_EFFECT_HEALTH_LEECH)
        || si->HasAura(SPELL_AURA_OBS_MOD_HEALTH) || si->HasAura(SPELL_AURA_PERIODIC_LEECH))
        return false;
    if (si->Id == 56160)
        return false;
    if (si->Id == 45470 || si->Id == 47633)
        return true;
    if (si->SpellFamilyName == SPELLFAMILY_DRUID && (si->SpellFamilyFlags[1] & 0x10))   // Lifebloom, every rank
        return true;
    if (si->Id == 18562 || si->Id == 379 || si->Id == 33110 || si->Id == 33778)
        return true;
    for (uint8 i = 0; i < MAX_SPELL_EFFECTS; ++i)
        if ((si->Effects[i].Effect == SPELL_EFFECT_HEAL || si->Effects[i].ApplyAuraName == SPELL_AURA_PERIODIC_HEAL) && si->Effects[i].CalcValue() >= 100)
            return true;
    return false;
}

namespace
{
    struct HealTickMark { uint32 const* amount = nullptr; SpellInfo const* si = nullptr; };
    thread_local HealTickMark gHealTickMark;
    // the spells HandlePeriodicHealAurasTick runs for (periodic heal, percent-of-health regeneration) and no damage tick
    bool HealTickSpell(SpellInfo const* si) { return Amdwow::IsHealTickSpell(si); }   // shared test, amdwow_spellkind.h
    bool TakeHealTick(uint32 const* amount, SpellInfo const* si)
    {
        bool tick = gHealTickMark.amount && gHealTickMark.amount == amount && gHealTickMark.si == si;
        gHealTickMark = { };
        return tick;
    }
}

char const* AmdwowHealClass(SpellInfo const* si)
{
    if (!si)
        return "x1";
    if (AmdwowHealScaled(si))
        return "scaled";
    if (si->HasEffect(SPELL_EFFECT_HEAL_MAX_HEALTH) || si->HasEffect(SPELL_EFFECT_HEAL_PCT) || si->HasAura(SPELL_AURA_OBS_MOD_HEALTH))
        return "pct";
    if (si->HasEffect(SPELL_EFFECT_HEALTH_LEECH) || si->HasAura(SPELL_AURA_PERIODIC_LEECH))
        return "leech";
    return "x1";
}

float AmdwowParryLinearValue(Player const* p) { return ParryLinear(p); }
void AmdwowStatRulesNow(Player* p)
{
    std::lock_guard<std::mutex> l(gIntSpLock);
    IntSp& s = gIntSp[p->GetGUID().GetCounter()];
    s.spec = p->GetMostPointsTalentTree();
    UpdateIntSp(p, s);
    PetManaRule(p, s);
    PetHealth(p);
}
bool AmdwowTotOffhandStrike(uint32 id) { return TotOffhandStrike(id); }

namespace AmdwowDuelDmg
{
    void Stage(Unit* vic, Unit* att, uint32 pre, SpellInfo const* si, char kind, uint32 hookIn);
    void Final(Unit* att, Unit* vic, uint32 damage);
    void TickResil(Unit* vic, Unit* att, float pct);
}

namespace
{
    // hands the value a Modify* hook leaves behind (after this module's scaling, before the core's armor / crit / resilience) to the duel log
    struct StageGuard
    {
        Unit* vic; Unit* att; SpellInfo const* si; char kind; uint32 const* u; int32 const* i;
        uint32 in = 0;
        bool off = false;
        ~StageGuard() { if (!off) AmdwowDuelDmg::Stage(vic, att, u ? *u : uint32(std::max(0, *i)), si, kind, in); }
    };
}

namespace
{
    bool AutoShotSpell(SpellInfo const* si) { return si && (si->Id == SPELL_AUTO_SHOT || si->Id == SPELL_WILD_QUIVER_SHOT); }

    // A spell that hits back with a share of the damage a shield ABSORBED (Reflective
    // Shield 33619; AC spell_pri_power_word_shield casts it with bp = talent % of the absorbed amount, inside the absorb). A white
    // swing or Auto Shot has its x8 BEFORE the absorb, so the absorbed amount is already x8 and the reflect must not get the ability
    // rate again. A direct spell is absorbed BEFORE its last-step x8, so its reflect keeps the rate (x8 once). A DoT tick is x1, so
    // its reflect is x1 too. tWhiteAbsorb marks "a scaled white hit from `atk` on `vic` is being resolved on this thread": set where
    // the white x8 is applied, cleared by the next non-reflect spell hit and by the white's own OnDamage.
    bool AbsorbReflectSpell(SpellInfo const* si) { return si && si->Id == 33619; }
    struct WhiteAbsorbMark { Unit const* atk = nullptr; Unit const* vic = nullptr; };
    thread_local WhiteAbsorbMark tWhiteAbsorb;

    void SpellRate(Unit* target, Unit* attacker, int32& damage, SpellInfo const* spellInfo, bool dry = false)
    {
        StageGuard stage{ target, attacker, spellInfo, 'D', nullptr, &damage };
        stage.off = dry;
        stage.in = uint32(std::max(0, damage));
        if (attacker != target)
            ScaleTaken(damage, target);
        if (!SourcePlayer(attacker) || attacker == target)
            return;
        if (ItemSpell(spellInfo))
            return;
        uint32 pct = gRates.abilityPct;
        bool autoShot = AutoShotSpell(spellInfo);
        // Auto Shot and Wild Quiver are spells to the core but white damage to us: dmg_pvp_white_pct between players or their pets,
        // dmg_pve_white_pct on creatures, never the ability rate (that would make x8 of a hunter's Auto Shot) and not
        // dmg_white_pct. Anything else (a charmed hunter shooting its own pet) stays at x1, like a melee swing.
        if (autoShot)
            pct = PlayerVsPlayer(attacker, target) ? gRates.pvpWhitePct : PlayerVsCreature(attacker, target) ? gRates.pveWhitePct : 100;
        else if (spellInfo && spellInfo->Id == SPELL_EXPLOSIVE_SHOT_TICK)
            pct = std::max<uint32>(gRates.abilityPct * gRates.explosivePct / 100, 100);   // never below stock
        else if (spellInfo && CopiedDamage(spellInfo->Id))
            pct = 100;
        else if (Player* p = attacker->ToPlayer(); p && spellInfo && !(spellInfo->GetSchoolMask() & SPELL_SCHOOL_MASK_NORMAL)
            && spellInfo->SpellFamilyName == sChrClassesStore.AssertEntry(p->getClass())->spellfamily)   // not bombs, rockets
        {
            if (uint32 rate = TunePct(p, spellInfo, TK_RATE); rate != 100)   // 100 = no "rate" row
                pct = rate;
        }
        if (gRates.dkTotOffhandPct && spellInfo && damage > 0 && TotOffhandStrike(spellInfo->Id))
        {
            float stock = 0.5f * attacker->GetTotalAuraMultiplier(SPELL_AURA_MOD_OFFHAND_DAMAGE_PCT);
            if (stock > 0.0f)
                damage = int32(float(damage) * (float(gRates.dkTotOffhandPct) / 10000.0f) / stock);
        }
        if (spellInfo && (autoShot || WeaponDamageSpell(spellInfo)))
        {
            if (!dry)
                AmdwowLabWeaponLine(attacker->ToPlayer(), attacker, target, spellInfo, damage);
            if (dry ? AmdwowLabWeaponP1Peek(attacker->ToPlayer()) : AmdwowLabWeaponP1(attacker->ToPlayer()))
                pct = 100;
        }
        Scale(damage, pct, target);
        ScaleTune(damage, DealtPct(attacker, spellInfo, autoShot ? TK_WHITE : TK_DIRECT));
        ScaleTune(damage, DealtPvpPct(attacker, target, spellInfo, autoShot ? TK_WHITE : TK_DIRECT));
        if (dry)
            return;
        MeterAccess ma(attacker);
        if (Meter* m = ma.m)
        {
            if (autoShot) m->white += std::max(0, damage);
            else m->ability += std::max(0, damage);
        }
    }

    // the module's part of a damage tick
    void PeriodicTick(Unit* target, Unit* attacker, uint32& damage, SpellInfo const* spellInfo)
    {
        {
            StageGuard stage{ target, attacker, spellInfo, 'P', &damage, nullptr };
            if (attacker != target)
                ScaleTaken(damage, target);
            if (SourcePlayer(attacker) && attacker != target && !ItemSpell(spellInfo))
            {
                bool bleed = !spellInfo || (spellInfo->GetSchoolMask() & SPELL_SCHOOL_MASK_NORMAL);   // bleeds are physical
                Scale(damage, bleed ? gRates.dotPct : gRates.spellDotPct, target);
                ScaleTune(damage, DealtPct(attacker, spellInfo, bleed ? TK_BLEED : TK_DOT));
                ScaleTune(damage, DealtPvpPct(attacker, target, spellInfo, bleed ? TK_BLEED : TK_DOT));
                MeterAccess ma(attacker);
                if (Meter* m = ma.m) m->dot += damage;
            }
        }   // the duel log has the tick as it stands here ("pre")
        if (gRates.pvpDotResilCapPct && target && attacker && attacker != target && target->IsPlayer())
        {
            float cut = std::min(target->GetSpellCritChanceReduction(), float(gRates.pvpDotResilCapPct));
            if (cut > 0.0f)
            {
                damage = uint32(float(damage) * (1.0f - cut / 100.0f));
                AmdwowDuelDmg::TickResil(target, attacker, cut);
            }
        }
    }
}

namespace AmdwowDuelDmg { extern thread_local bool tLateStage; }   // amdwow_duellog.cpp

// The core's last-step call (gAmdwowSpellDamageLast, AmdwowCoreHooks.h): after crit, armor, block, resilience, absorb and
// resist of a direct spell hit, and on a split aura's share of it (victim = the aura's caster). Auto Shot / Wild Quiver never
// come here (their factor is applied at the stock hook, as a melee swing's).
int32 AmdwowSpellDamageLast(Unit* attacker, Unit* victim, SpellInfo const* spellInfo, int32 damage)
{
    if (!gRates.abilityLastStep || AutoShotSpell(spellInfo) || !attacker || !victim)
        return damage;
    // the reflected share of an absorbed white (already x8) takes no second ability rate
    if (AbsorbReflectSpell(spellInfo) && tWhiteAbsorb.atk == victim && tWhiteAbsorb.vic == attacker)
        return damage;
    if (gAmdwowLateDryRun)
    {
        SpellRate(victim, attacker, damage, spellInfo, true);
        return damage;
    }
    AmdwowDuelDmg::tLateStage = true;
    SpellRate(victim, attacker, damage, spellInfo);
    AmdwowDuelDmg::tLateStage = false;
    return damage;
}

// for the duel log (amdwow_duellog.cpp) and the bots (amdwow_botpvp.cpp)
float AmdwowExpertisePct(Player const* attacker, Unit const* victim, WeaponAttackType attType, bool strike)
{
    return ExpertisePct(attacker, victim, attType, strike);
}

class amdwow_damage_unitscript : public UnitScript
{
public:
    amdwow_damage_unitscript() : UnitScript("amdwow_damage_unitscript", true,
        { UNITHOOK_ON_DAMAGE, UNITHOOK_MODIFY_PERIODIC_DAMAGE_AURAS_TICK, UNITHOOK_MODIFY_MELEE_DAMAGE, UNITHOOK_MODIFY_SPELL_DAMAGE_TAKEN,
          UNITHOOK_MODIFY_HEAL_RECEIVED, UNITHOOK_ON_AURA_APPLY, UNITHOOK_ON_AURA_REMOVE, UNITHOOK_ON_BEFORE_ROLL_MELEE_OUTCOME_AGAINST }) { }

    // White swings: the core takes the stock share of the expertise off after this hook, so only the difference comes off here
    void OnBeforeRollMeleeOutcomeAgainst(Unit const* attacker, Unit const* victim, WeaponAttackType attType, int32& /*attackerMaxSkill*/,
        int32& /*victimMaxSkill*/, int32& /*attackerWeaponSkill*/, int32& /*victimDefenseSkill*/, int32& /*crit*/, int32& /*miss*/,
        int32& dodge, int32& parry, int32& /*block*/) override
    {
        Player const* p = attacker->ToPlayer();
        if (!p)
            return;
        int32 more = int32(ExpertisePct(p, victim, attType, false) * 100) - int32(p->GetExpertiseDodgeOrParryReduction(attType) * 100);
        dodge -= more;
        parry -= more;
    }

    void ModifyMeleeDamage(Unit* target, Unit* attacker, uint32& damage) override
    {
        StageGuard stage{ target, attacker, nullptr, 'W', &damage, nullptr };
        uint32 hookIn = damage;
        if (attacker != target)
            ScaleTaken(damage, target);
        if (!SourcePlayer(attacker) || attacker == target)
            return;
        tWhiteAbsorb = { attacker, target };   // this white gets its x8 here, before the absorb
        AmdwowLabWeaponLine(attacker->ToPlayer(), attacker, target, nullptr, hookIn);
        if (AmdwowLabWeaponP1(attacker->ToPlayer()))
        {
            ScaleTune(damage, DealtPct(attacker, nullptr, TK_WHITE));
            ScaleTune(damage, DealtPvpPct(attacker, target, nullptr, TK_WHITE));
            MeterAccess ma(attacker);
            if (Meter* m = ma.m) m->white += damage;
            return;
        }
        Scale(damage, gRates.whitePct, target);
        ScaleTune(damage, DealtPct(attacker, nullptr, TK_WHITE));
        ScaleTune(damage, DealtPvpPct(attacker, target, nullptr, TK_WHITE));
        if (gRates.pvpWhitePct != 100 && PlayerVsPlayer(attacker, target))
            ScaleTune(damage, gRates.pvpWhitePct);
        else if (gRates.pveWhitePct != 100 && PlayerVsCreature(attacker, target))
            ScaleTune(damage, gRates.pveWhitePct);
        MeterAccess ma(attacker);
        if (Meter* m = ma.m) m->white += damage;
    }

    void ModifySpellDamageTaken(Unit* target, Unit* attacker, int32& damage, SpellInfo const* spellInfo) override
    {
        if (AutoShotSpell(spellInfo))
            tWhiteAbsorb = { attacker, target };   // Auto Shot / Wild Quiver get the white x8 here, before the absorb
        else if (!AbsorbReflectSpell(spellInfo))
            tWhiteAbsorb = {};                     // any other direct hit: its own absorb happens before its x8
        if (gRates.abilityLastStep && !AutoShotSpell(spellInfo))
            return;
        SpellRate(target, attacker, damage, spellInfo);
    }

    void ModifyPeriodicDamageAurasTick(Unit* target, Unit* attacker, uint32& damage, SpellInfo const* spellInfo) override
    {
        if (HealTickSpell(spellInfo))
        {
            gHealTickMark = { &damage, spellInfo };
            return;
        }
        if (attacker && GroundTick(spellInfo))
            return;   // SpellBonusDone does it
        PeriodicTick(target, attacker, damage, spellInfo);
    }

    // Healing is stock unless a tuning row says otherwise. The core calls this as (healer, healed) from Unit::HealBySpell.
    void ModifyHealReceived(Unit* healer, Unit* healed, uint32& heal, SpellInfo const* spellInfo) override
    {
        struct Stash
        {
            Unit* a; Unit* b; uint32& heal; SpellInfo const* si;
            ~Stash() { AmdwowDuelLogHealStash(a, b, si, heal); }
        } stash{ healer, healed, heal, spellInfo };
        bool tick = TakeHealTick(&heal, spellInfo);
        if (ItemSpell(spellInfo))
            return;
        if (tick)
        {
            std::swap(healer, healed);
            std::swap(stash.a, stash.b);
        }
        Player* p = SourcePlayer(healer);
        if (!p || !heal)
            return;
        if (spellInfo && healed && gRates.healthstonePct && IsHealthstoneHeal(spellInfo->Id))
        {
            // the stock amount becomes healthstonePct of max health; what changed the stock amount (glyph, healing cuts) stays a ratio
            int32 base = 0;
            for (uint8 i = 0; i < MAX_SPELL_EFFECTS && !base; ++i)
                if (spellInfo->Effects[i].Effect == SPELL_EFFECT_HEAL)
                    base = spellInfo->Effects[i].CalcValue();
            if (base > 0)
            {
                uint64 want = uint64(healed->GetMaxHealth()) * gRates.healthstonePct / 100;
                // the ratio is capped at 1.5 (Glyph of Healthstone is 1.2) so a spell power bonus, if the core ever added one, cannot blow it up
                uint64 ratioHeal = std::min<uint64>(heal, uint64(base) * 3 / 2);
                heal = uint32(std::min<uint64>(ratioHeal * want / uint64(base), healed->GetMaxHealth()));
            }
            return;
        }
        bool hot = spellInfo && (spellInfo->HasAura(SPELL_AURA_PERIODIC_HEAL) || spellInfo->HasAura(SPELL_AURA_OBS_MOD_HEALTH));
        if (uint32 lab = spellInfo ? AmdwowLabHealPct(p, spellInfo) : 0)
        {
            uint32 stock = heal;
            ScaleTune(heal, lab);
            AmdwowLabHealNote(p, spellInfo, stock, heal, hot);
            return;
        }
        if (gRates.healClassMode && spellInfo && SourcePlayer(healed) && AmdwowHealScaled(spellInfo))
        {
            if (uint32 x = tick ? 1 : gRates.healClassX[p->getClass() % MAX_CLASSES]; x > 1)
                ScaleTune(heal, x * 100);
            return;
        }
        if (gRates.healXPct && gRates.healXPct != 100 && spellInfo && SourcePlayer(healed) && AmdwowHealScaled(spellInfo))
        {
            ScaleTune(heal, gRates.healXPct);
            return;
        }
        ScaleTune(heal, TunePct(p, spellInfo, hot ? TK_HOT : TK_HEAL));
    }

    // Absorb shields cast by players ("absorb" rows, by the caster's class/spec/spell).
    void OnAuraApply(Unit* /*unit*/, Aura* aura) override
    {
        if (!aura)
            return;
        Player* p = SourcePlayer(aura->GetCaster());
        if (!p)
            return;
        uint32 lab = AmdwowLabAbsorbPct(p);
        if (!gTuneAny && !lab)
            return;
        uint32 pct = 100;
        bool looked = false;
        for (uint8 i = 0; i < MAX_SPELL_EFFECTS; ++i)
        {
            AuraEffect* eff = aura->GetEffect(i);
            // Power Word: Shield, Ice Barrier, Sacred Shield ... (school absorb) and Mana Shield (absorb paid with mana)
            if (!eff || (eff->GetAuraType() != SPELL_AURA_SCHOOL_ABSORB && eff->GetAuraType() != SPELL_AURA_MANA_SHIELD) || eff->GetAmount() <= 0)
                continue;
            if (!looked)
            {
                pct = lab ? lab : TunePct(p, aura->GetSpellInfo(), TK_ABSORB);
                looked = true;
            }
            if (pct == 100)
                return;
            std::lock_guard<std::mutex> l(gAbsorbLock);
            auto it = gScaledAbsorb.find(eff);
            if (it != gScaledAbsorb.end() && it->second == eff->GetAmount())
                continue;   // this hook fires again for the same shield (stack / re-apply) without a recalculation
            int32 amount = int32(std::min<int64>(int64(eff->GetAmount()) * pct / 100, 0x7FFFFFFF));
            eff->ChangeAmount(amount, false);
            gScaledAbsorb[eff] = amount;
        }
    }

    void OnAuraRemove(Unit* /*unit*/, AuraApplication* aurApp, AuraRemoveMode /*mode*/) override
    {
        if (!aurApp || !aurApp->GetBase())
            return;
        std::lock_guard<std::mutex> l(gAbsorbLock);
        if (gScaledAbsorb.empty())
            return;
        for (uint8 i = 0; i < MAX_SPELL_EFFECTS; ++i)
            if (AuraEffect* eff = aurApp->GetBase()->GetEffect(i))
                gScaledAbsorb.erase(eff);
    }

    void OnDamage(Unit* attacker, Unit* victim, uint32& damage) override
    {
        if (tWhiteAbsorb.atk == attacker && tWhiteAbsorb.vic == victim)
            tWhiteAbsorb = {};   // the white hit is dealt; its absorb (and any reflect) is over
        AmdwowDuelDmg::Final(attacker, victim, damage);
        if (!damage || attacker == victim)
            return;
        MeterAccess ma(attacker);
        Meter* m = ma.m;
        if (!m)
            return;
        uint32 now = GameTime::GetGameTimeMS().count();
        if (!m->hits)
            m->firstMs = now;
        m->lastMs = now;
        ++m->hits;
        m->total += damage;
        m->maxHit = std::max(m->maxHit, damage);
    }
};

class amdwow_damage_playerscript : public PlayerScript
{
public:
    amdwow_damage_playerscript() : PlayerScript("amdwow_damage_playerscript", { PLAYERHOOK_ON_UPDATE, PLAYERHOOK_ON_LOGIN, PLAYERHOOK_ON_LOGOUT, PLAYERHOOK_ON_EQUIP, PLAYERHOOK_CAN_CAST_ITEM_COMBAT_SPELL }) { }

    void OnPlayerEquip(Player* p, Item* it, uint8 /*bag*/, uint8 slot, bool /*update*/) override
    {
        if (slot == EQUIPMENT_SLOT_BODY && it->GetEntry() == MAGIC_RISE_SHIRT)
            p->RemoveAurasDueToSpell(63388);   // Shirt of Uber Aura
    }

    bool OnPlayerCanCastItemCombatSpell(Player* player, Unit* target, WeaponAttackType attType, uint32 procVictim, uint32 /*procEx*/,
                                        Item* item, ItemTemplate const* /*proto*/) override
    {
        ItemHitProcs(player, target, attType, procVictim, item);
        return true;
    }

    void OnPlayerLogin(Player* player) override
    {
        std::lock_guard<std::mutex> l(gIntSpLock);
        IntSp& s = gIntSp[player->GetGUID().GetCounter()];
        s = IntSp();   // a fresh login starts without the bonus
        UpdateIntSp(player, s);
    }

    void OnPlayerLogout(Player* player) override
    {
        {
            std::lock_guard<std::mutex> l(gIntSpLock);
            gIntSp.erase(player->GetGUID().GetCounter());
        }
        std::lock_guard<std::mutex> l(gMeterLock);   // the .dps meter goes with the character
        gMeters.erase(player->GetGUID().GetCounter());
    }

    // once a second: follow Intellect changes (gear, buffs, the setting)
    void OnPlayerUpdate(Player* player, uint32 diff) override
    {
        if (float n = DodgeAgiFor(player); n > 0.f)
            player->SetStatFloatValue(PLAYER_DODGE_PERCENTAGE, DodgeByAgi(player, n));
        else if (std::fabs(player->GetFloatValue(PLAYER_DODGE_PERCENTAGE) - player->GetRealDodge()) > 0.005f)
            player->SetStatFloatValue(PLAYER_DODGE_PERCENTAGE, player->GetRealDodge());
        if (float parry = ParryChance(player); std::fabs(player->GetFloatValue(PLAYER_PARRY_PERCENTAGE) - parry) > 0.005f)
            player->SetStatFloatValue(PLAYER_PARRY_PERCENTAGE, parry);
        if (float cap = gAmdwowDodgeCap[player->getClass() % MAX_CLASSES]; player->GetFloatValue(PLAYER_DODGE_PERCENTAGE) > cap)
            player->SetStatFloatValue(PLAYER_DODGE_PERCENTAGE, cap);
        if (float cap = float(player->getClass() == CLASS_DEATH_KNIGHT ? gRates.critCapDkPct : gRates.critCapPct); cap < 1000.0f)
            for (uint16 field : { uint16(PLAYER_CRIT_PERCENTAGE), uint16(PLAYER_OFFHAND_CRIT_PERCENTAGE), uint16(PLAYER_RANGED_CRIT_PERCENTAGE) })
                if (player->GetFloatValue(field) > cap)
                    player->SetStatFloatValue(field, cap);
        PetHealth(player);
        std::lock_guard<std::mutex> l(gIntSpLock);
        IntSp& s = gIntSp[player->GetGUID().GetCounter()];   // created on first use too (in case a login hook was missed)
        if (s.bot < 0)   // bots have no client to show a sheet to: skip the seven aura scans a tick for them
            s.bot = Amdwow::Bots::IsBot(player) ? 1 : 0;
        int32 const hide = gRates.intSpHidden ? s.fromInt : 0;
        int32 const hideHeal = gRates.intSpHidden ? s.healFromInt : 0;
        if (!s.bot && (hide || hideHeal || s.shownHidden))
        {
            int32 heal = std::max<int32>(0, player->SpellBaseHealingBonusDone(SPELL_SCHOOL_MASK_ALL) - hideHeal);
            if (player->GetInt32Value(PLAYER_FIELD_MOD_HEALING_DONE_POS) != heal)
                player->SetStatInt32Value(PLAYER_FIELD_MOD_HEALING_DONE_POS, heal);
            for (int i = SPELL_SCHOOL_HOLY; i < MAX_SPELL_SCHOOL; ++i)
            {
                int32 dmg = std::max<int32>(0, player->SpellBaseDamageBonusDone(SpellSchoolMask(1 << i)) - hide);
                if (player->GetInt32Value(PLAYER_FIELD_MOD_DAMAGE_DONE_POS + i) != dmg)
                    player->SetStatInt32Value(PLAYER_FIELD_MOD_DAMAGE_DONE_POS + i, dmg);
            }
            s.shownHidden = hide || hideHeal;   // one more pass after the switch goes off puts the full value back
        }
        s.timer += diff;
        if (s.timer < 1000)
            return;
        s.timer = 0;
        s.spec = player->GetMostPointsTalentTree();   // first, so an "intsp" row for the spec applies in the same second
        UpdateIntSp(player, s);
        PetManaRule(player, s);
    }
};

int32 AmdwowLabKap(Player* p);
namespace AmdwowDuelDmg { void NoteK(Unit* caster, uint32 spell, uint32 k); }
class spell_amdwow_dk_spell_k : public SpellScript
{
    PrepareSpellScript(spell_amdwow_dk_spell_k);

    void HandleLaunch(SpellEffIndex /*effIndex*/)
    {
        Player* p = GetCaster() ? GetCaster()->ToPlayer() : nullptr;
        if (!p || p->getClass() != CLASS_DEATH_KNIGHT)
            return;
        int32 lab = AmdwowLabKap(p);
        uint32 permille = lab >= 0 ? uint32(lab) : gRates.dkSpellKApPermille;
        if (!permille)
            return;
        float ap = std::max(p->GetTotalAttackPowerValue(BASE_ATTACK), 0.0f);
        int32 k = int32(std::min(double(ap) * permille / 1000.0, 1.0e9));
        SetEffectValue(GetEffectValue() + k);
        AmdwowDuelDmg::NoteK(p, GetSpellInfo()->Id, uint32(k));
    }

    void Register() override
    {
        OnEffectLaunchTarget += SpellEffectFn(spell_amdwow_dk_spell_k::HandleLaunch, EFFECT_0, SPELL_EFFECT_SCHOOL_DAMAGE);
    }
};

class spell_amdwow_divine_aegis : public AuraScript
{
    PrepareAuraScript(spell_amdwow_divine_aegis);

    static constexpr uint32 SPELL_AEGIS_SHIELD = 47753;

    bool Validate(SpellInfo const* /*spellInfo*/) override { return ValidateSpellInfo({ SPELL_AEGIS_SHIELD }); }

    bool CheckProc(ProcEventInfo& eventInfo) { return eventInfo.GetProcTarget() && eventInfo.GetHealInfo(); }

    void HandleProc(AuraEffect const* aurEff, ProcEventInfo& eventInfo)
    {
        PreventDefaultAction();

        Unit* target = eventInfo.GetProcTarget();
        if (Aura* shield = target->GetAura(SPELL_AEGIS_SHIELD))
        {
            shield->RefreshDuration();
            return;
        }

        int32 absorb = CalculatePct(int32(eventInfo.GetHealInfo()->GetHeal()), aurEff->GetAmount());
        GetTarget()->CastCustomSpell(SPELL_AEGIS_SHIELD, SPELLVALUE_BASE_POINT0, absorb, target, true, nullptr, aurEff);
    }

    void Register() override
    {
        DoCheckProc += AuraCheckProcFn(spell_amdwow_divine_aegis::CheckProc);
        OnEffectProc += AuraEffectProcFn(spell_amdwow_divine_aegis::HandleProc, EFFECT_0, SPELL_AURA_DUMMY);
    }
};

// Lines of talents the "Magic rise Shirt" borrows that give nothing when they come from the shirt (spell_script_names).
// The paladin and shaman talents of the same ids stay stock.
static void OffFromMagicRiseShirt(AuraScript& script, int32& amount)
{
    Player* p = script.GetUnitOwner() ? script.GetUnitOwner()->ToPlayer() : nullptr;
    Item const* item = p ? p->GetItemByGuid(script.GetAura()->GetCastItemGUID()) : nullptr;
    if (item && item->GetEntry() == MAGIC_RISE_SHIRT)
        amount = 0;
}

// 53503 and 30814: the attack power lines; ShirtSpellPower above makes the sum the original's way.
class spell_amdwow_magic_rise_shirt : public AuraScript
{
    PrepareAuraScript(spell_amdwow_magic_rise_shirt);

    void Off(AuraEffect const* /*aurEff*/, int32& amount, bool& /*canBeRecalculated*/) { OffFromMagicRiseShirt(*this, amount); }

    void Register() override
    {
        DoEffectCalcAmount += AuraEffectCalcAmountFn(spell_amdwow_magic_rise_shirt::Off, EFFECT_ALL, SPELL_AURA_MOD_SPELL_DAMAGE_OF_ATTACK_POWER);
        DoEffectCalcAmount += AuraEffectCalcAmountFn(spell_amdwow_magic_rise_shirt::Off, EFFECT_ALL, SPELL_AURA_MOD_SPELL_HEALING_OF_ATTACK_POWER);
    }
};

class spell_amdwow_magic_rise_shirt_healing : public AuraScript
{
    PrepareAuraScript(spell_amdwow_magic_rise_shirt_healing);

    void Off(AuraEffect const* /*aurEff*/, int32& amount, bool& /*canBeRecalculated*/) { OffFromMagicRiseShirt(*this, amount); }

    void OffForDruids(AuraEffect const* /*aurEff*/, int32& amount, bool& /*canBeRecalculated*/)
    {
        if (GetUnitOwner() && GetUnitOwner()->getClass() == CLASS_DRUID)
            OffFromMagicRiseShirt(*this, amount);
    }

    void Register() override
    {
        DoEffectCalcAmount += AuraEffectCalcAmountFn(spell_amdwow_magic_rise_shirt_healing::Off, EFFECT_1, SPELL_AURA_MOD_CRITICAL_HEALING_AMOUNT);
        DoEffectCalcAmount += AuraEffectCalcAmountFn(spell_amdwow_magic_rise_shirt_healing::OffForDruids, EFFECT_2, SPELL_AURA_MOD_SPELL_HEALING_OF_STAT_PERCENT);
    }
};

class amdwow_damage_worldscript : public WorldScript
{
public:
    amdwow_damage_worldscript() : WorldScript("amdwow_damage_worldscript", { WORLDHOOK_ON_STARTUP }) { }
    void OnStartup() override { LoadRates(); StartupSpellRules(); }
};

// .dps            show your damage since the last reset (total, DPS, white / ability / dot split, biggest hit)
// .dps reset      start a new measurement
// .amdwow damage reload   (GM) re-read dmg_* rows of world.amdwow_setting
class amdwow_damage_commandscript : public CommandScript
{
public:
    amdwow_damage_commandscript() : CommandScript("amdwow_damage_commandscript") { }

    ChatCommandTable GetCommands() const override
    {
        static ChatCommandTable dpsTable = {
            { "reset", HandleDpsReset, SEC_PLAYER, Console::No },
            { "",      HandleDps,      SEC_PLAYER, Console::No },
        };
        static ChatCommandTable damageTable = {
            { "reload", HandleReload, SEC_GAMEMASTER, Console::Yes },
            { "",       HandleShow,   SEC_PLAYER,     Console::Yes },
        };
        static ChatCommandTable amdwowTable = { { "damage", damageTable } };
        static ChatCommandTable root = { { "dps", dpsTable }, { "amdwow", amdwowTable } };
        return root;
    }

    static std::string Fmt(uint64 v)
    {
        if (v >= 1000000) return Acore::StringFormat("{:.2f}M", v / 1000000.0);
        if (v >= 1000) return Acore::StringFormat("{:.1f}K", v / 1000.0);
        return std::to_string(v);
    }

    static bool HandleDps(ChatHandler* handler)
    {
        Player* p = handler->GetSession()->GetPlayer();
        Meter m;   // a copy: the map threads keep writing
        {
            std::lock_guard<std::mutex> l(gMeterLock);
            auto it = gMeters.find(p->GetGUID().GetCounter());
            if (it != gMeters.end())
                m = it->second;
        }
        if (!m.hits)
        {
            handler->SendSysMessage("No damage recorded since the last .dps reset.");
            return true;
        }
        double secs = std::max(1.0, (m.lastMs - m.firstMs) / 1000.0);
        uint64 pre = m.white + m.ability + m.dot;
        auto pct = [pre](uint64 x) { return pre ? 100.0 * x / pre : 0.0; };
        handler->PSendSysMessage("DPS meter: {} damage in {:.1f} s = {} DPS, {} hits, biggest {}.", Fmt(m.total), secs, Fmt(uint64(m.total / secs)), m.hits, Fmt(m.maxHit));
        handler->PSendSysMessage("Split (before armor): white {:.0f}%, abilities {:.0f}%, periodic {:.0f}%.", pct(m.white), pct(m.ability), pct(m.dot));
        handler->PSendSysMessage("Damage rule now: abilities x{:.2f}, white x{:.2f}, periodic x{:.2f}.", gRates.abilityPct / 100.0, gRates.whitePct / 100.0, gRates.dotPct / 100.0);
        return true;
    }

    static bool HandleDpsReset(ChatHandler* handler)
    {
        {
            std::lock_guard<std::mutex> l(gMeterLock);
            gMeters.erase(handler->GetSession()->GetPlayer()->GetGUID().GetCounter());
        }
        handler->SendSysMessage("DPS meter reset. Start hitting.");
        return true;
    }

    static bool HandleShow(ChatHandler* handler)
    {
        handler->PSendSysMessage("AMDWoW damage rule: abilities/spells x{:.2f}, auto-attacks x{:.2f}, periodic x{:.2f}, PvP factor x{:.2f}.",
            gRates.abilityPct / 100.0, gRates.whitePct / 100.0, gRates.dotPct / 100.0, gRates.pvpPct / 100.0);
        handler->PSendSysMessage("Explosive Shot ticks: {}% of the ability rate. Intellect -> spell power: {}%. Resilience can cut player damage by at most {}%. Auto Shot x{:.2f} between players, x{:.2f} on creatures. Spell DoTs x{:.2f}. Healthstones heal {}% of max health.", gRates.explosivePct, gRates.intSpPct, gRates.pvpResilCapPct, gRates.pvpWhitePct / 100.0, gRates.pveWhitePct / 100.0, gRates.spellDotPct / 100.0, gRates.healthstonePct);
        std::shared_ptr<TuneSet const> tune = CurrentTune();
        handler->PSendSysMessage("Tuning rows (world.amdwow_damage_tune): {}", tune->rows.size());
        bool const staff = handler->IsConsole() || handler->GetSession()->GetSecurity() >= SEC_GAMEMASTER;   // row notes are for staff only
        for (TuneRow const& t : tune->rows)
            handler->PSendSysMessage("  class {} spec {} spell {} {}: {}%  {}", t.cls ? std::to_string(t.cls) : std::string("any"),
                t.spec < 3 ? std::to_string(t.spec) : std::string("any"), t.spell ? std::to_string(t.spell) : std::string("any"),
                TUNE_KIND_NAMES[t.kind], t.pct, staff ? t.note : std::string());
        return true;
    }

    static bool HandleReload(ChatHandler* handler)
    {
        LoadRates();
        return HandleShow(handler);
    }
};

// 32748 Deadly Throw Interrupt (equip aura of the rogue Gladiator-type gloves; all VIP rogue gloves carry it). Its DBC tooltip: Deadly
// Throw interrupts spellcasting and locks that school for 3 sec. The DBC effect is a bare dummy aura and the core has no script for
// it, so it did nothing; only the spell_proc row (Deadly Throw, on hit) exists. 32747 is the core's 3 sec interrupt.
class spell_amdwow_deadly_throw_interrupt : public AuraScript
{
    PrepareAuraScript(spell_amdwow_deadly_throw_interrupt);

    bool Validate(SpellInfo const* /*spellInfo*/) override
    {
        return ValidateSpellInfo({ SPELL_INTERRUPT_NONPLAYER });
    }

    void HandleProc(AuraEffect const* aurEff, ProcEventInfo& eventInfo)
    {
        PreventDefaultAction();
        if (Unit* target = eventInfo.GetActionTarget())
            GetTarget()->CastSpell(target, SPELL_INTERRUPT_NONPLAYER, true, nullptr, aurEff);
    }

    void Register() override
    {
        OnEffectProc += AuraEffectProcFn(spell_amdwow_deadly_throw_interrupt::HandleProc, EFFECT_0, SPELL_AURA_DUMMY);
    }
};

void AddAmdwowDamageScripts()
{
    new amdwow_damage_unitscript();
    new amdwow_damage_playerscript();
    new amdwow_damage_worldscript();
    RegisterSpellScript(spell_amdwow_dk_spell_k);
    RegisterSpellScript(spell_amdwow_divine_aegis);
    RegisterSpellScript(spell_amdwow_magic_rise_shirt);
    RegisterSpellScript(spell_amdwow_magic_rise_shirt_healing);
    RegisterSpellScript(spell_amdwow_deadly_throw_interrupt);
    new amdwow_damage_commandscript();
}
