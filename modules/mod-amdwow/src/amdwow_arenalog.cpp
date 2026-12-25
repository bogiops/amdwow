
#include "Battleground.h"
#include "Config.h"
#include "GameTime.h"
#include "Log.h"
#include "Map.h"
#include "ObjectAccessor.h"
#include "Player.h"
#include "ScriptMgr.h"
#include "Spell.h"
#include "SpellAuras.h"
#include "SpellInfo.h"
#include "StringFormat.h"
#include "Timer.h"
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <mutex>
#include <unordered_map>
#ifdef _WIN32
#define gmtime_r(t, out) gmtime_s((out), (t))   // the Windows compiler's name for it, arguments swapped
#endif

bool AmdwowArenaLogEnabled();   // amdwow_duellog.cpp

namespace
{
    struct MatchLog
    {
        FILE* f = nullptr;
        uint32 timer = 0, startMs = 0;
        uint8 lastStatus = 0;
    };
    std::mutex gLock;
    std::unordered_map<uint32, MatchLog> gLogs;   // by arena map instance id

    std::string Dir()
    {
        std::string d = sConfigMgr->GetOption<std::string>("LogsDir", "");
        if (!d.empty() && d.back() != '/')
            d += '/';
        return d + "arena/";
    }

    std::string Clock()
    {
        time_t t = time(nullptr);
        tm g{};
        gmtime_r(&t, &g);
        char b[16];
        strftime(b, sizeof(b), "%H:%M:%S", &g);
        return b;
    }

    MatchLog* Get(Map* map, bool open)
    {
        auto it = gLogs.find(map->GetInstanceId());
        if (it != gLogs.end())
            return &it->second;
        if (!open)
            return nullptr;
        MatchLog& m = gLogs[map->GetInstanceId()];
        std::error_code ec;
        std::filesystem::create_directories(Dir(), ec);
        time_t t = time(nullptr);
        tm g{};
        gmtime_r(&t, &g);
        char b[32];
        strftime(b, sizeof(b), "%Y%m%d-%H%M%S", &g);
        std::string path = Acore::StringFormat("{}arena_{}_map{}_inst{}.log", Dir(), b, map->GetId(), map->GetInstanceId());
        m.f = fopen(path.c_str(), "w");
        m.startMs = getMSTime();
        if (m.f)
            LOG_INFO("module", "AMDWoW arena log: {}", path);
        return &m;
    }

    void Line(MatchLog& m, std::string const& s)
    {
        if (!m.f)
            return;
        fprintf(m.f, "%s +%6.1f %s\n", Clock().c_str(), getMSTimeDiff(m.startMs, getMSTime()) / 1000.0, s.c_str());
    }

    bool InArenaMatch(Player* p) { return p && p->GetMap() && p->GetMap()->IsBattleArena() && p->InArena(); }

    char const* Ctrl(Unit* u)
    {
        if (u->HasUnitState(UNIT_STATE_STUNNED)) return "STUN";
        if (u->HasUnitState(UNIT_STATE_FLEEING)) return "FEAR";
        if (u->HasUnitState(UNIT_STATE_CONFUSED)) return "CONF";
        if (u->HasAuraType(SPELL_AURA_MOD_POSSESS) || u->HasAuraType(SPELL_AURA_MOD_CHARM)) return "CHARM";
        if (u->HasUnitFlag(UNIT_FLAG_SILENCED)) return "SILENCE";
        if (u->HasUnitFlag(UNIT_FLAG_PACIFIED)) return "PACIFY";
        if (u->HasUnitState(UNIT_STATE_ROOT)) return "ROOT";
        return "-";
    }

    bool Enabled() { return AmdwowArenaLogEnabled(); }
}

class amdwow_arenalog_map : public AllMapScript
{
public:
    amdwow_arenalog_map() : AllMapScript("amdwow_arenalog_map", { ALLMAPHOOK_ON_MAP_UPDATE, ALLMAPHOOK_ON_DESTROY_MAP }) { }

