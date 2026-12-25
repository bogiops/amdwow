#include "amdwow_bots.h"
#include "amdwow_citybattle.h"
#include "amdwow_worldfight.h"
#include "CellImpl.h"
#include "Corpse.h"
#include "DatabaseEnv.h"
#include "GridNotifiers.h"
#include "GameGraveyard.h"
#include "GameTime.h"
#include "GridNotifiersImpl.h"
#include "Group.h"
#include "Log.h"
#include "Map.h"
#include "ModelIgnoreFlags.h"
#include "ObjectAccessor.h"
#include "Player.h"
#include "Playerbots.h"
#include "PlayerbotAI.h"
#include "Random.h"
#include "ScriptMgr.h"
#include "Timer.h"
#include <atomic>
#include <cmath>
#include <mutex>
#include <unordered_map>
#include <vector>

bool AmdwowIsTestBot(Player const* p);
bool AmdwowDuelLabBusy(Player* p);
bool AmdwowInLabCrowd(Player const* p);  // amdwow_devtools_stub.cpp
bool AmdwowInBotRaid(Player const* p);   // amdwow_botplay.cpp: it brings its own dead back

namespace
{
    struct Cfg
    {
        std::atomic<int32> on{ 1 }, releaseMinMs{ 3000 }, releaseMaxMs{ 8000 }, resWaitS{ 60 }, resRange{ 60 }, resPlsPct{ 50 };
        std::atomic<int32> campRange{ 35 }, campMaxS{ 90 }, gemPct{ 40 }, gemMinVip{ 3 }, gemCost{ 10 * GOLD };
        std::atomic<int32> safeMin{ 20 }, safeMax{ 60 }, safeHostile{ 40 }, safeMob{ 20 };
        std::atomic<int32> world{ 1 }, wGem{ 60 }, wStone{ 20 }, wBody{ 35 }, wHealer{ 15 }, wHub{ 8 };   // how much a world bot likes each way back
    } cfg;

    void LoadSettings()
    {
        static std::pair<char const*, std::atomic<int32>*> const keys[] = {
            { "botdeath_on", &cfg.on }, { "botdeath_release_min_ms", &cfg.releaseMinMs }, { "botdeath_release_max_ms", &cfg.releaseMaxMs },
            { "botdeath_res_wait_s", &cfg.resWaitS }, { "botdeath_res_range", &cfg.resRange }, { "botdeath_respls_pct", &cfg.resPlsPct },
            { "botdeath_camp_range", &cfg.campRange }, { "botdeath_camp_max_s", &cfg.campMaxS }, { "botdeath_gem_pct", &cfg.gemPct },
            { "botdeath_gem_min_vip", &cfg.gemMinVip }, { "botdeath_gem_cost", &cfg.gemCost }, { "botdeath_safe_min", &cfg.safeMin },
            { "botdeath_safe_max", &cfg.safeMax }, { "botdeath_safe_hostile_range", &cfg.safeHostile }, { "botdeath_safe_mob_range", &cfg.safeMob },
            { "botdeath_world", &cfg.world }, { "botdeath_w_gem", &cfg.wGem }, { "botdeath_w_stone", &cfg.wStone }, { "botdeath_w_body", &cfg.wBody },
            { "botdeath_w_healer", &cfg.wHealer }, { "botdeath_w_hub", &cfg.wHub } };
        QueryResult r = WorldDatabase.Query("SELECT name, value FROM amdwow_setting WHERE name LIKE 'botdeath\\_%'");
        if (!r)
            return;
        do
        {
            Field* f = r->Fetch();
            std::string n = f[0].Get<std::string>();
            for (auto const& [key, val] : keys)
                if (n == key)
                    *val = f[1].Get<int32>();
        } while (r->NextRow());
    }

    enum class Plan : uint8 { Release, WaitRes, Gem, Stock, World };
    enum Way : uint8 { W_GEM, W_STONE, W_BODY, W_HEALER, W_HUB, WAYS };
    constexpr char const* WAY_NAME[WAYS] = { "gem", "stone", "body", "healer", "hub" };
    enum class GemStep : uint8 { None, Travel, Teleport };

    struct DeathRec
    {
        uint32 start = 0;          // getMSTime() first seen dead
        Plan plan = Plan::Stock;
        uint32 releaseAt = 0;      // ms after start (Release / WaitRes / Gem while still a corpse)
        uint32 resPlsAt = 0;       // ms after start, 0 = no "res pls"
        GemStep gem = GemStep::None;
        uint32 gemAt = 0;          // getMSTime() of the next Gem step
        float gx = 0, gy = 0, gz = 0;
        uint32 campSince = 0;      // getMSTime() a corpse reclaim was first held for campers
        Way way = WAYS;            // Plan::World: the way back it picked, WAYS = not picked yet
        uint8 looks = 0;           // ... how often it has picked
        uint8 inARow = 1;          // ... deaths with less than DEATH_ROW_MS between them, this one included
    };

