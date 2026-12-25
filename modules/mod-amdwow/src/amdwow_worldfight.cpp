
#include "amdwow_worldfight.h"
#include "amdwow_bots.h"
#include "amdwow_citybattle.h"
#include "AiFactory.h"
#include "Chat.h"
#include "CommandScript.h"
#include "Config.h"
#include "Corpse.h"
#include "DatabaseEnv.h"
#include "GameGraveyard.h"
#include "GameTime.h"
#include "Group.h"
#include "Log.h"
#include "Map.h"
#include "ObjectAccessor.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "Playerbots.h"
#include "ScriptMgr.h"
#include "Spell.h"
#include "SpellAuraEffects.h"
#include "SpellAuras.h"
#include "SpellInfo.h"
#include "StringFormat.h"
#include "Timer.h"
#include <algorithm>
#include <atomic>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <unordered_map>
#include <vector>

using namespace Acore::ChatCommands;

bool AmdwowDuelLabBusy(Player* p);
bool AmdwowInLabCrowd(Player const* p);  // amdwow_devtools_stub.cpp

namespace
{
    using Amdwow::WorldFight::Place;

    struct Cfg
    {
        std::atomic<int32> log{ 1 }, spareS{ 20 }, spareYd{ 30 }, sparePlayers{ 1 }, campers{ 10 },
            crowdFree{ 2 }, crowdJoin{ 40 };
    } cfg;

    constexpr float PLACE_YD = 300.f, BATTLE_YD = 260.f;      // our choice: a place and its graveyard (Gurubashi 174 yd, City Battle 131 yd)
    constexpr float FLAG_YD = 90.f, CLOSE_YD = 25.f;          // our choice: the landings are 93 and 54 yd from the flag
    constexpr float LANDING_YD = 25.f;                        // our choice: this near its landing somebody has only just arrived
    constexpr uint32 LANDING_AFTER_MS = 4 * MINUTE * IN_MILLISECONDS;   // our choice: a bot stays in the hub 15 s to 2.5 min
    constexpr uint32 LANDING_DEAD_MS = 30 * IN_MILLISECONDS, LANDING_SHUN_MS = 10 * MINUTE * IN_MILLISECONDS;   // our choice: see LandingKilled
    constexpr uint32 CAMP_HABIT_S = 3 * HOUR;                 // our choice
    constexpr uint32 CROWD_THINK_S = 60;                      // our choice: how long a bot sticks to its answer about one enemy
    constexpr size_t MAX_WATCH = 4;
    constexpr uint32 WATCH_MAX_S = 45 * MINUTE;

    struct Spot { std::string name; uint32 map; float x, y, z; };
    std::vector<Spot> spots;   // written at server start only

    // at = the revive (the record counts from it); spareFrom, map, x, y = where and since when it is left alone: the revive, then the landing
    struct Back { uint32 at = 0; uint32 map = 0; float x = 0.f, y = 0.f; uint32 spareFrom = 0; bool landed = false; };
    std::shared_mutex backLock;
    std::unordered_map<ObjectGuid, Back> backs;
    std::unordered_map<ObjectGuid, uint32> landingKilled;     // when (backLock)
    thread_local char const* tWay = nullptr;

    std::mutex fileLock;
    std::ofstream deaths;

    typedef std::map<std::pair<std::string, std::string>, std::pair<uint32, uint64>> Sums;   // who, on whom: number, amount
    struct Watch
    {
        std::string name;
        uint32 map = 0, start = 0, ms = 0;
        float x = 0.f, y = 0.f, radius = 0.f;
        std::ofstream out;
        Sums hits, heals;

        std::string Now() const { return Acore::StringFormat("{:.1f}", getMSTimeDiff(start, getMSTime()) / 1000.0); }
    };
    std::mutex watchLock;   // hits and casts come from map threads
    std::vector<std::unique_ptr<Watch>> watches;
    std::atomic<bool> watching{ false };

