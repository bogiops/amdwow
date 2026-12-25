#include "ScriptMgr.h"
#include "Player.h"
#include "DatabaseEnv.h"
#include "WorldPacket.h"
#include "WorldSession.h"
#include "SharedDefines.h"
#include "Opcodes.h"
#include "Chat.h"
#include "StringFormat.h"
#include "Chat.h"
#include "amdwow_killrank.h"
#include "amdwow_bots.h"
#include <unordered_map>
#include <mutex>
#include <atomic>

namespace
{
    std::mutex gHealMutex;
    std::unordered_map<ObjectGuid::LowType, uint64> gPendingHeal;   // healing not yet written to the DB
    uint32 gFlushTimer = 0;

    void FlushHealing()
    {
        std::unordered_map<ObjectGuid::LowType, uint64> pending;
        {
            std::lock_guard<std::mutex> lock(gHealMutex);
            pending.swap(gPendingHeal);
        }
        for (auto const& [guid, heal] : pending)
            CharacterDatabase.DirectExecute("INSERT INTO amdwow_kill_rank (guid, killing_blows, healing) VALUES ({}, 0, {}) "
                                            "ON DUPLICATE KEY UPDATE healing = healing + {}", guid, heal, heal);
    }
}

namespace
{
    std::mutex gResetMutex;
    std::unordered_map<ObjectGuid::LowType, uint32> gResetIn;   // ms until the winner-less resend
    std::atomic<bool> gResetPending{false};   // !gResetIn.empty(), read on every player tick without the lock
}

namespace KillRank
{
    void Send(Player* player, bool ended);
    void Show(Player* player)
    {
        Send(player, true);
        std::lock_guard<std::mutex> lock(gResetMutex);
        gResetIn[player->GetGUID().GetCounter()] = 10 * IN_MILLISECONDS;
        gResetPending.store(true, std::memory_order_relaxed);
    }

    void Send(Player* player, bool ended)
    {
        FlushHealing();
        QueryResult r = CharacterDatabase.Query(
            "SELECT c.guid, CAST(IFNULL(k.killing_blows,0) AS UNSIGNED), c.totalKills, CAST(IFNULL(k.healing,0) AS UNSIGNED), c.totalHonorPoints, c.race, c.account "
            "FROM characters c LEFT JOIN amdwow_kill_rank k ON k.guid = c.guid "
            "WHERE IFNULL(k.killing_blows,0) > 0 OR c.totalKills > 0 "
            "ORDER BY IFNULL(k.killing_blows,0) DESC, c.totalKills DESC, c.guid ASC LIMIT 1000");   // guid: same tie order as Broadcast

        struct Row { uint32 guid, kb, hk, honor; uint64 heal; bool alliance; };
        std::vector<Row> rows;
        uint32 alliance = 0, horde = 0;
        if (r)
            do
            {
                Field* f = r->Fetch();
                if (Amdwow::Bots::IsBotAccount(f[6].Get<uint32>()))
                    continue;
                if (rows.size() >= 20)
                    break;
                Row row{ f[0].Get<uint32>(), uint32(f[1].Get<uint64>()), f[2].Get<uint32>(), f[4].Get<uint32>(), f[3].Get<uint64>(),   // IFNULL() columns come back as BIGINT
                         Player::TeamIdForRace(f[5].Get<uint8>()) == TEAM_ALLIANCE };
                (row.alliance ? alliance : horde)++;
                rows.push_back(row);
            } while (r->NextRow());

        WorldPacket data(MSG_PVP_LOG_DATA, 1 + 1 + 1 + 4 + 40 * rows.size());
        data << uint8(0);                                                        // battleground, not arena
        data << uint8(ended ? 1 : 0);                                            // ended -> title "<Faction> Wins"
        if (ended)
            data << uint8(alliance >= horde ? PVP_TEAM_ALLIANCE : PVP_TEAM_HORDE);   // winner
        data << uint32(rows.size());
        for (Row const& row : rows)
        {
            data << ObjectGuid::Create<HighGuid::Player>(row.guid);
            data << uint32(row.kb);                                              // Killing Blows
            data << uint32(row.hk);                                              // Honorable Kills
            data << uint32(0);                                                   // Deaths (0 on film)
            data << uint32(row.honor);                                           // Honor Gained
            data << uint32(0);                                                   // Damage Done (0 on film)
            data << uint32(std::min<uint64>(row.heal, 0xFFFFFFFFull));           // Healing Done
            data << uint32(0);                                                   // no objective columns
        }
        player->SendDirectMessage(&data);
    }
}

