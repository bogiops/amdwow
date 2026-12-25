
#include "amdwow_bots.h"
#include "amdwow_citybattle.h"
#include "Group.h"
#include "Log.h"
#include "Playerbots.h"
#include "PlayerbotAI.h"
#include <atomic>
#include <set>
#include "amdwow_botlife.h"
#include "amdwow_botplay.h"
#include <mutex>
#include "Chat.h"
#include "CommandScript.h"
#include "DatabaseEnv.h"
#include "GameObject.h"
#include "GameTime.h"
#include "Map.h"
#include "MapMgr.h"
#include "MotionMaster.h"
#include "ObjectAccessor.h"
#include <mutex>
#include <shared_mutex>
#include "Player.h"
#include "Random.h"
#include "ScriptMgr.h"
#include "SpellScript.h"
#include "SpellScriptLoader.h"
#include "StringFormat.h"
#include "WorldPacket.h"
#include "WorldSession.h"
#include "WorldSessionMgr.h"
#include "WorldState.h"
#include <algorithm>
#include <vector>

int32 AmdwowBotWpChange(uint32 guid, int32 delta);   // amdwow_botprogress.cpp

using namespace Acore::ChatCommands;

namespace CityBattle
{
    constexpr uint32 MAP = 1, AREA_MIRAGE_RACEWAY = 2240;
    constexpr uint32 GO_NEUTRAL = 900300, GO_ALLIANCE = 900301, GO_HORDE = 900302, GO_CONTESTED_A = 900303, GO_CONTESTED_H = 900304;
    // world states (saved in characters.worldstates); WOW HELPER page 900003 rows use them as gossip conditions
    constexpr uint32 WS_RUNNING = 900100, WS_WINNER = 900101 /*0 none, 1 Alliance, 2 Horde*/, WS_NEXT_START = 900102 /*unix time*/;
    constexpr uint32 COUNTDOWN_MIN = 10, CAPTURE_SEC = 60, HOLD_SEC = 600, CAP_SEC = 30 * 60, INTERVAL_SEC = 60 * 60, FIRST_DELAY_SEC = 15 * 60;
    constexpr int32 MONEY = 1000 * 10000, LOSER_MONEY = -1000 * 10000;
    constexpr float LOOT_MULT = 1.05f;
    constexpr uint32 WP_PER_KILL = 3;
    constexpr uint32 BOT_WP_PK_PCT = 50;

    struct Click { ObjectGuid guid; std::string name; TeamId team; };

    float fx = -6195.0f, fy = -3905.0f, fz = -58.75f, fo = 0.0f;
    TeamId owner = TEAM_NEUTRAL, contester = TEAM_NEUTRAL;
    time_t contestEnd = 0, holdSince = 0, battleStart = 0;
    uint32 lastAnnounced = 0;
    ObjectGuid flagGuid;
    std::vector<Click> clicks;   // filled by the Opening spell (map thread), handled in the world update
    std::mutex clickLock;        // guards clicks: only map 1 writes today, but a lock keeps it safe if the flag ever moves
    TeamId lootWinner = TEAM_NEUTRAL;

    bool IsFlag(uint32 entry) { return entry >= GO_NEUTRAL && entry <= GO_CONTESTED_H; }
    bool Running() { return sWorldState->getWorldState(WS_RUNNING) != 0; }
    char const* Name(TeamId t) { return t == TEAM_ALLIANCE ? "Alliance" : "Horde"; }
    ChatMsg Colour(TeamId t) { return t == TEAM_ALLIANCE ? CHAT_MSG_BG_SYSTEM_ALLIANCE : t == TEAM_HORDE ? CHAT_MSG_BG_SYSTEM_HORDE : CHAT_MSG_BG_SYSTEM_NEUTRAL; }

    void Broadcast(ChatMsg type, std::string const& text)
    {
        WorldPacket data;
        ChatHandler::BuildChatPacket(data, type, LANG_UNIVERSAL, static_cast<WorldObject const*>(nullptr), static_cast<WorldObject const*>(nullptr), text);
        sWorldSessionMgr->SendGlobalMessage(&data);
    }

    std::string AwardLine(TeamId t) { return Acore::StringFormat("{} players awards: Loot(+5.000000%),Money(+1000),Arena(+50),Honor(+100).", Name(t)); }
    std::string PunishLine(TeamId t) { return Acore::StringFormat("{} players punished: Loot(-0.000000%),Money(-1000),Arena(-10),Honor(-100).", Name(t)); }

    uint32 FlagEntry()
    {
        if (contester == TEAM_ALLIANCE) return GO_CONTESTED_A;
        if (contester == TEAM_HORDE) return GO_CONTESTED_H;
        if (owner == TEAM_ALLIANCE) return GO_ALLIANCE;
        if (owner == TEAM_HORDE) return GO_HORDE;
        return GO_NEUTRAL;
    }

    Map* GetMap() { return sMapMgr->CreateBaseMap(MAP); }

    void RemoveFlag()
    {
        if (!flagGuid)
            return;
        if (Map* map = GetMap())
            if (GameObject* go = map->GetGameObject(flagGuid))
            {
                go->setActive(false);
                go->SetRespawnTime(0);
                go->Delete();
            }
        flagGuid.Clear();
    }

    void SpawnFlag()
    {
        RemoveFlag();
        Map* map = GetMap();
        if (!map)
            return;
        map->LoadGrid(fx, fy);
        float z = map->GetHeight(fx, fy, fz + 5.0f);
        if (z < fz - 20.0f)
            z = fz;
        if (GameObject* go = map->SummonGameObject(FlagEntry(), fx, fy, z, fo, 0, 0, 0, 0, 0))
        {
            go->setActive(true);   // keep the grid loaded while nobody is there
            flagGuid = go->GetGUID();
        }
    }

    void LoadFlagSpot()
    {
        if (QueryResult r = WorldDatabase.Query("SELECT x, y, z, o FROM amdwow_citybattle_flag WHERE id = 1"))
        {
            Field* f = r->Fetch();
            fx = f[0].Get<float>(); fy = f[1].Get<float>(); fz = f[2].Get<float>(); fo = f[3].Get<float>();
        }
    }

    constexpr uint32 SPELL_OPENING = 21651;
    constexpr uint32 DECIDE_SEC = 2;
    constexpr float CLAIM_RANGE = 30.0f, CLEAR_RANGE = 20.0f, FALLBACK_RANGE = 60.0f, DEFEND_RANGE = 30.0f;
    constexpr uint32 WIN_MARGIN = 2;
    constexpr float CLAIM_MIN_HP = 50.0f;
    constexpr uint32 OBJECTIVE_PCT = 35;
    constexpr uint32 RETRY_COOLDOWN_SEC = 10;
    constexpr uint32 STALEMATE_SEC = 240;
    constexpr uint32 WALK_GIVEUP_SEC = 20;         // 30 yd at run speed is ~4 s
    constexpr uint32 DEFENDERS = 3;

