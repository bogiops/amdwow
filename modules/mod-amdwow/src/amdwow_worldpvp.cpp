#include "amdwow_bots.h"
#include "amdwow_botlife.h"
#include "Chat.h"
#include "ChatCommand.h"
#include "CommandScript.h"
#include "DatabaseEnv.h"
#include "GameTime.h"
#include "Log.h"
#include "Map.h"
#include "ObjectAccessor.h"
#include "Player.h"
#include "Opcodes.h"
#include "Random.h"
#include "ScriptMgr.h"
#include "StringFormat.h"
#include "WorldPacket.h"
#include "WorldSession.h"
#include "Playerbots.h"
#include "PlayerbotAI.h"
#include "RandomPlayerbotMgr.h"
#include <atomic>
#include <cmath>
#include <iterator>
#include <unordered_map>
#include <unordered_set>
#include <shared_mutex>
#include <string>
#include <vector>

bool AmdwowDuelLabBusy(Player* p);

using namespace Acore::ChatCommands;

namespace
{
    struct Point { uint32 map = 0; float x = 0, y = 0, z = 0; bool ok = false; };
    struct PvpSpot { std::string name; Point at; float radius = 15; };

    std::vector<PvpSpot> pvpSpots;
    Point hub[2];      // 0 Alliance (Stormwind Valley of Heroes), 1 Horde (Durotar, Orgrimmar gate): from amdwow_bot_spot
    Point stage[2];    // where raiders ON that hub's doorstep gather: index = the hub being raided

    bool raidOn = true;
    uint32 raidMin = 45, raidMax = 90;   // minutes between raids
    uint32 raidSize = 6;                 // bots per raid
    uint32 raidLen = 10;                 // minutes a raid lasts
    std::atomic<uint32> peacefulPct{ 35 };   // percent of random bots in a peaceful mood at any time
    float hubRadius = 120.f;                 // open-hub radius around each hub centre (0 = off)
    std::unordered_set<uint32> hubFlagged;   // players this file flagged at a hub (world thread)
    std::atomic<int> raidedHub{ -1 };        // hub index under a running raid (-1 none): read from map threads

    enum class Phase { Idle, Active, Ending };
    Phase phase = Phase::Idle;
    TeamId raidTeam = TEAM_ALLIANCE;     // the raiding faction (raids the other faction's hub)
    uint32 nextRaidAt = 0, phaseStart = 0, sent = 0;
    TeamId lastTeam = TEAM_HORDE;

    constexpr float RAID_RANGE = 450.f;  // a raiding-faction random bot this close to the raided hub counts as a raider
    constexpr float END_RANGE = 1200.f;  // at the end, also collect raiders that died and released (graveyards lie farther out)

    bool IsRandomBot(Player* p) { return p && sRandomPlayerbotMgr.IsRandomBot(p); }

    Point Tele(char const* name, Point fallback)
    {
        if (QueryResult r = WorldDatabase.Query("SELECT map, position_x, position_y, position_z FROM game_tele WHERE name = '{}'", name))
        {
            Field* f = r->Fetch();
            return { f[0].Get<uint32>(), f[1].Get<float>(), f[2].Get<float>(), f[3].Get<float>(), true };
        }
        return fallback;
    }