    std::string Dir()
    {
        std::string d = sConfigMgr->GetOption<std::string>("LogsDir", "");
        if (!d.empty() && d.back() != '/')
            d += '/';
        d += "world/";
        std::error_code ec;
        std::filesystem::create_directories(d, ec);
        return d;
    }

    void LoadSettings()
    {
        if (QueryResult r = WorldDatabase.Query("SELECT name, value FROM amdwow_setting WHERE name IN ('world_death_log', 'botdeath_spare_s', 'botdeath_spare_yd', "
                                                "'botdeath_spare_players', 'botdeath_campers', 'botcrowd_free', 'botcrowd_join_pct')"))
            do
            {
                std::string const n = r->Fetch()[0].Get<std::string>();
                int32 const v = std::max(0, r->Fetch()[1].Get<int32>());
                (n == "world_death_log" ? cfg.log : n == "botdeath_spare_s" ? cfg.spareS : n == "botdeath_spare_yd" ? cfg.spareYd
                    : n == "botdeath_spare_players" ? cfg.sparePlayers : n == "botcrowd_free" ? cfg.crowdFree : n == "botcrowd_join_pct" ? cfg.crowdJoin
                    : cfg.campers) = v;
            } while (r->NextRow());
    }

    bool OpenWorld(Player const* p)
    {
        return p->IsInWorld() && !p->InBattleground() && !p->InArena() && !p->GetMap()->Instanceable() && !AmdwowDuelLabBusy(const_cast<Player*>(p))
            && !AmdwowInLabCrowd(p);
    }

    int32 SinceBack(Player const* p)
    {
        std::shared_lock l(backLock);
        auto it = backs.find(p->GetGUID());
        return it == backs.end() ? -1 : int32(getMSTimeDiff(it->second.at, getMSTime()) / IN_MILLISECONDS);
    }

    float FromGrave(Player* p)
    {
        GraveyardStruct const* g = sGraveyard->GetClosestGraveyard(p, p->GetTeamId());
        return g && g->Map == p->GetMapId() ? p->GetExactDist2d(g->x, g->y) : -1.f;
    }

    void Note(Player* p, char const* what, std::string const& more)
    {
        Place const place = Amdwow::WorldFight::PlaceOf(p, p->GetPositionX(), p->GetPositionY());
        std::string const line = Acore::StringFormat("{}\t{}\t{}\t{}\t{:.0f}\t{:.0f}\t{}", what, p->GetName(),
            Amdwow::Bots::IsBot(p) ? std::to_string(Amdwow::Bots::ChatVipLevel(p)) : "player", place.name,
            place.known ? p->GetExactDist2d(place.x, place.y) : -1.f, FromGrave(p), more);
        if (cfg.log)
        {
            std::lock_guard l(fileLock);
            if (deaths)
                deaths << GameTime::GetGameTime().count() << '\t' << line << '\n';
        }
        if (watching)
        {
            std::lock_guard l(watchLock);
            for (auto const& w : watches)
                if (p->GetMapId() == w->map && p->GetExactDist2d(w->x, w->y) <= w->radius + 150.f)   // the graveyard too
                    w->out << w->Now() << '\t' << line << '\n';
        }
    }

    Watch* WatchOf(Unit const* u)   // under watchLock
    {
        for (auto const& w : watches)
            if (u->GetMapId() == w->map && u->GetExactDist2d(w->x, w->y) <= w->radius)
                return w.get();
        return nullptr;
    }

    void Count(Sums Watch::* sums, Unit* who, Unit* on, uint32 amount)
    {
        if (!watching || !who || !on || !amount || !on->IsPlayer() || !on->IsInWorld())
            return;
        Player* p = who->GetCharmerOrOwnerPlayerOrPlayerItself();
        if (!p)
            return;
        std::lock_guard l(watchLock);
        if (Watch* w = WatchOf(on))
        {
            auto& [n, sum] = ((*w).*sums)[{ p->GetName(), on->GetName() }];
            ++n;
            sum += amount;
        }
    }