    struct BotClaimer { ObjectGuid guid; time_t start = 0, giveUp = 0; bool casting = false; char window = 0; uint32 lastHp = 0; };
    BotClaimer claimers[2];                                   // [0] Alliance, [1] Horde
    std::atomic<uint64> claimerRaw[2] = { { 0 }, { 0 } };    // the guids for the map-thread hooks (IsClaimer)
    ObjectGuid lastFailed[2];                                 // not picked for the immediate retry
    bool retryLeft[2] = { true, true };
    time_t nextTry[2] = { 0, 0 }, lastTry[2] = { 0, 0 };
    time_t nextDecide = 0;
    std::set<std::pair<uint64, uint64>> defendSent;           // (defender, capper) pairs already sent this cast
    uint32 cbTries[4] = { 0, 0, 0, 0 };                       // windows a, b, c, fallback
    uint32 cbCasts = 0, cbCastFails = 0, cbInterrupts = 0, cbAborts = 0, cbClaims = 0, cbGiveUps = 0, cbDefends = 0;
    uint64 cbClaimSecs = 0;

    uint8 Ti(TeamId t) { return t == TEAM_HORDE ? 1 : 0; }
    char const* TName(uint8 i) { return i ? "Horde" : "Alliance"; }

    void SetClaimer(uint8 i, BotClaimer const& c) { claimers[i] = c; claimerRaw[i] = c.guid.GetRawValue(); }

    // a bot in a real player's party follows its master, not the flag
    bool InPlayerParty(Player* p)
    {
        Group* g = p->GetGroup();
        if (!g)
            return false;
        Player* leader = ObjectAccessor::FindConnectedPlayer(g->GetLeaderGUID());
        return leader && !Amdwow::Bots::IsBot(leader);
    }

    bool MeleeHit(Player* p)
    {
        for (Unit* a : p->getAttackers())
            if (a && a->GetVictim() == p && a->IsWithinMeleeRange(p))
                return true;
        return false;
    }

    // out of the fight for now: crowd-controlled or running in fear
    bool Disabled(Unit* u)
    {
        return u->HasUnitState(UNIT_STATE_FLEEING | UNIT_STATE_CONFUSED | UNIT_STATE_STUNNED) || u->HasBreakableByDamageCrowdControlAura()
            || u->HasAuraType(SPELL_AURA_MOD_FEAR) || u->HasAuraType(SPELL_AURA_MOD_STUN) || u->HasAuraType(SPELL_AURA_MOD_CONFUSE);
    }

    bool Objective(Player* p) { return (uint64(p->GetGUID().GetCounter()) * 2654435761ull) % 100 < OBJECTIVE_PCT; }

    bool IsHealer(Player* p) { return PlayerbotAI::IsHeal(p); }

    void HoldAi(Player* p, uint32 ms)
    {
        if (PlayerbotAI* ai = GET_PLAYERBOT_AI(p))
            ai->SetNextCheckDelay(ms);
    }

    // the near players of the battle (bots and people), alive, within FALLBACK_RANGE of the flag
    struct Near { Player* p; float d; };
    std::vector<Near> NearFlag(GameObject* go)
    {
        std::vector<Near> v;
        std::shared_lock lock(*HashMapHolder<Player>::GetLock());
        for (auto const& [guid, p] : ObjectAccessor::GetPlayers())
            if (p && p->IsInWorld() && p->GetMapId() == MAP && p->IsAlive() && !p->IsBeingTeleported() && !p->IsGameMaster())
                if (float d = p->GetDistance(go); d <= FALLBACK_RANGE)
                    v.push_back({ p, d });
        return v;
    }

    // some enemy of p (near the flag) has p as its target or victim
    bool Targeted(Player* p, std::vector<Near> const& nearOne)
    {
        for (Near const& n : nearOne)
            if (n.p->GetTeamId() != p->GetTeamId() && !Disabled(n.p) && (n.p->GetVictim() == p || n.p->GetTarget() == p->GetGUID()))
                return true;
        return false;
    }

    void EndClaim(uint8 i, char const* why, bool failed)
    {
        BotClaimer& c = claimers[i];
        time_t now = GameTime::GetGameTime().count();
        if (Player* p = ObjectAccessor::FindPlayer(c.guid))
            HoldAi(p, 0);   // back to its own fight
        LOG_INFO("module", "AMDWoW citybattle: {} claim by {} (window {}) ended after {} s: {}", TName(i), c.guid.ToString(), c.window,
            now - c.start, why);
        if (failed)
        {
            lastFailed[i] = c.guid;
            nextTry[i] = retryLeft[i] ? now : now + RETRY_COOLDOWN_SEC;   // one immediate retry by another bot, then a pause
            retryLeft[i] = false;
        }
        SetClaimer(i, BotClaimer());
    }

