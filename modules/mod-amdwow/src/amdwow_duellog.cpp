
#include "Config.h"
#include "DatabaseEnv.h"
#include "Item.h"
#include "Log.h"
#include "Map.h"
#include "ObjectAccessor.h"
#include "Pet.h"
#include "Player.h"
#include "ScriptMgr.h"
#include "Spell.h"
#include "SpellAuraEffects.h"
#include "SpellAuras.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "TemporarySummon.h"
#include "StringFormat.h"
#include "SmartEnum.h"
#include "Timer.h"
#include <atomic>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace AmdwowLogCfg
{
    std::atomic<uint32> duelLog{0}, arenaLog{1};
}

#include "AmdwowCoreHooks.h"
#ifdef _WIN32
#define gmtime_r(t, out) gmtime_s((out), (t))   // the Windows compiler's name for it, arguments swapped
#endif

namespace DuelLab { bool Used(uint64 g); bool AuraList(); bool AtGo(Player* p1, Player* p2); }
void AmdwowLabCrowdNote(Player* p, std::string const& text);
void AmdwowDuelLogGoSnapshot(Player* p, Player* o);
char const* AmdwowHealClass(SpellInfo const* si);
float AmdwowExpertisePct(Player const* attacker, Unit const* victim, WeaponAttackType attType, bool strike);   // amdwow_damage.cpp

namespace
{
    constexpr uint32 SNAP_MS = 500;

    struct DuelLog
    {
        FILE* f = nullptr;
        uint32 startMs = 0, timer = 0, mapId = 0, instId = 0;
        bool placed = false;
        ObjectGuid a, b;
        std::string name[2];
        uint32 wRoll[2] = {}, wLand[2] = {}, aCast[2] = {}, aLand[2] = {};
        uint32 wMiss[2] = {}, wDodge[2] = {}, wParry[2] = {}, wBack[2] = {};   // white swings by the core's roll; wBack = rolled from behind
        uint32 sCast[2] = {}, sLand[2] = {}, sTick[2] = {};
        bool rollNoted[2] = {};
        bool pve = false;
        uint64 dmg[2] = {};
        uint32 hits[2] = {}, maxHit[2] = {};
        ~DuelLog() { if (f) fclose(f); }
    };
    std::mutex gLock;
    std::atomic<uint32> gOpen{0};   // open duel logs: the damage hooks return at once while this is 0
    std::unordered_map<ObjectGuid, std::shared_ptr<DuelLog>> gByPlayer;   // both duellists point at the same log

    std::string Dir()
    {
        std::string d = sConfigMgr->GetOption<std::string>("LogsDir", "");
        if (!d.empty() && d.back() != '/')
            d += '/';
        return d + "duel/";
    }

    void Line(DuelLog& m, std::string const& s)
    {
        if (m.f)
            fprintf(m.f, "+%6.1f %s\n", getMSTimeDiff(m.startMs, getMSTime()) / 1000.0, s.c_str());
    }

    std::shared_ptr<DuelLog> Find(Player* p)
    {
        auto it = gByPlayer.find(p->GetGUID());
        return it == gByPlayer.end() ? nullptr : it->second;
    }

    char const* Ctrl(Unit* u)
    {
        if (u->HasUnitState(UNIT_STATE_STUNNED)) return "STUN";
        if (u->HasUnitState(UNIT_STATE_FLEEING)) return "FEAR";
        if (u->HasUnitState(UNIT_STATE_CONFUSED)) return "CONF";
        if (u->HasUnitFlag(UNIT_FLAG_SILENCED)) return "SILENCE";
        if (u->HasUnitFlag(UNIT_FLAG_PACIFIED)) return "PACIFY";
        return "-";
    }

    void AuraStart(DuelLog& m, Unit* p)
    {
        std::string list;
        for (auto const& [id, app] : p->GetAppliedAuras())
        {
            Aura const* au = app->GetBase();
            if (au->IsPassive())
                continue;
            Unit* c = au->GetCaster();
            list += Acore::StringFormat(" | {} '{}' by {} {}", id, au->GetSpellInfo()->SpellName[0], c ? c->GetName() : "?",
                au->GetMaxDuration() > 0 ? Acore::StringFormat("{:.1f}s left", au->GetDuration() / 1000.0) : std::string("perm"));
            if (list.size() > 3500) { list += " | ..."; break; }
        }
        Line(m, Acore::StringFormat("AURASTART {}{}", p->GetName(), list.empty() ? " | none" : list));
    }

    // Rage, energy or runic power, and a rogue's or cat's combo points: a button held back can only be judged with them in sight
    std::string OwnPower(Player* p)
    {
        switch (p->getPowerType())
        {
            case POWER_RAGE:         return Acore::StringFormat(" rage {}", p->GetPower(POWER_RAGE) / 10);
            case POWER_ENERGY:       return Acore::StringFormat(" energy {} points {}", p->GetPower(POWER_ENERGY), p->GetComboPoints());
            case POWER_RUNIC_POWER:  return Acore::StringFormat(" runic {}", p->GetPower(POWER_RUNIC_POWER) / 10);
            default:                 return "";
        }
    }

    void Snap(DuelLog& m, Player* p, Unit* o)
    {
        Spell* cast = p->GetCurrentSpell(CURRENT_GENERIC_SPELL);
        if (!cast) cast = p->GetCurrentSpell(CURRENT_CHANNELED_SPELL);
        Pet* pet = p->GetPet();
        Line(m, Acore::StringFormat("SNAP {:<12} hp {:5.1f}% pos ({:.1f},{:.1f},{:.1f}) d {:5.1f} speed {:4.1f}{}{}{} ctrl {} cast {}{}{}{}{}{}{}",
            p->GetName(), p->GetHealthPct(), p->GetPositionX(), p->GetPositionY(), p->GetPositionZ(), p->GetExactDist(o), p->GetSpeed(MOVE_RUN),
            p->isMoving() ? " moving" : " still", p->HasAuraType(SPELL_AURA_MOD_DECREASE_SPEED) ? " SLOWED" : "",
            p->HasAuraType(SPELL_AURA_MOD_ROOT) ? " ROOTED" : "", Ctrl(p), cast ? cast->GetSpellInfo()->Id : 0,
            p->GetCurrentSpell(CURRENT_AUTOREPEAT_SPELL) ? " autoshot" : "", p->HasInArc(float(M_PI), o) ? "" : " facing-away",
            p->IsWithinLOSInMap(o) ? "" : " NO-LOS",
            pet && pet->IsAlive() ? Acore::StringFormat(" pet {:.0f}% d {:.1f}", pet->GetHealthPct(), pet->GetExactDist(o)) : "",
            p->getPowerType() == POWER_MANA || p->GetMaxPower(POWER_MANA) > 0
                ? Acore::StringFormat(" mana {}/{}", p->GetPower(POWER_MANA), p->GetMaxPower(POWER_MANA)) : "", OwnPower(p)));
    }

    char const* CastMark(Spell const* spell)
    {
        if (spell->IsTriggered())
            return " [proc]";
        return spell->GetSpellInfo()->StartRecoveryTime > 0 ? " [press]" : " [off-gcd]";
    }