    void Load()
    {
        pvpSpots.clear();
        hub[0] = hub[1] = Point();
        if (QueryResult r = WorldDatabase.Query("SELECT name, map, x, y, z, radius FROM amdwow_bot_spot WHERE enabled = 1 AND (name LIKE 'wpvp\\_%' OR name IN ('alliance_hub', 'horde_hub'))"))
            do
            {
                Field* f = r->Fetch();
                std::string name = f[0].Get<std::string>();
                Point p{ f[1].Get<uint32>(), f[2].Get<float>(), f[3].Get<float>(), f[4].Get<float>(), true };
                if (name == "alliance_hub") hub[0] = p;
                else if (name == "horde_hub") hub[1] = p;
                else pvpSpots.push_back({ name, p, f[5].Get<float>() });
            } while (r->NextRow());
        // staging: the stock teleport points of the hub's zone, about 400 yd out on the road in (out of sight of the hub)
        stage[0] = Tele("ElwynnForest", { 0, -9449.06f, 64.8392f, 56.3581f, true });   // raiders of Stormwind start near Goldshire
        stage[1] = Tele("Durotar", { 1, 1007.78f, -4446.22f, 11.2022f, true });         // raiders of the Durotar hub start on the road south
        if (QueryResult r = WorldDatabase.Query("SELECT name, value FROM amdwow_setting WHERE name LIKE 'wpvp\\_%'"))
            do
            {
                std::string n = r->Fetch()[0].Get<std::string>();
                uint32 v = std::max(0, r->Fetch()[1].Get<int32>());
                if (n == "wpvp_raid") raidOn = v != 0;
                else if (n == "wpvp_raid_min") raidMin = std::max<uint32>(5, v);
                else if (n == "wpvp_raid_max") raidMax = std::max<uint32>(5, v);
                else if (n == "wpvp_raid_size") raidSize = std::min<uint32>(std::max<uint32>(1, v), 20);
                else if (n == "wpvp_raid_len") raidLen = std::max<uint32>(1, v);
                else if (n == "wpvp_hub_radius") hubRadius = float(std::min<uint32>(v, 500));
                else if (n == "wpvp_peaceful") peacefulPct = std::min<uint32>(v, 100);
            } while (r->NextRow());
        if (raidMax < raidMin) raidMax = raidMin;
        LOG_INFO("module", "AMDWoW world PvP: {} PvP spots, hub raids {} every {}-{} min, {} bots for {} min", pvpSpots.size(),
            raidOn ? "on" : "off", raidMin, raidMax, raidSize, raidLen);
    }

    void ScheduleNext()
    {
        nextRaidAt = GameTime::GetGameTime().count() + urand(raidMin, raidMax) * MINUTE;
    }

    Point const& Target() { return hub[raidTeam == TEAM_ALLIANCE ? 1 : 0]; }   // the hub being raided
    Point const& Stage() { return stage[raidTeam == TEAM_ALLIANCE ? 1 : 0]; }

    bool StartRaid(TeamId team)
    {
        raidTeam = team;
        Point const& t = Target();
        Point const& s = Stage();
        sent = 0;
        Point const& at = t.ok ? t : s;
        if (at.ok)
            sent = Amdwow::Bots::SendBots(at.map, at.x, at.y, at.z, 8.f, team, 2, 80, true);   // the others one by one: MoreRaiders
        if (sent < 2)   // no hub/stage point, or not enough idle level-80 bots out of players' sight: try again in 5 minutes
        {
            nextRaidAt = GameTime::GetGameTime().count() + 5 * MINUTE;
            return false;
        }
        phase = Phase::Active;
        raidedHub = team == TEAM_ALLIANCE ? 1 : 0;
        phaseStart = GameTime::GetGameTime().count();
        lastTeam = team;
        LOG_INFO("module", "AMDWoW world PvP: {} raid on the {} hub, {} bots here, up to {} come", team == TEAM_ALLIANCE ? "Alliance" : "Horde",
            team == TEAM_ALLIANCE ? "Horde" : "Alliance", sent, raidSize);
        return true;
    }

    constexpr uint32 RAID_GATHER_S = MINUTE;   // our choice: 20 raiders need about 20 s
    void MoreRaiders(uint32 now)
    {
        if (sent >= raidSize || now - phaseStart > RAID_GATHER_S)
            return;
        Point const& at = Target().ok ? Target() : Stage();
        sent += Amdwow::Bots::SendBots(at.map, at.x, at.y, at.z, 8.f, raidTeam, 1, 80, true);
    }

    template <class F> void ForRaiders(float range, F&& f)
    {
        Point const& t = Target();
        std::vector<Player*> list;
        {
            std::shared_lock lock(*HashMapHolder<Player>::GetLock());
            for (auto const& [guid, p] : ObjectAccessor::GetPlayers())
                if (p && p->IsInWorld() && !p->IsBeingTeleported() && p->GetTeamId() == raidTeam && p->GetMapId() == t.map
                    && !p->GetGroup() && IsRandomBot(p) && !AmdwowDuelLabBusy(p) && p->GetExactDist2d(t.x, t.y) <= range)
                    list.push_back(p);
        }
        for (Player* p : list)
            f(p);
    }