    // the claimer of faction i: walk, cast, or give it back to the fight
    void KeepClaimer(uint8 i, GameObject* go, std::vector<Near> const& nearOne, time_t now)
    {
        BotClaimer& c = claimers[i];
        Player* p = ObjectAccessor::FindPlayer(c.guid);
        if (!go || !p || !p->IsInWorld() || p->GetMapId() != MAP || !p->IsAlive())
        {
            EndClaim(i, "dead or gone", true);
            return;
        }
        if (Ti(owner) == i && owner != TEAM_NEUTRAL)
        {
            EndClaim(i, "the flag is ours", false);
            return;
        }
        if (c.casting)
        {
            if (p->IsNonMeleeSpellCast(false))
            {
                HoldAi(p, 1500);
                return;
            }
            // cast over: a finished Opening has queued its click (HandleClick runs right after this, same update)
            bool claimed;
            {
                std::lock_guard<std::mutex> l(clickLock);
                claimed = std::any_of(clicks.begin(), clicks.end(), [&](Click const& k) { return k.guid == c.guid; });
            }
            if (claimed)
            {
                ++cbClaims;
                cbClaimSecs += uint64(now - c.start);
                retryLeft[i] = true;
                EndClaim(i, "CLAIMED", false);
            }
            else
            {
                ++cbInterrupts;
                EndClaim(i, "cast interrupted: back to fighting", true);
            }
            return;
        }
        if (Ti(contester) == i && contester != TEAM_NEUTRAL)
        {
            EndClaim(i, "someone of ours claimed it first", false);
            return;
        }
        bool hurt = p->GetHealth() < c.lastHp;
        c.lastHp = p->GetHealth();
        if (hurt || p->GetHealthPct() < CLAIM_MIN_HP || MeleeHit(p) || Targeted(p, nearOne))
        {
            ++cbAborts;
            EndClaim(i, hurt ? "took damage on the way: back to fighting" : "focused by an enemy: back to fighting", true);
            return;
        }
        if (now >= c.giveUp)
        {
            ++cbGiveUps;
            EndClaim(i, "could not reach the flag", true);
            return;
        }
        HoldAi(p, 1500);   // playerbots does not pull it back into the fight
        if (p->GetVictim())
            p->AttackStop();
        if (p->GetDistance(go) <= 3.5f)
        {
            p->StopMoving();
            p->GetMotionMaster()->Clear();
            p->SetFacingToObject(go);
            // the cast fails on a mount (NOT_MOUNTED): a mounted bot gets off its mount first,
            // as a player would
            if (p->IsMounted())
            {
                p->Dismount();
                p->RemoveAurasByType(SPELL_AURA_MOUNTED);
            }
            SpellCastResult r = p->CastSpell(go, SPELL_OPENING, false);
            if (r == SPELL_CAST_OK)
            {
                c.casting = true;
                ++cbCasts;
                LOG_INFO("module", "AMDWoW citybattle: {} bot {} casts Opening ({} s after the decision, {:.0f}% HP)", TName(i), p->GetName(),
                    now - c.start, p->GetHealthPct());
            }
            else
            {
                ++cbCastFails;
                EndClaim(i, Acore::StringFormat("cast failed ({})", uint32(r)).c_str(), true);
            }
        }
        else if (!p->isMoving() || p->GetMotionMaster()->GetCurrentMovementGeneratorType() != POINT_MOTION_TYPE)
        {
            p->GetMotionMaster()->Clear();
            p->GetMotionMaster()->MovePoint(0, go->GetPositionX() + frand(-1.5f, 1.5f), go->GetPositionY() + frand(-1.5f, 1.5f), go->GetPositionZ());
        }
    }

    // is there a moment for faction i to claim? returns the window ('a', 'b', 'c', 'f' fallback) and the bot, or 0
    char Decide(uint8 i, std::vector<Near> const& nearOne, time_t now, Player*& who, std::string& why)
    {
        uint32 ours30 = 0, theirs30 = 0, active20 = 0, living20 = 0, enemiesBusy = 0;
        for (Near const& n : nearOne)
        {
            bool ours = Ti(n.p->GetTeamId()) == i;
            if (n.d <= CLAIM_RANGE)
                ++(ours ? ours30 : theirs30);
            if (!ours && n.d <= CLEAR_RANGE)
            {
                ++living20;
                if (!Disabled(n.p))
                    ++active20;
            }
            if (!ours && n.d <= CLAIM_RANGE && n.p->GetVictim() && n.p->GetVictim()->GetTypeId() == TYPEID_PLAYER)
                ++enemiesBusy;
        }
        bool clear = active20 == 0, empty = living20 == 0, winning = ours30 >= theirs30 + WIN_MARGIN;
        bool stalemate = now - std::max(lastTry[i], battleStart) >= STALEMATE_SEC;
        why = Acore::StringFormat("ours {} / theirs {} within 30 yd, enemies within 20 yd {} ({} not disabled)", ours30, theirs30, living20, active20);
        std::vector<Near> cand;
        uint32 oursHere = 0;
        for (Near const& n : nearOne)
            if (Ti(n.p->GetTeamId()) == i && n.d <= CLAIM_RANGE)
                ++oursHere;
        for (Near const& n : nearOne)
        {
            Player* p = n.p;
            float range = (stalemate && clear) ? FALLBACK_RANGE : CLAIM_RANGE;
            if (Ti(p->GetTeamId()) != i || n.d > range || !Amdwow::Bots::IsBot(p) || InPlayerParty(p) || p->GetGUID() == lastFailed[i]
                || Disabled(p) || p->GetHealthPct() < CLAIM_MIN_HP || MeleeHit(p) || Targeted(p, nearOne) || (IsHealer(p) && oursHere > 1))
                continue;
            cand.push_back(n);
        }
        std::sort(cand.begin(), cand.end(), [](Near const& a, Near const& b) { return a.d < b.d; });
        for (Near const& n : cand)
        {
            Player* p = n.p;
            bool obj = Objective(p);
            if (n.d <= CLAIM_RANGE && empty) { who = p; return 'a'; }                     // nobody there at all: anyone goes
            if (n.d <= CLAIM_RANGE && clear && obj) { who = p; return 'a'; }
            if (n.d <= CLAIM_RANGE && winning && obj) { who = p; return 'b'; }
            if (n.d <= CLAIM_RANGE && obj && p->HasStealthAura() && (p->getClass() == CLASS_ROGUE || p->getClass() == CLASS_DRUID)
                && theirs30 > 0 && enemiesBusy == theirs30) { who = p; return 'c'; }
        }
        if (stalemate && clear && !cand.empty()) { who = cand.front().p; return 'f'; }
        return 0;
    }

    // anyone casting Opening on the flag draws the nearest enemy bots onto him (they interrupt, stun or simply hit him)
    void Defend(std::vector<Near> const& nearOne)
    {
        for (Near const& cap : nearOne)
        {
            Spell* sp = cap.p->GetCurrentSpell(CURRENT_GENERIC_SPELL);
            if (!sp || sp->GetSpellInfo()->Id != SPELL_OPENING)
                continue;
            std::vector<Near> def;
            for (Near const& n : nearOne)
                if (n.p->GetTeamId() != cap.p->GetTeamId() && Amdwow::Bots::IsBot(n.p) && !InPlayerParty(n.p) && !Disabled(n.p)
                    && n.p->GetDistance(cap.p) <= DEFEND_RANGE && n.p->IsValidAttackTarget(cap.p)
                    && n.p->GetGUID().GetRawValue() != claimerRaw[0] && n.p->GetGUID().GetRawValue() != claimerRaw[1])
                    def.push_back({ n.p, n.p->GetDistance(cap.p) });
            std::sort(def.begin(), def.end(), [](Near const& a, Near const& b) { return a.d < b.d; });
            for (size_t k = 0; k < def.size() && k < DEFENDERS; ++k)
            {
                Player* d = def[k].p;
                if (d->GetVictim() == cap.p)
                    continue;
                if (PlayerbotAI* ai = GET_PLAYERBOT_AI(d))
                    ai->GetAiObjectContext()->GetValue<Unit*>("current target")->Set(cap.p);
                d->SetSelection(cap.p->GetGUID());
                d->Attack(cap.p, !PlayerbotAI::IsRanged(d));
                if (defendSent.insert({ d->GetGUID().GetRawValue(), cap.p->GetGUID().GetRawValue() }).second)
                {
                    ++cbDefends;
                    LOG_INFO("module", "AMDWoW citybattle: {} bot {} goes for {} who is opening the flag ({:.0f} yd)", TName(Ti(d->GetTeamId())),
                        d->GetName(), cap.p->GetName(), def[k].d);
                }
            }
        }
    }