    std::mutex gLock;
    std::unordered_map<ObjectGuid::LowType, DeathRec> gRec;   // node-based: a pointer stays valid while other bots are added
    std::atomic<bool> gAny{ false };
    std::atomic<uint32> nRelease{ 0 }, nWaitRes{ 0 }, nGem{ 0 }, nGemNoSpot{ 0 }, nCampHold{ 0 };
    std::atomic<uint32> nWay[WAYS]{};

    // world bots: deaths in a row, and those that went to their hub and come back to the fight (gLock)
    constexpr uint32 DEATH_ROW_MS = 3 * MINUTE * IN_MILLISECONDS, HUB_BACK_MIN_MS = 15000, HUB_BACK_MAX_MS = 40000, HUB_BACK_GIVE_UP_MS = 2 * MINUTE * IN_MILLISECONDS,
                     HUB_WAIT_MS = 90000, GHOST_MAX_MS = 2 * MINUTE * IN_MILLISECONDS;   // our choice
    constexpr float GRAVE_CLEAR_YD = 45.f, BODY_CLEAR_YD = 35.f;   // our choice: nobody walks up unseen in the first seconds
    constexpr float BODY_RING_YD = 120.f, FLAG_RING_YD = 130.f;   // our choice: far enough for a spot out of the sight of somebody in the middle
    struct Row { uint32 last = 0; uint8 n = 0; };
    std::unordered_map<ObjectGuid::LowType, Row> gRow;
    struct HubTrip { ObjectGuid guid; Amdwow::WorldFight::Place fight; uint32 map = 0; uint32 at = 0; bool there = false; };
    std::vector<HubTrip> gTrips;
    thread_local bool tGemRevive = false;   // our own ResurrectPlayer call (not held by OnPlayerCanResurrect)

    DeathRec* Find(Player* p)
    {
        if (!gAny.load(std::memory_order_relaxed))
            return nullptr;
        std::lock_guard<std::mutex> g(gLock);
        auto it = gRec.find(p->GetGUID().GetCounter());
        return it == gRec.end() ? nullptr : &it->second;
    }

    void Forget(Player* p)
    {
        std::lock_guard<std::mutex> g(gLock);
        gRec.erase(p->GetGUID().GetCounter());
        gAny = !gRec.empty();
    }

    Player* PersonMaster(Player* bot)
    {
        PlayerbotAI* ai = GET_PLAYERBOT_AI(bot);
        if (!ai || !bot->GetGroup())
            return nullptr;
        Player* m = ai->GetMaster();
        return m && m != bot && IsRealPlayer(m) ? m : nullptr;
    }

    bool CanRes(uint8 cls) { return cls == CLASS_PRIEST || cls == CLASS_PALADIN || cls == CLASS_SHAMAN || cls == CLASS_DRUID; }

    // A living group member on the bot's map who can resurrect it (instance: anywhere on the map; world: within resRange yd)
    bool ResserNear(Player* bot)
    {
        Group* grp = bot->GetGroup();
        if (!grp)
            return false;
        bool inst = bot->GetMap()->Instanceable();
        for (GroupReference* ref = grp->GetFirstMember(); ref; ref = ref->next())
        {
            Player* m = ref->GetSource();
            if (m && m != bot && m->IsAlive() && m->IsInMap(bot) && CanRes(m->getClass())
                && (inst || m->IsWithinDist(bot, float(cfg.resRange.load()))))
                return true;
        }
        return false;
    }

    bool EnemyPlayer(Player* bot, Unit* u)
    {
        Player* o = u->ToPlayer();
        return o && o != bot && o->IsAlive() && !o->IsGameMaster() && (o->GetTeamId() != bot->GetTeamId() || (o->IsFFAPvP() && bot->IsFFAPvP()));
    }

    bool AggressiveMob(Player* bot, Unit* u)
    {
        Creature* c = u->ToCreature();
        return c && c->IsAlive() && !c->IsCivilian() && !c->IsTotem() && c->IsHostileTo(bot) && c->HasReactState(REACT_AGGRESSIVE)
            && !c->IsTrigger();
    }

    // Enemy player within `range` yd of the bot (ghost at its body)
    bool CampersNear(Player* bot, float range)
    {
        std::list<Unit*> units;
        Acore::AnyUnitInObjectRangeCheck check(bot, range);
        Acore::UnitListSearcher<Acore::AnyUnitInObjectRangeCheck> searcher(bot, units, check);
        Cell::VisitObjects(bot, searcher, range);
        for (Unit* u : units)
            if (EnemyPlayer(bot, u))
                return true;
        return false;
    }