    // Raiders not fighting walk on toward the hub (pathfinding); playerbots' own combat AI picks the fights on the way.
    void RaidPass()
    {
        Point const& t = Target();
        ForRaiders(RAID_RANGE, [&](Player* p)
        {
            if (!p->IsAlive() || p->IsInCombat())
                return;
            if (!p->IsPvP())
                p->UpdatePvP(true, true);
            if (p->GetExactDist2d(t.x, t.y) < 12.f || p->isMoving())
                return;
            float a = frand(0.f, 2 * float(M_PI)), d = frand(0.f, 10.f);
            p->GetMotionMaster()->MovePoint(0, t.x + d * std::cos(a), t.y + d * std::sin(a), t.z);
        });
    }

    // Ending: raiders go home, out of a real player's sight when possible (forced after 5 minutes).
    uint32 EndPass(bool force)
    {
        uint32 left = 0;
        ForRaiders(END_RANGE, [&](Player* p)
        {
            PlayerbotAI* ai = GET_PLAYERBOT_AI(p);
            if (!ai)
                return;
            if (!force && (p->IsInCombat() || ai->HasPlayerNearby(100.f)))
            {
                ++left;
                return;
            }
            Point const& h = hub[raidTeam == TEAM_HORDE ? 1 : 0];
            if (!h.ok)
                return;
            if (!p->IsAlive())
                p->ResurrectPlayer(1.0f);
            p->CombatStop(true);
            p->UpdatePvP(false, true);
            if (p->IsMounted())
                p->Dismount();
            p->GetMotionMaster()->Clear();
            ai->Reset(true);
            float a = frand(0.f, 2 * float(M_PI)), d = frand(0.f, 12.f);
            p->TeleportTo(h.map, h.x + d * std::cos(a), h.y + d * std::sin(a), h.z + 0.5f, frand(0.f, 2 * float(M_PI)));
        });
        return left;
    }

    // Random bots at a world-PvP spot keep their PvP flag (it would time out after leaving a hostile area; harmless where the
    // realm rules flag them anyway). Gurubashi's ring sets the FFA flag by itself (AreaTable "arena" flag).
    void FlagPass()
    {
        std::vector<Player*> list;
        {
            std::shared_lock lock(*HashMapHolder<Player>::GetLock());
            for (auto const& [guid, p] : ObjectAccessor::GetPlayers())
            {
                if (!p || !p->IsInWorld() || !p->IsAlive() || p->IsPvP() || p->GetGroup() || !IsRandomBot(p))
                    continue;
                for (PvpSpot const& s : pvpSpots)
                    if (p->GetMapId() == s.at.map && p->GetExactDist2d(s.at.x, s.at.y) <= std::max(60.f, s.radius * 3))
                    {
                        list.push_back(p);
                        break;
                    }
            }
        }
        for (Player* p : list)
            p->UpdatePvP(true, true);
    }

    // Every 2 s: everyone at a hub is PvP flagged; those who left get the normal 5-minute timer (UpdatePvP(true) without override).
    void HubPass()
    {
        std::vector<Player*> flag, release;
        {
            std::shared_lock lock(*HashMapHolder<Player>::GetLock());
            for (auto const& [guid, p] : ObjectAccessor::GetPlayers())
            {
                if (!p || !p->IsInWorld() || p->IsBeingTeleported())
                    continue;
                bool atHub = false;
                if (hubRadius > 0 && !p->IsGameMaster() && !p->InBattleground() && !p->InArena())
                    for (Point const& h : hub)
                        if (h.ok && p->GetMapId() == h.map && p->GetExactDist2d(h.x, h.y) <= hubRadius)
                            atHub = true;
                uint32 g = p->GetGUID().GetCounter();
                if (atHub)
                {
                    if (!p->IsPvP() || p->pvpInfo.EndTimer)
                        flag.push_back(p);
                }
                else if (hubFlagged.contains(g))
                    release.push_back(p);
            }
        }
        for (Player* p : flag)
        {
            p->UpdatePvP(true, true);
            hubFlagged.insert(p->GetGUID().GetCounter());
        }
        for (Player* p : release)
        {
            hubFlagged.erase(p->GetGUID().GetCounter());
            if (p->IsPvP() && !p->pvpInfo.IsHostile && !p->HasPlayerFlag(PLAYER_FLAGS_IN_PVP))
                p->UpdatePvP(true, false);   // keeps the flag, starts the 5-minute timer
        }
        if (hubFlagged.size() > 20000)
            hubFlagged.clear();
    }