    int CastKind(Spell const* spell)
    {
        SpellInfo const* si = spell->GetSpellInfo();
        if (spell->IsTriggered())
            return 0;
        bool direct = si->HasEffect(SPELL_EFFECT_WEAPON_DAMAGE) || si->HasEffect(SPELL_EFFECT_WEAPON_DAMAGE_NOSCHOOL)
            || si->HasEffect(SPELL_EFFECT_NORMALIZED_WEAPON_DMG) || si->HasEffect(SPELL_EFFECT_WEAPON_PERCENT_DAMAGE)
            || si->HasEffect(SPELL_EFFECT_SCHOOL_DAMAGE);
        if (si->DmgClass == SPELL_DAMAGE_CLASS_MELEE)
            return direct ? 1 : 0;
        return direct || si->HasEffect(SPELL_EFFECT_HEALTH_LEECH) || si->HasAura(SPELL_AURA_PERIODIC_DAMAGE) || si->HasAura(SPELL_AURA_PERIODIC_LEECH)
            || si->HasAura(SPELL_AURA_PERIODIC_DAMAGE_PERCENT) ? 2 : 0;
    }
    // a staged damage line of the log's own duellist (not its pet): which counter it belongs to
    void CountLanded(DuelLog& m, int i, char kind, uint32 spell)
    {
        if (kind == 'W')
        {
            ++m.wLand[i];
            return;
        }
        SpellInfo const* si = sSpellMgr->GetSpellInfo(spell);
        if (!si)
            return;
        if (si->DmgClass == SPELL_DAMAGE_CLASS_MELEE)
        {
            if (kind != 'P')
                ++m.aLand[i];
        }
        else if (kind == 'P')
            ++m.sTick[i];
        else
            ++m.sLand[i];
    }

    void Close(Player* p, std::string const& why)
    {
        std::lock_guard l(gLock);
        std::shared_ptr<DuelLog> m = Find(p);
        if (!m)
            return;
        for (int i = 0; i < 2; ++i)
            Line(*m, Acore::StringFormat("MELEE {}: white swings {} rolled, {} landed, {} did no damage ({} missed, {} dodged, {} parried, the rest fully absorbed; {} of the rolled from behind; "
                "rolled is an upper bound, it can exceed the swings that fit the time); ability swings {} cast, {} damage lines (a two-weapon strike gives two)",
                m->name[i], m->wRoll[i], m->wLand[i], m->wRoll[i] > m->wLand[i] ? m->wRoll[i] - m->wLand[i] : 0, m->wMiss[i], m->wDodge[i],
                m->wParry[i], m->wBack[i], m->aCast[i], m->aLand[i]));
        for (int i = 0; i < 2; ++i)
            Line(*m, Acore::StringFormat("SPELL {}: damaging spells and shots {} cast, {} direct damage lines, {} tick lines (resisted / missed / immune "
                "casts are not visible: cast minus landed is the nearest reading; an area or multi-effect spell gives several lines per cast)",
                m->name[i], m->sCast[i], m->sLand[i], m->sTick[i]));
        Line(*m, why);
        if (gOpen)
            --gOpen;
        gByPlayer.erase(m->a);
        gByPlayer.erase(m->b);
    }
}

namespace AmdwowDuelDmg
{
    // tLateStage: set by amdwow_damage.cpp while it stages from the core's last-step call (gAmdwowSpellDamageLast), where
    // "pre" is already after armor, crit, resilience, absorb and resist. Auto Shot / Wild Quiver stage at the stock hook.
    thread_local bool tLateStage = false;
    struct Pending { ObjectGuid att, vic; uint32 spell = 0, school = 0, pre = 0, armor = 0, resil = 0, ms = 0; char kind = '?'; float dotResil = 0.f;
                     uint8 whiteCalls = 0; uint32 hookIn = 0; bool late = false; };
    thread_local Pending tPend;
    struct HealPend { ObjectGuid a, b; SpellInfo const* si = nullptr; uint32 amount = 0, ms = 0; };
    thread_local HealPend tHeal;
    struct IntPend { ObjectGuid by, victim; uint32 bySpell = 0, victimSpell = 0, ms = 0; int32 left = 0; };
    thread_local IntPend tInt;

    ObjectGuid gWatch;
    std::mutex gWatchLock;
    std::vector<std::string> gWatchLines;

    void Watch(ObjectGuid g)
    {
        std::lock_guard l(gWatchLock);
        if (bool(gWatch) != bool(g))
        {
            if (g) ++gOpen;
            else if (gOpen) --gOpen;
        }
        gWatch = g;
        gWatchLines.clear();
    }

    std::vector<std::string> WatchLines()
    {
        std::lock_guard l(gWatchLock);
        std::vector<std::string> out;
        out.swap(gWatchLines);
        return out;
    }

    void Stage(Unit* vic, Unit* att, uint32 pre, SpellInfo const* si, char kind, uint32 hookIn)
    {
        if (!gOpen || !vic || !att || att == vic)
            return;
        Pending& p = tPend;
        Pending add;
        if (kind == 'W' && p.kind == 'W' && p.whiteCalls == 1 && att->IsPlayer() && p.att == att->GetGUID() && p.vic == vic->GetGUID()
            && getMSTimeDiff(p.ms, getMSTime()) < 5)
            add = p;
        p.whiteCalls = kind == 'W' ? (add.whiteCalls ? 2 : 1) : 0;
        p.hookIn = hookIn;
        p.att = att->GetGUID(); p.vic = vic->GetGUID(); p.spell = si ? si->Id : 0; p.pre = pre; p.kind = kind; p.ms = getMSTime();
        p.dotResil = 0.f;
        SpellSchoolMask mask = si ? si->GetSchoolMask() : att->GetMeleeDamageSchoolMask();
        p.school = uint32(mask);
        p.armor = Unit::IsDamageReducedByArmor(mask, si) ? Unit::CalcArmorReducedDamage(att, vic, pre, si, 0, BASE_ATTACK) : pre;
        uint32 cut = !si || si->DmgClass == SPELL_DAMAGE_CLASS_MELEE ? vic->GetMeleeDamageReduction(p.armor)
            : si->DmgClass == SPELL_DAMAGE_CLASS_RANGED ? vic->GetRangedDamageReduction(p.armor) : vic->GetSpellDamageReduction(p.armor);
        p.resil = p.armor > cut ? p.armor - cut : 0;
        p.late = kind == 'D' && tLateStage;
        if (p.late)
            p.armor = p.resil = pre;
        p.pre += add.pre; p.armor += add.armor; p.resil += add.resil;
    }

    void TickResil(Unit* vic, Unit* att, float pct)
    {
        if (!gOpen || !vic || !att)
            return;
        Pending& p = tPend;
        if (p.kind != 'P' || p.att != att->GetGUID() || p.vic != vic->GetGUID())
            return;
        p.resil = uint32(float(p.resil) * (1.0f - pct / 100.0f));
        p.dotResil = pct;
    }

    struct KNote { uint32 spell = 0, k = 0, ms = 0; };
    static std::mutex gKLock;
    static std::unordered_map<uint64, KNote> gKNotes;
    void NoteK(Unit* caster, uint32 spell, uint32 k)
    {
        if (!gOpen || !caster)
            return;
        std::lock_guard l(gKLock);
        if (gKNotes.size() > 4096)
            gKNotes.clear();
        gKNotes[caster->GetGUID().GetRawValue()] = { spell, k, getMSTime() };
    }
    static std::string KSuffix(Unit* att)
    {
        Pending const& p = tPend;
        if (p.kind != 'D' || !p.spell || p.att != att->GetGUID())
            return "";
        std::lock_guard l(gKLock);
        auto it = gKNotes.find(att->GetGUID().GetRawValue());
        if (it == gKNotes.end() || it->second.spell != p.spell || getMSTimeDiff(it->second.ms, getMSTime()) > 3000)
            return "";
        return Acore::StringFormat(" k {}", it->second.k);
    }