    // who is around a dead bot's body
    struct Around { std::vector<Unit*> foes, friends, mobs, people; };   // people: real players of both sides

    Around LookAround(Player* bot, Corpse* corpse, float range)
    {
        Around a;
        std::list<Unit*> units;
        Acore::AnyUnitInObjectRangeCheck check(corpse, range);
        Acore::UnitListSearcher<Acore::AnyUnitInObjectRangeCheck> searcher(corpse, units, check);
        Cell::VisitObjects(corpse, searcher, range);
        for (auto const& ref : corpse->GetMap()->GetPlayers())   // the search above finds only the living, but somebody lying there looks on too
            if (Player* o = ref.GetSource(); o && o->IsInWorld() && !Amdwow::Bots::IsBot(o) && o->IsWithinDist(corpse, range))
                a.people.push_back(o);
        for (Unit* u : units)
        {
            if (u->HasStealthAura())
                continue;   // it doesn't see them either
            if (EnemyPlayer(bot, u))
                a.foes.push_back(u);
            else if (AggressiveMob(bot, u))
                a.mobs.push_back(u);
            else if (Player* o = u->ToPlayer(); o && o != bot && o->IsAlive() && o->GetTeamId() == bot->GetTeamId())
                a.friends.push_back(u);
        }
        return a;
    }

    uint32 Near(std::vector<Unit*> const& units, float x, float y, float range)
    {
        return std::count_if(units.begin(), units.end(), [&](Unit* u) { return u->GetExactDist2d(x, y) < range; });
    }

    // the ring in which a spot is looked for: around the body, or around the flag of a City Battle
    struct Ring
    {
        float x, y, z, rMin, rMax;
        float tx = 0.f, ty = 0.f;                 // a spot in this direction is better (unit vector, 0 0 = none)
        float unseen = 0.f;                       // at least so far from every real player: nobody gets up out of nothing before their eyes
        float ax = 0.f, ay = 0.f, away = 0.f;     // at least `away` yd from this point (the graveyard); 0 = no such point
    };

    // Safe revive spot (see the header). Returns false when none.
    bool SafeSpot(Player* bot, Ring const& ring, Around const& around, float& ox, float& oy, float& oz)
    {
        Map* map = bot->GetMap();
        float const hostileR = float(cfg.safeHostile.load()), mobR = float(cfg.safeMob.load());
        float const climb = std::max(12.f, ring.rMax * 0.2f);
        float best = -1e9f;
        bool found = false;
        uint32 const rings = 4, angles = 16;
        for (uint32 ri = 0; ri < rings; ++ri)
            for (uint32 ai = 0; ai < angles; ++ai)
            {
                float r = ring.rMin + (ring.rMax - ring.rMin) * ri / (rings - 1);
                float a = 2.0f * float(M_PI) * ai / angles;
                float x = ring.x + r * std::cos(a), y = ring.y + r * std::sin(a);
                if (ring.away > 0.f && std::hypot(x - ring.ax, y - ring.ay) < ring.away)
                    continue;
                if (ring.unseen > 0.f && Near(around.people, x, y, ring.unseen))
                    continue;
                float z = map->GetHeight(bot->GetPhaseMask(), x, y, ring.z + climb, true, climb * 2.f + 16.0f);
                if (z <= INVALID_HEIGHT || std::fabs(z - ring.z) > climb || map->IsInWater(bot->GetPhaseMask(), x, y, z, bot->GetCollisionHeight()))
                    continue;
                // ground reachable from the middle without walls in between (no spot behind a cliff face or inside a building)
                if (!map->isInLineOfSight(ring.x, ring.y, ring.z + 2.0f, x, y, z + 2.0f, bot->GetPhaseMask(), LINEOFSIGHT_ALL_CHECKS, VMAP::ModelIgnoreFlags::Nothing))
                    continue;
                float score = 0;
                bool bad = false;
                for (Unit* e : around.foes)
                {
                    float d = e->GetExactDist(x, y, z);
                    if (d > hostileR)
                        continue;
                    bool seen = map->isInLineOfSight(e->GetPositionX(), e->GetPositionY(), e->GetPositionZ() + 2.0f, x, y, z + 2.0f,
                        bot->GetPhaseMask(), LINEOFSIGHT_ALL_CHECKS, VMAP::ModelIgnoreFlags::Nothing);
                    if (seen || d < hostileR * 0.5f) { bad = true; break; }
                    score -= (hostileR - d);   // behind cover: allowed, further is better
                }
                for (Unit* m : around.mobs)
                    if (!bad && m->GetExactDist(x, y, z) < mobR)
                        bad = true;
                if (bad)
                    continue;
                for (Unit* e : around.foes)
                    score += std::min(e->GetExactDist(x, y, z), 100.0f) * 0.2f;   // away from the campers
                score += 10.0f * (ring.tx * std::cos(a) + ring.ty * std::sin(a));
                score -= std::fabs(r - (ring.rMin + ring.rMax) * 0.5f) * 0.1f;   // not too far, not on the body
                if (score > best)
                {
                    best = score; ox = x; oy = y; oz = z; found = true;
                }
            }
        return found;
    }