    void OnMapUpdate(Map* map, uint32 diff) override
    {
        if (!map->IsBattleArena() || !map->HavePlayers())
            return;
        Battleground* bg = static_cast<BattlegroundMap*>(map)->GetBG();
        if (!bg)
            return;
        std::lock_guard l(gLock);
        MatchLog* m = Get(map, Enabled());
        if (!m)
            return;
        uint8 st = uint8(bg->GetStatus());
        if (st != m->lastStatus)
        {
            static char const* const names[] = { "NONE", "WAIT_QUEUE", "WAIT_JOIN (preparation)", "IN_PROGRESS (gates open)", "WAIT_LEAVE (ended)" };
            std::string s = Acore::StringFormat("STATUS {} arena {}v{} rated {} map {}", st < 5 ? names[st] : "?", bg->GetArenaType(), bg->GetArenaType(),
                                                bg->isRated() ? 1 : 0, map->GetId());
            if (st == STATUS_WAIT_LEAVE)
                s += Acore::StringFormat(" winner {}", bg->GetWinner() == PVP_TEAM_HORDE ? "Horde side" : bg->GetWinner() == PVP_TEAM_ALLIANCE ? "Alliance side" : "none");
            Line(*m, s);
            m->lastStatus = st;
            if (m->f) fflush(m->f);
        }
        m->timer += diff;
        if (m->timer < 1000 || st == STATUS_WAIT_LEAVE)
            return;
        m->timer = 0;
        for (auto const& ref : map->GetPlayers())
        {
            Player* p = ref.GetSource();
            if (!p || p->IsGameMaster())
                continue;
            Unit* t = p->GetVictim();
            if (!t)
                if (ObjectGuid sel = p->GetTarget())
                    t = ObjectAccessor::GetUnit(*p, sel);
            Spell* cast = p->GetCurrentSpell(CURRENT_GENERIC_SPELL);
            if (!cast) cast = p->GetCurrentSpell(CURRENT_CHANNELED_SPELL);
            Line(*m, Acore::StringFormat("SNAP {:<12} team {} {} hp {:3}% {:>8} pw {:>7} pos ({:.1f},{:.1f},{:.1f}) tgt {:<12} d {:4.1f} los {} cast {} ctrl {}{}",
                p->GetName(), p->GetBgTeamId() == TEAM_HORDE ? "H" : "A", p->IsAlive() ? "alive" : "DEAD ", uint32(p->GetHealthPct()), p->GetHealth(),
                p->GetPower(p->getPowerType()), p->GetPositionX(), p->GetPositionY(), p->GetPositionZ(),
                t ? t->GetName() : "-", t ? p->GetExactDist(t) : 0.f, t ? (p->IsWithinLOSInMap(t) ? "y" : "N") : "-",
                cast ? cast->GetSpellInfo()->Id : 0, Ctrl(p), p->isMoving() ? " moving" : ""));
        }
        if (m->f) fflush(m->f);
    }

    void OnDestroyMap(Map* map) override
    {
        std::lock_guard l(gLock);
        auto it = gLogs.find(map->GetInstanceId());
        if (it == gLogs.end())
            return;
        Line(it->second, "MAP CLOSED");
        if (it->second.f)
            fclose(it->second.f);
        gLogs.erase(it);
    }
};

class amdwow_arenalog_player : public PlayerScript
{
public:
    amdwow_arenalog_player() : PlayerScript("amdwow_arenalog_player", { PLAYERHOOK_ON_SPELL_CAST, PLAYERHOOK_ON_PVP_KILL }) { }

    void OnPlayerSpellCast(Player* p, Spell* spell, bool /*skipCheck*/) override
    {
        if (!InArenaMatch(p) || !spell)
            return;
        Unit* t = spell->m_targets.GetUnitTarget();
        std::lock_guard l(gLock);
        if (MatchLog* m = Get(p->GetMap(), false))
            Line(*m, Acore::StringFormat("CAST {:<12} {} {} -> {}{}", p->GetName(), spell->GetSpellInfo()->Id, spell->GetSpellInfo()->SpellName[0],
                                         t ? t->GetName() : "-", t && t != p ? Acore::StringFormat(" ({:.1f} yd, los {})", p->GetExactDist(t), p->IsWithinLOSInMap(t) ? "y" : "N") : ""));
    }

    void OnPlayerPVPKill(Player* killer, Player* killed) override
    {
        if (!InArenaMatch(killed))
            return;
        std::lock_guard l(gLock);
        if (MatchLog* m = Get(killed->GetMap(), false))
            Line(*m, Acore::StringFormat("KILL {} killed {}", killer ? killer->GetName() : "?", killed->GetName()));
    }
};

class amdwow_arenalog_unit : public UnitScript
{
public:
    amdwow_arenalog_unit() : UnitScript("amdwow_arenalog_unit", true, { UNITHOOK_ON_AURA_APPLY }) { }

    void OnAuraApply(Unit* u, Aura* aura) override
    {
        Player* p = u ? u->ToPlayer() : nullptr;
        if (!InArenaMatch(p) || !aura || aura->IsPassive() || aura->GetMaxDuration() <= 0)
            return;
        SpellInfo const* si = aura->GetSpellInfo();
        Unit* c = aura->GetCaster();
        uint32 mech = si->GetAllEffectsMechanicMask();
        std::lock_guard l(gLock);
        if (MatchLog* m = Get(p->GetMap(), false))
            Line(*m, Acore::StringFormat("AURA {:<12} {} {} by {} {:.1f}s{}", p->GetName(), si->Id, si->SpellName[0], c ? c->GetName() : "?",
                                         aura->GetMaxDuration() / 1000.0, mech ? Acore::StringFormat(" mech 0x{:x}", mech) : ""));
    }
};

// a decision line from other AMDWoW arena code (pillar play, stalemate breaker) into the match's log file
void AmdwowArenaLogNote(Player* p, std::string const& text)
{
    if (!InArenaMatch(p))
        return;
    std::lock_guard l(gLock);
    if (MatchLog* m = Get(p->GetMap(), false))
        Line(*m, Acore::StringFormat("BOT {:<12} {}", p->GetName(), text));
}

void AddAmdwowArenaLogScripts()
{
    new amdwow_arenalog_map();
    new amdwow_arenalog_player();
    new amdwow_arenalog_unit();
}
