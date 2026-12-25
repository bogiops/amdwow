#include "Chat.h"
#include "CombatManager.h"
#include "Creature.h"
#include "DatabaseEnv.h"
#include "GameTime.h"
#include "MotionMaster.h"
#include "ObjectAccessor.h"
#include "Pet.h"
#include "Player.h"
#include "ScriptMgr.h"
#include "Spell.h"
#include "SpellAuras.h"
#include "SpellInfo.h"
#include "Unit.h"
#include "amdwow_spellkind.h"
#include <atomic>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace BossShield
{
    constexpr uint32 MIN_ENTRY = 900000;
    constexpr uint32 SCAN_MS = 500;
    std::atomic<uint32> gShieldMs{ 30000 };

    struct State { uint32 lastBossMs = 0; uint32 lastMsgMs = 0; };
    struct PendingAura { uint32 spellId; ObjectGuid caster; };
    std::unordered_map<ObjectGuid, State> gState;                       // player guid -> state
    std::unordered_map<ObjectGuid, std::vector<PendingAura>> gPending;  // shielded victim -> harmful auras to strip
    std::mutex gLock;                                                    // maps update on several threads
    std::atomic<uint32> gPendingCount{0};                                // gPending.size(), read without the lock

    uint32 Now() { return uint32(GameTime::GetGameTimeMS().count()); }

    bool IsCustomBoss(Unit const* u)
    {
        Creature const* c = u ? u->ToCreature() : nullptr;
        return c && !c->IsPet() && c->GetEntry() >= MIN_ENTRY && c->GetCreatureTemplate()->rank == CREATURE_ELITE_WORLDBOSS;
    }

    bool InBossFight(Player* p)
    {
        for (auto const& [guid, ref] : p->GetCombatManager().GetPvECombatRefs())
            if (IsCustomBoss(ref->GetOther(p)))
                return true;
        return false;
    }

    bool Shielded(Player const* p)
    {
        uint32 dur = gShieldMs.load();
        if (!p || !dur)
            return false;
        std::lock_guard<std::mutex> g(gLock);
        auto it = gState.find(p->GetGUID());
        return it != gState.end() && it->second.lastBossMs && Now() - it->second.lastBossMs < dur;
    }

    // true when harm from a's side to b's side must be blocked
    bool Blocked(Unit const* a, Unit const* b, Player** outA = nullptr, Player** outB = nullptr)
    {
        if (!a || !b || !gShieldMs.load() || !a->IsInWorld() || !b->IsInWorld())
            return false;
        Player* pa = const_cast<Unit*>(a)->GetCharmerOrOwnerPlayerOrPlayerItself();
        Player* pb = const_cast<Unit*>(b)->GetCharmerOrOwnerPlayerOrPlayerItself();
        if (!pa || !pb || pa == pb)
            return false;
        if (pa->duel && pa->duel->Opponent == pb)
            return false;
        if (!Shielded(pa) && !Shielded(pb))
            return false;
        if (outA) *outA = pa;
        if (outB) *outB = pb;
        return true;
    }

    void Tell(Player* attacker, Player* victim)
    {
        if (!attacker || !attacker->GetSession())
            return;
        uint32 now = Now();
        {
            std::lock_guard<std::mutex> g(gLock);
            State& s = gState[attacker->GetGUID()];
            if (s.lastMsgMs && now - s.lastMsgMs < 3000)
                return;
            s.lastMsgMs = now;
        }
        bool self = Shielded(attacker) && !Shielded(victim);
        ChatHandler(attacker->GetSession()).SendSysMessage(self
            ? "You can't attack other players while you are fighting a boss."
            : "You can't attack a player who is fighting a boss.");
    }

    void LoadSetting()
    {
        uint32 sec = 30;
        if (QueryResult r = WorldDatabase.Query("SELECT value FROM amdwow_setting WHERE name='boss_pvp_shield_sec'"))
            sec = r->Fetch()[0].Get<uint32>();
        gShieldMs = sec * 1000;
    }
}

using namespace BossShield;

bool AmdwowBossShielded(Player const* p) { return Shielded(p); }   // used for logging only

class amdwow_bossshield_player : public PlayerScript
{
public:
    amdwow_bossshield_player() : PlayerScript("amdwow_bossshield_player", { PLAYERHOOK_ON_UPDATE, PLAYERHOOK_ON_LOGOUT }) { }

