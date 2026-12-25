
#include "Battleground.h"
#include "DatabaseEnv.h"
#include "GameTime.h"
#include "Map.h"
#include "PathGenerator.h"
#include "Player.h"
#include "ScriptMgr.h"
#include "Spell.h"
#include "StringFormat.h"
#include <algorithm>
#include <atomic>
#include <cmath>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

void AmdwowArenaLogNote(Player* p, std::string const& text);   // amdwow_arenalog.cpp

namespace
{
    std::atomic<bool> gOn{false};   // off by default (botarena_pillar)
    std::atomic<uint32> gRadius{20}, gStep{5}, gKiteHp{45}, gHealRange{38}, gApproachSec{25}, gStallSec{12};
    std::atomic<bool> gUnstick{true};
    std::atomic<uint32> gBgWalkOnSec{5};
    std::unordered_map<uint32, uint32> gActive;   // bot guid -> last time (ms) it fought or was fought
    std::unordered_map<uint32, uint32> gActiveInst;
    std::mutex gLock;
    std::unordered_map<uint32, uint32> gNext;   // bot guid -> next decision (ms game time)

    struct Pt { float x, y, z; };

    struct Search
    {
        uint32 inst = 0;
        bool seen = false;
        Pt last{};
        uint8 step = 0;
        float bestD = 1e9f;   // closest 2D distance reached to the current search point
        uint8 noGain = 0;     // calls in a row without closing in by 1 yd (one call every ~3 s while stalled)
    };
    std::unordered_map<uint32, Search> gSearch;

    bool CasterClass(Player* p)
    {
        switch (p->getClass())
        {
            case CLASS_HUNTER: case CLASS_MAGE: case CLASS_WARLOCK: case CLASS_PRIEST: case CLASS_SHAMAN: case CLASS_DRUID:
                return true;
            default:
                return false;
        }
    }

    bool Sees(Map* m, uint32 phase, float x1, float y1, float z1, float x2, float y2, float z2)
    {
        return m->isInLineOfSight(x1, y1, z1 + 2.0f, x2, y2, z2 + 2.0f, phase, LINEOFSIGHT_ALL_CHECKS, VMAP::ModelIgnoreFlags::M2);
    }

    bool Sees(Map* m, Unit* a, Pt const& p) { return Sees(m, a->GetPhaseMask(), a->GetPositionX(), a->GetPositionY(), a->GetPositionZ(), p.x, p.y, p.z); }

    struct Ctx
    {
        std::vector<Player*> mates, enemies, casters, melee;   // enemies / casters / melee: only those the bot can see or detect
        uint32 enemiesAlive = 0;                                // all living enemies (the match is not over: a player knows that)
    };

    Ctx Gather(Player* bot, Battleground* bg)
    {
        Ctx c;
        for (auto const& [guid, p] : bg->GetPlayers())
        {
            if (!p || p == bot || !p->IsAlive() || p->GetMap() != bot->GetMap() || p->IsGameMaster())
                continue;
            if (p->GetBgTeamId() == bot->GetBgTeamId())
                c.mates.push_back(p);
            else
            {
                ++c.enemiesAlive;
                if (!bot->CanSeeOrDetect(p))
                    continue;
                c.enemies.push_back(p);
                (CasterClass(p) ? c.casters : c.melee).push_back(p);
            }
        }
        return c;
    }