namespace KillRank
{
    // The character's place on the [Rank] board (killing blows, then honorable kills, then guid; bot accounts left out) and
    // the killing blows missing to draw level with the next one up. One rule for every place that names a rank.
    uint32 Place(uint32 g, uint32& need)
    {
        QueryResult r = CharacterDatabase.Query(
            "SELECT c.guid, CAST(IFNULL(k.killing_blows,0) AS UNSIGNED), c.totalKills, c.account "
            "FROM characters c LEFT JOIN amdwow_kill_rank k ON k.guid = c.guid "
            "WHERE IFNULL(k.killing_blows,0) > 0 OR c.totalKills > 0 OR c.guid = {} "
            "ORDER BY IFNULL(k.killing_blows,0) DESC, c.totalKills DESC, c.guid ASC", g);
        uint32 rank = 1;
        uint64 prevKb = 0, myKb = 0;
        bool havePrev = false;
        if (r)
            do
            {
                Field* f = r->Fetch();
                if (f[0].Get<uint32>() == g)
                {
                    myKb = f[1].Get<uint64>();
                    break;
                }
                if (Amdwow::Bots::IsBotAccount(f[3].Get<uint32>()))
                    continue;   // bots stay off the board
                ++rank;
                prevKb = f[1].Get<uint64>();
                havePrev = true;
            } while (r->NextRow());
        need = havePrev && prevKb > myKb ? uint32(prevKb - myKb) : 0;
        return rank;
    }

    void Broadcast(Player* player)
    {
        if (!player || !player->GetSession() || Amdwow::Bots::IsBot(player))
            return;   // a bot has no client to show the line
        FlushHealing();
        uint32 need = 0;
        uint32 const rank = Place(player->GetGUID().GetCounter(), need);
        ChatHandler(player->GetSession()).SendSysMessage(Acore::StringFormat(
            "|cffff0000[Battlefield broadcast]|rCurrently your Rank {} in the server. You need to kill {} players.", rank, need));
    }
}

class amdwow_killrank_player : public PlayerScript
{
public:
    amdwow_killrank_player() : PlayerScript("amdwow_killrank_player", { PLAYERHOOK_ON_PVP_KILL, PLAYERHOOK_ON_LOGIN, PLAYERHOOK_ON_LOGOUT }) { }

    void OnPlayerPVPKill(Player* killer, Player* killed) override
    {
        if (!killer || !killed || killer == killed)
            return;
        if (Amdwow::Bots::IsBot(killer))
            return;
        CharacterDatabase.DirectExecute("INSERT INTO amdwow_kill_rank (guid, killing_blows, healing) VALUES ({}, 1, 0) "
                                        "ON DUPLICATE KEY UPDATE killing_blows = killing_blows + 1", killer->GetGUID().GetCounter());
        SendRankLine(killer);
    }

    static void SendRankLine(Player* p) { KillRank::Broadcast(p); }

    void OnPlayerLogin(Player* player) override { KillRank::Broadcast(player); }   // WhGd 0:35: the line arrives right after login
    void OnPlayerLogout(Player* player) override
    {
        FlushHealing();
        std::lock_guard<std::mutex> lock(gResetMutex);
        if (gResetIn.erase(player->GetGUID().GetCounter()))
            gResetPending.store(!gResetIn.empty(), std::memory_order_relaxed);
    }
};

class amdwow_killrank_unit : public UnitScript
{
public:
    amdwow_killrank_unit() : UnitScript("amdwow_killrank_unit", true, { UNITHOOK_ON_HEAL }) { }

    void OnHeal(Unit* healer, Unit* /*receiver*/, uint32& gain) override
    {
        if (!healer || !gain)
            return;
        Player* p = healer->ToPlayer();
        if (!p)
            if (Unit* owner = healer->GetCharmerOrOwner())
                p = owner->ToPlayer();
        if (!p || Amdwow::Bots::IsBot(p))
            return;
        std::lock_guard<std::mutex> lock(gHealMutex);
        gPendingHeal[p->GetGUID().GetCounter()] += gain;
    }
};

class amdwow_killrank_world : public WorldScript
{
public:
    amdwow_killrank_world() : WorldScript("amdwow_killrank_world", { WORLDHOOK_ON_UPDATE }) { }

    void OnUpdate(uint32 diff) override
    {
        gFlushTimer += diff;
        if (gFlushTimer < 5 * MINUTE * IN_MILLISECONDS)
            return;
        gFlushTimer = 0;
        FlushHealing();
    }
};


class amdwow_killrank_reset : public PlayerScript
{
public:
    amdwow_killrank_reset() : PlayerScript("amdwow_killrank_reset", { PLAYERHOOK_ON_UPDATE }) { }

    void OnPlayerUpdate(Player* player, uint32 diff) override
    {
        if (!gResetPending.load(std::memory_order_relaxed))
            return;   // the usual case, no lock
        {
            std::lock_guard<std::mutex> lock(gResetMutex);
            if (gResetIn.empty())
                return;
            auto it = gResetIn.find(player->GetGUID().GetCounter());
            if (it == gResetIn.end())
                return;
            if (it->second > diff)
            {
                it->second -= diff;
                return;
            }
            gResetIn.erase(it);
            gResetPending.store(!gResetIn.empty(), std::memory_order_relaxed);
        }
        KillRank::Send(player, false);
    }
};

void AddAmdwowKillRankScripts()
{
    new amdwow_killrank_player();
    new amdwow_killrank_unit();
    new amdwow_killrank_world();
    new amdwow_killrank_reset();
}