    std::string AreaSpellOn(Player* p)
    {
        for (auto const& [id, app] : p->GetAppliedAuras())
            if (Aura const* a = app->GetBase(); a->GetType() == DYNOBJ_AURA_TYPE)
                if (Unit* c = a->GetCaster(); c && c->IsHostileTo(p))
                    return a->GetSpellInfo()->SpellName[0];
        return "-";
    }

    // world thread, no map runs
    void Snapshot()
    {
        std::vector<Player*> all;
        {
            std::shared_lock lock(*HashMapHolder<Player>::GetLock());
            for (auto const& [guid, p] : ObjectAccessor::GetPlayers())
                if (p && p->IsInWorld() && !p->IsBeingTeleported())
                    all.push_back(p);
        }
        std::lock_guard l(watchLock);
        for (auto const& w : watches)
        {
            std::string const now = w->Now();
            for (auto [kind, sums] : { std::pair{ "HIT", &w->hits }, std::pair{ "HEAL", &w->heals } })
            {
                for (auto const& [pair, sum] : *sums)
                    w->out << now << '\t' << kind << '\t' << pair.first << '\t' << pair.second << '\t' << sum.first << '\t' << sum.second << '\n';
                sums->clear();
            }
            for (Player* p : all)
            {
                if (p->GetMapId() != w->map || p->GetExactDist2d(w->x, w->y) > w->radius)
                    continue;
                Unit* t = p->GetVictim() ? p->GetVictim() : ObjectAccessor::GetUnit(*p, p->GetTarget());
                Spell const* s = p->GetCurrentSpell(CURRENT_GENERIC_SPELL) ? p->GetCurrentSpell(CURRENT_GENERIC_SPELL) : p->GetCurrentSpell(CURRENT_CHANNELED_SPELL);
                Group* g = p->GetGroup();
                w->out << now << "\tS\t" << p->GetName() << '\t' << (p->GetTeamId() == TEAM_HORDE ? 'H' : 'A') << '\t' << uint32(p->getClass()) << '.'
                       << uint32(AiFactory::GetPlayerSpecTab(p)) << '\t' << (Amdwow::Bots::IsBot(p) ? std::to_string(Amdwow::Bots::ChatVipLevel(p)) : "player") << '\t'
                       << (p->IsAlive() ? int32(std::ceil(p->GetHealthPct())) : p->HasPlayerFlag(PLAYER_FLAGS_GHOST) ? -1 : 0) << '\t' << uint32(p->GetPowerPct(p->getPowerType()))
                       << Acore::StringFormat("\t{:.0f}\t{:.0f}\t{:.0f}\t", p->GetPositionX(), p->GetPositionY(), p->GetPositionZ())
                       << (t ? t->GetName() : "-") << '\t' << p->IsInCombat() << '\t' << (g ? g->GetLeaderName() : "-") << '\t'
                       << (s ? s->GetSpellInfo()->SpellName[0] : "-") << '\t' << AreaSpellOn(p) << '\n';
            }
        }
        std::erase_if(watches, [](auto const& w) { return getMSTimeDiff(w->start, getMSTime()) >= w->ms; });
        watching = !watches.empty();
    }

    uint32 Hash(uint32 guid, uint32 salt)
    {
        uint32 h = (guid * 2654435761u) ^ (salt * 0x9E3779B9u);
        h ^= h >> 15; h *= 0x85EBCA6Bu; h ^= h >> 13;
        return h;
    }

    int32 PlayersOn(Unit const* who, Player const* but)
    {
        return int32(std::ranges::count_if(who->getAttackers(), [&](Unit const* a) { return a != but && a->IsPlayer() && a->IsAlive(); }));
    }

    bool Camps(Player const* bot)
    {
        return int32(Hash(bot->GetGUID().GetCounter(), uint32(GameTime::GetGameTime().count() / CAMP_HABIT_S)) % 100) < cfg.campers;
    }
}