    static std::string HitSuffix(Unit* att, Unit* vic)
    {
        AmdwowLastHit const& h = gAmdwowLastHit;
        if (h.attacker != att->GetGUID() || h.victim != vic->GetGUID())
            return "";
        std::string out = Acore::StringFormat(" crit {} absorbed {} resisted {} blocked {}", h.crit ? 1 : 0, h.absorb, h.resist, h.blocked);
        Pending const& p = tPend;
        if (p.kind == 'D' && p.late && p.hookIn && p.att == att->GetGUID() && p.vic == vic->GetGUID())
        {
            double sc = double(p.pre) / double(p.hookIn);
            out += Acore::StringFormat(" hookscale {:.4f} absorbed_scaled {:.0f} resisted_scaled {:.0f}", sc, double(h.absorb) * sc, double(h.resist) * sc);
        }
        out += KSuffix(att);
        return out;
    }

    struct LastCast { ObjectGuid caster; uint32 spell = 0, school = 0, ms = 0; };
    static thread_local LastCast tCast;
    void NoteCast(Unit* caster, SpellInfo const* si)
    {
        tCast.caster = caster->GetGUID(); tCast.spell = si->Id; tCast.school = si->GetSchoolMask(); tCast.ms = getMSTime();
    }
    static void NoDamageUnstaged(Unit* att, Unit* vic)
    {
        AmdwowLastHit const h = gAmdwowLastHit;
        if (h.attacker != att->GetGUID() || h.victim != vic->GetGUID() || (!h.absorb && !h.resist && !h.blocked))
            return;
        LastCast c = tCast;
        if (c.caster != att->GetGUID() || getMSTimeDiff(c.ms, getMSTime()) > 10)
            c = LastCast();
        Player* pa = att->GetCharmerOrOwnerPlayerOrPlayerItself();
        Player* pv = vic->GetCharmerOrOwnerPlayerOrPlayerItself();
        if (pa == pv || (!pa && !pv))
            return;
        std::lock_guard l(gLock);
        std::shared_ptr<DuelLog> m = Find(pa ? pa : pv);
        if (!m)
            return;
        if (pa && pv ? (m->a != pv->GetGUID() && m->b != pv->GetGUID()) : (!m->pve || m->b != (pa ? vic : att)->GetGUID()))
            return;
        gAmdwowLastHit = AmdwowLastHit();   // tCast stays: an area spell can be resisted in full by a second target
        Line(*m, Acore::StringFormat("NODMG {} -> {} spell {} direct school {} pre 0 armor 0 resil 0 final 0: nothing got through crit {} absorbed {} resisted {} blocked {} unstaged{}{}",
            att->GetName(), vic->GetName(), c.spell, c.school, h.crit ? 1 : 0, h.absorb, h.resist, h.blocked,
            h.resist && !h.absorb && !h.blocked ? " (full resist)" : h.absorb && !h.resist && !h.blocked ? " (full absorb)" : "",
            c.spell ? "" : " (spell unknown: not cast in the same instant)"));
    }

    void NoDamage(Unit* att, Unit* vic)
    {
        Pending q = tPend;
        if (q.att != att->GetGUID() || q.vic != vic->GetGUID() || getMSTimeDiff(q.ms, getMSTime()) >= 100)
        {
            NoDamageUnstaged(att, vic);
            return;
        }
        Player* pa = att->GetCharmerOrOwnerPlayerOrPlayerItself();
        Player* pv = vic->GetCharmerOrOwnerPlayerOrPlayerItself();
        if (pa == pv || (!pa && !pv))
            return;
        std::string const hs = HitSuffix(att, vic);
        std::lock_guard l(gLock);
        std::shared_ptr<DuelLog> m = Find(pa ? pa : pv);
        if (!m)
            return;
        if (pa && pv ? (m->a != pv->GetGUID() && m->b != pv->GetGUID()) : (!m->pve || m->b != (pa ? vic : att)->GetGUID()))
            return;
        tPend = Pending();
        Line(*m, Acore::StringFormat("NODMG {} -> {} spell {} {} school {} pre {} armor {} resil {} final 0: nothing got through{}", att->GetName(),
            vic->GetName(), q.spell, q.kind == 'W' ? "white" : q.kind == 'P' ? "tick" : "direct", q.school, q.pre, q.armor, q.resil, hs));
    }

    void Final(Unit* att, Unit* vic, uint32 damage)
    {
        if (gOpen && att && vic && !damage && att != vic)
            NoDamage(att, vic);
        if (!gOpen || !att || !vic || !damage || att == vic)
            return;
        std::string const hs = HitSuffix(att, vic);
        if (gWatch && (att->GetGUID() == gWatch || vic->GetGUID() == gWatch))
        {
            Pending const& w = tPend;
            bool st = w.att == att->GetGUID() && w.vic == vic->GetGUID() && getMSTimeDiff(w.ms, getMSTime()) < 100;
            std::lock_guard l(gWatchLock);
            if (gWatchLines.size() < 200)
                gWatchLines.push_back(st
                    ? Acore::StringFormat("SWING {} -> {} spell {} {} pre {} armor {} resil {} final {}{}", att->GetName(), vic->GetName(), w.spell,
                        w.kind == 'W' ? "white" : w.kind == 'P' ? "tick" : "direct", w.pre, w.armor, w.resil, damage, hs)
                    : Acore::StringFormat("SWING {} -> {} final {} (no stage seen)", att->GetName(), vic->GetName(), damage));
        }
        Player* pa = att->GetCharmerOrOwnerPlayerOrPlayerItself();
        Player* pv = vic->GetCharmerOrOwnerPlayerOrPlayerItself();
        if (pa == pv)
            return;
        if (!pa || !pv)
        {
            Player* pl = pa ? pa : pv;
            Unit* mob = pa ? vic : att;
            Pending q = tPend;
            bool st = q.att == att->GetGUID() && q.vic == vic->GetGUID() && getMSTimeDiff(q.ms, getMSTime()) < 100;
            std::lock_guard l(gLock);
            std::shared_ptr<DuelLog> m = Find(pl);
            if (!m || !m->pve || m->b != mob->GetGUID())
                return;
            if (st)
                tPend = Pending();
            int i = pa ? 0 : 1;
            m->dmg[i] += damage;
            ++m->hits[i];
            m->maxHit[i] = std::max(m->maxHit[i], damage);
            if (st && (att == pl || att == mob))
                CountLanded(*m, i, q.kind, q.spell);
            if (st)
                Line(*m, Acore::StringFormat("DMG {} -> {} spell {} {} school {} pre {} armor {} resil {} final {} x{:.2f}{}{}", att->GetName(), vic->GetName(),
                    q.spell, q.kind == 'W' ? "white" : q.kind == 'P' ? "tick" : "direct", q.school, q.pre, q.armor, q.resil, damage,
                    q.resil ? float(damage) / float(q.resil) : 0.f,
                    q.kind != 'P' && !vic->HasInArc(float(M_PI), att) ? " behind" : q.kind == 'P' && q.dotResil > 0.f ? Acore::StringFormat(" dotresil {:.2f}%", q.dotResil).c_str() : "", hs));
            else
                Line(*m, Acore::StringFormat("DMG {} -> {} final {} (no stage seen: not through the melee / spell / periodic hooks)", att->GetName(),
                    vic->GetName(), damage));
            return;
        }
        Pending p = tPend;
        bool staged = p.att == att->GetGUID() && p.vic == vic->GetGUID() && getMSTimeDiff(p.ms, getMSTime()) < 100;
        bool copy = false;
        if (!staged && att->GetEntry() == 27893 && p.kind == 'W' && p.att == att->GetOwnerGUID() && p.vic == vic->GetGUID()
            && getMSTimeDiff(p.ms, getMSTime()) < 100)
        {
            staged = copy = true;
            p.pre /= 2; p.armor /= 2; p.resil /= 2;
        }
        if (staged)
            tPend = Pending();
        std::lock_guard l(gLock);
        std::shared_ptr<DuelLog> m = Find(pa);
        if (!m || (m->a != pv->GetGUID() && m->b != pv->GetGUID()))
            return;
        if (staged && !copy && att == pa)
        {
            int i = m->a == pa->GetGUID() ? 0 : 1;
            CountLanded(*m, i, p.kind, p.spell);
        }
        if (staged)
            Line(*m, Acore::StringFormat("DMG {} -> {} spell {} {} school {} pre {} armor {} resil {} final {} x{:.2f}{}{}", att->GetName(), vic->GetName(),
                p.spell, copy ? "white-copy" : p.kind == 'W' ? "white" : p.kind == 'P' ? "tick" : "direct", p.school, p.pre, p.armor, p.resil, damage,
                p.resil ? float(damage) / float(p.resil) : 0.f,
                    p.kind != 'P' && !vic->HasInArc(float(M_PI), att) ? " behind" : p.kind == 'P' && p.dotResil > 0.f ? Acore::StringFormat(" dotresil {:.2f}%", p.dotResil).c_str() : "", hs));
        else
            Line(*m, Acore::StringFormat("DMG {} -> {} final {} (no stage seen: not through the melee / spell / periodic hooks)", att->GetName(),
                vic->GetName(), damage));
    }
}