    // Gem spot of a bot in a group: near the body, towards the master, else the leader
    bool GroupGemSpot(Player* bot, Corpse* corpse, float& ox, float& oy, float& oz)
    {
        Ring ring{ corpse->GetPositionX(), corpse->GetPositionY(), corpse->GetPositionZ(), float(cfg.safeMin.load()),
                   float(std::max(cfg.safeMin.load(), cfg.safeMax.load())) };
        Player* toward = PersonMaster(bot);
        if (!toward && bot->GetGroup())
            toward = ObjectAccessor::FindConnectedPlayer(bot->GetGroup()->GetLeaderGUID());
        if (toward && toward != bot && toward->IsInMap(bot) && toward->GetExactDist2d(ring.x, ring.y) > 5.0f)
        {
            float d = toward->GetExactDist2d(ring.x, ring.y);
            ring.tx = (toward->GetPositionX() - ring.x) / d;
            ring.ty = (toward->GetPositionY() - ring.y) / d;
        }
        return SafeSpot(bot, ring, LookAround(bot, corpse, ring.rMax + float(std::max(cfg.safeHostile.load(), cfg.safeMob.load()))), ox, oy, oz);
    }

    // every way back of this file ends here
    void ComeBack(Player* bot, Way way)
    {
        ++nWay[way];
        Amdwow::WorldFight::ComesBackBy(WAY_NAME[way]);
        tGemRevive = true;
        bot->ResurrectPlayer(way == W_BODY || way == W_HEALER ? 0.5f : 1.0f);
        tGemRevive = false;
        bot->SpawnCorpseBones();
        bot->SetTarget();
        if (PlayerbotAI* ai = GET_PLAYERBOT_AI(bot))
        {
            ai->GetAiObjectContext()->GetValue<Unit*>("current target")->Set(nullptr);
            ai->GetAiObjectContext()->GetValue<uint32>("death count")->Set(0);
        }
    }

    void GemRevive(Player* bot)
    {
        if (!bot->HasEnoughMoney(uint32(cfg.gemCost.load())))
            return;
        bot->ModifyMoney(-cfg.gemCost.load());
        ComeBack(bot, W_GEM);
    }

    // ------------------------------------------------------------------ world bots without a player
    // its own liking for one way back, the same at every death: 0.6 to 1.4
    float Habit(Player const* bot, Way way)
    {
        uint32 h = (bot->GetGUID().GetCounter() * 2654435761u) ^ ((way + 1) * 0x9E3779B9u);
        h ^= h >> 15; h *= 0x85EBCA6Bu; h ^= h >> 13;
        return 0.6f + 0.8f * float(h % 1000) / 999.f;
    }

    uint32 ReclaimWaitMs(Player* bot, Corpse* corpse)
    {
        time_t const ready = corpse->GetGhostTime() + bot->GetCorpseReclaimDelay(corpse->GetType() == CORPSE_RESURRECTABLE_PVP);
        time_t const now = GameTime::GetGameTime().count();
        return ready > now ? uint32(ready - now) * IN_MILLISECONDS : 0;
    }

    bool BodyCalm(Around const& a, Corpse* corpse)
    {
        uint32 const foes = Near(a.foes, corpse->GetPositionX(), corpse->GetPositionY(), BODY_CLEAR_YD);
        return !foes || Near(a.friends, corpse->GetPositionX(), corpse->GetPositionY(), BODY_CLEAR_YD) > foes;
    }

    float RunMs(Player* bot, float x, float y) { return bot->GetExactDist2d(x, y) / 10.5f * 1000.f; }   // a ghost runs about 1.5 x 7 yd/s

    Around LookForWays(Player* bot, Corpse* corpse, Amdwow::WorldFight::Place const& fight)
    {
        float range = std::max(bot->GetExactDist2d(corpse) + GRAVE_CLEAR_YD, BODY_RING_YD + Amdwow::Bots::APPEAR_YD);
        if (fight.known)
            range = std::max(range, corpse->GetExactDist2d(fight.x, fight.y) + FLAG_RING_YD + Amdwow::Bots::APPEAR_YD);
        return LookAround(bot, corpse, std::min(range, 330.f));
    }