    void BotClaims(time_t now)
    {
        Map* map = GetMap();
        GameObject* go = (map && flagGuid) ? map->GetGameObject(flagGuid) : nullptr;
        if (!go)
            return;
        std::vector<Near> nearOne = NearFlag(go);
        Defend(nearOne);
        bool anyCast = false;
        for (Near const& n : nearOne)
            if (Spell* sp = n.p->GetCurrentSpell(CURRENT_GENERIC_SPELL); sp && sp->GetSpellInfo()->Id == SPELL_OPENING)
                anyCast = true;
        if (!anyCast)
            defendSent.clear();
        for (uint8 i = 0; i < 2; ++i)
            if (claimers[i].guid)
                KeepClaimer(i, go, nearOne, now);
        if (now < nextDecide)
            return;
        nextDecide = now + DECIDE_SEC;
        for (uint8 i = 0; i < 2; ++i)
        {
            if (claimers[i].guid || now < nextTry[i] || (owner != TEAM_NEUTRAL && Ti(owner) == i) || (contester != TEAM_NEUTRAL && Ti(contester) == i))
                continue;
            Player* who = nullptr;
            std::string why;
            char w = Decide(i, nearOne, now, who, why);
            if (!w)
                continue;
            ++cbTries[w == 'a' ? 0 : w == 'b' ? 1 : w == 'c' ? 2 : 3];
            lastTry[i] = now;
            BotClaimer c;
            c.guid = who->GetGUID();
            c.start = now;
            c.giveUp = now + WALK_GIVEUP_SEC;
            c.window = w;
            c.lastHp = who->GetHealth();
            SetClaimer(i, c);
            LOG_INFO("module", "AMDWoW citybattle: {} decides to claim: {} goes (window {}: {}; {}; {:.0f} yd, {:.0f}% HP, {})", TName(i), who->GetName(), w,
                w == 'a' ? "flag area clear" : w == 'b' ? "winning the fight there" : w == 'c' ? "stealth sneak" : "stalemate fallback", why,
                who->GetDistance(go), who->GetHealthPct(), Objective(who) ? "objective-minded" : "fighter");
        }
    }

    std::string ClaimStats()
    {
        return Acore::StringFormat("bot claims this battle: decided {} (clear {}, winning {}, sneak {}, fallback {}), casts {} ({} failed to start), "
            "interrupted {}, back to fighting on the way {}, could not reach {}, CLAIMED {}{}; defenders sent at a capper {}",
            cbTries[0] + cbTries[1] + cbTries[2] + cbTries[3], cbTries[0], cbTries[1], cbTries[2], cbTries[3], cbCasts, cbCastFails, cbInterrupts,
            cbAborts, cbGiveUps, cbClaims, cbClaims ? Acore::StringFormat(" (avg {} s from decision to claim)", cbClaimSecs / cbClaims) : std::string(),
            cbDefends);
    }

    void ResetClaims()
    {
        for (uint8 i = 0; i < 2; ++i)
        {
            SetClaimer(i, BotClaimer());
            lastFailed[i].Clear();
            retryLeft[i] = true;
            nextTry[i] = lastTry[i] = 0;
        }
        nextDecide = 0;
        defendSent.clear();
        for (uint32& t : cbTries) t = 0;
        cbCasts = cbCastFails = cbInterrupts = cbAborts = cbClaims = cbGiveUps = cbDefends = 0;
        cbClaimSecs = 0;
    }

    constexpr float LAND_H[3] = { -6131.4873f, -3901.5344f, -59.911713f };
    constexpr float LAND_A[3] = { -6269.05f, -3904.27f, -61.94f };
    uint32 botsPerTeam = 40, botsAtOnce = 5, botsEverySec = 20;
    constexpr float BOT_STRAY_RANGE = 220.0f;     // a bot this close still belongs to the battle: the graveyard lies 131 yd from the flag
    time_t nextBotArrival[2] = { 0, 0 }, nextBotWalk = 0;

    void BotArrivals(time_t now, uint32 want)
    {
        bool const comes[2] = { now >= nextBotArrival[0], now >= nextBotArrival[1] };
        if (!comes[0] && !comes[1])
            return;
        uint32 have[2] = { 0, 0 };
        {
            std::shared_lock lock(*HashMapHolder<Player>::GetLock());
            for (auto const& [guid, p] : ObjectAccessor::GetPlayers())
                if (p && p->IsInWorld() && p->GetMapId() == MAP && Amdwow::Bots::IsBot(p) && p->GetExactDist2d(fx, fy) <= BOT_STRAY_RANGE)
                    ++have[p->GetTeamId() == TEAM_HORDE ? 1 : 0];
        }
        for (uint8 t = 0; t < 2; ++t)
            if (comes[t])
            {
                nextBotArrival[t] = now + urand(1, std::max<uint32>(1, 2 * botsEverySec / botsAtOnce - 1));
                if (have[t] >= want)
                    continue;
                float const* l = t ? LAND_H : LAND_A;
                Amdwow::Bots::SendBots(MAP, l[0], l[1], l[2], 2.0f, t ? TEAM_HORDE : TEAM_ALLIANCE, 1, 80, true);
            }
    }


    constexpr uint32 SPELL_HEARTHSTONE = 8690;
    struct Leaver { ObjectGuid guid; time_t at; uint8 stage; };   // stage 0 linger, 1 walking to the landing, 2 hearthing
    std::vector<Leaver> leavers;

    void ScheduleLeavers()
    {
        leavers.clear();
        time_t now = GameTime::GetGameTime().count();
        std::shared_lock lock(*HashMapHolder<Player>::GetLock());
        for (auto const& [guid, p] : ObjectAccessor::GetPlayers())
            if (p && p->IsInWorld() && p->GetMapId() == MAP && Amdwow::Bots::IsBot(p) && !p->GetGroup() && p->GetExactDist2d(fx, fy) <= 250.0f)
                leavers.push_back({ p->GetGUID(), now + time_t(urand(30, 240)), 0 });
    }