namespace
{
    void GearLines(DuelLog& m, Player* p, Player* o)
    {
        std::string items;
        for (uint8 slot = EQUIPMENT_SLOT_START; slot < EQUIPMENT_SLOT_END; ++slot)
        {
            Item* it = p->GetItemByPos(INVENTORY_SLOT_BAG_0, slot);
            items += Acore::StringFormat("{}{}", slot ? "," : "", it ? it->GetEntry() : 0);
        }
        Line(m, Acore::StringFormat("GEAR {} items {} armor {} auras {} crit {:.1f}% critrating {} agility {:.0f} dodge {:.2f}% dodgesheet {:.2f}% dodgerating {} defense {:.0f} defrating {} dodgeauras {}% parry {:.2f}% block {:.2f}% "
            "missed-by-opponent {:.2f}% expertise {} exprating {} hitrating {} ap {:.0f} sp {} healsp {}{} resilrating {} resil {:.2f}% res holy {} fire {} nature {} frost {} shadow {} arcane {} rap {:.0f} apbase {} apmodsraw {:#x} apmodslo {} apmodshi {} apmult {:.3f} rapbase {} rapmodsraw {:#x}", p->GetName(), items, p->GetArmor(), p->GetAppliedAuras().size(),
            p->GetFloatValue(PLAYER_CRIT_PERCENTAGE), p->GetUInt32Value(PLAYER_FIELD_COMBAT_RATING_1 + CR_CRIT_MELEE), p->GetStat(STAT_AGILITY),
            p->GetUnitDodgeChance(), p->GetFloatValue(PLAYER_DODGE_PERCENTAGE), p->GetUInt32Value(PLAYER_FIELD_COMBAT_RATING_1 + CR_DODGE),
            float(p->GetSkillValue(SKILL_DEFENSE)) + p->GetRatingBonusValue(CR_DEFENSE_SKILL), p->GetUInt32Value(PLAYER_FIELD_COMBAT_RATING_1 + CR_DEFENSE_SKILL),
            p->GetTotalAuraModifier(SPELL_AURA_MOD_DODGE_PERCENT),
            p->GetUnitParryChance(), p->GetUnitBlockChance(),
            o->MeleeSpellMissChance(p, BASE_ATTACK, int32(static_cast<Unit*>(o)->GetWeaponSkillValue(BASE_ATTACK, p)) - int32(static_cast<Unit*>(p)->GetMaxSkillValueForLevel(o)), 0),
            p->GetUInt32Value(PLAYER_EXPERTISE), p->GetUInt32Value(PLAYER_FIELD_COMBAT_RATING_1 + CR_EXPERTISE),
            p->GetUInt32Value(PLAYER_FIELD_COMBAT_RATING_1 + CR_HIT_MELEE),
            p->GetTotalAttackPowerValue(BASE_ATTACK), p->SpellBaseDamageBonusDone(SPELL_SCHOOL_MASK_ALL),
            p->SpellBaseHealingBonusDone(SPELL_SCHOOL_MASK_ALL),
            p->getClass() != CLASS_DEATH_KNIGHT ? "" : p->HasAura(48263) ? " presence frost" : p->HasAura(48266) ? " presence blood"
                : p->HasAura(48265) ? " presence unholy" : " presence none",
            p->GetUInt32Value(PLAYER_FIELD_COMBAT_RATING_1 + CR_CRIT_TAKEN_SPELL), p->GetRatingBonusValue(CR_CRIT_TAKEN_SPELL),
            p->GetResistance(SPELL_SCHOOL_HOLY), p->GetResistance(SPELL_SCHOOL_FIRE), p->GetResistance(SPELL_SCHOOL_NATURE),
            p->GetResistance(SPELL_SCHOOL_FROST), p->GetResistance(SPELL_SCHOOL_SHADOW), p->GetResistance(SPELL_SCHOOL_ARCANE),
            p->GetTotalAttackPowerValue(RANGED_ATTACK),
            p->GetInt32Value(UNIT_FIELD_ATTACK_POWER), p->GetUInt32Value(UNIT_FIELD_ATTACK_POWER_MODS),
            int32(int16(p->GetUInt32Value(UNIT_FIELD_ATTACK_POWER_MODS) & 0xFFFF)), int32(int16(p->GetUInt32Value(UNIT_FIELD_ATTACK_POWER_MODS) >> 16)),
            p->GetFloatValue(UNIT_FIELD_ATTACK_POWER_MULTIPLIER),
            p->GetInt32Value(UNIT_FIELD_RANGED_ATTACK_POWER), p->GetUInt32Value(UNIT_FIELD_RANGED_ATTACK_POWER_MODS)));
        AuraStart(m, p);
        if (DuelLab::AuraList())
        {
            std::string list;
            for (auto const& [id, app] : p->GetAppliedAuras())
            {
                std::string eff;
                for (uint8 e = 0; e < MAX_SPELL_EFFECTS; ++e)
                    if (AuraEffect const* ae = app->GetBase()->GetEffect(e); ae && ae->GetAmount())
                        eff += Acore::StringFormat("{}{}={}", eff.empty() ? "" : ",", uint32(ae->GetAuraType()), ae->GetAmount());
                list += Acore::StringFormat(" {}{}", id, eff.empty() ? "" : "(" + eff + ")");
                if (list.size() > 3500) { list += " ..."; break; }
            }
            Line(m, Acore::StringFormat("AURAS {}{}", p->GetName(), list));
        }
    }

}

class amdwow_duellog_player : public PlayerScript
{
public:
    amdwow_duellog_player() : PlayerScript("amdwow_duellog_player",
        { PLAYERHOOK_ON_DUEL_START, PLAYERHOOK_ON_DUEL_END, PLAYERHOOK_ON_SPELL_CAST, PLAYERHOOK_ON_LOGOUT }) { }