    // The ghost stands at the graveyard and picks its way back.
    void PickWay(Player* bot, Corpse* corpse, DeathRec* rec, uint32 now)
    {
        float const cx = corpse->GetPositionX(), cy = corpse->GetPositionY();
        Amdwow::WorldFight::Place const fight = Amdwow::WorldFight::PlaceOf(bot, cx, cy);
        Around const around = LookForWays(bot, corpse, fight);

        Ring ring{ cx, cy, corpse->GetPositionZ(), 35.f, Near(around.people, cx, cy, BODY_RING_YD + 40.f) ? BODY_RING_YD : 70.f };
        if (float x, y, z; Amdwow::CityBattle::Flag(x, y, z) && bot->GetMapId() == corpse->GetMapId() && fight.known && fight.x == x && fight.y == y)
        {
            ring = { x, y, z, 70.f, FLAG_RING_YD };   // back into the battle, not to where it was chased
            float lx, ly;
            Amdwow::CityBattle::Landing(bot->GetTeamId(), lx, ly);
            float const d = std::max(1.f, std::hypot(lx - x, ly - y));
            ring.tx = (lx - x) / d;
            ring.ty = (ly - y) / d;
        }
        if (GraveyardStruct const* grave = sGraveyard->GetClosestGraveyard(bot, bot->GetTeamId()); grave && grave->Map == bot->GetMapId())
        {
            ring.ax = grave->x;
            ring.ay = grave->y;
            ring.away = std::hypot(grave->x - ring.x, grave->y - ring.y) < 60.f ? 35.f : 60.f;   // GM Island: its graveyard lies in the fight
        }
        ring.unseen = Amdwow::Bots::APPEAR_YD;
        float sx = 0.f, sy = 0.f, sz = 0.f;
        bool const spot = SafeSpot(bot, ring, around, sx, sy, sz);

        float score[WAYS] = {};
        if (spot && cfg.gemMinVip.load() > 0 && Amdwow::Bots::ChatVipLevel(bot) >= cfg.gemMinVip.load() && bot->HasEnoughMoney(uint32(cfg.gemCost.load())))
            score[W_GEM] = float(cfg.wGem.load());
        if (spot)
            score[W_STONE] = float(cfg.wStone.load());
        if (BodyCalm(around, corpse) && getMSTimeDiff(rec->start, now) + ReclaimWaitMs(bot, corpse) < GHOST_MAX_MS)
            score[W_BODY] = float(cfg.wBody.load()) * (Near(around.foes, cx, cy, BODY_CLEAR_YD) ? 0.7f : 1.f) * (rec->inARow >= 3 ? 0.5f : 1.f)
                * (ReclaimWaitMs(bot, corpse) > MINUTE * IN_MILLISECONDS ? 0.5f : 1.f);
        if (!Near(around.foes, bot->GetPositionX(), bot->GetPositionY(), GRAVE_CLEAR_YD))
            score[W_HEALER] = float(cfg.wHealer.load());
        if (!Amdwow::WorldFight::LandingKilled(bot))   // else the same bots land and die there again and again
            score[W_HUB] = float(cfg.wHub.load()) * (1.f + 0.5f * std::min<uint8>(rec->inARow - 1, 3));

        Way best = W_HUB;
        float top = 0.f;
        for (uint8 w = 0; w < WAYS; ++w)
            if (float const v = score[w] * Habit(bot, Way(w)) * frand(0.92f, 1.08f); v > top)
            {
                top = v;
                best = Way(w);
            }
        if (++rec->looks > 3)
            best = W_HUB;   // enemies turned up wherever it went
        rec->way = best;
        rec->gem = GemStep::Travel;
        switch (best)
        {
            case W_GEM: case W_STONE:
                rec->gx = sx; rec->gy = sy; rec->gz = sz;
                rec->gemAt = now + uint32(RunMs(bot, sx, sy)) + urand(2000, 5000);   // the run, then the menu
                break;
            case W_BODY:
                if (!SafeSpot(bot, { cx, cy, corpse->GetPositionZ(), 4.f, CORPSE_RECLAIM_RADIUS - 6.f }, around, rec->gx, rec->gy, rec->gz))
                    corpse->GetPosition(rec->gx, rec->gy, rec->gz);
                rec->gemAt = now + std::max(uint32(RunMs(bot, rec->gx, rec->gy)), ReclaimWaitMs(bot, corpse)) + urand(500, 2500);
                break;
            default:
                bot->GetPosition(rec->gx, rec->gy, rec->gz);
                rec->gemAt = now + urand(2000, 6000);
                break;
        }
    }

    // Is the place it picked still good? Asked right before it goes there.
    bool StillGood(Player* bot, Corpse* corpse, DeathRec const* rec)
    {
        Around const around = LookForWays(bot, corpse, Amdwow::WorldFight::PlaceOf(bot, corpse->GetPositionX(), corpse->GetPositionY()));
        switch (rec->way)
        {
            case W_GEM: case W_STONE: return !Near(around.foes, rec->gx, rec->gy, float(cfg.safeHostile.load()) * 0.6f)
                && !Near(around.people, rec->gx, rec->gy, Amdwow::Bots::APPEAR_YD);
            case W_BODY: return BodyCalm(around, corpse);
            case W_HEALER: return !Near(around.foes, rec->gx, rec->gy, GRAVE_CLEAR_YD);
            default: return true;
        }
    }