    bool SearchPoint(Player* bot, Battleground* bg, Ctx const& c, float& x, float& y, float& z, char const*& what)
    {
        constexpr float NEAR_2D = 5.0f, LEVEL_TOL = 8.0f;
        Position const* mine = bg->GetTeamStartPosition(bot->GetBgTeamId());
        Position const* theirs = bg->GetTeamStartPosition(bot->GetBgTeamId() == TEAM_ALLIANCE ? TEAM_HORDE : TEAM_ALLIANCE);
        if (!mine || !theirs)
            return false;
        auto ground = [bot](float px, float py, Pt& out)
        {
            float gz = bot->GetMap()->GetHeight(bot->GetPhaseMask(), px, py, bot->GetPositionZ() + 2.0f, true, 30.0f);
            if (gz <= INVALID_HEIGHT || std::fabs(gz - bot->GetPositionZ()) > LEVEL_TOL)
                return false;   // no ground, or another level of the room
            out = { px, py, gz };
            return true;
        };
        auto there = [bot](Pt const& p)
        {
            return bot->GetExactDist2d(p.x, p.y) <= NEAR_2D && std::fabs(p.z - bot->GetPositionZ()) <= LEVEL_TOL;
        };
        std::lock_guard l(gLock);
        Search& se = gSearch[bot->GetGUID().GetCounter()];
        if (se.inst != bg->GetInstanceID())
            se = Search{ bg->GetInstanceID() };
        if (!c.enemies.empty())
            return false;
        // stuck on the current point (no 1 yd gained in 3 calls): give it up
        auto closing = [&](Pt const& p)
        {
            float d = bot->GetExactDist2d(p.x, p.y);
            if (d < se.bestD - 1.0f)
            {
                se.bestD = d;
                se.noGain = 0;
                return true;
            }
            return ++se.noGain < 3;
        };
        auto next = [&]() { se.bestD = 1e9f; se.noGain = 0; };
        if (se.seen)
        {
            Pt p;
            if (ground(se.last.x, se.last.y, p) && !there(p) && closing(p))
            {
                x = p.x; y = p.y; z = p.z;
                what = "the spot it last saw an enemy";
                return true;
            }
            se.seen = false;
            next();
        }
        float mx = (mine->GetPositionX() + theirs->GetPositionX()) / 2, my = (mine->GetPositionY() + theirs->GetPositionY()) / 2;
        float sx[4] = { mx, theirs->GetPositionX(), mx, mine->GetPositionX() };
        float sy[4] = { my, theirs->GetPositionY(), my, mine->GetPositionY() };
        for (int i = 0; i < 4; ++i)
        {
            uint8 k = se.step % 4;
            Pt p;
            if (ground(sx[k], sy[k], p) && !there(p) && closing(p))
            {
                x = p.x; y = p.y; z = p.z;
                what = k == 1 ? "the enemy start" : k == 3 ? "its own start" : "the middle";
                return true;
            }
            ++se.step;
            next();
        }
        return false;
    }

    void NoteSeen(Player* bot, Battleground* bg, Ctx const& c)
    {
        if (c.enemies.empty())
            return;
        Player* nearOne = nullptr;
        for (Player* e : c.enemies)
            if (!nearOne || bot->GetExactDist(e) < bot->GetExactDist(nearOne))
                nearOne = e;
        std::lock_guard l(gLock);
        Search& se = gSearch[bot->GetGUID().GetCounter()];
        se.inst = bg->GetInstanceID();
        se.seen = true;
        se.last = { nearOne->GetPositionX(), nearOne->GetPositionY(), nearOne->GetPositionZ() };
        se.bestD = 1e9f;
        se.noGain = 0;
    }

    // candidate points around the bot that stand on walkable ground close to the bot's height
    std::vector<Pt> Candidates(Player* bot)
    {
        std::vector<Pt> out;
        Map* m = bot->GetMap();
        float bx = bot->GetPositionX(), by = bot->GetPositionY(), bz = bot->GetPositionZ();
        uint32 step = std::max<uint32>(2, gStep), radius = std::max<uint32>(step, gRadius);
        for (uint32 r = step; r <= radius; r += step)
            for (int a = 0; a < 16; ++a)
            {
                float ang = a * float(M_PI) / 8.0f;
                float x = bx + r * std::cos(ang), y = by + r * std::sin(ang);
                float z = m->GetHeight(bot->GetPhaseMask(), x, y, bz + 5.0f, true, 15.0f);
                if (z <= INVALID_HEIGHT || std::fabs(z - bz) > 6.0f)
                    continue;
                out.push_back({x, y, z});
            }
        return out;
    }

