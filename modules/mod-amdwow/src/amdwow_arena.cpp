
#include "ArenaTeam.h"
#include "ArenaTeamMgr.h"
#include "Battleground.h"
#include "BattlegroundMgr.h"
#include "BattlegroundQueue.h"
#include "Chat.h"
#include "ChatCommand.h"
#include "CommandScript.h"
#include "DatabaseEnv.h"
#include "GameTime.h"
#include "Group.h"
#include "Log.h"
#include "ObjectAccessor.h"
#include "Player.h"
#include "Playerbots.h"
#include "PlayerbotAI.h"
#include "RandomPlayerbotMgr.h"
#include "ScriptMgr.h"
#include "StringFormat.h"
#include "WorldSession.h"
#include "amdwow_bots.h"
#include <algorithm>
#include <cmath>
#include <mutex>
#include <shared_mutex>
#include <unordered_map>
#include <unordered_set>

bool AmdwowDuelLabBusy(Player* p);
bool AmdwowIsTestBot(Player const* p);
bool AmdwowInBotRaid(Player const* bot);    // amdwow_botplay.cpp

namespace
{
    std::mutex gLock;
    uint32 gWanted[6] = { 0, 0, 0, 0, 0, 0 };   // by arena type (2, 3, 5): the captain low guid that may answer, 0 = anyone

    struct TypeState
    {
        uint32 groupKey = 0;                  // the real group being answered (its arena team id, or its first player's guid)
        uint32 captain = 0, since = 0;
        std::unordered_set<uint32> tried;
        uint32 picks = 0;
    };
    TypeState gState[6];
    uint32 answerSec = 40;
    uint32 tierGap = 1;
    uint32 skirmish2 = 0, skirmish3 = 0;   // skirmishes the bots keep going among themselves
    bool enabled = true;
    std::string lastLog[6];

    uint32 Now() { return uint32(GameTime::GetGameTime().count()); }

    bool Free(Player* p)
    {
        if (!p || !p->IsInWorld() || p->IsBeingTeleported() || p->GetLevel() != 80 || !p->IsAlive() || p->IsInCombat())
            return false;
        if (p->InBattleground() || Amdwow::Bots::WaitsForMatch(p) || p->duel || AmdwowDuelLabBusy(p) || AmdwowIsTestBot(p) || AmdwowInBotRaid(p))
            return false;
        PlayerbotAI* ai = GET_PLAYERBOT_AI(p);
        if (!ai || !sRandomPlayerbotMgr.IsRandomBot(p))
            return false;
        if (Player* m = ai->GetMaster(); m && m != p && !GET_PLAYERBOT_AI(m))
            return false;   // a real player's party bot stays with him
        return true;
    }

    uint32 TeamMmr(ArenaTeam* t)
    {
        uint32 sum = 0, n = 0;
        for (ArenaTeamMember const& m : t->GetMembers())
        {
            sum += m.MatchMakerRating;
            ++n;
        }
        return n ? sum / n : 0;
    }

