#include "Creature.h"
#include "GameTime.h"
#include "ObjectAccessor.h"
#include "Player.h"
#include "ScriptMgr.h"
#include "Unit.h"
#include <mutex>
#include <unordered_map>
#include <unordered_set>

namespace
{
    // Fresher quest kill targets: New weapons boss, snow boss, snow fire, snow thunder dragon, snow mud tiger/giant,
    // snow puppet, snow shanail (quests 900101-900160 and 900170).
    std::unordered_set<uint32> const kSharedEntries = { 900400, 900401, 900003, 900403, 900404, 900405, 900407, 900002 };
    constexpr uint32 kWindowMs = 120000;
    constexpr float kRange = 100.0f;

    struct Hits { std::unordered_map<ObjectGuid, uint32> byPlayer; };
    std::unordered_map<ObjectGuid, Hits> gHits;   // creature guid -> players who hit it, last hit time
    std::mutex gLock;                             // maps update on several threads
    uint32 gNextSweep = 0;                        // under gLock

    void SweepStale(uint32 now)
    {
        if (int32(now - gNextSweep) < 0)   // not yet (wrap-safe on the 32-bit ms clock)
            return;
        gNextSweep = now + 60000;
        for (auto it = gHits.begin(); it != gHits.end();)
        {
            bool fresh = false;
            for (auto const& [guid, at] : it->second.byPlayer)
                if (now - at <= kWindowMs)
                {
                    fresh = true;
                    break;
                }
            it = fresh ? std::next(it) : gHits.erase(it);
        }
    }
}

class amdwow_shared_credit : public UnitScript
{
public:
    amdwow_shared_credit() : UnitScript("amdwow_shared_credit", true, { UNITHOOK_ON_DAMAGE, UNITHOOK_ON_UNIT_DEATH }) { }

    void OnDamage(Unit* attacker, Unit* victim, uint32& damage) override
    {
        if (!damage || !attacker || !victim || !victim->IsCreature() || !kSharedEntries.count(victim->GetEntry()))
            return;
        Player* p = attacker->GetCharmerOrOwnerPlayerOrPlayerItself();
        if (!p)
            return;
        uint32 now = GameTime::GetGameTimeMS().count();
        std::lock_guard<std::mutex> g(gLock);
        SweepStale(now);
        gHits[victim->GetGUID()].byPlayer[p->GetGUID()] = now;
    }

    void OnUnitDeath(Unit* unit, Unit* /*killer*/) override
    {
        if (!unit || !unit->IsCreature() || !kSharedEntries.count(unit->GetEntry()))
            return;
        Creature* c = unit->ToCreature();
        Hits hits;
        {
            std::lock_guard<std::mutex> g(gLock);
            auto it = gHits.find(c->GetGUID());
            if (it == gHits.end())
                return;
            hits = std::move(it->second);
            gHits.erase(it);
        }
        uint32 now = GameTime::GetGameTimeMS().count();
        for (auto const& [guid, at] : hits.byPlayer)
        {
            if (now - at > kWindowMs)
                continue;
            Player* p = ObjectAccessor::FindPlayer(guid);
            if (!p || !p->IsInWorld() || p->GetMap() != c->GetMap() || !p->IsWithinDistInMap(c, kRange))
                continue;
            if (c->isTappedBy(p))
                continue;   // already credited by the core
            p->KilledMonsterCredit(c->GetEntry(), c->GetGUID());
        }
    }
};

void AddAmdwowSharedCreditScripts()
{
    new amdwow_shared_credit();
}