    bool Walkable(Player* bot, Pt const& p)
    {
        PathGenerator path(bot);
        path.CalculatePath(p.x, p.y, p.z, false);
        if (path.GetPathType() & (PATHFIND_NOPATH | PATHFIND_INCOMPLETE))
            return false;
        float straight = bot->GetExactDist(p.x, p.y, p.z);
        return path.getPathLength() <= straight * 1.8f + 5.0f;
    }

    // best scored point (lower score better) that is walkable; checks paths only for the best few
    template <typename Score>
    bool Pick(Player* bot, std::vector<Pt> const& cand, Score score, Pt& out)
    {
        std::vector<std::pair<float, Pt>> ok;
        for (Pt const& p : cand)
        {
            float s = score(p);
            if (s < 1e8f)
                ok.push_back({s, p});
        }
        std::sort(ok.begin(), ok.end(), [](auto const& a, auto const& b) { return a.first < b.first; });
        for (size_t i = 0; i < ok.size() && i < 6; ++i)
            if (Walkable(bot, ok[i].second))
            {
                out = ok[i].second;
                return true;
            }
        return false;
    }

    bool HiddenFromCasters(Map* m, Ctx const& c, Pt const& p)
    {
        for (Player* e : c.casters)
            if (e->GetExactDist(p.x, p.y, p.z) < 45.0f && Sees(m, e, p))
                return false;
        return true;
    }

    float MeleePenalty(Ctx const& c, Pt const& p)
    {
        float pen = 0;
        for (Player* e : c.melee)
        {
            float d = e->GetExactDist(p.x, p.y, p.z);
            if (d < 10.0f)
                pen += (10.0f - d) * 3.0f;
        }
        return pen;
    }
}