    void Pass()
    {
        uint32 now = Now();
        uint32 want[6] = { 0, 0, 0, 0, 0, 0 };
        for (uint8 type : { ARENA_TYPE_2v2, ARENA_TYPE_3v3, ARENA_TYPE_5v5 })
        {
            TypeState& st = gState[type];
            BattlegroundQueueTypeId qt = BattlegroundMgr::BGQueueTypeId(BATTLEGROUND_AA, type);
            BattlegroundQueue& q = sBattlegroundMgr->GetBattlegroundQueue(qt);
            // the real players' rated groups waiting (not invited yet), the earliest first; and whether a bot rated group waits too
            GroupQueueInfo real{};
            bool haveReal = false, botQueued = false;
            uint32 realKey = 0;
            {
                std::shared_lock lock(*HashMapHolder<Player>::GetLock());
                for (auto const& [guid, p] : ObjectAccessor::GetPlayers())
                {
                    if (!p || !p->IsInWorld() || !p->InBattlegroundQueueForBattlegroundQueueType(qt))
                        continue;
                    GroupQueueInfo gi;
                    if (!q.GetPlayerGroupInfoData(p->GetGUID(), &gi) || !gi.IsRated || gi.IsInvitedToBGInstanceGUID)
                        continue;
                    if (GET_PLAYERBOT_AI(p) && sRandomPlayerbotMgr.IsRandomBot(p))
                    {
                        // a random bot's group, unless it is queued with a real player (his partners are random bots too)
                        bool withReal = false;
                        for (ObjectGuid g : gi.Players)
                            if (Player* o = ObjectAccessor::FindPlayer(g); o && !GET_PLAYERBOT_AI(o))
                                withReal = true;
                        if (!withReal)
                            botQueued = true;
                        continue;
                    }
                    if (GET_PLAYERBOT_AI(p))
                        continue;
                    if (!haveReal || gi.JoinTime < real.JoinTime)
                    {
                        real = gi;
                        haveReal = true;
                        realKey = gi.ArenaTeamId ? gi.ArenaTeamId : p->GetGUID().GetCounter();
                    }
                }
            }
            if (!haveReal)
            {
                st = TypeState();
                continue;
            }
            if (st.groupKey != realKey)
            {
                st = TypeState();
                st.groupKey = realKey;
            }
            if (botQueued)
            {
                if (st.captain)
                    lastLog[type] = Acore::StringFormat("{}v{}: a bot team is in the rated queue against MMR {} (picked captain {})", type, type,
                                                        real.ArenaMatchmakerRating, st.captain);
                want[type] = st.captain;
                continue;
            }
            if (st.captain && now - st.since < answerSec)
            {
                want[type] = st.captain;
                continue;
            }
            if (st.captain)
                st.tried.insert(st.captain);
            // the closest free, complete, level-80 bot team of this type
            ArenaTeam* best = nullptr;
            uint32 bestDiff = UINT32_MAX, bestMmr = 0;
            for (auto const& [id, t] : sArenaTeamMgr->GetArenaTeams())
            {
                if (!t || t->GetType() != type || id == real.ArenaTeamId || t->GetMembersSize() < type)
                    continue;
                uint32 cap = t->GetCaptain().GetCounter();
                if (st.tried.count(cap))
                    continue;
                Player* captain = ObjectAccessor::FindPlayer(t->GetCaptain());
                if (!Free(captain))
                    continue;
                uint32 free = 0;
                uint8 lo = 255, hi = 0;
                for (ArenaTeamMember const& m : t->GetMembers())
                    if (Player* mp = ObjectAccessor::FindPlayer(m.Guid); Free(mp))
                    {
                        ++free;
                        uint8 tier = Amdwow::Bots::KitVipLevel(mp);
                        lo = std::min(lo, tier);
                        hi = std::max(hi, tier);
                    }
                if (free < type)
                    continue;
                if (hi - lo > int32(tierGap))
                    continue;
                uint32 mmr = TeamMmr(t);
                uint32 diff = uint32(std::abs(int32(mmr) - int32(real.ArenaMatchmakerRating)));
                if (diff < bestDiff)
                {
                    best = t;
                    bestDiff = diff;
                    bestMmr = mmr;
                }
            }
            if (!best)
            {
                st.captain = 0;   // nobody free: the stock rule (any captain) until one is
                lastLog[type] = Acore::StringFormat("{}v{}: no free complete level-80 bot team for MMR {} ({} tried): any captain may answer",
                                                    type, type, real.ArenaMatchmakerRating, st.tried.size());
                continue;
            }
            st.captain = best->GetCaptain().GetCounter();
            st.since = now;
            ++st.picks;
            for (ArenaTeamMember const& m : best->GetMembers())   // playerbots queues nobody who still waits for a battleground
                if (Player* mp = ObjectAccessor::FindPlayer(m.Guid); Free(mp))
                    Amdwow::Bots::LeaveQueues(mp);
            want[type] = st.captain;
            lastLog[type] = Acore::StringFormat("{}v{}: real team MMR {} -> bot team '{}' MMR {} (diff {}, pick {})", type, type,
                                                real.ArenaMatchmakerRating, best->GetName(), bestMmr, bestDiff, st.picks);
            LOG_INFO("module", "AMDWoW arena: {}", lastLog[type]);
        }
        std::lock_guard l(gLock);
        for (int i = 0; i < 6; ++i)
            gWanted[i] = want[i];
    }
}

// Called by mod-playerbots (RandomPlayerbotMgr::CheckBgQueue, world thread).
uint32 AmdwowSkirmishesWanted(uint8 type) { return type == ARENA_TYPE_2v2 ? skirmish2 : type == ARENA_TYPE_3v3 ? skirmish3 : 0; }