    void ProcessLeavers(time_t now)
    {
        for (auto it = leavers.begin(); it != leavers.end();)
        {
            if (now < it->at)
            {
                ++it;
                continue;
            }
            Player* p = ObjectAccessor::FindPlayer(it->guid);
            if (!p || !p->IsInWorld() || p->GetMapId() != MAP || p->IsBeingTeleported() || p->GetGroup() || p->GetExactDist2d(fx, fy) > 250.0f
                || (Running() && it->stage == 0))   // gone already, or a new battle started: leave it be
            {
                it = leavers.erase(it);
                continue;
            }
            if (!p->IsAlive() || it->stage == 2)
            {
                Amdwow::Bots::SendHome(MAP, p->GetPositionX(), p->GetPositionY(), p->GetPositionZ(), 0.5f);   // this bot only
                it = leavers.erase(it);
                continue;
            }
            if (it->stage == 0 && urand(0, 1))
            {
                float const* l = p->GetTeamId() == TEAM_HORDE ? LAND_H : LAND_A;
                p->GetMotionMaster()->MovePoint(0, l[0] + frand(-3.f, 3.f), l[1] + frand(-3.f, 3.f), l[2]);
                it->stage = 1;
                it->at = now + time_t(urand(20, 40));
                ++it;
                continue;
            }
            p->StopMoving();
            p->CastSpell(p, SPELL_HEARTHSTONE, TRIGGERED_IGNORE_SPELL_AND_CATEGORY_CD);
            it->stage = 2;
            it->at = now + 25;
            ++it;
        }
    }

    constexpr uint32 CB_GUARDS = 2;
    constexpr float CB_GUARD_RANGE = 15.0f, CB_LANDING_RANGE = 25.0f, CB_FAR = 60.0f, CB_CAMP = 93.0f;
    time_t lastPush[2] = { 0, 0 }, nextPushGap[2] = { 75, 75 };

    void WalkToFlag(Player* p)
    {
        float a = frand(0.f, 2 * float(M_PI)), r = frand(3.f, 10.f);
        p->GetMotionMaster()->MovePoint(0, fx + r * std::cos(a), fy + r * std::sin(a), fz);
    }

    void BotWalk(time_t now)
    {
        if (now < nextBotWalk)
            return;
        nextBotWalk = now + 5;
        std::vector<Player*> walkers;
        std::vector<Player*> idle[2];
        uint32 guards[2] = { 0, 0 };
        bool tactics = Amdwow::BotPlay::CbTactics();
        {
            std::shared_lock lock(*HashMapHolder<Player>::GetLock());
            for (auto const& [guid, p] : ObjectAccessor::GetPlayers())
            {
                if (!p || !p->IsInWorld() || p->GetMapId() != MAP || !p->IsAlive() || p->GetGroup() || !Amdwow::Bots::IsBot(p)
                    || p->GetGUID() == claimers[0].guid || p->GetGUID() == claimers[1].guid)   // the claimers are busy
                    continue;
                float d = p->GetExactDist2d(fx, fy);
                uint8 t = p->GetTeamId() == TEAM_HORDE ? 1 : 0;
                if (d <= CB_GUARD_RANGE)
                    ++guards[t];
                if (p->IsInCombat() || p->isMoving() || d > BOT_STRAY_RANGE)
                    continue;
                if (tactics)
                    idle[t].push_back(p);
                else if (d > CLAIM_RANGE * 0.5f)
                    walkers.push_back(p);
            }
        }
        for (Player* p : walkers)
            WalkToFlag(p);
        if (!tactics)
            return;
        for (uint8 t = 0; t < 2; ++t)
        {
            TeamId team = t ? TEAM_HORDE : TEAM_ALLIANCE;
            float const* land = t ? LAND_H : LAND_A;
            float const* enemy = t ? LAND_A : LAND_H;
            float const k = std::max(1.f, CB_CAMP / std::hypot(land[0] - fx, land[1] - fy));
            float const own[2] = { fx + (land[0] - fx) * k, fy + (land[1] - fy) * k };
            bool defending = owner == team || contester == team;
            if (defending)
            {
                for (Player* p : idle[t])
                {
                    float d = p->GetExactDist2d(fx, fy);
                    if (d > CB_FAR || (d > CB_GUARD_RANGE && guards[t] < CB_GUARDS))   // far out, e.g. at the graveyard: back to the flag at once
                    {
                        WalkToFlag(p);
                        ++guards[t];
                    }
                    else if (d <= CB_GUARD_RANGE && guards[t] > CB_GUARDS)
                    {
                        float k = frand(0.25f, 0.5f);   // intercept between the flag and the enemy landing
                        p->GetMotionMaster()->MovePoint(0, fx + (enemy[0] - fx) * k + frand(-8.f, 8.f), fy + (enemy[1] - fy) * k + frand(-8.f, 8.f), fz);
                        --guards[t];
                    }
                    else if (d > CB_GUARD_RANGE && urand(0, 99) < 20)
                    {
                        float k = frand(0.2f, 0.5f);   // not up to the enemy landing: that ends as spawn camping
                        p->GetMotionMaster()->MovePoint(0, fx + (enemy[0] - fx) * k + frand(-10.f, 10.f), fy + (enemy[1] - fy) * k + frand(-10.f, 10.f), fz);
                    }
                }
                continue;
            }
            // attacking
            std::vector<Player*> gathered;
            for (Player* p : idle[t])
            {
                float dl = p->GetExactDist2d(own[0], own[1]), df = p->GetExactDist2d(fx, fy);
                if (dl <= CB_LANDING_RANGE)
                    gathered.push_back(p);
                else if (df > CB_GUARD_RANGE)   // off the flag, not where they gather: regroup there (fresh from the graveyard, stuck)
                {
                    if (now - lastPush[t] < 20)   // a push is on: join it
                        WalkToFlag(p);
                    else
                    {
                        float const x = own[0] + frand(-4.f, 4.f), y = own[1] + frand(-4.f, 4.f);
                        float z = land[2];
                        p->UpdateAllowedPositionZ(x, y, z);
                        p->GetMotionMaster()->MovePoint(0, x, y, z);
                    }
                }
            }
            if (gathered.empty() || now - lastPush[t] < 20)
                continue;
            if (gathered.size() >= 3 || now - lastPush[t] >= nextPushGap[t])
            {
                for (Player* p : gathered)
                    WalkToFlag(p);
                lastPush[t] = now;
                nextPushGap[t] = urand(60, 90);
            }
        }
    }