// in combat: a point to move to for cover / line of sight, or false to keep fighting where it stands
bool AmdwowArenaCover(Player* bot, bool healer, float& x, float& y, float& z, std::string& why)
{
    if (!gOn || !bot || !bot->InArena() || !bot->IsAlive() || bot->IsNonMeleeSpellCast(false))
        return false;
    if (bot->HasUnitState(UNIT_STATE_ROOT | UNIT_STATE_STUNNED | UNIT_STATE_CONFUSED | UNIT_STATE_FLEEING))
        return false;
    Battleground* bg = bot->GetBattleground();
    if (!bg || bg->GetStatus() != STATUS_IN_PROGRESS)
        return false;
    uint32 now = getMSTime();
    {
        std::lock_guard l(gLock);
        uint32& next = gNext[bot->GetGUID().GetCounter()];
        if (now < next && next - now < 10000)
            return false;
        next = now + 1500;
    }
    Map* m = bot->GetMap();
    Ctx c = Gather(bot, bg);
    NoteSeen(bot, bg, c);
    if (c.enemies.empty())
        return false;
    Pt here{bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ()};

    bool targeted = false, casterSees = false;
    for (Player* e : c.enemies)
        if (e->GetTarget() == bot->GetGUID() || e->GetVictim() == bot)
        {
            targeted = true;
            if (CasterClass(e) && e->GetExactDist(bot) < 45.0f && Sees(m, e, here))
                casterSees = true;
        }

    Pt best{};
    if (healer)
    {
        // team mate needing heals most (lowest HP %), the bot itself left out
        Player* hurt = nullptr;
        for (Player* p : c.mates)
            if (!hurt || p->GetHealthPct() < hurt->GetHealthPct())
                hurt = p;
        float range = float(gHealRange);
        if (hurt && hurt->GetHealthPct() < 90.0f && (bot->GetExactDist(hurt) > range || !Sees(m, hurt, here)))
        {
            auto score = [&](Pt const& p) {
                if (hurt->GetExactDist(p.x, p.y, p.z) > range || !Sees(m, hurt, p))
                    return 1e9f;
                return bot->GetExactDist(p.x, p.y, p.z) + (HiddenFromCasters(m, c, p) ? 0.f : 15.f) + MeleePenalty(c, p);
            };
            if (Pick(bot, Candidates(bot), score, best))
            {
                x = best.x; y = best.y; z = best.z;
                why = "healer regains LoS to " + hurt->GetName();
                AmdwowArenaLogNote(bot, Acore::StringFormat("cover: {} -> ({:.1f},{:.1f},{:.1f})", why, x, y, z));
                return true;
            }
        }
        if (casterSees && (!c.mates.empty() || bot->HealthBelowPct(50)))
        {
            auto score = [&](Pt const& p) {
                if (!HiddenFromCasters(m, c, p))
                    return 1e9f;
                if (hurt && (hurt->GetExactDist(p.x, p.y, p.z) > range || !Sees(m, hurt, p)))
                    return 1e9f;
                return bot->GetExactDist(p.x, p.y, p.z) + MeleePenalty(c, p);
            };
            if (Pick(bot, Candidates(bot), score, best))
            {
                x = best.x; y = best.y; z = best.z;
                why = "healer breaks caster LoS";
                AmdwowArenaLogNote(bot, Acore::StringFormat("cover: {} -> ({:.1f},{:.1f},{:.1f})", why, x, y, z));
                return true;
            }
        }
        return false;
    }

    if (targeted && bot->GetHealthPct() < float(gKiteHp) && (casterSees || !c.melee.empty()))
    {
        auto score = [&](Pt const& p) {
            if (!c.casters.empty() && !HiddenFromCasters(m, c, p))
                return 1e9f;
            float s = bot->GetExactDist(p.x, p.y, p.z) * 0.5f + MeleePenalty(c, p) * 2.0f;
            for (Player* e : c.melee)
                s -= std::min(15.0f, e->GetExactDist(p.x, p.y, p.z));   // further from melee is better
            return s;
        };
        if (Pick(bot, Candidates(bot), score, best))
        {
            x = best.x; y = best.y; z = best.z;
            why = "kite behind cover";
            AmdwowArenaLogNote(bot, Acore::StringFormat("cover: {} -> ({:.1f},{:.1f},{:.1f})", why, x, y, z));
            return true;
        }
    }
    return false;
}

// out of combat, early in the match: a covered point toward the enemy for healers / ranged
bool AmdwowArenaApproach(Player* bot, bool healerOrRanged, float& x, float& y, float& z)
{
    if (!gOn || !healerOrRanged || !bot || !bot->InArena() || bot->IsInCombat())
        return false;
    Battleground* bg = bot->GetBattleground();
    if (!bg || bg->GetStatus() != STATUS_IN_PROGRESS || bg->GetStartTime() > 60000 + gApproachSec * 1000)
        return false;
    Map* m = bot->GetMap();
    Ctx c = Gather(bot, bg);
    if (c.enemies.empty())
        return false;
    float ex = 0, ey = 0, ez = 0;
    for (Player* e : c.enemies) { ex += e->GetPositionX(); ey += e->GetPositionY(); ez += e->GetPositionZ(); }
    ex /= c.enemies.size(); ey /= c.enemies.size(); ez /= c.enemies.size();
    float now = bot->GetExactDist(ex, ey, ez);
    if (now < 40.0f)
        return false;
    Pt best{};
    auto score = [&](Pt const& p) {
        float d = std::sqrt((p.x - ex) * (p.x - ex) + (p.y - ey) * (p.y - ey));
        if (d >= now - 3.0f)
            return 1e9f;   // must advance
        bool hidden = true;
        for (Player* e : c.enemies)
            if (Sees(m, e, p)) { hidden = false; break; }
        return d + (hidden ? 0.f : 25.f);
    };
    if (!Pick(bot, Candidates(bot), score, best))
        return false;
    x = best.x; y = best.y; z = best.z;
    AmdwowArenaLogNote(bot, Acore::StringFormat("approach behind cover -> ({:.1f},{:.1f},{:.1f})", x, y, z));
    return true;
}