namespace Amdwow::WorldFight
{
    Place PlaceOf(Player const* p, float x, float y)
    {
        Place r;
        if (p->GetMapId() == 1 && CityBattle::Flag(r.x, r.y, r.z) && std::hypot(x - r.x, y - r.y) <= BATTLE_YD)
        {
            r.name = "city_battle";
            r.known = r.battle = true;
            return r;
        }
        r = Place();
        for (Spot const& s : spots)
            if (s.map == p->GetMapId() && std::hypot(x - s.x, y - s.y) <= PLACE_YD)
                return { s.name.c_str(), s.x, s.y, s.z, true, false };
        return r;
    }

    void ComesBackBy(char const* way) { tWay = way; }

    bool JustBack(Player const* p)
    {
        if (p->GetVictim())
            return false;
        std::shared_lock l(backLock);
        auto it = backs.find(p->GetGUID());
        return it != backs.end() && it->second.map == p->GetMapId() && getMSTimeDiff(it->second.spareFrom, getMSTime()) < uint32(cfg.spareS) * IN_MILLISECONDS
            && p->GetExactDist2d(it->second.x, it->second.y) <= float(cfg.spareYd);
    }

    bool LandingKilled(Player const* p)
    {
        std::shared_lock l(backLock);
        auto it = landingKilled.find(p->GetGUID());
        return it != landingKilled.end() && getMSTimeDiff(it->second, getMSTime()) < LANDING_SHUN_MS;
    }
}

// Called by mod-playerbots (NearestEnemyPlayersValue, map threads): true = this bot doesn't start a fight with that enemy. See the header.
bool AmdwowLeavesAlone(Player* bot, Player* enemy)
{
    if (bot->InBattleground() || bot->InArena() || enemy->GetVictim() == bot || bot->GetCombatManager().IsInCombatWith(enemy))
        return false;
    if (PlayerbotAI* ai = GET_PLAYERBOT_AI(bot); ai && ai->GetMaster() && ai->GetMaster() != bot && !Amdwow::Bots::IsBot(ai->GetMaster()))
        return false;   // a player's party fights whom the player fights
    if (bot->IsInvitedForBattlegroundInstance())
        return true;   // called into a match: the core lets nobody into an arena out of a fight (the match would start a player short)
    if (Amdwow::WorldFight::JustBack(enemy) && (cfg.sparePlayers || Amdwow::Bots::IsBot(enemy)) && !Camps(bot))
        return true;
    float x, y, z;
    if (!cfg.spareS || bot->GetMapId() != 1 || !Amdwow::CityBattle::Flag(x, y, z) || bot->GetExactDist2d(x, y) > BATTLE_YD || bot->GetExactDist2d(enemy) <= CLOSE_YD)
        return false;
    float lx, ly;
    Amdwow::CityBattle::Landing(enemy->GetTeamId(), lx, ly);
    return enemy->GetExactDist2d(x, y) > FLAG_YD || enemy->GetExactDist2d(lx, ly) <= LANDING_YD;
}