    void OnPlayerDuelStart(Player* p1, Player* p2) override
    {
        if (!p1 || !p2)
            return;
        if (!DuelLab::AtGo(p1, p2))
            return;
        uint32 mode = AmdwowLogCfg::duelLog.load(std::memory_order_relaxed);   // no query on the map thread
        bool lab = DuelLab::Used(p1->GetGUID().GetRawValue()) || DuelLab::Used(p2->GetGUID().GetRawValue());
        if (!mode || (mode == 1 && !lab))
            return;
        std::error_code ec;
        std::filesystem::create_directories(Dir(), ec);
    std::filesystem::permissions(Dir(), std::filesystem::perms::all, ec);
        time_t t = time(nullptr);
        tm g{};
        gmtime_r(&t, &g);
        char b[32];
        strftime(b, sizeof(b), "%Y%m%d-%H%M%S", &g);
        auto m = std::make_shared<DuelLog>();
        std::string path = Acore::StringFormat("{}duel_{}_{}_{}.log", Dir(), b, p1->GetName(), p2->GetName());
        m->f = fopen(path.c_str(), "w");
        if (!m->f)
            return;
        m->startMs = getMSTime();
        m->a = p1->GetGUID();
        m->b = p2->GetGUID();
        m->mapId = p1->GetMapId();
        m->instId = p1->GetInstanceId();
        for (Player* p : { p1, p2 })
            Line(*m, Acore::StringFormat("START {} class {} level {} hp {} at ({:.1f},{:.1f},{:.1f}), {:.1f} yd apart", p->GetName(), p->getClass(),
                                         p->GetLevel(), p->GetMaxHealth(), p->GetPositionX(), p->GetPositionY(), p->GetPositionZ(), p1->GetExactDist(p2)));
        for (Player* p : { p1, p2 })
        {
            m->name[p == p1 ? 0 : 1] = p->GetName();
            if (lab)
                Line(*m, Acore::StringFormat("NOTE {} test duel: the GEAR / AURASTART lines are written at go, after the kit and prebuff steps", p->GetName()));
            else
                GearLines(*m, p, p == p1 ? p2 : p1);
        }
        {
            std::lock_guard l(gLock);
            gByPlayer[m->a] = m;
            gByPlayer[m->b] = m;
            ++gOpen;
        }
        if (lab)
        {
            AmdwowDuelLogGoSnapshot(p1, p2);
            AmdwowDuelLogGoSnapshot(p2, p1);
        }
    }

    void OnPlayerDuelEnd(Player* winner, Player* loser, DuelCompleteType type) override
    {
        if (winner)
            Close(winner, Acore::StringFormat("END winner {} loser {} type {} (0 interrupted, 1 won, 2 fled); winner hp {:.1f}% loser hp {:.1f}%",
                                              winner->GetName(), loser ? loser->GetName() : "?", uint32(type), winner->GetHealthPct(),
                                              loser ? loser->GetHealthPct() : 0.f));
    }

    void OnPlayerLogout(Player* p) override { Close(p, "END logout"); }

    void OnPlayerSpellCast(Player* p, Spell* spell, bool /*skipCheck*/) override
    {
        if (!p || !spell || (!p->duel && !gOpen))
            return;
        if (gOpen && spell->GetSpellInfo() && !spell->GetSpellInfo()->IsPositive())
            AmdwowDuelDmg::NoteCast(p, spell->GetSpellInfo());
        std::lock_guard l(gLock);
        std::shared_ptr<DuelLog> m = Find(p);
        if (!m)
            return;
        if (m->pve)
        {
            SpellInfo const* csi = spell->GetSpellInfo();
            if (int k = CastKind(spell))
                ++(k == 1 ? m->aCast : m->sCast)[0];
            Line(*m, Acore::StringFormat("CAST {:<12} {} {}{}", p->GetName(), csi->Id, csi->SpellName[0], CastMark(spell)));
            return;
        }
        if (!p->duel)
            return;
        Player* o = p->duel->Opponent;
        if (o)
        {
            Spell* oc = o->GetCurrentSpell(CURRENT_GENERIC_SPELL);
            if (!oc) oc = o->GetCurrentSpell(CURRENT_CHANNELED_SPELL);
            AmdwowDuelDmg::IntPend& ip = AmdwowDuelDmg::tInt;
            ip = AmdwowDuelDmg::IntPend();
            if (oc)
            {
                ip.by = p->GetGUID(); ip.victim = o->GetGUID(); ip.bySpell = spell->GetSpellInfo()->Id;
                ip.victimSpell = oc->GetSpellInfo()->Id; ip.left = oc->GetCastTimeRemaining(); ip.ms = getMSTime();
            }
        }
        if (int k = CastKind(spell))
            ++(k == 1 ? m->aCast : m->sCast)[m->a == p->GetGUID() ? 0 : 1];
        Line(*m, Acore::StringFormat("CAST {:<12} {} {}{}{}", p->GetName(), spell->GetSpellInfo()->Id, spell->GetSpellInfo()->SpellName[0],
                                     o && o->IsInMap(p) ? Acore::StringFormat(" (opponent at {:.1f} yd)", p->GetExactDist(o)) : "", CastMark(spell)));
    }
};

void AmdwowDuelLogGoSnapshot(Player* p, Player* o)
{
    if (!gOpen || !p || !o)
        return;
    std::lock_guard l(gLock);
    std::shared_ptr<DuelLog> m = Find(p);
    if (!m || m->pve)
        return;
    Powers pt = p->getPowerType();
    Line(*m, Acore::StringFormat("GO {} hp {} of {} at go power {} {} of {}", p->GetName(), p->GetHealth(), p->GetMaxHealth(),
        uint32(pt), p->GetPower(pt), p->GetMaxPower(pt)));
    GearLines(*m, p, o);
}

class amdwow_duellog_map : public AllMapScript
{
public:
    amdwow_duellog_map() : AllMapScript("amdwow_duellog_map", { ALLMAPHOOK_ON_MAP_UPDATE }) { }

    void OnMapUpdate(Map* map, uint32 diff) override
    {
        if (!gOpen.load(std::memory_order_relaxed))
            return;
        std::lock_guard l(gLock);
        if (gByPlayer.empty())
            return;
        for (auto const& [guid, m] : gByPlayer)
        {
            if (guid != m->a || m->mapId != map->GetId() || m->instId != map->GetInstanceId())
                continue;   // once per log, on its own map only
            m->timer += diff;
            if (m->timer < SNAP_MS)
                continue;
            m->timer = 0;
            Player* a = ObjectAccessor::GetPlayer(map, m->a);
            if (a && m->pve)
            {
                if (Creature* c = ObjectAccessor::GetCreature(*a, m->b))
                {
                    Snap(*m, a, c);
                    Line(*m, Acore::StringFormat("SNAP {:<12} hp {:5.1f}% ({} of {})", c->GetName(), c->GetHealthPct(), c->GetHealth(), c->GetMaxHealth()));
                    fflush(m->f);
                }
                continue;
            }
            Player* b = ObjectAccessor::GetPlayer(map, m->b);
            if (!a || !b)
                continue;
            if (!m->placed)
            {
                m->placed = true;
                auto PetOf = [](Player* p) -> std::string
                {
                    if (Pet* pet = p->GetPet())
                        return Acore::StringFormat("pet entry {} {} max health {} ({:.2f} of owner {}) max mana {} ({:.2f} of owner {})",
                            pet->GetEntry(), pet->IsAlive() ? "alive" : "dead", pet->GetMaxHealth(),
                            p->GetMaxHealth() ? float(pet->GetMaxHealth()) / float(p->GetMaxHealth()) : 0.0f, p->GetMaxHealth(),
                            pet->GetMaxPower(POWER_MANA),
                            p->GetMaxPower(POWER_MANA) ? float(pet->GetMaxPower(POWER_MANA)) / float(p->GetMaxPower(POWER_MANA)) : 0.0f,
                            p->GetMaxPower(POWER_MANA));
                    for (Unit* c : p->m_Controlled)
                        if (c && c->IsAlive())
                            return Acore::StringFormat("no pet, controls entry {} max health {} ({:.2f} of owner {}) max mana {}", c->GetEntry(),
                                c->GetMaxHealth(), p->GetMaxHealth() ? float(c->GetMaxHealth()) / float(p->GetMaxHealth()) : 0.0f,
                                p->GetMaxHealth(), c->GetMaxPower(POWER_MANA));
                    return "no pet";
                };
                Line(*m, Acore::StringFormat("PLACE {:.1f} yd apart at the first snapshot; {}: {}; {}: {}", a->GetExactDist(b), a->GetName(), PetOf(a),
                                             b->GetName(), PetOf(b)));
            }
            Snap(*m, a, b);
            Snap(*m, b, a);
            fflush(m->f);
        }
    }
};