int AmdwowArenaUnstick(Player* bot, float& x, float& y, float& z)
{
    if (!gUnstick || !bot || !bot->InArena() || !bot->IsAlive())
        return 0;
    Battleground* bg = bot->GetBattleground();
    if (!bg)
        return 0;
    uint32 now = getMSTime();
    if (bg->GetStatus() != STATUS_IN_PROGRESS)
    {
        std::lock_guard l(gLock);
        gActive[bot->GetGUID().GetCounter()] = now;
        return 0;
    }
    Ctx c = Gather(bot, bg);
    NoteSeen(bot, bg, c);
    if (!c.enemiesAlive)
        return 0;
    // Fighting = casting, or an enemy player to fight within sight. Combat alone isn't enough: a hunter's or warlock's pet biting on kept both sides
    // "in combat" while their owners stood behind a wall, and arenas never ended (e.g. a paladin on the Ruins tomb, a hunter below it).
    bool active = bot->IsNonMeleeSpellCast(false);
    if (!active)
        for (Player* e : c.enemies)
            if (e->GetExactDist(bot) <= 40.0f && bot->IsWithinLOSInMap(e) && ((bot->IsInCombat() && !c.mates.empty()) || bot->GetVictim() == e || e->GetTarget() == bot->GetGUID() || e->GetVictim() == bot))
                active = true;
    uint32 g = bot->GetGUID().GetCounter();
    {
        std::lock_guard l(gLock);
        uint32& last = gActive[g];
        uint32& inst = gActiveInst[g];
        if (inst != bg->GetInstanceID())
        {
            inst = bg->GetInstanceID();
            last = now;
            return 0;
        }
        if (active || !last || getMSTimeDiff(last, now) > 10 * 60000)   // first sight, or a stale entry from an older match
        {
            last = now;
            return 0;
        }
        if (getMSTimeDiff(last, now) < gStallSec * 1000)
            return 0;
        last = now - gStallSec * 1000 + 3000;   // act again in 3 s at most if still stuck
    }
    Player* nearOne = nullptr;
    for (Player* e : c.enemies)
        if (!nearOne || bot->GetExactDist(e) < bot->GetExactDist(nearOne))
            nearOne = e;
    if (bot->GetMapId() == 617 && bot->GetPositionZ() > 10.0f)   // Dalaran Sewers pipe top: the floor below is z 3.2
    {
        x = bot->GetPositionX(); y = bot->GetPositionY();
        z = bot->GetMap()->GetHeight(bot->GetPhaseMask(), x, y, 6.0f, true, 10.0f);
        if (z > INVALID_HEIGHT && z < 8.0f)
        {
            AmdwowArenaLogNote(bot, "unstick: dropped from a Dalaran pipe top");
            return 2;
        }
    }
    if (!nearOne)
    {
        char const* what = "";
        if (!SearchPoint(bot, bg, c, x, y, z, what))
            return 0;
        AmdwowArenaLogNote(bot, Acore::StringFormat("unstick: {} s without fighting, no enemy in sight, searching at {}", uint32(gStallSec), what));
        return 1;
    }
    if (bot->GetExactDist(nearOne) < 5.0f && bot->IsWithinLOSInMap(nearOne))
        return 0;
    x = nearOne->GetPositionX(); y = nearOne->GetPositionY(); z = nearOne->GetPositionZ();
    AmdwowArenaLogNote(bot, Acore::StringFormat("unstick: {} s without fighting, walking to {}", uint32(gStallSec), nearOne->GetName()));
    return 1;
}