    void WorldGhost(Player* bot, DeathRec* rec, uint32 now)
    {
        if (bot->IsBeingTeleported() || bot->isResurrectRequested())
            return;
        Corpse* corpse = bot->GetCorpse();
        if (!rec->gemAt)
        {
            rec->gemAt = now + urand(2000, 6000);   // looks around (our choice)
            return;
        }
        bool const tooLong = getMSTimeDiff(rec->start, now) > GHOST_MAX_MS;
        if (int32(rec->gemAt - now) > 0 && (!tooLong || rec->way == W_HUB))
            return;
        if (!corpse || !corpse->IsInMap(bot) || tooLong)   // the body lies on another map, or no way worked out
            rec->way = W_HUB;
        else if (rec->way == WAYS)
            return PickWay(bot, corpse, rec, now);
        else if (rec->gem == GemStep::Travel && !StillGood(bot, corpse, rec))
            return PickWay(bot, corpse, rec, now);
        if (rec->way == W_HUB)
        {
            std::lock_guard<std::mutex> g(gLock);
            if (std::none_of(gTrips.begin(), gTrips.end(), [bot](HubTrip const& t) { return t.guid == bot->GetGUID(); }))
                gTrips.push_back({ bot->GetGUID(), corpse ? Amdwow::WorldFight::PlaceOf(bot, corpse->GetPositionX(), corpse->GetPositionY())
                    : Amdwow::WorldFight::Place(), bot->GetMapId(), now, false });
            rec->gemAt = now + 10000;   // the world thread takes it from here (HubTrips)
            return;
        }
        if (rec->way != W_HEALER && rec->gem == GemStep::Travel)
        {
            rec->gem = GemStep::Teleport;   // nobody sees a ghost: it stands where its run would have brought it
            bot->NearTeleportTo(rec->gx, rec->gy, rec->gz + 0.3f, bot->GetAngle(corpse));
            return;
        }
        if (rec->way == W_GEM)
            bot->ModifyMoney(-cfg.gemCost.load());
        ComeBack(bot, rec->way);   // rec is gone after this
    }

    bool WithRealPlayer(Player* bot)
    {
        if (Group* group = bot->GetGroup())
            for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
                if (Player* m = ref->GetSource(); m && !Amdwow::Bots::IsBot(m))
                    return true;
        return false;
    }

    // World thread: .st for those who chose it, and the way back to the fight through the teleporter.
    void HubTrips()
    {
        std::vector<HubTrip> trips;
        {
            std::lock_guard<std::mutex> g(gLock);
            trips.swap(gTrips);
        }
        uint32 const now = getMSTime();
        std::erase_if(trips, [now](HubTrip& t)
        {
            Player* p = ObjectAccessor::FindPlayer(t.guid);
            if (!p || p->InBattleground())
                return true;
            if (p->IsBeingTeleported() || int32(t.at - now) > 0)
                return false;
            if (!t.there)
            {
                if (!p->IsAlive())
                    ComeBack(p, W_HUB);
                Amdwow::Bots::SendHub(p);
                t.there = true;
                t.at = now + urand(HUB_BACK_MIN_MS, HUB_BACK_MAX_MS) + (t.fight.battle && Amdwow::WorldFight::LandingKilled(p) ? HUB_WAIT_MS : 0);
                // no fight to go back to, or killed there at the landing: it stays in the hub like a player who has had enough, and others fill the place (SpotPass)
                return !t.fight.known || (!t.fight.battle && Amdwow::WorldFight::LandingKilled(p));
            }
            float x = t.fight.x, y = t.fight.y, z = t.fight.z, fx, fy, fz;
            bool const battle = t.fight.battle;
            if (!p->IsAlive() || p->IsInCombat() || WithRealPlayer(p) || AmdwowInBotRaid(p) || p->IsInvitedForBattlegroundInstance() || (battle && !Amdwow::CityBattle::Flag(fx, fy, fz)))
                return true;
            if (battle)
                Amdwow::CityBattle::Landing(p->GetTeamId(), x, y, &z);
            // not while a real player looks on (SendBot refuses); for so long it tries again, then it stays
            return Amdwow::Bots::SendBot(p, t.map, x, y, z, battle ? 2.f : 8.f, true) || getMSTimeDiff(t.at, now) > HUB_BACK_GIVE_UP_MS;
        });
        std::lock_guard<std::mutex> g(gLock);
        gTrips.insert(gTrips.end(), trips.begin(), trips.end());
    }

    void Release(Player* bot)
    {
        bot->BuildPlayerRepop();
        bot->RepopAtGraveyard();
    }
}