bool AmdwowTooCrowded(Player* bot, Unit* target)
{
    Player* enemy = target ? target->ToPlayer() : nullptr;
    int32 const join = cfg.crowdJoin, enough = cfg.crowdFree;
    if (!enemy || !enough || bot->InArena() || bot->duel || bot->GetVictim() == enemy || enemy->GetVictim() == bot
        || enemy->GetTarget() == bot->GetGUID())   // a real caster has no victim, only a target
        return false;
    if (PlayerbotAI* ai = GET_PLAYERBOT_AI(bot); ai && ai->GetMaster() && ai->GetMaster() != bot && !Amdwow::Bots::IsBot(ai->GetMaster()))
        return false;   // a player's party fights whom the player fights
    if (enemy->HasAura(23333) || enemy->HasAura(23335) || enemy->HasAura(34976) || Amdwow::CityBattle::IsClaimer(enemy))
        return false;   // the flag's carrier, or who is about to take it: everybody's target
    int32 const on = PlayersOn(enemy, bot);
    if (on < enough)
        return false;
    // The first one over the number joins with crowdJoin percent, each further one half as often. A kill in reach, a healer or somebody much stronger draws
    // more; some people jump in anyway, others never do. One answer for each enemy and minute, not a roll every tick.
    uint32 const minute = uint32(GameTime::GetGameTime().count() / CROWD_THINK_S);
    float pct = float(join) / float(1u << std::min(on - enough, 10));
    if (enemy->GetHealthPct() < 35.f)
        pct *= 1.5f;
    if (PlayerbotAI::IsHeal(enemy, true))
        pct *= 1.5f;
    if (enemy->GetMaxHealth() > bot->GetMaxHealth() + bot->GetMaxHealth() / 2)
        pct *= 1.5f;
    pct *= float(Hash(bot->GetGUID().GetCounter(), 0) % 3) * 0.75f + 0.25f;   // its nature: 0.25, 1 or 1.75
    return float(Hash(bot->GetGUID().GetCounter(), enemy->GetGUID().GetCounter() + minute * 7919u) % 100) >= pct;
}

// Called by the same two: that enemy fights one of ours who has two or more on him. Battlegrounds and arenas keep their own rules.
bool AmdwowFriendNeedsHelp(Player* bot, Unit* enemy)
{
    if (!cfg.crowdFree || bot->InBattleground() || bot->InArena())
        return false;
    Player const* mine = enemy->GetVictim() ? enemy->GetVictim()->ToPlayer() : nullptr;
    return mine && mine != bot && bot->IsFriendlyTo(mine) && PlayersOn(mine, nullptr) >= 2;
}

class amdwow_worldfight_player : public PlayerScript
{
public:
    amdwow_worldfight_player() : PlayerScript("amdwow_worldfight_player", { PLAYERHOOK_ON_PLAYER_JUST_DIED, PLAYERHOOK_ON_PVP_KILL, PLAYERHOOK_ON_PLAYER_KILLED_BY_CREATURE, PLAYERHOOK_ON_PLAYER_RESURRECT,
        PLAYERHOOK_ON_SPELL_CAST, PLAYERHOOK_ON_LOGOUT, PLAYERHOOK_ON_BEFORE_TELEPORT }) { }

    // Back from the hub into a fight: see AmdwowLeavesAlone at the top. Once for each revive; whoever only travels there gets nothing.
    bool OnPlayerBeforeTeleport(Player* p, uint32 map, float x, float y, float /*z*/, float /*o*/, uint32 /*options*/, Unit* /*target*/) override
    {
        if (!p->IsAlive())
            return true;
        float lx, ly, fx, fy, fz;
        Amdwow::CityBattle::Landing(p->GetTeamId(), lx, ly);
        if (map == 1 && Amdwow::CityBattle::Flag(fx, fy, fz) && std::hypot(x - fx, y - fy) <= BATTLE_YD)
        {
            if (std::hypot(x - lx, y - ly) > 10.f || (p->GetMapId() == map && p->GetExactDist2d(fx, fy) <= BATTLE_YD))   // already in the battle: no way back from the hub
                return true;
        }
        else if (auto const to = std::ranges::find_if(spots, [&](Spot const& s) { return s.name.starts_with("wpvp_") && s.map == map && std::hypot(x - s.x, y - s.y) <= PLACE_YD; });
                 to == spots.end() || (p->GetMapId() == map && p->GetExactDist2d(to->x, to->y) <= PLACE_YD))   // no place people fight over, or already there
            return true;
        std::unique_lock l(backLock);
        auto it = backs.find(p->GetGUID());
        uint32 const now = getMSTime();
        if (it != backs.end() && !it->second.landed && getMSTimeDiff(it->second.at, now) < LANDING_AFTER_MS)
            it->second = { it->second.at, map, x, y, now, true };
        return true;
    }