// Battlegrounds, asked by mod-playerbots (BGTactics and the Warsong route) for a bot in combat: stock stops walking to the objective for as long as the
// combat lasts, and a pet biting behind a wall or a bleed keeps that up with nobody to fight, and the match stands still.
// True = no enemy player in sight within 40 yd, no creature fighting it there and no cast for botbg_walk_on_s: it walks on until there is one.
// Somebody's pet alone doesn't hold it. Called in the bot's map thread.
bool AmdwowBgWalksOn(Player* bot)
{
    struct Walk { uint32 fight = 0; uint32 look = 0; bool on = false; };
    static std::mutex lock;
    static std::unordered_map<uint32, Walk> walks;   // node-based; only the bot's own map thread touches its entry
    uint32 const wait = gBgWalkOnSec * IN_MILLISECONDS;
    if (!wait || !bot->InBattleground() || bot->InArena())
        return false;
    Walk* w;
    {
        std::lock_guard l(lock);
        w = &walks[bot->GetGUID().GetCounter()];
    }
    uint32 const now = getMSTime();
    if (w->look && getMSTimeDiff(w->look, now) < 500)
        return w->on;
    if (!w->look || getMSTimeDiff(w->look, now) > (w->on ? 20000u : 3000u))
        w->fight = now;
    w->look = now;
    auto fights = [bot](Unit* u) { return u && u->IsAlive() && u->IsInMap(bot) && bot->GetExactDist(u) <= 40.0f && bot->CanSeeOrDetect(u) && bot->IsWithinLOSInMap(u); };
    bool fight = bot->IsNonMeleeSpellCast(false);
    if (Battleground* bg = bot->GetBattleground(); bg && !fight)
        for (auto const& [guid, p] : bg->GetPlayers())
            if (p && p->GetBgTeamId() != bot->GetBgTeamId() && fights(p))
            {
                fight = true;
                break;
            }
    if (!fight)
        for (auto const& [guid, ref] : bot->GetCombatManager().GetPvECombatRefs())
            if (Unit* u = ref->GetOther(bot); u && !u->IsControlledByPlayer() && fights(u))
            {
                fight = true;
                break;
            }
    if (fight)
        w->fight = now;
    w->on = !fight && getMSTimeDiff(w->fight, now) >= wait;
    return w->on;
}

class amdwow_arenacover_world : public WorldScript
{
public:
    amdwow_arenacover_world() : WorldScript("amdwow_arenacover_world", { WORLDHOOK_ON_UPDATE }) { }

    void OnUpdate(uint32 diff) override
    {
        _t += diff;
        if (_t < 60000 && _loaded)
            return;
        _t = 0;
        _loaded = true;
        if (QueryResult r = WorldDatabase.Query("SELECT name, value FROM amdwow_setting WHERE name LIKE 'botarena\\_%' OR name = 'botbg_walk_on_s'"))
            do
            {
                std::string n = r->Fetch()[0].Get<std::string>();
                int32 v = r->Fetch()[1].Get<int32>();
                if (n == "botarena_pillar") gOn = v != 0;
                else if (n == "botarena_cover_radius") gRadius = uint32(std::clamp(v, 5, 40));
                else if (n == "botarena_cover_step") gStep = uint32(std::clamp(v, 2, 10));
                else if (n == "botarena_kite_hp") gKiteHp = uint32(std::clamp(v, 0, 100));
                else if (n == "botarena_heal_range") gHealRange = uint32(std::clamp(v, 10, 40));
                else if (n == "botarena_approach_sec") gApproachSec = uint32(std::clamp(v, 0, 120));
                else if (n == "botbg_walk_on_s") gBgWalkOnSec = uint32(std::clamp(v, 0, 60));
                else if (n == "botarena_unstick") gUnstick = v != 0;
                else if (n == "botarena_stall_sec") gStallSec = uint32(std::clamp(v, 5, 120));
            } while (r->NextRow());
    }

private:
    uint32 _t = 0;
    bool _loaded = false;
};

void AddAmdwowArenaCoverScripts()
{
    new amdwow_arenacover_world();
}