    void OnPlayerUpdate(Player* p, uint32 diff) override
    {
        if (!gShieldMs.load() || !p->IsInWorld())
            return;

        std::vector<PendingAura> strip;
        uint32 phase = (Now() + p->GetGUID().GetCounter() * 37u) % SCAN_MS;
        bool scan = phase < std::max<uint32>(diff, 1);
        if (gPendingCount.load(std::memory_order_relaxed))
        {
            std::lock_guard<std::mutex> g(gLock);
            auto it = gPending.find(p->GetGUID());
            if (it != gPending.end()) { strip = std::move(it->second); gPending.erase(it); gPendingCount = uint32(gPending.size()); }
        }
        for (PendingAura const& a : strip)
            p->RemoveAura(a.spellId, a.caster);

        if (!scan)
            return;
        if (p->IsInCombat() && InBossFight(p))
        {
            std::lock_guard<std::mutex> g(gLock);
            gState[p->GetGUID()].lastBossMs = Now();
        }
        // stop auto-attack (player and pet) across the shield
        Player* pa = nullptr; Player* pb = nullptr;
        if (Unit* v = p->GetVictim())
            if (Blocked(p, v, &pa, &pb)) { p->AttackStop(); Tell(pa, pb); }
        if (Pet* pet = p->GetPet())
            if (Unit* v = pet->GetVictim())
                if (Blocked(pet, v)) { pet->AttackStop(); pet->GetMotionMaster()->MoveFollow(p, PET_FOLLOW_DIST, pet->GetFollowAngle()); }
    }

    void OnPlayerLogout(Player* p) override
    {
        std::lock_guard<std::mutex> g(gLock);
        gState.erase(p->GetGUID());
        gPending.erase(p->GetGUID());
        gPendingCount = uint32(gPending.size());
    }
};

class amdwow_bossshield_unit : public UnitScript
{
public:
    amdwow_bossshield_unit() : UnitScript("amdwow_bossshield_unit", true, { UNITHOOK_ON_DAMAGE, UNITHOOK_MODIFY_MELEE_DAMAGE,
        UNITHOOK_MODIFY_SPELL_DAMAGE_TAKEN, UNITHOOK_MODIFY_PERIODIC_DAMAGE_AURAS_TICK, UNITHOOK_ON_AURA_APPLY }) { }

    void ModifyMeleeDamage(Unit* target, Unit* attacker, uint32& damage) override
    {
        if (damage && Blocked(attacker, target)) damage = 0;
    }

    void ModifySpellDamageTaken(Unit* target, Unit* attacker, int32& damage, SpellInfo const* /*spellInfo*/) override
    {
        if (damage > 0 && Blocked(attacker, target)) damage = 0;
    }

    // The core also runs this hook for heal-over-time ticks (heal amount in `damage`); the shield blocks harm only.
    void ModifyPeriodicDamageAurasTick(Unit* target, Unit* attacker, uint32& damage, SpellInfo const* spellInfo) override
    {
        if (Amdwow::IsHealTickSpell(spellInfo))
            return;
        if (damage && Blocked(attacker, target)) damage = 0;
    }

    void OnDamage(Unit* attacker, Unit* victim, uint32& damage) override
    {
        if (damage && Blocked(attacker, victim)) damage = 0;
    }

    // harmful auras (stuns, fears, slows, taunts...) from the other side: stripped on the victim's next update
    void OnAuraApply(Unit* unit, Aura* aura) override
    {
        if (!unit || !aura || aura->GetSpellInfo()->IsPositive() || !unit->IsPlayer())
            return;
        Unit* caster = aura->GetCaster();
        if (!caster || caster == unit || !Blocked(caster, unit))
            return;
        std::lock_guard<std::mutex> g(gLock);
        gPending[unit->GetGUID()].push_back({ aura->GetId(), aura->GetCasterGUID() });
        gPendingCount = uint32(gPending.size());
    }
};

class amdwow_bossshield_spell : public AllSpellScript
{
public:
    amdwow_bossshield_spell() : AllSpellScript("amdwow_bossshield_spell", { ALLSPELLHOOK_ON_SPELL_CHECK_CAST }) { }

    void OnSpellCheckCast(Spell* spell, bool /*strict*/, SpellCastResult& res) override
    {
        if (res != SPELL_CAST_OK || spell->GetSpellInfo()->IsPositive())
            return;
        Unit* caster = spell->GetCaster() ? spell->GetCaster()->ToUnit() : nullptr;
        // resolve the target by GUID: autorepeat / melee-spell rechecks (Unit::_UpdateAutoRepeatSpell, Unit::AttackerStateUpdate)
        // call CheckCast without Spell::UpdatePointers, so the cached target pointer can be stale after a logout
        Unit* target = caster ? ObjectAccessor::GetUnit(*caster, spell->m_targets.GetUnitTargetGUID()) : nullptr;
        Player* pa = nullptr; Player* pb = nullptr;
        if (caster && target && Blocked(caster, target, &pa, &pb))
        {
            res = SPELL_FAILED_BAD_TARGETS;
            Tell(pa, pb);
        }
    }
};

class amdwow_bossshield_world : public WorldScript
{
public:
    amdwow_bossshield_world() : WorldScript("amdwow_bossshield_world", { WORLDHOOK_ON_STARTUP }) { }
    void OnStartup() override { LoadSetting(); }
};

void AddAmdwowBossShieldScripts()
{
    new amdwow_bossshield_player();
    new amdwow_bossshield_unit();
    new amdwow_bossshield_spell();
    new amdwow_bossshield_world();
}