    void OnPlayerJustDied(Player* p) override
    {
        if (!OpenWorld(p))
            return;
        {
            std::unique_lock l(backLock);
            uint32 const now = getMSTime();
            if (auto it = backs.find(p->GetGUID()); it != backs.end() && it->second.landed && it->second.map == p->GetMapId()
                && getMSTimeDiff(it->second.spareFrom, now) < LANDING_DEAD_MS && p->GetExactDist2d(it->second.x, it->second.y) <= LANDING_YD)
                landingKilled[p->GetGUID()] = now;
        }
        Note(p, "DIED", std::to_string(SinceBack(p)));
    }

    void OnPlayerPVPKill(Player* killer, Player* killed) override
    {
        if (killer && killed && killer != killed && OpenWorld(killed))
            Note(killed, "KILL", Acore::StringFormat("{}\t{}", killer->GetName(), SinceBack(killed)));
    }

    void OnPlayerKilledByCreature(Creature* killer, Player* killed) override
    {
        if (killer)
            OnPlayerPVPKill(killer->GetCharmerOrOwnerPlayerOrPlayerItself(), killed);
    }

    void OnPlayerResurrect(Player* p, float /*percent*/, bool& /*sickness*/) override
    {
        char const* way = std::exchange(tWay, nullptr);
        if (!OpenWorld(p))
            return;
        {
            std::unique_lock l(backLock);
            uint32 const now = getMSTime();
            backs[p->GetGUID()] = { now, p->GetMapId(), p->GetPositionX(), p->GetPositionY(), now, false };
        }
        // without a word from amdwow_botrelease.cpp it is playerbots or a player; where it stands tells which way
        Corpse* corpse = p->GetCorpse();
        Note(p, "BACK", way ? way : corpse && corpse->IsWithinDistInMap(p, CORPSE_RECLAIM_RADIUS) ? "stock body" : "stock graveyard or other");
    }

    void OnPlayerSpellCast(Player* p, Spell* spell, bool /*skipCheck*/) override
    {
        if (!watching || !spell || spell->IsTriggered())
            return;
        Unit* t = spell->m_targets.GetUnitTarget();
        std::lock_guard l(watchLock);
        if (Watch* w = WatchOf(p))
            w->out << w->Now() << "\tCAST\t" << p->GetName() << '\t' << spell->GetSpellInfo()->Id << '\t' << spell->GetSpellInfo()->SpellName[0] << '\t'
                   << (t ? t->GetName() : "-") << '\n';
    }

    void OnPlayerLogout(Player* p) override
    {
        std::unique_lock l(backLock);
        backs.erase(p->GetGUID());
        landingKilled.erase(p->GetGUID());
    }
};

class amdwow_worldfight_unit : public UnitScript
{
public:
    amdwow_worldfight_unit() : UnitScript("amdwow_worldfight_unit", true, { UNITHOOK_ON_DAMAGE, UNITHOOK_ON_HEAL }) { }

    void OnDamage(Unit* attacker, Unit* victim, uint32& damage) override
    {
        if (watching && victim)
            Count(&Watch::hits, attacker, victim, std::min(damage, victim->GetHealth()));
    }

    void OnHeal(Unit* healer, Unit* receiver, uint32& gain) override { Count(&Watch::heals, healer, receiver, gain); }
};

class amdwow_worldfight_world : public WorldScript
{
public:
    amdwow_worldfight_world() : WorldScript("amdwow_worldfight_world", { WORLDHOOK_ON_STARTUP, WORLDHOOK_ON_UPDATE }) { }

    void OnStartup() override
    {
        LoadSettings();
        if (QueryResult r = WorldDatabase.Query("SELECT name, map, x, y, z FROM amdwow_bot_spot WHERE map <> 529 AND name <> 'city_battle'"))
            do
            {
                Field* f = r->Fetch();
                spots.push_back({ f[0].Get<std::string>(), f[1].Get<uint32>(), f[2].Get<float>(), f[3].Get<float>(), f[4].Get<float>() });
            } while (r->NextRow());
        std::lock_guard l(fileLock);
        deaths.open(Dir() + "deaths.tsv", std::ios::app);
        if (deaths)
            deaths << "# server start " << GameTime::GetGameTime().count() << '\n';
        else
            LOG_ERROR("module", "AMDWoW world fights: {}deaths.tsv can't be written", Dir());
    }