    void LoadBotSettings()
    {
        if (QueryResult r = WorldDatabase.Query("SELECT name, value FROM amdwow_setting WHERE name IN ('botcb_team', 'botcb_arrive', 'botcb_arrive_sec')"))
            do
            {
                std::string const n = r->Fetch()[0].Get<std::string>();
                uint32 const v = uint32(std::max(1, r->Fetch()[1].Get<int32>()));
                (n == "botcb_team" ? botsPerTeam : n == "botcb_arrive" ? botsAtOnce : botsEverySec) = std::min<uint32>(v, 100);
            } while (r->NextRow());
    }

    void Start()
    {
        LoadBotSettings();
        owner = contester = TEAM_NEUTRAL;
        contestEnd = holdSince = 0;
        battleStart = GameTime::GetGameTime().count();
        { std::lock_guard<std::mutex> l(clickLock); clicks.clear(); }
        sWorldState->setWorldState(WS_RUNNING, 1);
        SpawnFlag();
        Broadcast(CHAT_MSG_BG_SYSTEM_NEUTRAL, "CityBattle has already begun.");
        Amdwow::BotLife::OnCityBattle(Amdwow::BotLife::CB_START, TEAM_NEUTRAL);   // bot chat reactions
        ResetClaims();
        nextDecide = battleStart + 120;   // give players a head start
        nextBotWalk = 0;
        lastPush[0] = lastPush[1] = battleStart;   // CB tactics: first push 60-90 s after the start
        Amdwow::Bots::SetSpotEnabled("city_battle", true);
        Amdwow::Bots::SetSpotEnabled("wpvp_city_battle", false);   // its walks (StrayPass) would pull the battle's bots away
    }

    void End(TeamId winner)
    {
        for (uint8 i = 0; i < 2; ++i)
            if (claimers[i].guid)
                EndClaim(i, "battle over", false);
        LOG_INFO("module", "AMDWoW citybattle: ended, winner {}; {}", winner == TEAM_NEUTRAL ? "none" : Name(winner), ClaimStats());
        RemoveFlag();
        Amdwow::Bots::SetSpotEnabled("city_battle", false);
        Amdwow::Bots::SetSpotEnabled("wpvp_city_battle", true);
        ScheduleLeavers();
        time_t now = GameTime::GetGameTime().count();
        sWorldState->setWorldState(WS_RUNNING, 0);
        sWorldState->setWorldState(WS_NEXT_START, uint64(now + INTERVAL_SEC));
        lastAnnounced = 0;
        { std::lock_guard<std::mutex> l(clickLock); clicks.clear(); }
        if (winner != TEAM_NEUTRAL)
        {
            TeamId loser = winner == TEAM_ALLIANCE ? TEAM_HORDE : TEAM_ALLIANCE;
            sWorldState->setWorldState(WS_WINNER, winner == TEAM_ALLIANCE ? 1 : 2);
            lootWinner = winner;
            Broadcast(Colour(winner), Acore::StringFormat("{} player to win the CityBattle.", Name(winner)));
            Broadcast(Colour(winner), AwardLine(winner));    // iZcW 7:37 (2011, blue) and W42 0:51 (2012, red): all three end lines in the WINNER colour
            Broadcast(Colour(winner), PunishLine(loser));
            for (auto const& [id, session] : sWorldSessionMgr->GetAllSessions())
            {
                Player* p = session ? session->GetPlayer() : nullptr;
                if (!p || !p->IsInWorld())
                    continue;
                bool won = p->GetTeamId() == winner;
                p->ModifyMoney(won ? MONEY : LOSER_MONEY);
                p->ModifyArenaPoints(won ? 50 : -10);
                p->ModifyHonorPoints(won ? 100 : -100);
            }
        }
        else
        {
            sWorldState->setWorldState(WS_WINNER, 0);
            lootWinner = TEAM_NEUTRAL;
        }
        Broadcast(CHAT_MSG_BG_SYSTEM_NEUTRAL, "CityBattle has come to an end,the next is after 60 minutes.");
        Amdwow::BotLife::OnCityBattle(Amdwow::BotLife::CB_END, winner);
    }

    void HandleClick(Click const& c)
    {
        if (c.team == owner || c.team == contester)
            return;
        owner = TEAM_NEUTRAL;
        contester = c.team;
        contestEnd = GameTime::GetGameTime().count() + CAPTURE_SEC;
        SpawnFlag();
        Broadcast(Colour(c.team), Acore::StringFormat("{} claims the flag! If left unchallenged, the {} will control it in 1 minute!", c.name, Name(c.team)));
        Amdwow::BotLife::OnCityBattle(Amdwow::BotLife::CB_CLAIM, c.team);
    }

    void Update()
    {
        time_t now = GameTime::GetGameTime().count();
        ProcessLeavers(now);
        if (!Running())
        {
            time_t next = time_t(sWorldState->getWorldState(WS_NEXT_START));
            if (!next)
            {
                sWorldState->setWorldState(WS_NEXT_START, uint64(now + FIRST_DELAY_SEC));
                return;
            }
            if (now >= next)
            {
                Start();
                return;
            }
            uint32 minutes = uint32((next - now + 59) / 60);
            if (minutes <= COUNTDOWN_MIN && minutes != lastAnnounced)
            {
                lastAnnounced = minutes;
                Broadcast(CHAT_MSG_BG_SYSTEM_NEUTRAL, Acore::StringFormat("{} minutes until the battle for CityBattle begins!", minutes));
                if (minutes == COUNTDOWN_MIN)
                    LoadBotSettings();
                if (minutes == 5)
                    Amdwow::BotLife::OnCityBattle(Amdwow::BotLife::CB_SOON, TEAM_NEUTRAL);
            }
            if (minutes <= COUNTDOWN_MIN)
                BotArrivals(now, botsPerTeam * (COUNTDOWN_MIN + 1 - minutes) / (2 * COUNTDOWN_MIN));
            return;
        }

        BotArrivals(now, botsPerTeam);
        BotWalk(now);
        BotClaims(now);
        std::vector<Click> pending;
        { std::lock_guard<std::mutex> l(clickLock); pending.swap(clicks); }
        for (Click const& c : pending)
            HandleClick(c);

        if (contester != TEAM_NEUTRAL && now >= contestEnd)
        {
            owner = contester;
            contester = TEAM_NEUTRAL;
            holdSince = now;
            SpawnFlag();
            Broadcast(Colour(owner), Acore::StringFormat("The {} has taken the flag! After the victory 10 minutes.", Name(owner)));
            Amdwow::BotLife::OnCityBattle(Amdwow::BotLife::CB_TAKEN, owner);
        }
        if (owner != TEAM_NEUTRAL && now - holdSince >= HOLD_SEC)
        {
            End(owner);
            return;
        }
        if (now - battleStart >= CAP_SEC)
        {
            End(owner);
            return;
        }
        // flag lost (e.g. a GM deleted it): put it back
        if (Map* map = GetMap())
            if (!flagGuid || !map->GetGameObject(flagGuid))
                SpawnFlag();
    }
}