// The result of a white swing's roll (core edit, Unit::CalculateMeleeDamage): one WHITE line per swing that missed or was avoided -
// a landed one has its DMG line - and the counts of the MELEE line at the end.
static void SwingRolled(Unit const* attacker, Unit const* victim, WeaponAttackType attType, uint8 outcome)
{
    if (!gOpen || !attacker || !victim)
        return;
    std::lock_guard l(gLock);
    auto it = gByPlayer.find(attacker->GetGUID());
    if (it == gByPlayer.end())
        return;
    DuelLog& m = *it->second;
    if (m.a != victim->GetGUID() && m.b != victim->GetGUID())
        return;
    int i = m.a == attacker->GetGUID() ? 0 : 1;
    if (!victim->HasInArc(float(M_PI), attacker))
        ++m.wBack[i];
    char const* what = nullptr;
    switch (outcome)
    {
        case MELEE_HIT_MISS:  ++m.wMiss[i];  what = "miss";  break;
        case MELEE_HIT_DODGE: ++m.wDodge[i]; what = "dodge"; break;
        case MELEE_HIT_PARRY: ++m.wParry[i]; what = "parry"; break;
        default: return;
    }
    Line(m, Acore::StringFormat("WHITE {} -> {} {} hand: {}", attacker->GetName(), victim->GetName(), attType == OFF_ATTACK ? "off" : "main", what));
}

class amdwow_duellog_unit : public UnitScript
{
public:
    amdwow_duellog_unit() : UnitScript("amdwow_duellog_unit", true,
        { UNITHOOK_ON_AURA_APPLY, UNITHOOK_ON_AURA_REMOVE, UNITHOOK_ON_BEFORE_ROLL_MELEE_OUTCOME_AGAINST, UNITHOOK_ON_HEAL }) { }

    void OnHeal(Unit* healer, Unit* receiver, uint32& gain) override
    {
        if (!gOpen || !healer || !receiver)
            return;
        Player* hp = healer->GetCharmerOrOwnerPlayerOrPlayerItself();
        Player* rp = receiver->GetCharmerOrOwnerPlayerOrPlayerItself();
        if (!hp && !rp)
            return;
        AmdwowDuelDmg::HealPend h = AmdwowDuelDmg::tHeal;
        AmdwowDuelDmg::tHeal = AmdwowDuelDmg::HealPend();
        bool seen = h.si && getMSTimeDiff(h.ms, getMSTime()) < 100
            && ((h.a == healer->GetGUID() && h.b == receiver->GetGUID()) || (h.a == receiver->GetGUID() && h.b == healer->GetGUID()));
        char const* kind = "direct";
        if (seen && (h.si->HasAura(SPELL_AURA_PERIODIC_HEAL) || h.si->HasAura(SPELL_AURA_OBS_MOD_HEALTH)))
            if (Aura const* a = receiver->GetAura(h.si->Id, healer->GetGUID()); a && a->GetMaxDuration() - a->GetDuration() > 500)
                kind = "tick";
        uint32 asked = seen ? h.amount : gain;
        std::lock_guard l(gLock);
        std::shared_ptr<DuelLog> m = hp ? Find(hp) : nullptr;
        if (!m && rp)
            m = Find(rp);
        if (!m)
            return;
        Line(*m, Acore::StringFormat("HEAL {} -> {} spell {} {} {} asked {} healed {} overheal {} target hp {:.1f}% split {}{}", healer->GetName(),
            receiver->GetName(), seen ? h.si->Id : 0, seen ? h.si->SpellName[0] : "(not through the spell heal hook)", kind, asked, gain,
            asked > gain ? asked - gain : 0, receiver->GetHealthPct(), seen ? AmdwowHealClass(h.si) : "-",
            healer->IsPlayer() ? Acore::StringFormat(" ap {:.0f} healsp {}", healer->GetTotalAttackPowerValue(BASE_ATTACK),
                healer->SpellBaseHealingBonusDone(SPELL_SCHOOL_MASK_ALL)) : std::string()));
    }

    void OnBeforeRollMeleeOutcomeAgainst(Unit const* attacker, Unit const* victim, WeaponAttackType attType, int32& /*attackerMaxSkill*/,
        int32& /*victimMaxSkill*/, int32& /*attackerWeaponSkill*/, int32& /*victimDefenseSkill*/, int32& crit, int32& miss, int32& /*dodge*/,
        int32& /*parry*/, int32& block) override
    {
        if (!gOpen || !attacker || !victim)
            return;
        Unit const* pl = attacker->IsPlayer() ? attacker : victim->IsPlayer() ? victim : nullptr;
        if (!pl)
            return;
        Unit const* other = pl == attacker ? victim : attacker;
        std::lock_guard l(gLock);
        auto it = gByPlayer.find(pl->GetGUID());
        if (it == gByPlayer.end())
            return;
        DuelLog& m = *it->second;
        if (m.a != other->GetGUID() && m.b != other->GetGUID())
            return;
        int i = m.a == attacker->GetGUID() ? 0 : 1;
        Player const* ap = attacker->ToPlayer();
        ++m.wRoll[i];
        if (!m.rollNoted[i])
        {
            m.rollNoted[i] = true;
            Line(m, Acore::StringFormat("ROLL {} -> {} white swing table: miss {:.2f}% dodge {:.2f}% parry {:.2f}% block {:.2f}% crit {:.2f}% "
                "(before the attacker's expertise comes off dodge and parry: {:.2f}% for a white swing, {:.2f}% for a melee ability; "
                "a swing from behind cannot be dodged, parried or blocked)",
                attacker->GetName(), victim->GetName(), miss / 100.f, victim->GetUnitDodgeChance(), victim->GetUnitParryChance(), block / 100.f, crit / 100.f,
                ap ? AmdwowExpertisePct(ap, victim, attType, false) : 0.f, ap ? AmdwowExpertisePct(ap, victim, attType, true) : 0.f));
        }
    }