    void OnUpdate(uint32 diff) override
    {
        _second += diff;
        _settings += diff;
        if (_second >= IN_MILLISECONDS)
        {
            _second = 0;
            if (watching)
                Snapshot();
        }
        if (_settings >= 30 * IN_MILLISECONDS)
        {
            _settings = 0;
            LoadSettings();
            std::lock_guard l(fileLock);
            deaths.flush();
            if (deaths && deaths.tellp() > std::streampos(100 * 1024 * 1024))
            {
                deaths.close();
                std::error_code error;
                std::filesystem::rename(Dir() + "deaths.tsv", Dir() + "deaths.tsv.1", error);
                deaths.open(Dir() + "deaths.tsv", std::ios::app);
            }
        }
    }

private:
    uint32 _second = 0, _settings = 0;
};

class amdwow_worldfight_commandscript : public CommandScript
{
public:
    amdwow_worldfight_commandscript() : CommandScript("amdwow_worldfight_commandscript") { }

    ChatCommandTable GetCommands() const override
    {
        static ChatCommandTable sub = { { "start", HandleStart, SEC_GAMEMASTER, Console::Yes }, { "stop", HandleStop, SEC_GAMEMASTER, Console::Yes },
            { "status", HandleStatus, SEC_GAMEMASTER, Console::Yes } };
        static ChatCommandTable root = { { "worldlog", sub } };
        return root;
    }

    static bool HandleStart(ChatHandler* handler, std::string name, uint32 map, float x, float y, float radius, uint32 seconds)
    {
        std::lock_guard l(watchLock);
        if (name.empty() || name.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_") != std::string::npos || radius <= 0.f || radius > 300.f || !seconds
            || seconds > WATCH_MAX_S)
            handler->PSendSysMessage("ERROR name a-z 0-9 _, radius up to 300 yd, up to {} seconds", WATCH_MAX_S);
        else if (watches.size() >= MAX_WATCH || std::any_of(watches.begin(), watches.end(), [&](auto const& w) { return w->name == name; }))
            handler->PSendSysMessage("ERROR {} places are being recorded, or this name is", watches.size());
        else
        {
            auto w = std::make_unique<Watch>();
            w->name = name; w->map = map; w->x = x; w->y = y; w->radius = radius;
            w->start = getMSTime();
            w->ms = seconds * IN_MILLISECONDS;
            w->out.open(Dir() + "fight_" + name + ".tsv", std::ios::trunc);
            if (!w->out)
                handler->SendSysMessage("ERROR the file can't be written");
            else
            {
                w->out << "# start " << GameTime::GetGameTime().count() << " map " << map << " x " << x << " y " << y << " radius " << radius << '\n';
                watches.push_back(std::move(w));
                watching = true;
                handler->PSendSysMessage("recording {} for {} s", name, seconds);
            }
        }
        return true;
    }

    static bool HandleStop(ChatHandler* handler)
    {
        std::lock_guard l(watchLock);
        handler->PSendSysMessage("{} recordings stopped", watches.size());
        watches.clear();
        watching = false;
        return true;
    }

    static bool HandleStatus(ChatHandler* handler)
    {
        std::lock_guard l(watchLock);
        for (auto const& w : watches)
            handler->PSendSysMessage("{}: {} of {} s", w->name, w->Now(), w->ms / IN_MILLISECONDS);
        handler->PSendSysMessage("{} places are being recorded", watches.size());
        return true;
    }
};

void AddAmdwowWorldFightScripts()
{
    new amdwow_worldfight_player();
    new amdwow_worldfight_unit();
    new amdwow_worldfight_world();
    new amdwow_worldfight_commandscript();
}