// Called from mod-playerbots AttackersValue: at the Raceway while the battle runs every enemy player is in the fight
bool AmdwowInCityBattle(Player const* player)
{
    return player->GetMapId() == CityBattle::MAP && player->GetAreaId() == CityBattle::AREA_MIRAGE_RACEWAY && CityBattle::Running();
}

float Amdwow::CityBattle::LootFactor()
{
    return ::CityBattle::LOOT_MULT;
}

float Amdwow::CityBattle::LootFactor(Player const* player)
{
    return ::CityBattle::lootWinner != TEAM_NEUTRAL && player->GetTeamId() == ::CityBattle::lootWinner ? ::CityBattle::LOOT_MULT : 1.f;
}

bool Amdwow::CityBattle::Flag(float& x, float& y, float& z)
{
    x = ::CityBattle::fx; y = ::CityBattle::fy; z = ::CityBattle::fz;
    return ::CityBattle::Running();
}

void Amdwow::CityBattle::Landing(TeamId team, float& x, float& y, float* z)
{
    float const* l = team == TEAM_HORDE ? ::CityBattle::LAND_H : ::CityBattle::LAND_A;
    x = l[0]; y = l[1];
    if (z)
        *z = l[2];
}

bool Amdwow::CityBattle::IsClaimer(Player const* player)
{
    if (!player)
        return false;
    uint64 g = player->GetGUID().GetRawValue();
    return g == ::CityBattle::claimerRaw[0].load() || g == ::CityBattle::claimerRaw[1].load();
}

// Clicking a banner casts "Opening" (21651, the Alterac Valley banner spell, lock 1479). Outside a battleground the core would open a loot
// window, so the effect is replaced for the City Battle banners.
class spell_amdwow_citybattle_open : public SpellScript
{
    PrepareSpellScript(spell_amdwow_citybattle_open);

    SpellCastResult CheckCast()
    {
        GameObject* go = GetExplTargetGObj();
        if (!go || !CityBattle::IsFlag(go->GetEntry()))
            return SPELL_CAST_OK;
        Player* p = GetCaster()->ToPlayer();
        if (!p || !CityBattle::Running())
            return SPELL_FAILED_BAD_TARGETS;
        TeamId t = p->GetTeamId();
        if (t == CityBattle::owner || t == CityBattle::contester)
            return SPELL_FAILED_BAD_TARGETS;
        return SPELL_CAST_OK;
    }

    void HandleOpen(SpellEffIndex effIndex)
    {
        GameObject* go = GetHitGObj();
        if (!go || !CityBattle::IsFlag(go->GetEntry()))
            return;
        PreventHitDefaultEffect(effIndex);
        if (Player* p = GetCaster()->ToPlayer())
            if (CityBattle::Running())
                { std::lock_guard<std::mutex> l(CityBattle::clickLock); CityBattle::clicks.push_back({ p->GetGUID(), p->GetName(), p->GetTeamId() }); }
    }

    void Register() override
    {
        OnCheckCast += SpellCheckCastFn(spell_amdwow_citybattle_open::CheckCast);
        OnEffectHitTarget += SpellEffectFn(spell_amdwow_citybattle_open::HandleOpen, EFFECT_0, SPELL_EFFECT_OPEN_LOCK);
    }
};

class amdwow_citybattle_world : public WorldScript
{
public:
    amdwow_citybattle_world() : WorldScript("amdwow_citybattle_world") { }
    uint32 timer = 0;

    void OnStartup() override
    {
        CityBattle::LoadFlagSpot();
        uint32 w = uint32(sWorldState->getWorldState(CityBattle::WS_WINNER));
        CityBattle::lootWinner = w == 1 ? TEAM_ALLIANCE : w == 2 ? TEAM_HORDE : TEAM_NEUTRAL;
        if (CityBattle::Running())   // server stopped mid-battle: start over with the countdown
        {
            sWorldState->setWorldState(CityBattle::WS_RUNNING, 0);
            sWorldState->setWorldState(CityBattle::WS_NEXT_START, uint64(GameTime::GetGameTime().count() + CityBattle::FIRST_DELAY_SEC));
            Amdwow::Bots::SetSpotEnabled("city_battle", false);   // the bots' settings may have been read before this
            Amdwow::Bots::SetSpotEnabled("wpvp_city_battle", true);
        }
        else
        {
            time_t next = time_t(sWorldState->getWorldState(CityBattle::WS_NEXT_START));
            time_t now = GameTime::GetGameTime().count();
            if (next < now + 60)   // missed while the server was down
                sWorldState->setWorldState(CityBattle::WS_NEXT_START, uint64(now + CityBattle::FIRST_DELAY_SEC));
        }
    }

    void OnUpdate(uint32 diff) override
    {
        timer += diff;
        if (timer < 1000)
            return;
        timer = 0;
        CityBattle::Update();
    }
};

class amdwow_citybattle_player : public PlayerScript
{
public:
    amdwow_citybattle_player() : PlayerScript("amdwow_citybattle_player", { PLAYERHOOK_ON_PVP_KILL, PLAYERHOOK_ON_UPDATE_AREA }) { }