    std::unordered_map<uint32, uint32> lastEmote;   // bot guid -> game time of its last emote

    bool Peaceful(Player const* p)
    {
        uint32 hour = uint32(GameTime::GetGameTime().count() / HOUR);
        uint32 h = (p->GetGUID().GetCounter() * 2654435761u) ^ (hour * 0x9E3779B9u);
        h ^= h >> 15; h *= 0x85EBCA6Bu; h ^= h >> 13;
        uint32 pct = peacefulPct.load();
        switch (Amdwow::BotLife::PersonalityOf(p))
        {
            case Amdwow::BotLife::PERS_PVP: pct /= 3; break;
            case Amdwow::BotLife::PERS_HELPER: pct += (100 - pct) / 2; break;
            default: break;
        }
        return h % 100 < pct;
    }

    void TextEmote(Player* bot, uint32 emote, Player* target)
    {
        bot->SetFacingToObject(target);
        WorldPacket data(CMSG_TEXT_EMOTE);
        data << uint32(emote) << uint32(0) << target->GetGUID();
        bot->GetSession()->HandleTextEmoteOpcode(data);
    }

    void EmotePass()
    {
        uint32 now = GameTime::GetGameTime().count();
        std::vector<std::pair<Player*, Player*>> todo;
        {
            std::shared_lock lock(*HashMapHolder<Player>::GetLock());
            std::vector<Player*> here;
            for (auto const& [guid, p] : ObjectAccessor::GetPlayers())
            {
                if (!p || !p->IsInWorld() || !p->IsAlive())
                    continue;
                for (PvpSpot const& s : pvpSpots)
                    if (p->GetMapId() == s.at.map && p->GetExactDist2d(s.at.x, s.at.y) <= std::max(60.f, s.radius * 3))
                    {
                        here.push_back(p);
                        break;
                    }
            }
            for (Player* p : here)
            {
                if (p->IsInCombat() || p->GetGroup() || !IsRandomBot(p) || urand(0, 4))
                    continue;
                auto it = lastEmote.find(p->GetGUID().GetCounter());
                if (it != lastEmote.end() && now - it->second < 60)
                    continue;
                bool peaceful = Peaceful(p);
                Player* best = nullptr;
                bool bestReal = false;
                for (Player* o : here)
                {
                    if (o == p || o->GetMapId() != p->GetMapId() || !p->IsWithinDist(o, 12.f) || o->IsInCombat() || !p->CanSeeOrDetect(o))
                        continue;
                    if (!peaceful && p->GetTeamId() == o->GetTeamId())
                        continue;   // taunts go to enemies only
                    bool real = !Amdwow::Bots::IsBot(o);
                    if (!best || (real && !bestReal))
                        best = o, bestReal = real;
                }
                if (best)
                    todo.push_back({ p, best });
            }
        }
        static uint32 const greet[] = { TEXT_EMOTE_WAVE, TEXT_EMOTE_BOW, TEXT_EMOTE_HELLO, TEXT_EMOTE_CHEER, TEXT_EMOTE_DANCE, TEXT_EMOTE_SMILE, TEXT_EMOTE_SALUTE };
        static uint32 const taunt[] = { TEXT_EMOTE_RUDE, TEXT_EMOTE_CHICKEN, TEXT_EMOTE_LAUGH, TEXT_EMOTE_FLEX, TEXT_EMOTE_THREATEN, TEXT_EMOTE_ROAR };
        for (auto const& [bot, target] : todo)
        {
            lastEmote[bot->GetGUID().GetCounter()] = now;
            if (Peaceful(bot))
                TextEmote(bot, greet[urand(0, std::size(greet) - 1)], target);
            else
                TextEmote(bot, taunt[urand(0, std::size(taunt) - 1)], target);
        }
        if (lastEmote.size() > 5000)
            lastEmote.clear();
    }
}