// the patched playerbots rated-join check (map threads): may this captain's team answer the rated queue of this type now?
bool AmdwowArenaCaptainWanted(Player const* captain, uint8 arenaType, bool realPlayerQueued)
{
    if (!enabled || !realPlayerQueued || arenaType >= 6)
        return true;
    std::lock_guard l(gLock);
    return !gWanted[arenaType] || gWanted[arenaType] == captain->GetGUID().GetCounter();
}

class amdwow_arena_world : public WorldScript
{
public:
    amdwow_arena_world() : WorldScript("amdwow_arena_world", { WORLDHOOK_ON_STARTUP, WORLDHOOK_ON_UPDATE }) { }

    void OnStartup() override { Load(); }

    void OnUpdate(uint32 diff) override
    {
        timer += diff;
        if (timer < 3 * IN_MILLISECONDS)
            return;
        timer = 0;
        if (++reload >= 20)   // settings every minute
        {
            reload = 0;
            Load();
        }
        if (enabled)
            Pass();
    }

    static void Load()
    {
        if (QueryResult r = WorldDatabase.Query("SELECT name, value FROM amdwow_setting WHERE name LIKE 'botarena%'"))
            do
            {
                std::string n = r->Fetch()[0].Get<std::string>();
                int32 v = r->Fetch()[1].Get<int32>();
                if (n == "botarena_closest") enabled = v != 0;
                else if (n == "botarena_answer_sec") answerSec = uint32(std::clamp(v, 10, 600));
                else if (n == "botarena_tier_gap") tierGap = uint32(std::clamp(v, 0, 6));
                else if (n == "botarena_skirmish_2v2") skirmish2 = uint32(std::clamp(v, 0, 5));
                else if (n == "botarena_skirmish_3v3") skirmish3 = uint32(std::clamp(v, 0, 5));
            } while (r->NextRow());
    }

private:
    uint32 timer = 0, reload = 0;
};

class amdwow_arena_commandscript : public CommandScript
{
public:
    amdwow_arena_commandscript() : CommandScript("amdwow_arena_commandscript") { }

    Acore::ChatCommands::ChatCommandTable GetCommands() const override
    {
        using namespace Acore::ChatCommands;
        static ChatCommandTable root = { { "botarena", HandleStatus, SEC_GAMEMASTER, Console::Yes } };
        return root;
    }

    static bool HandleStatus(ChatHandler* handler)
    {
        handler->PSendSysMessage("Bot arena answer: closest MMR {} (answer within {} s).", enabled ? "on" : "off", answerSec);
        for (uint8 type : { 2, 3, 5 })
        {
            uint32 nTeams = 0, nComplete = 0, nFree = 0, lo = UINT32_MAX, hi = 0;
            uint32 ally = 0, horde = 0;
            for (auto const& [id, t] : sArenaTeamMgr->GetArenaTeams())
            {
                if (!t || t->GetType() != type)
                    continue;
                if (!sRandomPlayerbotMgr.IsRandomBot(t->GetCaptain().GetCounter()))
                    continue;
                ++nTeams;
                uint32 lvl80 = 0, free = 0;
                for (ArenaTeamMember const& m : t->GetMembers())
                {
                    if (Player* p = ObjectAccessor::FindPlayer(m.Guid))
                    {
                        if (p->GetLevel() == 80) ++lvl80;
                        if (Free(p)) ++free;
                    }
                }
                if (lvl80 >= type)
                {
                    ++nComplete;
                    uint32 mmr = TeamMmr(t);
                    lo = std::min(lo, mmr);
                    hi = std::max(hi, mmr);
                    if (Player* c = ObjectAccessor::FindPlayer(t->GetCaptain()))
                        (c->GetTeamId() == TEAM_ALLIANCE ? ally : horde)++;
                }
                if (free >= type)
                    ++nFree;
            }
            std::lock_guard l(gLock);
            handler->PSendSysMessage("  {}v{}: {} bot teams, {} complete at level 80 online ({} Alliance / {} Horde captains), {} free now, MMR {}-{}; answering captain {}",
                type, type, nTeams, nComplete, ally, horde, nFree, lo == UINT32_MAX ? 0 : lo, hi, gWanted[type]);
            if (!lastLog[type].empty())
                handler->PSendSysMessage("    last: {}", lastLog[type]);
        }
        return true;
    }
};

void AddAmdwowArenaScripts()
{
    new amdwow_arena_world();
    new amdwow_arena_commandscript();
}