// Called by mod-playerbots (find corpse, revive from corpse, spirit healer, repop, the timed revive): this file brings the bot back.
bool AmdwowGhostPlanned(Player* bot)
{
    if (!gAny.load(std::memory_order_relaxed))
        return false;
    std::lock_guard<std::mutex> g(gLock);
    auto it = gRec.find(bot->GetGUID().GetCounter());
    return it != gRec.end() && it->second.plan == Plan::World;
}

class amdwow_botdeath_player : public PlayerScript
{
public:
    amdwow_botdeath_player() : PlayerScript("amdwow_botdeath_player", { PLAYERHOOK_ON_UPDATE, PLAYERHOOK_CAN_RESURRECT, PLAYERHOOK_ON_PLAYER_RESURRECT, PLAYERHOOK_ON_LOGOUT }) { }

    void OnPlayerUpdate(Player* p, uint32 /*diff*/) override
    {
        if (p->IsAlive())
            return;   // the record goes in OnPlayerResurrect / OnPlayerLogout
        if (!cfg.on.load() || p->InBattleground() || p->InArena() || !Amdwow::Bots::IsBot(p) || AmdwowIsTestBot(p))
            return;
        uint32 now = getMSTime();
        DeathRec* rec = Find(p);
        if (!rec)
            rec = Begin(p, now);
        uint32 dead = getMSTimeDiff(rec->start, now);
        bool ghost = p->HasPlayerFlag(PLAYER_FLAGS_GHOST);

        if (!ghost)
        {
            if (p->getDeathState() != DeathState::Corpse || p->HasPreventResurectionAura())
                return;
            if (rec->resPlsAt && dead >= rec->resPlsAt)
            {
                rec->resPlsAt = 0;
                if (PlayerbotAI* ai = GET_PLAYERBOT_AI(p))
                    ai->SayToParty(urand(0, 1) ? "res pls" : "rez pls");
            }
            if (rec->plan == Plan::Stock || dead < rec->releaseAt || p->isResurrectRequested())
                return;
            if (rec->plan == Plan::WaitRes && ResserNear(p) && dead < uint32(cfg.resWaitS.load()) * 1000)
                return;
            Release(p);   // Release, Gem (go to the spot as a ghost), WaitRes timed out
            return;
        }

        if (rec->plan == Plan::World)
            return WorldGhost(p, rec, now);
        if (rec->plan != Plan::Gem)
            return;
        Corpse* corpse = p->GetCorpse();
        if (!corpse || !corpse->IsInMap(p))
        {
            rec->plan = Plan::Stock;   // body on another map (dungeon released outside): the normal corpse run
            return;
        }
        switch (rec->gem)
        {
            case GemStep::None:
                if (!GroupGemSpot(p, corpse, rec->gx, rec->gy, rec->gz))
                {
                    ++nGemNoSpot;
                    rec->plan = Plan::Stock;
                    return;
                }
                // the time a ghost run there would take (ghost speed ~1.5x run, 7 yd/s * 1.5) plus opening the Gem menu
                rec->gem = GemStep::Travel;
                rec->gemAt = now + uint32(p->GetExactDist2d(rec->gx, rec->gy) / 10.5f * 1000.0f) + urand(2000, 5000);
                return;
            case GemStep::Travel:
                if (int32(rec->gemAt - now) > 0)
                    return;
                rec->gem = GemStep::Teleport;
                rec->gemAt = now + 10000;
                p->NearTeleportTo(rec->gx, rec->gy, rec->gz, p->GetAngle(corpse));
                return;
            case GemStep::Teleport:
                if ((p->IsBeingTeleported() || p->GetExactDist(rec->gx, rec->gy, rec->gz) > 5.0f) && int32(rec->gemAt - now) > 0)
                    return;
                ++nGem;
                LOG_INFO("module", "AMDWoW bot death: {} (VIP{}) Gem revive {:.0f} yd from its body at map {} area {} ({} Gem revives since start)",
                    p->GetName(), Amdwow::Bots::ChatVipLevel(p), corpse->GetExactDist(p), p->GetMapId(), p->GetAreaId(), nGem.load());
                GemRevive(p);
                if (!p->IsAlive())
                    rec->plan = Plan::Stock;   // could not pay: the normal corpse run
                return;
        }
    }

    void OnPlayerResurrect(Player* p, float /*restorePercent*/, bool& /*applySickness*/) override
    {
        if (gAny.load(std::memory_order_relaxed))
            Forget(p);
    }

    void OnPlayerLogout(Player* p) override
    {
        if (gAny.load(std::memory_order_relaxed))
            Forget(p);
    }