// Called by mod-playerbots (EnemyPlayerValue, map threads) for bots without a master: true = do not start fights with players.
bool AmdwowInLabCrowd(Player const* p);   // amdwow_devtools_stub.cpp

bool AmdwowBotIsPeaceful(Player const* bot)
{
    if (AmdwowInLabCrowd(bot))   // here to fight; its bystanders look for nobody anyway
        return false;
    if (!bot || !Amdwow::Bots::IsBot(bot))   // account check: safe from map threads (the caller already skips bots with a master)
        return false;
    int raided = raidedHub.load();
    if (raided >= 0 && bot->GetTeamId() == (raided == 1 ? TEAM_ALLIANCE : TEAM_HORDE) && bot->GetMapId() == hub[raided].map
        && bot->GetExactDist2d(hub[raided].x, hub[raided].y) <= RAID_RANGE)
        return false;   // raiders are out for a fight
    return Peaceful(bot);
}

class amdwow_worldpvp_world : public WorldScript
{
public:
    amdwow_worldpvp_world() : WorldScript("amdwow_worldpvp_world", { WORLDHOOK_ON_STARTUP, WORLDHOOK_ON_UPDATE }) { }

    void OnStartup() override
    {
        Load();
        nextRaidAt = GameTime::GetGameTime().count() + 20 * MINUTE;   // not right after a restart: bots log in first
    }

    void OnUpdate(uint32 diff) override
    {
        flagTimer += diff; raidTimer += diff; gatherTimer += diff; emoteTimer += diff; hubTimer += diff;
        if (hubTimer >= 2 * IN_MILLISECONDS)
        {
            hubTimer = 0;
            HubPass();
        }
        if (flagTimer >= 10 * IN_MILLISECONDS)
        {
            flagTimer = 0;
            FlagPass();
        }
        if (emoteTimer >= 15 * IN_MILLISECONDS)
        {
            emoteTimer = 0;
            EmotePass();
        }
        if (gatherTimer >= IN_MILLISECONDS)
        {
            gatherTimer = 0;
            if (phase == Phase::Active)
                MoreRaiders(GameTime::GetGameTime().count());
        }
        if (raidTimer < 5 * IN_MILLISECONDS)
            return;
        raidTimer = 0;
        uint32 now = GameTime::GetGameTime().count();
        switch (phase)
        {
            case Phase::Idle:
                if (raidOn && now >= nextRaidAt)   // mostly the other faction's turn (2 in 3)
                    StartRaid(urand(0, 2) ? (lastTeam == TEAM_HORDE ? TEAM_ALLIANCE : TEAM_HORDE) : lastTeam);
                break;
            case Phase::Active:
                if (now - phaseStart >= raidLen * MINUTE)
                {
                    phase = Phase::Ending;
                    phaseStart = now;
                }
                else
                    RaidPass();
                break;
            case Phase::Ending:
            {
                bool force = now - phaseStart >= 5 * MINUTE;
                if (!EndPass(force) || force)
                {
                    phase = Phase::Idle;
                    raidedHub = -1;
                    ScheduleNext();
                }
                break;
            }
        }
    }

private:
    uint32 flagTimer = 0, raidTimer = 0, gatherTimer = 0, emoteTimer = 0, hubTimer = 0;
};

class amdwow_worldpvp_commandscript : public CommandScript
{
public:
    amdwow_worldpvp_commandscript() : CommandScript("amdwow_worldpvp_commandscript") { }