    void Log(Unit* u, Aura* aura, char const* what)
    {
        Player* p = u ? u->ToPlayer() : nullptr;
        if (!gOpen || !u || !aura || aura->IsPassive() || aura->GetMaxDuration() <= 0)
            return;
        if (!p)
        {
            Creature* cr = u->ToCreature();
            if (!cr || !cr->IsSummon() || !cr->ToTempSummon()->GetSummonerGUID().IsPlayer())
                return;
            std::lock_guard l(gLock);
            auto it = gByPlayer.find(cr->ToTempSummon()->GetSummonerGUID());
            if (it == gByPlayer.end() || !it->second->pve || it->second->b != cr->GetGUID())
                return;
            SpellInfo const* si = aura->GetSpellInfo();
            Unit* c = aura->GetCaster();
            Line(*it->second, Acore::StringFormat("{} {:<12} {} {} by {} {:.1f}s", what, cr->GetName(), si->Id, si->SpellName[0], c ? c->GetName() : "?",
                                         aura->GetMaxDuration() / 1000.0));
            return;
        }
        if (!p->duel && !DuelLab::Used(p->GetGUID().GetRawValue()))
            return;
        std::lock_guard l(gLock);
        std::shared_ptr<DuelLog> m = Find(p);
        if (!m)
            return;
        SpellInfo const* si = aura->GetSpellInfo();
        Unit* c = aura->GetCaster();
        uint32 mech = si->GetAllEffectsMechanicMask();
        Line(*m, Acore::StringFormat("{} {:<12} {} {} by {} {:.1f}s{}", what, p->GetName(), si->Id, si->SpellName[0], c ? c->GetName() : "?",
                                     aura->GetMaxDuration() / 1000.0, mech ? Acore::StringFormat(" mech 0x{:x}", mech) : ""));
    }

    void OnAuraApply(Unit* u, Aura* aura) override { Log(u, aura, "AURA"); }
    void OnAuraRemove(Unit* u, AuraApplication* app, AuraRemoveMode mode) override
    {
        if (!app)
            return;
        Log(u, app->GetBase(), "GONE");
        if (gOpen && u && u->IsPlayer() && u->ToPlayer()->duel && app->GetBase()->GetSpellInfo()->HasAura(SPELL_AURA_MOD_STEALTH))
        {
            Player* p = u->ToPlayer();
            Player* o = p->duel->Opponent;
            std::lock_guard l(gLock);
            if (std::shared_ptr<DuelLog> m = Find(p))
                Line(*m, Acore::StringFormat("STEALTH lost {} ({}): remove mode {} (1 default: a hit taken or an own action, 2 cancelled, 3 enemy "
                    "spell / dispel, 4 expired, 5 death), in combat {}, opponent at {:.1f} yd, {}", p->GetName(),
                    app->GetBase()->GetSpellInfo()->SpellName[0], uint32(mode), p->IsInCombat() ? "yes" : "no", o ? p->GetExactDist(o) : -1.f,
                    o && o->HasInArc(float(M_PI), p) ? "opponent facing it" : "opponent not facing it"));
        }
    }
};

struct AmdwowPveSum { uint64 dmg[2] = {}; uint32 hits[2] = {}, maxHit[2] = {}, wRoll[2] = {}, wLand[2] = {}, aCast = 0, aLand = 0, sCast = 0, sLand = 0, sTick = 0; bool found = false; };
bool AmdwowDuelLogOpenPve(Player* p, Creature* c, std::string const& label)
{
    if (!p || !c)
        return false;
    std::error_code ec;
    std::filesystem::create_directories(Dir(), ec);
    std::filesystem::permissions(Dir(), std::filesystem::perms::all, ec);
    time_t t = time(nullptr);
    tm g{};
    gmtime_r(&t, &g);
    char b[32];
    strftime(b, sizeof(b), "%Y%m%d-%H%M%S", &g);
    auto m = std::make_shared<DuelLog>();
    std::string path = Acore::StringFormat("{}pve_{}_{}_{}.log", Dir(), b, p->GetName(), c->GetEntry());
    m->f = fopen(path.c_str(), "w");
    if (!m->f)
        return false;
    m->pve = true;
    m->startMs = getMSTime();
    m->a = p->GetGUID();
    m->b = c->GetGUID();
    m->mapId = p->GetMapId();
    m->instId = p->GetInstanceId();
    m->name[0] = p->GetName();
    m->name[1] = c->GetName();
    Line(*m, Acore::StringFormat("START PVE {} class {} level {} hp {} vs creature {} '{}' level {} hp {} armor {}; {}", p->GetName(), uint32(p->getClass()),
        uint32(p->GetLevel()), p->GetMaxHealth(), c->GetEntry(), c->GetName(), uint32(c->GetLevel()), c->GetMaxHealth(), c->GetArmor(), label));
    std::string items;
    for (uint8 slot = EQUIPMENT_SLOT_START; slot < EQUIPMENT_SLOT_END; ++slot)
    {
        Item* it = p->GetItemByPos(INVENTORY_SLOT_BAG_0, slot);
        items += Acore::StringFormat("{}{}", slot ? "," : "", it ? it->GetEntry() : 0);
    }
    Line(*m, Acore::StringFormat("GEAR {} items {} armor {} auras {} crit {:.1f}% agility {:.0f} dodge {:.2f}% parry {:.2f}% block {:.2f}% ap {:.0f} sp {}{} resilrating {} resil {:.2f}% res holy {} fire {} nature {} frost {} shadow {} arcane {} rap {:.0f}",
        p->GetName(), items, p->GetArmor(), p->GetAppliedAuras().size(), p->GetFloatValue(PLAYER_CRIT_PERCENTAGE), p->GetStat(STAT_AGILITY),
        p->GetUnitDodgeChance(), p->GetUnitParryChance(), p->GetUnitBlockChance(), p->GetTotalAttackPowerValue(BASE_ATTACK),
        p->SpellBaseDamageBonusDone(SPELL_SCHOOL_MASK_ALL),
        p->getClass() != CLASS_DEATH_KNIGHT ? "" : p->HasAura(48263) ? " presence frost" : p->HasAura(48266) ? " presence blood"
            : p->HasAura(48265) ? " presence unholy" : " presence none",
        p->GetUInt32Value(PLAYER_FIELD_COMBAT_RATING_1 + CR_CRIT_TAKEN_SPELL), p->GetRatingBonusValue(CR_CRIT_TAKEN_SPELL),
            p->GetResistance(SPELL_SCHOOL_HOLY), p->GetResistance(SPELL_SCHOOL_FIRE), p->GetResistance(SPELL_SCHOOL_NATURE),
            p->GetResistance(SPELL_SCHOOL_FROST), p->GetResistance(SPELL_SCHOOL_SHADOW), p->GetResistance(SPELL_SCHOOL_ARCANE),
            p->GetTotalAttackPowerValue(RANGED_ATTACK)));
    AuraStart(*m, p);
    AuraStart(*m, c);
    std::lock_guard l(gLock);
    gByPlayer[m->a] = m;
    ++gOpen;
    return true;
}
AmdwowPveSum AmdwowDuelLogClosePve(Player* p, std::string const& why)
{
    AmdwowPveSum out;
    if (!p)
        return out;
    {
        std::lock_guard l(gLock);
        std::shared_ptr<DuelLog> m = Find(p);
        if (!m || !m->pve)
            return out;
        out.found = true;
        for (int i = 0; i < 2; ++i)
        {
            out.dmg[i] = m->dmg[i]; out.hits[i] = m->hits[i]; out.maxHit[i] = m->maxHit[i];
            out.wRoll[i] = m->wRoll[i]; out.wLand[i] = m->wLand[i];
        }
        out.aCast = m->aCast[0]; out.aLand = m->aLand[0];
        out.sCast = m->sCast[0]; out.sLand = m->sLand[0]; out.sTick = m->sTick[0];
        Line(*m, Acore::StringFormat("TOTAL {} dealt {} in {} hits (largest {}); {} dealt {} in {} hits (largest {})", m->name[0], m->dmg[0], m->hits[0],
            m->maxHit[0], m->name[1], m->dmg[1], m->hits[1], m->maxHit[1]));
    }
    Close(p, "END " + why);
    return out;
}

class amdwow_duellog_spell : public AllSpellScript
{
public:
    amdwow_duellog_spell() : AllSpellScript("amdwow_duellog_spell", { ALLSPELLHOOK_ON_CAST_CANCEL, ALLSPELLHOOK_ON_CAST, ALLSPELLHOOK_ON_PREPARE }) { }