    void OnPlayerPVPKill(Player* killer, Player* killed) override
    {
        if (!killer || !killed || killer == killed || killer->GetTeamId() == killed->GetTeamId())
            return;
        if ((killed->duel && killed->duel->Opponent == killer) || killed->GetMapId() == 37)
            return;
        bool kBot = Amdwow::Bots::IsBot(killer), vBot = Amdwow::Bots::IsBot(killed);
        uint32 kg = killer->GetGUID().GetCounter(), vg = killed->GetGUID().GetCounter();
        auto pkOn = [](uint32 g, bool bot)
        {
            if (bot)
                return (g * 2654435761u >> 16) % 100 < CityBattle::BOT_WP_PK_PCT;
            QueryResult r = CharacterDatabase.Query("SELECT 1 FROM amdwow_wp_pk WHERE enabled = 1 AND guid = {}", g);
            return bool(r);
        };
        if (!pkOn(kg, kBot) || !pkOn(vg, vBot))
            return;
        // WP: a player's is amdwow_wp_point; a bot's is its own progress row (the hourly draw it also spends on WP gear).
        uint32 n = CityBattle::WP_PER_KILL;
        if (vBot)
        {
            if (AmdwowBotWpChange(vg, -int32(n)) < 0)
                return;   // nothing to take
        }
        else
        {
            uint32 have = 0;
            if (QueryResult r = CharacterDatabase.Query("SELECT points FROM amdwow_wp_point WHERE guid = {}", vg))
                have = r->Fetch()[0].Get<uint32>();
            if (have < n)
                return;   // "Why I always miss points while been killed" (task Center FAQ): nothing to take
            CharacterDatabase.DirectExecute("UPDATE amdwow_wp_point SET points = points - {} WHERE guid = {} AND points >= {}", n, vg, n);   // never below 0
        }
        if (kBot)
            AmdwowBotWpChange(kg, int32(n));
        else
            CharacterDatabase.DirectExecute("INSERT INTO amdwow_wp_point (guid, points) VALUES ({}, {}) ON DUPLICATE KEY UPDATE points = points + {}", kg, n, n);
        LOG_INFO("module", "AMDWoW WP PK: {}{} took {} WP from {}{}", killer->GetName(), kBot ? " (bot)" : "", n, killed->GetName(), vBot ? " (bot)" : "");
        if (!kBot)   // the lines go to real players only; a bot's points just change
            ChatHandler(killer->GetSession()).PSendSysMessage("|cffff2020[Integral Add]|r|cffffff00You obtain |r|cffff2020{}|r|cffffff00 integrals from the enemy person body|r", n);
        if (!vBot)
            ChatHandler(killed->GetSession()).PSendSysMessage("|cff3399ff[Integral Reduce]|r|cffffff00The enemy obtains |r|cff3399ff{}|r|cffffff00 integrals from you body|r", n);
    }

    // Mirage Raceway is contested ground: during a battle everyone there is PvP flagged so the factions can fight.
    void OnPlayerUpdateArea(Player* player, uint32 /*oldArea*/, uint32 newArea) override
    {
        if (newArea == CityBattle::AREA_MIRAGE_RACEWAY && CityBattle::Running() && !player->IsGameMaster())
            player->UpdatePvP(true, true);
    }
};

// .cb                    status
// .cb         start      (GM) countdown of 1 minute, then the battle starts
// .cb         end        (GM) ends it now; the current holder wins (nobody holding = no winner)
// .cb         flaghere   (GM) the flag stands where you stand from now on (saved)
class amdwow_citybattle_commandscript : public CommandScript
{
public:
    amdwow_citybattle_commandscript() : CommandScript("amdwow_citybattle_commandscript") { }

    ChatCommandTable GetCommands() const override
    {
        static ChatCommandTable cb = {
            { "start",    HandleStart,    SEC_GAMEMASTER, Console::Yes },
            { "end",      HandleEnd,      SEC_GAMEMASTER, Console::Yes },
            { "flaghere", HandleFlagHere, SEC_GAMEMASTER, Console::No },
            { "",         HandleStatus,   SEC_PLAYER,     Console::Yes },
        };
        static ChatCommandTable root = { { "cb", cb } };
        return root;
    }

    static bool HandleStatus(ChatHandler* handler)
    {
        using namespace CityBattle;
        time_t now = GameTime::GetGameTime().count();
        if (Running())
            handler->PSendSysMessage("CityBattle is on ({} min). Flag: {}{}.", (now - battleStart) / 60,
                owner != TEAM_NEUTRAL ? Acore::StringFormat("{} for {} s", Name(owner), now - holdSince) : std::string("nobody"),
                contester != TEAM_NEUTRAL ? Acore::StringFormat(", claimed by the {} ({} s left)", Name(contester), contestEnd - now) : std::string());
        if (Running())
        {
            std::string now2;
            for (uint8 i = 0; i < 2; ++i)
                if (claimers[i].guid)
                    now2 += Acore::StringFormat("; {} claiming now: {} ({}, window {})", TName(i), claimers[i].guid.ToString(),
                        claimers[i].casting ? "casting" : "walking", claimers[i].window);
            handler->PSendSysMessage("{}{}", ClaimStats(), now2);
        }
        else
            handler->PSendSysMessage("Next CityBattle in {} minutes.", (int64(sWorldState->getWorldState(WS_NEXT_START)) - now + 59) / 60);
        return true;
    }

    static bool HandleStart(ChatHandler* handler)
    {
        if (CityBattle::Running())
        {
            handler->SendSysMessage("CityBattle is already on.");
            return true;
        }
        CityBattle::lastAnnounced = 0;
        sWorldState->setWorldState(CityBattle::WS_NEXT_START, uint64(GameTime::GetGameTime().count() + 60));
        handler->SendSysMessage("CityBattle starts in 1 minute.");
        return true;
    }

    static bool HandleEnd(ChatHandler* handler)
    {
        if (!CityBattle::Running())
        {
            handler->SendSysMessage("No CityBattle is on.");
            return true;
        }
        CityBattle::End(CityBattle::owner);
        return true;
    }

    static bool HandleFlagHere(ChatHandler* handler)
    {
        Player* p = handler->GetSession()->GetPlayer();
        if (p->GetMapId() != CityBattle::MAP)
        {
            handler->SendSysMessage("Stand at Mirage Raceway (Kalimdor) first.");
            return true;
        }
        CityBattle::fx = p->GetPositionX(); CityBattle::fy = p->GetPositionY(); CityBattle::fz = p->GetPositionZ(); CityBattle::fo = p->GetOrientation();
        WorldDatabase.DirectExecute("UPDATE amdwow_bot_spot SET x = {}, y = {}, z = {} WHERE name = 'city_battle'", CityBattle::fx, CityBattle::fy, CityBattle::fz);   // bots use it after a restart
        WorldDatabase.DirectExecute("REPLACE INTO amdwow_citybattle_flag (id, x, y, z, o) VALUES (1, {}, {}, {}, {})", CityBattle::fx, CityBattle::fy, CityBattle::fz, CityBattle::fo);
        if (CityBattle::Running())
            CityBattle::SpawnFlag();
        handler->PSendSysMessage("CityBattle flag spot saved: {:.2f} {:.2f} {:.2f}", CityBattle::fx, CityBattle::fy, CityBattle::fz);
        return true;
    }
};

void AddAmdwowCityBattleScripts()
{
    RegisterSpellScript(spell_amdwow_citybattle_open);
    new amdwow_citybattle_world();
    new amdwow_citybattle_player();
    new amdwow_citybattle_commandscript();
}