    ChatCommandTable GetCommands() const override
    {
        static ChatCommandTable sub = {
            { "raid",   HandleRaid,   SEC_GAMEMASTER, Console::Yes },
            { "stop",   HandleStop,   SEC_GAMEMASTER, Console::Yes },
            { "reload", HandleReload, SEC_GAMEMASTER, Console::Yes },
            { "",       HandleStatus, SEC_GAMEMASTER, Console::Yes },
        };
        static ChatCommandTable root = { { "worldpvp", sub } };
        return root;
    }

    static bool HandleStatus(ChatHandler* handler)
    {
        uint32 now = GameTime::GetGameTime().count();
        if (phase == Phase::Idle)
            handler->PSendSysMessage("Hub raids {}: next in {} min ({} bots, {} min each, every {}-{} min).", raidOn ? "on" : "off",
                nextRaidAt > now ? (nextRaidAt - now) / MINUTE : 0, raidSize, raidLen, raidMin, raidMax);
        else
        {
            uint32 n = 0;
            ForRaiders(RAID_RANGE, [&](Player* p) { if (p->IsAlive()) ++n; });
            handler->PSendSysMessage("{} raid on the {} hub: {} sent, {} alive near it, {} for {} min.",
                raidTeam == TEAM_ALLIANCE ? "Alliance" : "Horde", raidTeam == TEAM_ALLIANCE ? "Horde" : "Alliance", sent, n,
                phase == Phase::Active ? "running" : "ending", (now - phaseStart) / MINUTE);
        }
        handler->PSendSysMessage("Open hubs: everyone within {} yd of a hub is PvP flagged ({} flagged now).", hubRadius, hubFlagged.size());
        handler->PSendSysMessage("Bot moods: {}% peaceful (change every hour; raiders always hostile).", peacefulPct.load());
        if (Player* sel = handler->getSelectedPlayer())
            if (sRandomPlayerbotMgr.IsRandomBot(sel))
                handler->PSendSysMessage("Selected bot {} is {} right now.", sel->GetName(), AmdwowBotIsPeaceful(sel) ? "peaceful" : "hostile");
        for (PvpSpot const& s : pvpSpots)
        {
            uint32 c[2] = {}, flagged = 0;
            std::shared_lock lock(*HashMapHolder<Player>::GetLock());
            for (auto const& [guid, p] : ObjectAccessor::GetPlayers())
                if (p && p->IsInWorld() && p->GetMapId() == s.at.map && p->GetExactDist2d(s.at.x, s.at.y) <= std::max(60.f, s.radius * 3))
                {
                    ++c[p->GetTeamId() == TEAM_HORDE ? 1 : 0];
                    if (p->IsPvP() || p->IsFFAPvP()) ++flagged;
                }
            handler->PSendSysMessage("PvP spot {}: Alliance {} Horde {} ({} flagged).", s.name, c[0], c[1], flagged);
        }
        return true;
    }

    static bool HandleRaid(ChatHandler* handler, std::string side)
    {
        if (phase != Phase::Idle)
        {
            handler->SendSysMessage("A raid is already running (.worldpvp stop ends it).");
            return true;
        }
        TeamId team = (side == "horde" || side == "h") ? TEAM_HORDE : TEAM_ALLIANCE;
        if (StartRaid(team))
            handler->PSendSysMessage("{} bots sent to raid the {} hub.", sent, team == TEAM_ALLIANCE ? "Horde" : "Alliance");
        else
            handler->PSendSysMessage("Not started: {} idle level-80 bots out of players' sight (need 2), or no hub/stage point.", sent);
        return true;
    }

    static bool HandleStop(ChatHandler* handler)
    {
        if (phase == Phase::Idle)
        {
            handler->SendSysMessage("No raid running.");
            return true;
        }
        phase = Phase::Ending;
        phaseStart = GameTime::GetGameTime().count();
        handler->SendSysMessage("Raid ending: raiders go home within 5 minutes.");
        return true;
    }

    static bool HandleReload(ChatHandler* handler)
    {
        Load();
        handler->PSendSysMessage("World PvP reloaded: {} PvP spots, raids {}.", pvpSpots.size(), raidOn ? "on" : "off");
        return true;
    }
};

void AddAmdwowWorldPvpScripts()
{
    new amdwow_worldpvp_world();
    new amdwow_worldpvp_commandscript();
}