    // Corpse reclaim of a party bot held while enemy players camp its body (a res spell and our Gem revive are never held)
    bool OnPlayerCanResurrect(Player* p) override
    {
        if (tGemRevive || !gAny.load(std::memory_order_relaxed) || p->isResurrectRequested() || !p->HasPlayerFlag(PLAYER_FLAGS_GHOST))
            return true;
        DeathRec* rec = Find(p);
        Corpse* corpse = p->GetCorpse();
        if (!rec || !PersonMaster(p) || cfg.campRange.load() <= 0 || !corpse || !corpse->IsInMap(p)
            || !corpse->IsWithinDist(p, CORPSE_RECLAIM_RADIUS, true))
            return true;
        uint32 now = getMSTime();
        if (!CampersNear(p, float(cfg.campRange.load())))
        {
            rec->campSince = 0;
            return true;
        }
        if (!rec->campSince)
        {
            rec->campSince = now;
            ++nCampHold;
        }
        return getMSTimeDiff(rec->campSince, now) >= uint32(cfg.campMaxS.load()) * 1000;
    }

private:
    static DeathRec* Begin(Player* p, uint32 now)
    {
        DeathRec r;
        r.start = now;
        uint32 relMin = uint32(std::max(0, cfg.releaseMinMs.load())), relMax = std::max(relMin, uint32(std::max(0, cfg.releaseMaxMs.load())));
        uint8 vip = Amdwow::Bots::ChatVipLevel(p);
        bool gem = cfg.gemMinVip.load() > 0 && vip >= cfg.gemMinVip.load() && p->HasEnoughMoney(uint32(cfg.gemCost.load()))
            && roll_chance_i(cfg.gemPct.load());
        bool party = PersonMaster(p) != nullptr;
        if (cfg.world.load() && !WithRealPlayer(p) && !AmdwowInBotRaid(p) && !p->GetMap()->Instanceable() && p->GetLevel() >= 75 && !AmdwowDuelLabBusy(p) && !AmdwowInLabCrowd(p))
        {
            r.plan = Plan::World;
            r.releaseAt = urand(1000, 4000);   // a bot that is awake releases by itself before that
            std::lock_guard<std::mutex> g(gLock);
            Row& row = gRow[p->GetGUID().GetCounter()];
            row.n = row.n && getMSTimeDiff(row.last, now) < DEATH_ROW_MS ? std::min<uint8>(row.n + 1, 20) : 1;
            row.last = now;
            r.inARow = row.n;
        }
        else if (gem)
        {
            r.plan = Plan::Gem;   // a random bot releases at once (stock); a party bot after the think time
            r.releaseAt = urand(relMin, relMax);
        }
        else if (!party)
            r.plan = Plan::Stock;   // random bot: stock release and corpse run (recorded so the Gem roll is made once a death)
        else if (ResserNear(p))
        {
            r.plan = Plan::WaitRes;
            r.releaseAt = urand(relMin, relMax);   // re-checked against ResserNear / res_wait_s each tick
            if (roll_chance_i(cfg.resPlsPct.load()))
                r.resPlsAt = urand(2000, 6000);
            ++nWaitRes;
        }
        else
        {
            r.plan = Plan::Release;
            r.releaseAt = urand(relMin, relMax);
            ++nRelease;
        }
        std::lock_guard<std::mutex> g(gLock);
        DeathRec* rec = &(gRec[p->GetGUID().GetCounter()] = r);
        gAny = true;
        return rec;
    }
};

class amdwow_botdeath_world : public WorldScript
{
public:
    amdwow_botdeath_world() : WorldScript("amdwow_botdeath_world", { WORLDHOOK_ON_STARTUP, WORLDHOOK_ON_UPDATE }) { }

    void OnStartup() override { LoadSettings(); }

    void OnUpdate(uint32 diff) override
    {
        _hubTimer += diff;
        if (_hubTimer >= 1000)
        {
            _hubTimer = 0;
            HubTrips();
        }
        _timer += diff;
        if (_timer < 30000)
            return;
        _timer = 0;
        LoadSettings();
        if (++_logTick % 20 == 0)   // every 10 min
            LOG_INFO("module", "AMDWoW bot death: party releases {}, waited for a res {}, Gem revives {} (no safe spot {}), corpse camps held {}",
                nRelease.load(), nWaitRes.load(), nGem.load(), nGemNoSpot.load(), nCampHold.load());
        if (_logTick % 20 == 0)
            LOG_INFO("module", "AMDWoW bot death: ways back since start: gem {}, stone {}, body {}, spirit healer {}, hub {}", nWay[W_GEM].load(), nWay[W_STONE].load(),
                nWay[W_BODY].load(), nWay[W_HEALER].load(), nWay[W_HUB].load());
    }

private:
    uint32 _timer = 0, _logTick = 0, _hubTimer = 0;
};

void AddAmdwowBotReleaseScripts()
{
    new amdwow_botdeath_player();
    new amdwow_botdeath_world();
}