    void OnSpellPrepare(Spell* /*spell*/, Unit* caster, SpellInfo const* si) override
    {
        if (gOpen && caster && si && !caster->IsPlayer() && !si->IsPositive() && caster->GetCharmerOrOwnerPlayerOrPlayerItself())
            AmdwowDuelDmg::NoteCast(caster, si);
    }

    void OnSpellCast(Spell* spell, Unit* caster, SpellInfo const* si, bool /*skipCheck*/) override
    {
        if (!gOpen || !spell || !si || !caster)
            return;
        bool helpful = si->IsPositive();
        Player* p = caster->GetCharmerOrOwnerPlayerOrPlayerItself();
        if (!p)
            return;
        static char const* const NAME[] = { "hit", "miss", "resist", "dodge", "parry", "block", "evade", "immune", "immune", "deflect", "absorb", "reflect" };
        std::string out;
        for (TargetInfo const& t : *spell->GetUniqueTargetInfo())
        {
            if (t.missCondition == SPELL_MISS_NONE)
                continue;
            Unit* u = ObjectAccessor::GetUnit(*caster, t.targetGUID);
            if (helpful && t.missCondition != SPELL_MISS_REFLECT && !(u && caster->IsValidAttackTarget(u)))
                continue;
            uint8 mc = uint8(t.missCondition), rr = uint8(t.reflectResult);
            out += Acore::StringFormat(" {}: {}", u ? u->GetName() : "?", mc < 12 ? NAME[mc] : "?");
            if (t.missCondition == SPELL_MISS_REFLECT)
                out += Acore::StringFormat(" (on the caster: {})", rr < 12 ? NAME[rr] : "?");
        }
        if (out.empty())
            return;
        std::lock_guard l(gLock);
        std::shared_ptr<DuelLog> m = Find(p);
        if (!m)
            return;
        Line(*m, Acore::StringFormat("MISS {:<12} {} {} ->{}", caster->GetName(), si->Id, si->SpellName[0], out));
    }

    void OnSpellCastCancel(Spell* spell, Unit* caster, SpellInfo const* si, bool bySelf) override
    {
        if (!gOpen || bySelf || !spell || !si || !caster)
            return;
        Player* p = caster->ToPlayer();
        if (!p || !p->duel)
            return;
        AmdwowDuelDmg::IntPend ip = AmdwowDuelDmg::tInt;
        bool seen = ip.victim == p->GetGUID() && ip.victimSpell == si->Id && getMSTimeDiff(ip.ms, getMSTime()) < 100;
        if (seen)
            AmdwowDuelDmg::tInt = AmdwowDuelDmg::IntPend();
        Player* o = p->duel->Opponent;
        SpellInfo const* bi = seen ? sSpellMgr->GetSpellInfo(ip.bySpell) : nullptr;
        std::lock_guard l(gLock);
        std::shared_ptr<DuelLog> m = Find(p);
        if (!m)
            return;
        if (seen)
            Line(*m, Acore::StringFormat("INTERRUPTED {} {} {} by {} with {} {} ({:.1f} s of the cast left)", p->GetName(), si->Id, si->SpellName[0],
                o && o->GetGUID() == ip.by ? o->GetName() : "?", ip.bySpell, bi ? bi->SpellName[0] : "?", ip.left / 1000.f));
        else
            Line(*m, Acore::StringFormat("STOPPED {} {} {} ({:.1f} s of the cast left; not by a spell of the opponent seen at that moment)",
                p->GetName(), si->Id, si->SpellName[0], spell->GetCastTimeRemaining() / 1000.f));
    }
};

void AmdwowDuelLogHealStash(Unit* a, Unit* b, SpellInfo const* si, uint32 amount)
{
    if (!gOpen || !a || !b || !si)
        return;
    AmdwowDuelDmg::HealPend& h = AmdwowDuelDmg::tHeal;
    h.a = a->GetGUID(); h.b = b->GetGUID(); h.si = si; h.amount = amount; h.ms = getMSTime();
}

void AmdwowDuelLogNote(Player* p, std::string const& text)
{
    AmdwowLabCrowdNote(p, text);
    if (!p || (!p->duel && !gOpen))
        return;
    std::lock_guard l(gLock);
    if (std::shared_ptr<DuelLog> m = Find(p))
        Line(*m, Acore::StringFormat("BOT  {:<12} {}", p->GetName(), text));
}

void AmdwowDuelLogRefused(ObjectGuid player, uint32 spell, uint32 reason)
{
    SpellInfo const* si = sSpellMgr->GetSpellInfo(spell);
    std::lock_guard l(gLock);
    auto it = gByPlayer.find(player);
    if (it != gByPlayer.end())
        Line(*it->second, Acore::StringFormat("REFUSED {} {} {} ({})", it->second->name[it->second->a == player ? 0 : 1], spell, si ? si->SpellName[0] : "?",
            EnumUtils::ToConstant(SpellCastResult(reason))));
}

bool AmdwowArenaLogEnabled() { return AmdwowLogCfg::arenaLog.load(std::memory_order_relaxed) != 0; }

class amdwow_duellog_world : public WorldScript
{
public:
    amdwow_duellog_world() : WorldScript("amdwow_duellog_world", { WORLDHOOK_ON_UPDATE }) { }

    void OnUpdate(uint32 diff) override
    {
        if (_timer > diff && _loaded)
        {
            _timer -= diff;
            return;
        }
        _timer = 30 * IN_MILLISECONDS;
        uint32 keepDays = 0;
        if (QueryResult r = WorldDatabase.Query("SELECT name, value FROM amdwow_setting WHERE name IN ('duel_log', 'arena_log', 'log_keep_days')"))
            do
            {
                std::string n = r->Fetch()[0].Get<std::string>();
                uint32 v = uint32(std::max<int32>(0, r->Fetch()[1].Get<int32>()));
                if (n == "duel_log") AmdwowLogCfg::duelLog = v;
                else if (n == "arena_log") AmdwowLogCfg::arenaLog = v;
                else keepDays = v;
            } while (r->NextRow());
        if (!_loaded)
        {
            _loaded = true;
            if (keepDays)
                Prune(keepDays);
        }
    }

private:
    static void Prune(uint32 days)
    {
        std::string base = sConfigMgr->GetOption<std::string>("LogsDir", "");
        if (!base.empty() && base.back() != '/')
            base += '/';
        auto cutoff = std::filesystem::file_time_type::clock::now() - std::chrono::hours(24 * days);
        uint32 n = 0;
        for (char const* sub : { "duel", "arena" })
        {
            std::error_code ec;
            for (auto it = std::filesystem::directory_iterator(base + sub, ec); !ec && it != std::filesystem::directory_iterator(); it.increment(ec))
            {
                std::error_code e2;
                if (it->is_regular_file(e2) && it->path().extension() == ".log" && it->last_write_time(e2) < cutoff && !e2
                    && std::filesystem::remove(it->path(), e2))
                    ++n;
            }
        }
        if (n)
            LOG_INFO("module", "AMDWoW logs: deleted {} duel/arena log files older than {} days (log_keep_days)", n, days);
    }

    uint32 _timer = 0;
    bool _loaded = false;
};

void AddAmdwowDuelLogScripts()
{
    new amdwow_duellog_world();
    new amdwow_duellog_player();
    new amdwow_duellog_map();
    new amdwow_duellog_unit();
    new amdwow_duellog_spell();
    gAmdwowSwingRolled = &SwingRolled;
}
