#include "amdwow_botlife.h"
#include "amdwow_botplay.h"
#include "amdwow_bots.h"
#include "amdwow_botsocial.h"
#include "Chat.h"
#include "ChatCommand.h"
#include "CommandScript.h"
#include "Creature.h"
#include "CreatureAI.h"
#include "DatabaseEnv.h"
#include "GameTime.h"
#include "Group.h"
#include "Guild.h"
#include "GroupMgr.h"
#include "InstanceSaveMgr.h"
#include "Log.h"
#include "Map.h"
#include "MapMgr.h"
#include "MotionMaster.h"
#include "ObjectAccessor.h"
#include "ObjectMgr.h"
#include "Player.h"
#include "Random.h"
#include "ScriptMgr.h"
#include "StringFormat.h"
#include "World.h"
#include "WorldPacket.h"
#include "WorldSession.h"
#include "Opcodes.h"
#include "PathGenerator.h"
#include "Playerbots.h"
#include "PlayerbotAI.h"
#include "RandomPlayerbotMgr.h"
#include <algorithm>
#include <cmath>
#include <deque>
#include <mutex>
#include <shared_mutex>
#include <unordered_map>
#include <unordered_set>
#include <vector>

using namespace Acore::ChatCommands;
using namespace Amdwow::BotLife;

bool AmdwowDuelLabBusy(Player* p);
bool AmdwowInCityBattle(Player const* player);   // amdwow_citybattle.cpp
bool AmdwowInBotRaid(Player const* bot);   // below
bool AmdwowIsTestBot(Player const* p);

namespace
{
    // ------------------------------------------------------------------ settings
    struct Cfg
    {
        bool raid = true, duel = true, duelPlayers = false, cb = true;
        uint32 raidMax = 2, raidPerHour = 8, raidEvery = 180, duelMax = 2, duelEvery = 20, duelChance = 35;
        uint32 raidInvitePct = 25, raidInviteCdSec = 2 * HOUR, raidGuildPct = 50;
        bool ab = true;
        uint32 abEvery = 5 * MINUTE, abRange = 260;
        uint32 abEveryMax = 8 * MINUTE, abPerBase = 2;
        uint32 abLingerMin = 60, abLingerMax = 180, abChainPct = 60, abChainRange = 150, abChainMax = 3;
        uint32 raidCorpseRunS = 240;
        uint32 abClear = 30, abSpread = 12, abHomeSec = 180;   // path clearance from other bosses (yd), landing spread (yd), walk-home cap
        uint32 abPackSec = 300, abPackCap = 10 * MINUTE, abPackMax = 25;
        uint32 abDps[7] = { 150000, 250000, 350000, 450000, 550000, 700000, 900000 };
        bool abHub = false;
        bool den = true;
        uint32 denHours = 3;
    } cfg;

    uint32 Now() { return uint32(GameTime::GetGameTime().count()); }

    struct Target { uint32 spawn; uint8 size; uint32 weight; };
    std::vector<Target> targets;
    constexpr uint32 DEN_ROW = 48644;   // Oggleflint: his target row stands for the whole Dragon's Den
    uint8 denSize = 0;                  // group size of that row, 0 = no row
    // Arathi Basin landings (amdwow_bot_spot ab_horde / ab_alliance) and the AB bosses within botraid_ab_range of each
    struct AbBase { std::string name; uint32 map; float x, y, z; TeamId team; std::vector<std::pair<uint32, uint32>> bosses; uint32 next = 0; };
    std::unordered_map<uint32, std::vector<uint32>> abPacks;   // pack leader spawn -> every spawn of its linked pack (leader first)
    std::vector<AbBase> abBases;
    std::unordered_map<uint32, uint32> abPackOf;   // AB pack member spawn -> its pack leader spawn
    std::unordered_set<uint32> abAll;              // every AB boss spawn and pack member: the obstacles a walk keeps away from

    void LoadAll()
    {
        cfg = Cfg();
        if (QueryResult r = WorldDatabase.Query("SELECT name, value FROM amdwow_setting WHERE name LIKE 'botraid%' OR name LIKE 'botduel%' OR name = 'botcb_tactics'"))
            do
            {
                std::string n = r->Fetch()[0].Get<std::string>();
                uint32 v = uint32(std::max<int32>(0, r->Fetch()[1].Get<int32>()));
                if (n == "botraid") cfg.raid = v;
                else if (n == "botraid_max") cfg.raidMax = std::min<uint32>(v, 5);
                else if (n == "botraid_per_hour") cfg.raidPerHour = v;
                else if (n == "botraid_every_sec") cfg.raidEvery = std::max<uint32>(v, 30);
                else if (n == "botduel") cfg.duel = v;
                else if (n == "botduel_players") cfg.duelPlayers = v;
                else if (n == "botduel_max") cfg.duelMax = v;
                else if (n == "botduel_every_sec") cfg.duelEvery = std::max<uint32>(v, 5);
                else if (n == "botduel_chance") cfg.duelChance = std::min<uint32>(v, 100);
                else if (n == "botcb_tactics") cfg.cb = v;
                else if (n == "botraid_invite_pct") cfg.raidInvitePct = std::min<uint32>(v, 100);
                else if (n == "botraid_invite_cd_sec") cfg.raidInviteCdSec = std::max<uint32>(v, 600);
                else if (n == "botraid_guild_pct") cfg.raidGuildPct = std::min<uint32>(v, 100);
                else if (n == "botraid_ab") cfg.ab = v;
                else if (n == "botraid_ab_every_sec") cfg.abEvery = std::max<uint32>(v, 60);
                else if (n == "botraid_ab_every_max_sec") cfg.abEveryMax = std::max<uint32>(v, 60);
                else if (n == "botraid_ab_per_base") cfg.abPerBase = std::clamp<uint32>(v, 1, 4);
                else if (n == "botraid_ab_linger_min_sec") cfg.abLingerMin = std::min<uint32>(v, 600);
                else if (n == "botraid_corpse_run_sec") cfg.raidCorpseRunS = std::min<uint32>(v, 900);
                else if (n == "botraid_ab_linger_max_sec") cfg.abLingerMax = std::min<uint32>(v, 900);
                else if (n == "botraid_ab_chain_pct") cfg.abChainPct = std::min<uint32>(v, 100);
                else if (n == "botraid_ab_chain_range") cfg.abChainRange = std::clamp<uint32>(v, 30, 400);
                else if (n == "botraid_ab_chain_max") cfg.abChainMax = std::min<uint32>(v, 10);
                else if (n == "botraid_ab_path_clear") cfg.abClear = std::min<uint32>(v, 80);
                else if (n == "botraid_ab_spread") cfg.abSpread = std::clamp<uint32>(v, 2, 30);
                else if (n == "botraid_ab_home_sec") cfg.abHomeSec = std::clamp<uint32>(v, 60, 900);
                else if (n == "botraid_ab_range") cfg.abRange = std::clamp<uint32>(v, 50, 600);
                else if (n == "botraid_ab_pack_sec") cfg.abPackSec = std::clamp<uint32>(v, 60, 600);
                else if (n == "botraid_ab_pack_cap_sec") cfg.abPackCap = std::clamp<uint32>(v, 300, 1800);
                else if (n == "botraid_ab_hub") cfg.abHub = v;
                else if (n == "botraid_den") cfg.den = v;
                else if (n == "botraid_den_hours") cfg.denHours = std::clamp<uint32>(v, 1, 168);
                else if (n == "botraid_ab_pack_max") cfg.abPackMax = std::clamp<uint32>(v, 6, 40);
                else if (n.size() == 18 && n.compare(0, 17, "botraid_ab_dps_vi") == 0 && n[17] >= '0' && n[17] <= '6') cfg.abDps[n[17] - '0'] = v;
            } while (r->NextRow());
        targets.clear();
        denSize = 0;
        if (QueryResult r = WorldDatabase.Query("SELECT spawn, size, weight FROM amdwow_bot_raid_target WHERE weight > 0"))
            do
            {
                Target t{ r->Fetch()[0].Get<uint32>(), r->Fetch()[1].Get<uint8>(), r->Fetch()[2].Get<uint32>() };
                if (t.spawn == DEN_ROW)
                    denSize = std::min<uint8>(t.size, 25);
                else if (sObjectMgr->GetCreatureData(t.spawn) && t.size >= 2)
                    targets.push_back(t);
            } while (r->NextRow());
        abBases.clear();
        abPacks.clear();
        abPackOf.clear();
        abAll.clear();
        std::unordered_map<uint32, uint32>& packOf = abPackOf;   // spawn -> its pack leader spawn
        if (QueryResult r = WorldDatabase.Query("SELECT leaderGUID, memberGUID FROM creature_formations"))
            do
            {
                uint32 l = r->Fetch()[0].Get<uint32>(), m = r->Fetch()[1].Get<uint32>();
                std::vector<uint32>& v = abPacks[l];
                if (v.empty()) v.push_back(l);
                if (m != l) v.push_back(m);
                packOf[l] = l;
                packOf[m] = l;
            } while (r->NextRow());
        if (QueryResult r = WorldDatabase.Query("SELECT name, map, x, y, z, team FROM amdwow_bot_spot WHERE name IN ('ab_horde', 'ab_alliance') AND enabled = 1"))
            do
            {
                Field* f = r->Fetch();
                AbBase b{ f[0].Get<std::string>(), f[1].Get<uint32>(), f[2].Get<float>(), f[3].Get<float>(), f[4].Get<float>(),
                          f[5].Get<uint8>() == 1 ? TEAM_HORDE : TEAM_ALLIANCE, {}, 0 };
                if (QueryResult c = WorldDatabase.Query("SELECT c.guid, c.position_x, c.position_y FROM creature c JOIN creature_template t ON t.entry = c.id "
                                                        "WHERE c.map = {} AND c.id >= 900000 AND t.`rank` >= 1", b.map))
                    do
                    {
                        float d = std::hypot(c->Fetch()[1].Get<float>() - b.x, c->Fetch()[2].Get<float>() - b.y);
                        uint32 spawn = c->Fetch()[0].Get<uint32>();
                        // a linked pack is one target, its leader: the pack comes as a whole whatever is pulled
                        if (auto pk = packOf.find(spawn); pk != packOf.end())
                        {
                            if (pk->second != spawn)
                                continue;
                        }
                        if (d <= float(cfg.abRange))
                            b.bosses.push_back({ spawn, d <= 150.f ? 2u : 1u });
                    } while (c->NextRow());
                abBases.push_back(std::move(b));
            } while (r->NextRow());
        {
            std::unordered_set<uint32> used;
            for (AbBase const& b : abBases)
                for (auto const& bw : b.bosses)
                    used.insert(bw.first);
            for (auto it = abPacks.begin(); it != abPacks.end();)
                it = used.count(it->first) ? std::next(it) : abPacks.erase(it);
            abAll = used;
            for (auto const& [l, v] : abPacks)
                abAll.insert(v.begin(), v.end());
        }
        LOG_INFO("module", "AMDWoW bot play: AB base raids {} ({} landings, every {} s, bosses {}/{}, {} linked packs, pack raids sized for {} s, max {} bots)",
                 cfg.ab ? "on" : "off", abBases.size(), cfg.abEvery,
                 abBases.size() > 0 ? abBases[0].bosses.size() : 0, abBases.size() > 1 ? abBases[1].bosses.size() : 0, abPacks.size(), cfg.abPackSec, cfg.abPackMax);
        LOG_INFO("module", "AMDWoW bot play: raids {} (max {}, {}/h, {} targets), duels {} (players {}), CB tactics {}",
                 cfg.raid ? "on" : "off", cfg.raidMax, cfg.raidPerHour, targets.size(), cfg.duel ? "on" : "off", cfg.duelPlayers ? "on" : "off",
                 cfg.cb ? "on" : "off");
        LOG_INFO("module", "AMDWoW bot play: Dragon's Den runs {} (every {} h, {} bots)", cfg.den && denSize ? "on" : "off", cfg.denHours, denSize);
    }

    // ------------------------------------------------------------------ helpers
    bool IsRandomBot(Player* p) { return p && sRandomPlayerbotMgr.IsRandomBot(p); }

    int HubOf(Player* p) { return Amdwow::Bots::HubAt(p); }

    struct Online { std::vector<Player*> bots, real; };
    Online Collect()
    {
        Online o;
        std::shared_lock lock(*HashMapHolder<Player>::GetLock());
        for (auto const& [guid, p] : ObjectAccessor::GetPlayers())
        {
            if (!p || !p->IsInWorld() || p->IsBeingTeleported())
                continue;
            if (IsRandomBot(p))
                o.bots.push_back(p);
            else if (!Amdwow::Bots::IsBot(p) && p->GetSession() && !p->GetSession()->PlayerLoading())
                o.real.push_back(p);
        }
        return o;
    }

    // idle = free for a raid or a duel: alive, out of combat, no group, not led by someone, not in an instance/battleground, not mounted
    bool Idle(Player* p)
    {
        if (!p->IsAlive() || p->IsInCombat() || p->GetGroup() || p->InBattleground() || p->InArena() || p->duel || p->IsMounted()
            || p->GetMap()->Instanceable() || p->IsNonMeleeSpellCast(false))
            return false;
        PlayerbotAI* ai = GET_PLAYERBOT_AI(p);
        return ai && (!ai->GetMaster() || ai->GetMaster() == p);
    }

    bool CanAsk(Player* bot, Player* real)
    {
        return real->IsInWorld() && !real->IsGameMaster() && real->isGMVisible() && !real->HasStealthAura() && !real->HasInvisibilityAura()
            && bot->IsInMap(real) && bot->CanSeeOrDetect(real) && !real->duel && !real->IsInCombat();
    }

    std::mutex diedLock;
    std::unordered_map<uint32, bool> diedSeen;   // raid bots that died: was a real player watching at that moment

    bool SeenAt(Player* p, float x, float y, float z)
    {
        float range = p->GetMap()->GetVisibilityRange();
        for (auto const& ref : p->GetMap()->GetPlayers())
            if (Player* o = ref.GetSource(); o && o != p && o->IsInWorld() && !Amdwow::Bots::IsBot(o) && !o->IsGameMaster()
                && o->InSamePhase(p) && o->IsWithinDist3d(x, y, z, range))
                return true;
        return false;
    }

    bool SeenByRealPlayer(Player* p)
    {
        if (!p->IsInWorld())
            return false;
        if (SeenAt(p, p->GetPositionX(), p->GetPositionY(), p->GetPositionZ()))
            return true;
        if (p->IsAlive() || !p->HasPlayerFlag(PLAYER_FLAGS_GHOST))
            return false;
        {
            std::lock_guard l(diedLock);
            if (auto it = diedSeen.find(p->GetGUID().GetCounter()); it != diedSeen.end() && it->second)
                return true;
        }
        WorldLocation body = p->GetCorpseLocation();
        return body.GetMapId() == p->GetMapId() && SeenAt(p, body.GetPositionX(), body.GetPositionY(), body.GetPositionZ());
    }

    bool TeleportUnseen(Player* p, float x, float y, float z)
    {
        return !SeenByRealPlayer(p) && !SeenAt(p, x, y, z);
    }

    // true when p is alive afterwards
    bool Revive(Player* p)
    {
        if (p->IsAlive())
            return true;
        if (SeenByRealPlayer(p))
            return false;
        p->ResurrectPlayer(0.5f);
        p->SpawnCorpseBones();
        return true;
    }

    // a party line: real group members see it, like a player's /p or /raid
    void SayParty(Player* bot, Group* g, std::string const& key, std::string const& boss)
    {
        if (!bot || !g)
            return;
        Amdwow::BotLife::SayKey(bot, Amdwow::BotLife::SAY_PARTY, key, nullptr, boss);
    }

    // ------------------------------------------------------------------ raids
    std::shared_mutex raidSetLock;
    std::unordered_set<uint32> raidMembers;   // bot guid lows in a bot raid (read from map threads by the playerbots patch)

    constexpr uint32 SEEN_WAIT_S = 5 * MINUTE;   // our choice: how long a group waits for a boss spot out of sight
    enum RaidPhase : uint8 { R_FORM, R_GO, R_ARRIVE, R_FIGHT, R_DONE, R_HOME, R_WALK };
    struct Raid
    {
        uint32 id = 0;
        Target target{};
        uint32 map = 0;
        uint32 instance = 0;
        float x = 0, y = 0, z = 0, o = 0;
        std::string bossName;
        ObjectGuid leader, boss;
        std::vector<ObjectGuid> members;   // bots, leader included
        std::vector<ObjectGuid> joined;    // real players who asked to join
        ObjectGuid::LowType groupId = 0;
        uint8 phase = R_FORM, tries = 0;
        uint32 until = 0, started = 0, pulled = 0, runUntil = 0;   // runUntil: corpse-run wait
        uint32 restUntil = 0;
        bool recruiting = false, killed = false;
        std::string end;
        // AB base raid: formed from the bots at an Arathi Basin landing, walks to a nearby AB boss, walks back after
        bool abBase = false;
        float hx = 0, hy = 0, hz = 0;
        std::vector<uint32> pack;   // linked pack spawns (leader first): the raid ends when all of them are dead
        // walk watch (re-issue a stalled walk), chained kills, the walk home
        float lx = 0, ly = 0;
        uint32 moveCheck = 0, chained = 0;
        bool homeDone = false, restSaid = false;
        std::string homeWhy;
        // Dragon's Den run; `tries` counts its wipes, `target` and `bossName` are the boss it is on
        bool den = false;
        uint8 denIdx = 0, denGone = 0, denKills = 0, denTotal = 0;   // boss of denBoss; bits of the dead ones; counts
        uint8 denAt = 0, denStep = 0;                                // node of denWay reached last; the one it walks to
        uint32 legUntil = 0, resUntil = 0, lagSince = 0;
        float bossPct = 100.f;
        std::string hold;                                            // what the group waits for
    };
    std::vector<Raid> raids;
    uint32 nextRaidId = 1, raidTimer = 0;
    std::deque<uint32> killTimes;   // game times of bot raid kills in the last hour
    uint32 raidsStarted = 0, raidKills = 0, raidWipes = 0, raidGiveUps = 0, playersJoined = 0;
    std::vector<std::string> lastRaids;   // short history for .botplay

    // join requests (whisper hook, map/session threads)
    std::mutex joinLock;
    std::unordered_set<uint64> recruitingLeaders;              // leader guid raw (under joinLock)
    std::vector<std::pair<ObjectGuid, ObjectGuid>> joinQueue;  // leader, player

    void SetMember(ObjectGuid g, bool in)
    {
        std::unique_lock l(raidSetLock);
        if (in) raidMembers.insert(g.GetCounter());
        else raidMembers.erase(g.GetCounter());
    }

    void SetRecruiting(Raid& r, bool on)
    {
        r.recruiting = on;
        std::lock_guard l(joinLock);
        if (on) recruitingLeaders.insert(r.leader.GetRawValue());
        else recruitingLeaders.erase(r.leader.GetRawValue());
    }

    Group* GroupOf(Raid const& r) { return r.groupId ? sGroupMgr->GetGroupByGUID(r.groupId) : nullptr; }

    std::string RoleOf(Player* p)
    {
        // by talents, not by the current strategies: an ungrouped healer may run "holy dps"/"ret"/"ele", and the talent
        // read does not depend on which strategies a reset left on the bot
        //
        if (PlayerbotAI::IsTank(p, true)) return "tank";
        if (PlayerbotAI::IsHeal(p, true)) return "heal";
        return "dps";
    }

    void AiRaid(Player* p, bool leader)
    {
        if (PlayerbotAI* ai = GET_PLAYERBOT_AI(p))
        {
            ai->ResetStrategies(false);
            ai->ChangeStrategy("-rpg,-new rpg,-grind,-travel,-move random,-attack tagged,-start duel,-bg,-lfg,-quest,-gather", BOT_STATE_NON_COMBAT);
            if (leader)
                ai->ChangeStrategy("+stay", BOT_STATE_NON_COMBAT);
        }
    }

    void Release(Player* p)
    {
        if (PlayerbotAI* ai = GET_PLAYERBOT_AI(p))
        {
            if (ai->GetMaster() && ai->GetMaster() != p)
                ai->SetMaster(nullptr);
            ai->ResetStrategies(false);
        }
    }

    void Log(Raid const& r, std::string const& what)
    {
        std::string s = Acore::StringFormat("#{} {} ({} bots{}): {}", r.id, r.bossName, r.members.size(),
                                            r.joined.empty() ? "" : Acore::StringFormat(" + {} players", r.joined.size()), what);
        lastRaids.push_back(s);
        if (lastRaids.size() > 8)
            lastRaids.erase(lastRaids.begin());
        LOG_INFO("module", "AMDWoW bot raid {}", s);
    }

    // Who goes home after a raid, and when: ten of them landing in the hub in the same instant would not look like players. The core
    // puts whoever is left in an instance without its group out after 60 s, so all are gone before that.
    constexpr uint32 HOME_MIN_S = 2, HOME_MAX_S = 45;   // our choice
    struct Homer { ObjectGuid guid; uint32 at; uint32 map; };
    std::vector<Homer> homers;

    void HomePass(uint32 now)
    {
        std::erase_if(homers, [now](Homer const& h)
        {
            if (now < h.at)
                return false;
            Player* p = ObjectAccessor::FindPlayer(h.guid);
            if (!p || AmdwowInBotRaid(p) || p->GetGroup() || p->duel || AmdwowInCityBattle(p))
                return true;   // gone, or something else has it by now and set it up its own way
            Release(p);   // only now: free again inside an instance it would go and pull something
            if (p->IsInWorld() && p->IsAlive() && !p->IsBeingTeleported() && p->GetMapId() == h.map)
                Amdwow::Bots::SendHome(p->GetMapId(), p->GetPositionX(), p->GetPositionY(), p->GetPositionZ(), 0.5f);   // this bot only
            return true;
        });
    }

    // ends a raid: lines already said; disband, free the bots, send them home a little later each
    void StartHome(Raid& r, Player* leader, std::string const& why);

    void Finish(Raid& r, std::string const& why)
    {
        if (r.abBase && !r.homeDone && r.phase != R_HOME)
        {
            Player* leader = ObjectAccessor::FindPlayer(r.leader);
            Group* g = GroupOf(r);
            if (leader && g && leader->GetGroup() == g && leader->IsInWorld() && !leader->IsBeingTeleported()
                && leader->GetMapId() == r.map && leader->GetExactDist2d(r.hx, r.hy) > 12.f)
            {
                StartHome(r, leader, why);
                return;
            }
            r.homeDone = true;
        }
        SetRecruiting(r, false);
        r.end = why;
        Log(r, why);
        if (r.den)
            LOG_INFO("module", "Dragon's Den run: {} of {} bosses in {} min, {} wipes", r.denKills, r.denTotal, (Now() - r.started + 30) / MINUTE, r.tries);
        Group* g = GroupOf(r);
        for (ObjectGuid m : r.members)
        {
            SetMember(m, false);
            Player* p = ObjectAccessor::FindPlayer(m);
            if (!p)
                continue;
            if (p->GetGroup() && p->GetGroup() == g)
                p->RemoveFromGroup();
            bool alive = Revive(p);
            p->CombatStop(true);
            bool const goes = alive && p->IsInWorld() && !p->IsBeingTeleported();
            if (goes && !r.abBase)
            {
                homers.push_back({ m, Now() + urand(HOME_MIN_S, HOME_MAX_S), p->GetMapId() });
                continue;
            }
            Release(p);
            if (!goes)
                continue;   // dead in a real player's sight: its own corpse run (botrelease), then its normal errands
            if (r.abBase)
            {
                float a = frand(0.f, 2 * float(M_PI)), d = frand(2.f, float(cfg.abSpread));
                float tx = r.hx + d * std::cos(a), ty = r.hy + d * std::sin(a), tz = r.hz;
                auto onFloor = [&](float x, float y)
                {
                    float h = p->GetMap()->GetHeight(p->GetPhaseMask(), x, y, r.hz + 2.f, true, 4.f);
                    return h > INVALID_HEIGHT && std::fabs(h - r.hz) <= 1.f;
                };
                bool ok = onFloor(tx, ty) && onFloor(tx + 1.f, ty) && onFloor(tx - 1.f, ty) && onFloor(tx, ty + 1.f) && onFloor(tx, ty - 1.f);
                auto los = [&](float x1, float y1, float x2, float y2)
                {
                    return p->GetMap()->isInLineOfSight(x1, y1, r.hz + 1.5f, x2, y2, r.hz + 1.5f, p->GetPhaseMask(), LINEOFSIGHT_ALL_CHECKS,
                                                        VMAP::ModelIgnoreFlags::Nothing);
                };
                ok = ok && los(r.hx, r.hy, tx, ty) && los(tx, ty, tx + 1.f, ty) && los(tx, ty, tx - 1.f, ty) && los(tx, ty, tx, ty + 1.f)
                     && los(tx, ty, tx, ty - 1.f);
                if (ok)
                {
                    float len = std::hypot(tx - r.hx, ty - r.hy), last = r.hz;
                    for (float st = 1.f; ok && st < len; st += 1.f)
                    {
                        float h = p->GetMap()->GetHeight(p->GetPhaseMask(), r.hx + (tx - r.hx) * st / len, r.hy + (ty - r.hy) * st / len,
                                                         r.hz + 2.f, true, 4.f);
                        ok = h > INVALID_HEIGHT && std::fabs(h - r.hz) <= 1.f && std::fabs(h - last) < 0.7f;
                        last = h;
                    }
                }
                if (ok)
                    tz = p->GetMap()->GetHeight(p->GetPhaseMask(), tx, ty, r.hz + 2.f, true, 4.f);
                else
                    tx = r.hx + frand(-1.f, 1.f), ty = r.hy + frand(-1.f, 1.f), tz = r.hz;   // no clean floor there: the landing point itself
                PlayerbotAI* ai = GET_PLAYERBOT_AI(p);
                p->GetMotionMaster()->Clear();
                if (p->GetExactDist2d(r.hx, r.hy) <= 40.f || (ai && ai->HasPlayerNearby(150.0f)))
                    p->GetMotionMaster()->MovePoint(0, tx, ty, tz, FORCED_MOVEMENT_NONE, 0.f, 0.f, false);
                else
                    p->NearTeleportTo(tx, ty, tz + 0.5f, frand(0.f, 2 * float(M_PI)));
                if (ai)
                    ai->SetNextCheckDelay(urand(10, 20) * IN_MILLISECONDS);   // let the short walk finish before the AI picks an errand
            }
        }
        if (Group* g2 = GroupOf(r))   // only real players left (or nobody): let the group go
            if (g2->GetMembersCount() <= 1)
                g2->Disband();
        r.groupId = 0;
        r.phase = R_DONE;
    }

    bool BossFree(Target const& t, std::vector<Player*> const& real)
    {
        for (Raid const& r : raids)
            if (r.target.spawn == t.spawn)
                return false;
        CreatureData const* d = sObjectMgr->GetCreatureData(t.spawn);
        if (!d)
            return false;
        MapEntry const* me = sMapStore.LookupEntry(d->mapid);
        if (!me)
            return false;
        if (me->Instanceable())
            return true;   // a fresh instance for the bots, never the player's
        for (Player* p : real)
            if (p->GetMapId() == d->mapid && p->GetExactDist(d->posX, d->posY, d->posZ) < 150.f)
                return false;
        Map* m = sMapMgr->FindBaseMap(d->mapid);
        if (!m)
            return false;
        if (m->GetCreatureRespawnTime(t.spawn) > GameTime::GetGameTime().count())
            return false;   // killed, waiting for its respawn
        auto range = m->GetCreatureBySpawnIdStore().equal_range(t.spawn);
        for (auto it = range.first; it != range.second; ++it)
            if (it->second->IsInWorld())
                return it->second->IsAlive() && !it->second->IsInCombat();
        return true;   // grid not loaded: the boss is there (respawned) when the bots arrive, checked again on arrival
    }

    // now and then the leader invites one real player standing near it (a normal party invite he can decline).
    // Same faction, idle, not grouped, visible; one invite per player per botraid_invite_cd_sec (2 h); botraid_invite_pct (25 %).
    std::unordered_map<uint32, uint32> raidInvited;   // player guid low -> next allowed time
    uint32 raidInvitesSent = 0;

    void InviteNearby(Online const& o, Player* leader, Group* g, std::string const& boss)
    {
        if (!g || g->IsFull() || urand(0, 99) >= cfg.raidInvitePct)
            return;
        uint32 now = Now();
        for (Player* pl : o.real)
        {
            if (pl->GetTeamId() != leader->GetTeamId() || pl->GetGroup() || !pl->IsAlive() || !CanAsk(leader, pl)
                || leader->GetDistance(pl) > 40.f || pl->GetLevel() < 80 || now < raidInvited[pl->GetGUID().GetCounter()])
                continue;
            raidInvited[pl->GetGUID().GetCounter()] = now + cfg.raidInviteCdSec;
            WorldPacket p(CMSG_GROUP_INVITE, 10 + pl->GetName().size());
            p << pl->GetName();
            p << uint32(0);
            leader->GetSession()->HandleGroupInviteOpcode(p);
            Amdwow::BotLife::WhisperKey(leader, pl, "raid_invite", boss);
            ++raidInvitesSent;
            LOG_INFO("module", "AMDWoW bot raid: {} invited {} ({})", leader->GetName(), pl->GetName(), boss);
            return;   // one player a raid
        }
    }

    bool StartRaid(Online const& o, uint32 forceSpawn = 0, std::string* why = nullptr)
    {
        auto fail = [&](char const* s) { if (why) *why = s; return false; };
        // target
        std::vector<Target const*> pool;
        uint32 sum = 0;
        for (Target const& t : targets)
            if ((!forceSpawn || t.spawn == forceSpawn) && BossFree(t, o.real))
            {
                pool.push_back(&t);
                sum += forceSpawn ? 1 : t.weight;
            }
        if (pool.empty() || !sum)
            return fail("no free boss in amdwow_bot_raid_target");
        Target const* t = pool.back();
        uint32 roll = urand(0, sum - 1);
        for (Target const* c : pool)
        {
            uint32 w = forceSpawn ? 1 : c->weight;
            if (roll < w) { t = c; break; }
            roll -= w;
        }
        CreatureData const* d = sObjectMgr->GetCreatureData(t->spawn);
        CreatureTemplate const* ct = sObjectMgr->GetCreatureTemplate(d->id);
        MapEntry const* me = sMapStore.LookupEntry(d->mapid);
        std::vector<Player*> cands;
        for (Player* p : o.bots)
            if (p->GetLevel() >= 80 && HubOf(p) >= 0 && Idle(p))
                cands.push_back(p);
        if (cands.empty())
            return fail("no idle level-80 bot at a hub");
        Player* leader = nullptr;
        uint32 best = 0;
        for (Player* p : cands)
        {
            static uint32 const w[PERS_COUNT] = { 3, 4, 6, 3, 1 };
            uint32 s = w[PersonalityOf(p)] * 10 + urand(0, 25);
            if (Guild* g = p->GetGuild())
                if (Guild::Member const* m = g->GetMember(p->GetGUID()); m && m->GetRankId() <= GR_OFFICER)
                    s += 15;
            if (s > best) { best = s; leader = p; }
        }
        TeamId team = leader->GetTeamId();
        uint32 guildId = leader->GetGuildId();
        uint8 size = t->size;
        // members: same faction, same hub first, same guild first; 1 tank + 1 healer per 5
        std::vector<Player*> tanks, heals, dps;
        int hub = HubOf(leader);
        for (Player* p : o.bots)
        {
            if (p == leader || p->GetTeamId() != team || p->GetLevel() < 80 || !Idle(p))
                continue;
            std::string role = RoleOf(p);
            (role == "tank" ? tanks : role == "heal" ? heals : dps).push_back(p);
        }
        auto score = [&](Player* p) { return (guildId && p->GetGuildId() == guildId ? 2 : 0) + (HubOf(p) == hub ? 1 : 0); };
        for (auto* v : { &tanks, &heals, &dps })
        {
            Acore::Containers::RandomShuffle(*v);
            std::stable_sort(v->begin(), v->end(), [&](Player* a, Player* b) { return score(a) > score(b); });
        }
        std::vector<Player*> team5{ leader };
        std::string leaderRole = RoleOf(leader);
        uint32 wantTank = std::max<uint32>(1, size / 10 + (size > 5 ? 1 : 0)), wantHeal = std::max<uint32>(1, size / 5);
        auto take = [&](std::vector<Player*>& from, uint32 n)
        {
            for (uint32 i = 0; i < n && !from.empty() && team5.size() < size; ++i)
            {
                team5.push_back(from.front());
                from.erase(from.begin());
            }
        };
        take(tanks, wantTank - (leaderRole == "tank" ? 1 : 0));
        take(heals, wantHeal - (leaderRole == "heal" ? 1 : 0));
        take(dps, size);
        take(tanks, size);
        take(heals, size);
        if (team5.size() < std::max<uint32>(3, size * 4 / 5))
            return fail("not enough idle level-80 bots of one faction");

        Group* g = new Group();
        if (!g->Create(leader))
        {
            delete g;
            return fail("group create failed");
        }
        sGroupMgr->AddGroup(g);
        if (size > 5 || me->IsRaid())
            g->ConvertToRaid();
        Raid r;
        r.id = nextRaidId++;
        r.target = *t;
        r.map = d->mapid;
        // stand 25 yd in front of the spawn, facing it
        r.x = d->posX + 25.f * std::cos(d->orientation);
        r.y = d->posY + 25.f * std::sin(d->orientation);
        r.z = d->posZ + 1.f;
        r.o = d->orientation + float(M_PI);
        r.bossName = ct ? ct->Name : "the boss";
        r.leader = leader->GetGUID();
        r.groupId = g->GetGUID().GetCounter();
        r.started = Now();
        for (Player* p : team5)
        {
            if (p != leader && !g->AddMember(p))
                continue;
            r.members.push_back(p->GetGUID());
            SetMember(p->GetGUID(), true);
            Amdwow::Bots::LeaveQueues(p);
            if (PlayerbotAI* ai = GET_PLAYERBOT_AI(p))
                if (p != leader)
                    ai->SetMaster(leader);
            AiRaid(p, p == leader);
        }
        r.phase = R_FORM;
        r.until = Now() + urand(40, 70);   // members walk over to the leader (playerbots follow their master)
        SetRecruiting(r, true);
        ++raidsStarted;
        bool realOfFaction = std::any_of(o.real.begin(), o.real.end(), [&](Player* p) { return p->GetTeamId() == team; });
        if (realOfFaction)
            Amdwow::BotLife::SayKey(leader, Amdwow::BotLife::SAY_GENERAL, "raid_lfg", nullptr, r.bossName);
        if (leader->GetGuild() && urand(0, 99) < cfg.raidGuildPct)
            Amdwow::BotLife::SayKey(leader, Amdwow::BotLife::SAY_GUILD, "raid_guild", nullptr, r.bossName);
        InviteNearby(o, leader, g, r.bossName);
        raids.push_back(std::move(r));
        Log(raids.back(), Acore::StringFormat("formed by {} at hub {}, size {}", leader->GetName(), hub, raids.back().members.size()));
        return true;
    }

    Creature* LiveBoss(Player* p, uint32 spawn);
    void Pull(Raid& r, Player* leader, Creature* boss);

    // the stand point 25 yd from a boss on the side it is walked to from (fx, fy)
    void AbStand(Creature* boss, float fx, float fy, float& x, float& y, float& z, float& o)
    {
        float ang = std::atan2(fy - boss->GetPositionY(), fx - boss->GetPositionX());
        x = boss->GetPositionX() + 25.f * std::cos(ang);
        y = boss->GetPositionY() + 25.f * std::sin(ang);
        z = boss->GetPositionZ();
        float gz = boss->GetMap()->GetHeight(boss->GetPhaseMask(), x, y, z + 5.f, true, 15.f);
        if (gz > INVALID_HEIGHT)
            z = gz;
        o = ang + float(M_PI);
    }

    // A walk to an AB boss can stall ~15 yd from ANOTHER boss on the way (Tyre,
    // Headless Horseman 2): it pulls the leader, the leader stands fighting it, the walk never goes on. A real group picks a boss
    // it can reach without running through another one. Returns the first other live, idle AB boss (or pack mob) within
    // botraid_ab_path_clear yd of the navmesh path, or nullptr when the way is clear. *noPath: the navmesh has no way there.
    Creature* AbPathBlocker(Player* src, float fx, float fy, float fz, float tx, float ty, float tz,
                            uint32 target, std::vector<uint32> const& ownPack, bool* noPath = nullptr)
    {
        if (noPath)
            *noPath = false;
        std::vector<Creature*> obst;
        for (uint32 sp : abAll)
        {
            if (sp == target || std::find(ownPack.begin(), ownPack.end(), sp) != ownPack.end())
                continue;
            if (Creature* c = LiveBoss(src, sp); c && c->IsAlive() && !c->IsInCombat())
                obst.push_back(c);
        }
        float clear = float(cfg.abClear);
        float sx = fx, sy = fy, sz = fz;
        for (int hop = 0; hop < 8; ++hop)
        {
            PathGenerator path(src);
            path.CalculatePath(sx, sy, sz, tx, ty, tz, false);
            Movement::PointsArray const& pts = path.GetPath();
            if (pts.empty() || (path.GetPathType() & PATHFIND_NOPATH))
            {
                if (noPath) *noPath = true;
                return nullptr;
            }
            for (size_t i = 0; i < pts.size(); ++i)
            {
                // the points of a path can be far apart on open ground: check every 5 yd along each leg
                G3D::Vector3 a = i ? pts[i - 1] : pts[0], b = pts[i];
                float len = std::hypot(b.x - a.x, b.y - a.y);
                int steps = std::max(1, int(len / 5.f));
                for (int k = 0; k <= steps; ++k)
                {
                    float t = float(k) / float(steps);
                    float px = a.x + (b.x - a.x) * t, py = a.y + (b.y - a.y) * t, pz = a.z + (b.z - a.z) * t;
                    for (Creature* c : obst)
                        if (std::hypot(c->GetPositionX() - px, c->GetPositionY() - py) < clear && std::fabs(c->GetPositionZ() - pz) < 15.f)
                            return c;
                }
            }
            G3D::Vector3 const& end = pts.back();
            if (std::hypot(end.x - tx, end.y - ty) <= 4.f)
                return nullptr;
            if (!(path.GetPathType() & (PATHFIND_INCOMPLETE | PATHFIND_SHORT)) || std::hypot(end.x - sx, end.y - sy) < 3.f)
            {
                if (noPath) *noPath = true;
                return nullptr;
            }
            sx = end.x; sy = end.y; sz = end.z;
        }
        if (noPath) *noPath = true;
        return nullptr;
    }

    // a walk that stopped (playerbot actions such as a buff or eating stop the walk, isMoving() alone missed that): walk on
    void AbWalk(Raid& r, Player* leader, float x, float y, float z, uint32 now, bool force = false)
    {
        if (force || now - r.moveCheck >= 4)
        {
            bool stalled = std::hypot(leader->GetPositionX() - r.lx, leader->GetPositionY() - r.ly) < 1.5f;
            if (force || stalled)
            {
                leader->GetMotionMaster()->Clear();
                leader->GetMotionMaster()->MovePoint(0, x, y, z);
            }
            r.lx = leader->GetPositionX();
            r.ly = leader->GetPositionY();
            r.moveCheck = now;
        }
    }

    // AB boss (or pack mob) that is fighting one of the raid, not the raid's own target: what pulled the group on the way
    Creature* AbAttacker(Raid const& r, Player* leader)
    {
        for (ObjectGuid m : r.members)
            if (Player* p = ObjectAccessor::FindPlayer(m); p && p->IsInMap(leader) && p->IsInCombat())
                for (Unit* u : p->getAttackers())
                    if (Creature* c = u->ToCreature(); c && c->IsAlive() && abAll.count(c->GetSpawnId()))
                        return c;
        return nullptr;
    }

    // the raid's target becomes this boss (its whole pack when it is a pack mob)
    void AbRetarget(Raid& r, Creature* c, float fromX, float fromY)
    {
        uint32 sp = c->GetSpawnId();
        r.pack.clear();
        if (auto pk = abPackOf.find(sp); pk != abPackOf.end())
            if (auto it = abPacks.find(pk->second); it != abPacks.end())
                r.pack = it->second;
        r.target.spawn = r.pack.empty() ? sp : r.pack.front();
        r.bossName = c->GetName();
        r.boss = c->GetGUID();
        r.killed = false;
        r.tries = 0;
        AbStand(c, fromX, fromY, r.x, r.y, r.z, r.o);
    }

    // AB base raid: 3-5 idle bots at an Arathi Basin landing (at least one healer, a tank if there is one) walk to a free AB boss
    // within botraid_ab_range, fight it with the raid code above (pull, one retry after a wipe, 8 min cap) and go back to the landing.
    // Never one bot alone. Skips a boss that is dead, in combat, already targeted or has a real player within 150 yd (players first).
    bool StartAbBaseRaid(Online const& o, AbBase& b, std::string* why = nullptr, int want = 0)   // want: 0 any, 1 packs only, 2 single bosses only
    {
        auto fail = [&](char const* s) { if (why) *why = s; return false; };
        std::vector<Player*> tanks, heals, dps;      // idle at the landing
        std::vector<Player*> rTanks, rHeals, rDps;   // reserve for a pack raid: elsewhere on the AB map, Arathi Highlands, the hub (setting)
        Player* any = nullptr;
        auto idle = [&](Player* p)
        {
            if (!p->IsAlive() || p->IsInCombat() || p->GetGroup() || p->duel || p->IsNonMeleeSpellCast(false) || p->IsBeingTeleported())
                return false;
            PlayerbotAI* ai = GET_PLAYERBOT_AI(p);
            return ai && (!ai->GetMaster() || ai->GetMaster() == p) && !AmdwowDuelLabBusy(p);
        };
        for (Player* p : o.bots)
        {
            if (p->GetTeamId() != b.team || p->GetLevel() < 80 || p->GetMapId() != b.map || p->GetExactDist2d(b.x, b.y) > 40.f)
                continue;
            if (p->IsMounted() || !idle(p))
                continue;
            if (any && !p->IsInMap(any))   // one instance of the map
                continue;
            any = p;
            std::string role = RoleOf(p);
            (role == "tank" ? tanks : role == "heal" ? heals : dps).push_back(p);
        }
        for (Player* p : o.bots)
        {
            if (p->GetTeamId() != b.team || p->GetLevel() < 80 || !idle(p))
                continue;
            bool onMap = p->GetMapId() == b.map && p->GetExactDist2d(b.x, b.y) > 40.f;
            if (onMap && any && !p->IsInMap(any))
                continue;
            bool highlands = p->GetMapId() == 0 && p->GetZoneId() == 45;
            bool hub = cfg.abHub && HubOf(p) >= 0;
            if (!onMap && !highlands && !hub)
                continue;
            PlayerbotAI* ai = GET_PLAYERBOT_AI(p);
            if (!onMap && ai->HasPlayerNearby(150.0f))   // never let a real player see a bot blink away
                continue;
            if (!any && onMap)
                any = p;
            std::string role = RoleOf(p);
            (role == "tank" ? rTanks : role == "heal" ? rHeals : rDps).push_back(p);
        }
        if (!any)
            return fail("no idle bot of that faction in the AB map");
        if (want != 1 && heals.empty() && rTanks.empty() && rHeals.empty() && rDps.empty())
            return fail("no idle healer at the landing");
        if (want != 1 && tanks.size() + heals.size() + dps.size() < 3 && rTanks.size() + rHeals.size() + rDps.size() == 0)
            return fail("fewer than 3 idle bots at the landing");
        // the boss: a single boss, or the leader of a linked pack (the whole pack must be alive-or-dead, free and out of combat)
        auto playerNear = [&](Creature* c)
        {
            for (auto const& ref : any->GetMap()->GetPlayers())
                if (Player* pl = ref.GetSource(); pl && !Amdwow::Bots::IsBot(pl) && pl->GetExactDist(c) < 150.f)
                    return true;
            return false;
        };
        struct Pick { Creature* c; uint32 w; uint64 hp; };
        std::vector<Pick> pool;
        uint32 sum = 0, blocked = 0, noWay = 0;
        for (auto const& [spawn, w] : b.bosses)
        {
            if (std::any_of(raids.begin(), raids.end(), [&](Raid const& r) { return r.target.spawn == spawn && r.phase != R_DONE; }))
                continue;
            if ((want == 1 && !abPacks.count(spawn)) || (want == 2 && abPacks.count(spawn)))
                continue;
            Creature* c = LiveBoss(any, spawn);
            if (!c || !c->IsAlive() || c->IsInCombat() || playerNear(c))
                continue;
            uint64 hp = c->GetMaxHealth();
            if (auto pk = abPacks.find(spawn); pk != abPacks.end())
            {
                bool ok = true;
                hp = 0;
                for (uint32 m : pk->second)
                    if (Creature* mc = LiveBoss(any, m); mc && mc->IsAlive())
                    {
                        if (mc->IsInCombat() || playerNear(mc)) { ok = false; break; }
                        hp += mc->GetMaxHealth();
                    }
                if (!ok)
                    continue;
            }
            // only a boss the group can walk to without running past another one (see AbPathBlocker)
            {
                float sx, sy, sz, so;
                AbStand(c, b.x, b.y, sx, sy, sz, so);
                bool noPath = false;
                auto pk = abPacks.find(spawn);
                if (AbPathBlocker(any, b.x, b.y, b.z, sx, sy, sz, spawn, pk != abPacks.end() ? pk->second : std::vector<uint32>(), &noPath))
                {
                    ++blocked;
                    continue;
                }
                if (noPath)
                {
                    ++noWay;
                    continue;
                }
            }
            pool.push_back({ c, w, hp });
            sum += w;
        }
        if (pool.empty())
        {
            static std::string msg;
            msg = Acore::StringFormat("no free AB boss near the landing (grid not loaded, dead, busy, a player near; {} behind another boss, {} without a navmesh path)", blocked, noWay);
            return fail(msg.c_str());
        }
        uint32 roll = urand(0, sum - 1);
        Pick pick = pool.back();
        for (Pick const& pc : pool)
        {
            if (roll < pc.w) { pick = pc; break; }
            roll -= pc.w;
        }
        Creature* boss = pick.c;
        auto packIt = abPacks.find(boss->GetSpawnId());
        bool isPack = packIt != abPacks.end();
        for (auto* v : { &tanks, &heals, &dps, &rTanks, &rHeals, &rDps })
            Acore::Containers::RandomShuffle(*v);
        std::vector<Player*> team;
        uint64 teamDps = 0, needDps = 0;
        auto dpsOf = [&](Player* p, int role) -> uint64
        {
            uint64 d = cfg.abDps[std::min<uint8>(Amdwow::Bots::KitVipLevel(p), 6)];
            return role == 0 ? d * 6 / 10 : role == 1 ? d * 15 / 100 : d;
        };
        if (!isPack)
        {
            if (heals.empty())
                return fail("no idle healer at the landing");
            if (tanks.size() + heals.size() + dps.size() < 3)
                return fail("fewer than 3 idle bots at the landing");
            team.push_back(heals.front());
            heals.erase(heals.begin());
            if (!tanks.empty()) { team.push_back(tanks.front()); tanks.erase(tanks.begin()); }
            for (auto* v : { &dps, &heals, &tanks })
                for (Player* p : *v)
                    if (team.size() < 5)
                        team.push_back(p);
        }
        else
        {
            // sized from the pack: enough damage to kill it in botraid_ab_pack_sec, 2 tanks if there are, a healer per 5 bots (min 2)
            needDps = pick.hp / cfg.abPackSec;
            // the landing's bots first, then the reserve
            tanks.insert(tanks.end(), rTanks.begin(), rTanks.end());
            heals.insert(heals.end(), rHeals.begin(), rHeals.end());
            dps.insert(dps.end(), rDps.begin(), rDps.end());
            std::vector<Player*> tk, hl;
            for (size_t i = 0; i < tanks.size() && tk.size() < 2; ++i) tk.push_back(tanks[i]);
            for (Player* p : tk) { team.push_back(p); teamDps += dpsOf(p, 0); }
            size_t di = 0, hi = 0;
            auto healsNeeded = [&]() { return std::max<size_t>(2, (team.size() + 4) / 5); };
            while (team.size() < cfg.abPackMax)
            {
                if (hl.size() < healsNeeded() && hi < heals.size()) { hl.push_back(heals[hi]); team.push_back(heals[hi]); teamDps += dpsOf(heals[hi], 1); ++hi; continue; }
                if (teamDps >= needDps)
                    break;
                if (di < dps.size()) { team.push_back(dps[di]); teamDps += dpsOf(dps[di], 2); ++di; continue; }
                if (tk.size() < tanks.size()) { Player* p = tanks[tk.size()]; tk.push_back(p); team.push_back(p); teamDps += dpsOf(p, 0); continue; }
                if (hi < heals.size()) { team.push_back(heals[hi]); teamDps += dpsOf(heals[hi], 1); ++hi; continue; }
                break;
            }
            if (teamDps < needDps || hl.size() < 2)
                return fail(Acore::StringFormat("pack {} too strong for the idle bots: needs {}k dps for {} s, the {} idle bots bring {}k, healers {}",
                                                boss->GetName(), needDps / 1000, cfg.abPackSec, team.size(), teamDps / 1000, hl.size()).c_str());
            if (!tk.empty() && team.front() != tk.front())
                std::iter_swap(team.begin(), std::find(team.begin(), team.end(), tk.front()));
            // keep the "tank second" layout of the single-boss raid: leader = team[1]
            if (team.size() > 1)
                std::swap(team[0], team[1]);
        }
        // the tank (or the first dps) leads, the healer follows it
        Player* leader = team.size() > 1 ? team[1] : team[0];
        Group* g = new Group();
        if (!g->Create(leader))
        {
            delete g;
            return fail("group create failed");
        }
        sGroupMgr->AddGroup(g);
        if (team.size() > 5)
            g->ConvertToRaid();
        CreatureData const* d = sObjectMgr->GetCreatureData(boss->GetSpawnId());
        Raid r;
        r.id = nextRaidId++;
        r.target = Target{ boss->GetSpawnId(), uint8(std::min<size_t>(team.size(), 40)), 1 };
        if (isPack)
            r.pack = packIt->second;
        r.map = b.map;
        // stand 25 yd from the boss on the landing's side (the boss faces anywhere; the landing side is the walked side)
        AbStand(boss, b.x, b.y, r.x, r.y, r.z, r.o);
        r.bossName = boss->GetName();
        r.leader = leader->GetGUID();
        r.groupId = g->GetGUID().GetCounter();
        r.started = Now();
        r.abBase = true;
        r.hx = b.x; r.hy = b.y; r.hz = b.z;
        (void)d;
        uint32 recruits = 0;
        for (Player* p : team)
        {
            if (p != leader && !g->AddMember(p))
                continue;
            if (p->GetMapId() != b.map || p->GetExactDist2d(b.x, b.y) > 40.f)
            {
                // a reserve bot: to the landing (at the landing's own height: the AB floors are not in the base map's height data)
                float a = frand(0.f, 2 * float(M_PI)), dd = frand(0.f, 2.f);
                if (p->IsMounted())
                    p->Dismount();
                p->GetMotionMaster()->Clear();
                p->TeleportTo(b.map, b.x + dd * std::cos(a), b.y + dd * std::sin(a), b.z + 0.5f, a);
                ++recruits;
            }
            r.members.push_back(p->GetGUID());
            SetMember(p->GetGUID(), true);
            Amdwow::Bots::LeaveQueues(p);
            if (PlayerbotAI* ai = GET_PLAYERBOT_AI(p))
                if (p != leader)
                    ai->SetMaster(leader);
            AiRaid(p, false);   // the leader walks: no "stay"
        }
        if (r.members.size() < 3)
        {
            r.phase = R_FORM;
            raids.push_back(std::move(r));
            Finish(raids.back(), "group too small after invites");
            return fail("group too small after invites");
        }
        r.phase = R_FORM;
        r.until = Now() + (recruits ? 20 : 8);   // a moment to group up and buff (and for the reserve to arrive)
        ++raidsStarted;
        raids.push_back(std::move(r));
        if (isPack)
            Log(raids.back(), Acore::StringFormat("AB base PACK raid from {} led by {}, {} bots ({} from the reserve) on {} pack mobs, pack HP {}M, estimated {}k of {}k dps needed",
                b.name, leader->GetName(), raids.back().members.size(), recruits, raids.back().pack.size(), pick.hp / 1000000, teamDps / 1000, needDps / 1000));
        else
            Log(raids.back(), Acore::StringFormat("AB base raid from {} led by {}, {} bots", b.name, leader->GetName(), raids.back().members.size()));
        return true;
    }

    void HandleJoins()
    {
        std::vector<std::pair<ObjectGuid, ObjectGuid>> q;
        {
            std::lock_guard l(joinLock);
            q.swap(joinQueue);
        }
        for (auto const& [lg, pg] : q)
        {
            Player* leader = ObjectAccessor::FindPlayer(lg);
            Player* p = ObjectAccessor::FindPlayer(pg);
            if (!leader || !p)
                continue;
            auto it = std::find_if(raids.begin(), raids.end(), [&](Raid const& r) { return r.leader == lg && r.recruiting; });
            Group* g = it != raids.end() ? GroupOf(*it) : nullptr;
            if (!g || p->GetTeamId() != leader->GetTeamId())
            {
                Amdwow::BotLife::WhisperKey(leader, p, "raid_join_no", it != raids.end() ? it->bossName : "");
                continue;
            }
            if (p->GetGroup() || g->IsFull())
            {
                Amdwow::BotLife::WhisperKey(leader, p, p->GetGroup() ? "raid_join_grouped" : "raid_join_full", it->bossName);
                continue;
            }
            if (!g->AddMember(p))
                continue;
            it->joined.push_back(pg);
            ++playersJoined;
            Amdwow::BotLife::WhisperKey(leader, p, "raid_join_ok", it->bossName);
            Log(*it, Acore::StringFormat("{} joined", p->GetName()));
        }
    }

    Creature* LiveBoss(Player* p, uint32 spawn)
    {
        auto range = p->GetMap()->GetCreatureBySpawnIdStore().equal_range(spawn);
        for (auto it = range.first; it != range.second; ++it)
            if (it->second->IsInWorld())
                return it->second;
        return nullptr;
    }

    Player* RaidAnchor(Raid& r)
    {
        auto on = [&](Player* p) { return p && p->IsInWorld() && p->GetMapId() == r.map && !p->IsBeingTeleportedFar()
                                          && (!r.instance || p->GetInstanceId() == r.instance); };
        if (Player* l = ObjectAccessor::FindPlayer(r.leader); on(l))
            return l;
        for (ObjectGuid m : r.members)
            if (Player* p = ObjectAccessor::FindPlayer(m); on(p))
                return p;
        for (ObjectGuid pg : r.joined)
            if (Player* p = ObjectAccessor::FindPlayer(pg); on(p))
                return p;
        return nullptr;
    }

    bool PullIfEngaged(Raid& r, Player* leader)
    {
        Player* anchor = RaidAnchor(r);
        Creature* boss = anchor ? LiveBoss(anchor, r.target.spawn) : nullptr;
        if (!boss || !boss->IsAlive() || !boss->IsInCombat())
            return false;
        for (ObjectGuid m : r.members)
            if (Player* p = ObjectAccessor::FindPlayer(m); p && p->IsInMap(boss) && (p->IsInCombatWith(boss) || boss->GetVictim() == p))
            {
                Pull(r, leader->IsAlive() && leader->IsInMap(boss) ? leader : p, boss);
                return true;
            }
        return false;
    }

    void Pull(Raid& r, Player* leader, Creature* boss)
    {
        Player* tank = leader;
        std::vector<Player*> all;
        for (ObjectGuid m : r.members)
            if (Player* p = ObjectAccessor::FindPlayer(m); p && p->IsInMap(leader) && p->GetExactDist(leader) < 60.f)
            {
                all.push_back(p);
                if (tank == leader && RoleOf(p) == "tank")
                    tank = p;
            }
        for (Player* p : all)
        {
            bool seen = r.den || SeenByRealPlayer(p);   // the Den run gets nothing for free
            if (r.den ? !p->IsAlive() : !Revive(p))
                continue;   // dead in a real player's sight, it comes back by its own corpse run / res and joins late
            if (!seen)      // the top-up at the pull only out of sight; in sight the bots rested and ate (R_ARRIVE)
            {
                p->SetFullHealth();
                if (p->getPowerType() == POWER_MANA)
                    p->SetPower(POWER_MANA, p->GetMaxPower(POWER_MANA));
            }
            boss->AddThreat(p, p == tank ? 1000.f : 1.f);
            p->SetInCombatWith(boss);
            boss->SetInCombatWith(p);
            p->SetSelection(boss->GetGUID());
        }
        if (boss->AI())
            boss->AI()->AttackStart(tank);
        r.boss = boss->GetGUID();
        r.instance = boss->GetInstanceId();
        r.pulled = Now();
        r.phase = R_FIGHT;
        Log(r, Acore::StringFormat("PULL {} (try {}, {} bots, tank {})", r.bossName, r.tries + 1, all.size(), tank->GetName()));
    }

    bool AbPlayerNear(Creature* c)
    {
        for (auto const& ref : c->GetMap()->GetPlayers())
            if (Player* pl = ref.GetSource(); pl && !Amdwow::Bots::IsBot(pl) && pl->GetExactDist(c) < 150.f)
                return true;
        return false;
    }

    // after the rest: maybe on to the nearest free boss the group can walk to cleanly (no pack: a pack needs a group sized for it)
    bool AbChain(Raid& r, Player* leader, uint32 now)
    {
        if (r.chained >= cfg.abChainMax || urand(0, 99) >= cfg.abChainPct)
            return false;
        uint32 alive = 0;
        for (ObjectGuid m : r.members)
            if (Player* p = ObjectAccessor::FindPlayer(m); p && p->IsInMap(leader) && p->GetExactDist(leader) < 60.f)
                ++alive;
        if (alive < 3)
            return false;
        AbBase const* base = nullptr;
        for (AbBase const& b : abBases)
            if (b.x == r.hx && b.y == r.hy)
                base = &b;
        if (!base)
            return false;
        Creature* best = nullptr;
        float bestD = float(cfg.abChainRange);
        for (auto const& [spawn, w] : base->bosses)
        {
            if (abPacks.count(spawn) || spawn == r.target.spawn)
                continue;
            if (std::any_of(raids.begin(), raids.end(), [&](Raid const& o) { return &o != &r && o.target.spawn == spawn && o.phase != R_DONE; }))
                continue;
            Creature* c = LiveBoss(leader, spawn);
            if (!c || !c->IsAlive() || c->IsInCombat() || AbPlayerNear(c))
                continue;
            float d = leader->GetExactDist2d(c);
            if (d >= bestD)
                continue;
            float sx, sy, sz, so;
            AbStand(c, leader->GetPositionX(), leader->GetPositionY(), sx, sy, sz, so);
            bool noPath = false;
            if (AbPathBlocker(leader, leader->GetPositionX(), leader->GetPositionY(), leader->GetPositionZ(), sx, sy, sz, spawn, {}, &noPath) || noPath)
                continue;
            best = c;
            bestD = d;
        }
        if (!best)
            return false;
        if (!Revive(leader))
            return false;   // the leader lies dead in a real player's sight: no next boss, the raid ends (Finish)
        for (ObjectGuid m : r.members)   // in a real player's sight the dead stay dead, run back and follow the group
            if (Player* p = ObjectAccessor::FindPlayer(m))
                Revive(p);
        AbRetarget(r, best, leader->GetPositionX(), leader->GetPositionY());
        ++r.chained;
        r.restSaid = false;
        r.phase = R_GO;
        r.until = now + 120;
        SayParty(leader, GroupOf(r), "raid_next", r.bossName);
        AbWalk(r, leader, r.x, r.y, r.z, now, true);
        Log(r, Acore::StringFormat("on to {} ({:.0f} yd), boss {} of this group", r.bossName, bestD, r.chained + 1));
        return true;
    }

    void StartHome(Raid& r, Player* leader, std::string const& why)
    {
        uint32 now = Now();
        SetRecruiting(r, false);
        for (ObjectGuid m : r.members)
            if (Player* p = ObjectAccessor::FindPlayer(m))
            {
                p->CombatStop(true);
                Revive(p);
            }
        float a = frand(0.f, 2 * float(M_PI)), d = frand(0.f, 4.f);
        r.x = r.hx + d * std::cos(a);
        r.y = r.hy + d * std::sin(a);
        r.z = r.hz;
        r.homeWhy = why;
        r.phase = R_HOME;
        r.until = now + cfg.abHomeSec;
        if (urand(0, 99) < 60)
            SayParty(leader, GroupOf(r), "raid_home", r.bossName);
        AbWalk(r, leader, r.x, r.y, r.z, now, true);
        Log(r, why + ", walking home");
    }

    // ------------------------------------------------------------------ Dragon's Den run
    constexpr uint32 DEN_MAP = 389, DEN_RUN_S = 45 * MINUTE;
    constexpr uint32 DEN_RES_S = 20, DEN_RUNBACK_S = 90;
    constexpr uint8 DEN_NO_STEP = 255;
    WorldLocation const DEN_DOOR(DEN_MAP, 3.81f, -14.82f, -17.84f, 4.39f);

    // The ways as a tree: every node names the one before it on the way from the door, so there is one way between any two. Points of
    // the navmesh paths in playerbots_travelnode_path (map 389), about 25 yd apart; the walk between them is the navmesh's own.
    // 39-43 are not from there: that path crosses the end boss's platform, so the group goes round him past the spawns of the south
    // side. If the navmesh knows no way round, the walk leads by him, he pulls the group and is fought then.
    struct DenNode { uint8 up; float x, y, z; };
    DenNode const denWay[] =
    {
        {  0,    3.8f,  -14.8f, -17.8f },   //  0 the door
        {  0,   -5.2f,  -27.3f, -20.4f },
        {  1,  -16.6f,  -40.1f, -20.4f },   //  2 Runty Porthos, 21 yd
        {  2,  -36.3f,  -38.2f, -21.1f },
        {  3,  -56.1f,  -35.0f, -19.0f },
        {  4,  -79.8f,  -31.1f, -18.8f },
        {  5,  -99.5f,  -27.9f, -28.1f },
        {  6, -123.3f,  -29.4f, -31.1f },
        {  7, -147.3f,  -29.8f, -33.7f },
        {  8, -171.3f,  -30.2f, -41.6f },
        {  9, -195.3f,  -30.6f, -45.4f },
        { 10, -219.3f,  -31.0f, -53.4f },
        { 11, -243.3f,  -30.3f, -56.8f },
        { 12, -265.1f,  -21.9f, -59.1f },
        { 13, -280.5f,  -20.3f, -59.8f },   // 14 fork: back east to Oggleflint, or up
        { 14, -267.4f,  -11.0f, -62.5f },
        { 15, -243.8f,   -8.4f, -61.0f },
        { 16, -216.1f,   -4.8f, -61.1f },
        { 17, -192.5f,   -0.1f, -59.1f },
        { 18, -172.8f,    3.0f, -51.0f },
        { 19, -156.9f,    5.3f, -42.4f },
        { 20, -148.8f,   10.4f, -37.7f },   // 21 Oggleflint, 28 yd
        { 14, -293.6f,  -35.0f, -57.5f },
        { 22, -299.3f,  -19.1f, -56.6f },
        { 23, -298.5f,   -7.3f, -49.4f },
        { 24, -289.5f,    3.8f, -45.8f },
        { 25, -265.5f,    5.5f, -48.8f },
        { 26, -241.6f,    7.2f, -45.6f },
        { 27, -217.6f,    8.9f, -41.1f },
        { 28, -193.7f,   10.6f, -32.7f },
        { 29, -169.8f,   12.3f, -29.0f },
        { 30, -149.8f,   13.8f, -21.7f },
        { 31, -130.0f,   16.1f, -19.2f },
        { 32, -118.2f,   32.1f, -16.9f },
        { 33, -119.2f,   48.0f, -17.4f },
        { 34, -128.9f,   59.9f, -21.2f },
        { 35, -148.5f,   73.0f, -20.8f },
        { 36, -171.3f,   80.3f, -19.7f },
        { 37, -187.1f,   90.7f, -22.8f },   // 38 into the end boss's cave
        { 38, -210.0f,   85.9f, -24.9f },
        { 39, -223.5f,   87.3f, -24.9f },
        { 40, -261.4f,   94.9f, -24.9f },
        { 41, -267.4f,  110.8f, -24.9f },
        { 42, -283.6f,  143.9f, -25.3f },
        { 43, -284.6f,  153.0f, -24.3f },   // 44 fork: his west walkway, or on to the other two
        { 44, -294.3f,  164.9f, -22.4f },
        { 45, -298.0f,  184.5f, -22.2f },
        { 46, -305.3f,  203.1f, -23.9f },
        { 47, -318.2f,  215.7f, -20.5f },
        { 48, -334.1f,  214.1f, -19.8f },
        { 49, -350.0f,  212.3f, -20.9f },   // 50 Jergosh, 27 yd
        { 50, -359.7f,  219.6f, -20.3f },
        { 51, -342.6f,  229.9f, -16.2f },
        { 52, -332.3f,  236.2f, -15.0f },
        { 53, -327.4f,  242.0f, -10.3f },
        { 54, -332.8f,  250.5f,  -9.2f },
        { 55, -352.4f,  251.3f,  -5.1f },
        { 56, -369.7f,  241.5f,  -3.2f },
        { 57, -388.2f,  226.6f,  -2.3f },
        { 58, -400.6f,  211.0f,   0.8f },
        { 59, -401.9f,  191.9f,   5.6f },
        { 60, -401.0f,  179.9f,   8.6f },
        { 61, -396.3f,  165.1f,   8.7f },   // 62 Bazzalan, 22 yd
        { 44, -256.7f,  151.0f, -18.2f },   // 63 Taragaman, 12 yd: on the walkway, lava on both sides
    };
    // in the order of the run, with the node the group pulls from and the minutes for the way there (Jergosh's is the long one: 735 yd
    // and about half of the trash; the others are 415 yd at most)
    struct DenBoss { uint32 spawn; uint8 stand, minutes; };
    DenBoss const denBoss[] = { { 9008008, 2, 8 }, { DEN_ROW, 21, 8 }, { 48740, 50, 15 }, { 48750, 62, 8 }, { 48706, 63, 8 } };
    uint32 nextDen = 0;   // game time of the next run

    uint8 DenNext(uint8 at, uint8 to)
    {
        for (uint8 n = to; n; n = denWay[n].up)
            if (denWay[n].up == at)
                return n;
        return denWay[at].up;   // not further in from here: back to the fork
    }

    std::string DenTime(Raid const& r) { return Acore::StringFormat("{:.1f} min", float(Now() - r.started) / MINUTE); }

    void DenAim(Raid& r, uint8 idx)
    {
        r.denIdx = idx;
        r.target.spawn = denBoss[idx].spawn;
        CreatureData const* d = sObjectMgr->GetCreatureData(r.target.spawn);
        CreatureTemplate const* ct = d ? sObjectMgr->GetCreatureTemplate(d->id) : nullptr;
        r.bossName = ct ? ct->Name : "the boss";
    }

    // on to the first boss that still stands; false when none does
    bool DenOnward(Raid& r, uint32 now)
    {
        for (uint8 i = 0; i < std::size(denBoss); ++i)
            if (!(r.denGone & (1 << i)))
            {
                DenAim(r, i);
                r.phase = R_WALK;
                r.legUntil = now + denBoss[i].minutes * MINUTE;
                r.resUntil = r.lagSince = 0;
                r.denStep = DEN_NO_STEP;
                return true;
            }
        return false;
    }

    bool DenPort(Player* p, WorldLocation const& to)
    {
        if (p->IsMounted())
            p->Dismount();
        p->GetMotionMaster()->Clear();
        return p->TeleportTo(to);
    }

    // a living member in the run's instance, the leader first; nullptr = nobody left in there
    Player* DenAnchor(Raid const& r, Player* leader)
    {
        auto in = [&](Player* p) { return p && p->IsInWorld() && p->IsAlive() && p->GetMapId() == r.map && !p->IsBeingTeleportedFar()
                                          && p->GetInstanceId() == r.instance; };
        if (in(leader))
            return leader;
        for (ObjectGuid m : r.members)
            if (Player* p = ObjectAccessor::FindPlayer(m); in(p))
                return p;
        return nullptr;
    }

    void DenKilled(Raid& r, uint8 idx, Player* leader, Group* g, uint32 now)
    {
        DenAim(r, idx);
        r.denGone |= 1 << idx;
        ++r.denKills;
        ++raidKills;
        uint32 dead = std::count_if(r.members.begin(), r.members.end(), [](ObjectGuid m)
            { Player* p = ObjectAccessor::FindPlayer(m); return p && !p->IsAlive(); });
        Log(r, Acore::StringFormat("KILLED {} after {}, boss {} of {}, fight {} s, {} of {} bots dead", r.bossName, DenTime(r), r.denKills, r.denTotal,
            r.phase == R_FIGHT ? now - r.pulled : 0, dead, r.members.size()));
        SayParty(leader, g, "raid_kill", r.bossName);
        Amdwow::BotSocial::OnBotRaidKill(leader, r.bossName);
        if (DenOnward(r, now))
            SayParty(leader, g, "raid_next", r.bossName);
        else
        {
            r.phase = R_DONE;
            r.until = now + 45;   // loot
        }
    }

    // nobody alive in there: once more from the door after the same rest as the other raids, the second time it is over
    void DenWipe(Raid& r, Player* leader, Group* g, uint32 now)
    {
        ++r.tries;
        ++raidWipes;
        Log(r, r.phase == R_FIGHT ? Acore::StringFormat("WIPE {} after {}, on {} at {:.0f} % health, {} s into the fight", r.tries, DenTime(r), r.bossName, r.bossPct, now - r.pulled)
                                  : Acore::StringFormat("WIPE {} after {}, on the way to {}", r.tries, DenTime(r), r.bossName));
        SayParty(leader, g, r.tries >= 2 ? "raid_wipe_end" : "raid_wipe", r.bossName);
        if (r.tries >= 2)
        {
            ++raidGiveUps;
            Finish(r, "wiped twice");
            return;
        }
        r.phase = R_GO;
        r.restUntil = now + 45;
        r.until = now + std::max<uint32>(cfg.raidCorpseRunS, 60);
    }

    // the leader waits (a walk goes on by itself otherwise); its own fight or loot movement is left alone
    void DenHold(Raid& r, Player* leader, std::string const& why)
    {
        r.hold = why;
        r.denStep = DEN_NO_STEP;
        if (leader->IsAlive() && !leader->IsInCombat() && leader->GetMotionMaster()->GetCurrentMovementGeneratorType() == POINT_MOTION_TYPE)
        {
            leader->GetMotionMaster()->Clear();
            leader->StopMoving();
        }
    }

    // the dead and the ones outside; true = the group has to wait for them
    bool DenWaitForDead(Raid& r, Player* leader, Player* anchor, uint32 now)
    {
        std::vector<Player*> out;
        std::string names;
        bool loading = false, resser = false;
        for (ObjectGuid m : r.members)
        {
            Player* p = ObjectAccessor::FindPlayer(m);
            if (!p)
                continue;
            if (p->IsBeingTeleported())
                loading = true;
            else if (!p->IsAlive() || !p->IsInMap(anchor))
            {
                out.push_back(p);
                names += (names.empty() ? "" : ", ") + p->GetName();
            }
            else if (uint8 c = p->getClass(); c == CLASS_PRIEST || c == CLASS_PALADIN || c == CLASS_SHAMAN || c == CLASS_DRUID)
                resser = true;
        }
        if (out.empty() && !loading)
        {
            r.resUntil = 0;
            return false;
        }
        DenHold(r, leader, out.empty() ? "a loading screen" : names + " (dead)");
        if (out.empty())
            return true;
        if (!r.resUntil)
        {
            // playerbots releases at once without a real player in the group, so nobody is left for a healer to raise: the time a
            // resurrection or the run back would take passes, then they stand up beside the group at half health
            r.resUntil = now + (resser ? DEN_RES_S : DEN_RUNBACK_S);
            Log(r, Acore::StringFormat("{} dead or outside after {} on the way to {}, {}", names, DenTime(r), r.bossName, resser ? "resurrected" : "no resurrecter left, running back"));
            return true;
        }
        if (now < r.resUntil)
            return true;
        for (Player* p : out)
        {
            // not in a real player's sight; that one runs back by itself, or stays behind after the corpse-run time
            bool back = Revive(p) && ((p->IsInMap(anchor) && p->GetExactDist(anchor) <= 40.f) || (!SeenByRealPlayer(p) && DenPort(p, *anchor)));
            if (!back && now >= r.resUntil + cfg.raidCorpseRunS)
            {
                Log(r, p->GetName() + " does not come back, going on without");
                p->RemoveFromGroup();
            }
        }
        return true;
    }

    // everyone near, health 60 %, mana 40 %; true = the group has to wait
    bool DenWaitForRest(Raid& r, Player* leader, uint32 now)
    {
        std::string low;
        bool farOff = false;
        for (ObjectGuid m : r.members)
        {
            Player* p = ObjectAccessor::FindPlayer(m);
            if (!p)
                continue;
            if (p->GetExactDist(leader) > 40.f)
            {
                farOff = true;
                low = p->GetName() + " (behind)";
                if (r.lagSince && now - r.lagSince > 30 && TeleportUnseen(p, leader->GetPositionX(), leader->GetPositionY(), leader->GetPositionZ()))
                    DenPort(p, *leader);
            }
            else if (p->GetHealthPct() < 60.f)
                low = Acore::StringFormat("{} ({:.0f} % health)", p->GetName(), p->GetHealthPct());
            else if (p->getPowerType() == POWER_MANA && p->GetPowerPct(POWER_MANA) < 40.f)
                low = Acore::StringFormat("{} ({:.0f} % mana)", p->GetName(), p->GetPowerPct(POWER_MANA));
        }
        if (!farOff)
            r.lagSince = 0;
        else if (!r.lagSince)
            r.lagSince = now;
        if (low.empty())
            return false;
        DenHold(r, leader, low);
        return true;
    }

    void DenWalk(Raid& r, Player* leader, Group* g, uint32 now)
    {
        Player* anchor = DenAnchor(r, leader);
        if (!anchor)
        {
            DenWipe(r, leader, g, now);
            return;
        }
        // a boss that joined a trash fight counts, whichever it is: fight it, or note that it fell
        uint8 const aim = r.denIdx;
        for (uint8 i = 0; i < std::size(denBoss); ++i)
        {
            if (r.denGone & (1 << i))
                continue;
            Creature* c = LiveBoss(anchor, denBoss[i].spawn);
            if (!c || (c->IsAlive() && !c->IsInCombat()))
                continue;
            if (!c->IsAlive())
            {
                DenKilled(r, i, leader, g, now);
                return;
            }
            DenAim(r, i);
            r.bossPct = 100.f;
            if (PullIfEngaged(r, leader))
            {
                Log(r, Acore::StringFormat("{} came by itself after {}", r.bossName, DenTime(r)));
                return;
            }
            DenAim(r, aim);
        }
        if (now >= r.legUntil)
        {
            ++raidGiveUps;
            Finish(r, Acore::StringFormat("{} not reached in {} min, waiting for: {}", r.bossName, denBoss[r.denIdx].minutes, r.hold.empty() ? "nothing (stuck)" : r.hold));
            return;
        }
        for (ObjectGuid m : r.members)
            if (Player* p = ObjectAccessor::FindPlayer(m); p && p->IsInCombat() && p->IsInMap(anchor))
            {
                DenHold(r, leader, p->GetName() + " (in combat)");
                return;
            }
        if (DenWaitForDead(r, leader, anchor, now) || DenWaitForRest(r, leader, now))
            return;
        r.hold.clear();
        uint8 const stand = denBoss[r.denIdx].stand;
        auto left = [&](uint8 n) { return leader->GetExactDist(denWay[n].x, denWay[n].y, denWay[n].z); };
        uint8 next = r.denAt == stand ? stand : DenNext(r.denAt, stand);
        while (next != stand && left(next) <= 12.f)   // a pass every 2 s, 14 yd: no stop at every node
        {
            r.denAt = next;
            next = DenNext(next, stand);
        }
        if (next == stand && left(stand) <= 5.f)
        {
            r.denAt = stand;
            Creature* boss = LiveBoss(leader, r.target.spawn);
            if (!boss)
            {
                CreatureData const* d = sObjectMgr->GetCreatureData(r.target.spawn);
                leader->GetMap()->LoadGrid(d->posX, d->posY);
                r.hold = "the boss (not there)";
                return;
            }
            Log(r, Acore::StringFormat("reached {} after {}", r.bossName, DenTime(r)));
            r.bossPct = 100.f;
            Pull(r, leader, boss);
            return;
        }
        AbWalk(r, leader, denWay[next].x, denWay[next].y, denWay[next].z, now, next != r.denStep);
        r.denStep = next;
    }

    void DenTick(Raid& r, Player* leader, Group* g)
    {
        uint32 now = Now();
        auto giveUp = [&](std::string const& why)
        {
            ++raidGiveUps;
            Finish(r, why);
        };
        if (r.phase != R_DONE && now - r.started > DEN_RUN_S)
            return giveUp(Acore::StringFormat("time is up, on the way to or at {}", r.bossName));
        if (r.members.size() < 3)
            return giveUp("too few bots left");
        switch (r.phase)
        {
            case R_FORM:
                if (now < r.until)
                    return;
                // a new instance for all: with an old save each bot would land in its own copy, or the group in one with dead bosses
                for (ObjectGuid m : r.members)
                {
                    sInstanceSaveMgr->PlayerCreateBoundInstancesMaps(m);
                    sInstanceSaveMgr->PlayerUnbindInstance(m, r.map, DUNGEON_DIFFICULTY_NORMAL, true, ObjectAccessor::FindPlayer(m));
                }
                SayParty(leader, g, "raid_go", r.bossName);
                r.phase = R_GO;
                r.until = now + 60;
                return;
            case R_GO:   // the leader first, it makes the instance; the members enter the leader's
                if (leader->IsBeingTeleported() || !Revive(leader))
                {
                    if (now >= r.until)
                        giveUp("the leader does not get back up");
                    return;
                }
                if (leader->GetMapId() != r.map || leader->GetExactDist(DEN_DOOR) > 20.f)
                {
                    if (now >= r.until)
                        return giveUp("the leader could not get in");
                    leader->CombatStop(true);
                    DenPort(leader, DEN_DOOR);
                    return;
                }
                r.instance = leader->GetInstanceId();
                for (ObjectGuid m : r.members)
                    if (Player* p = ObjectAccessor::FindPlayer(m); p && p != leader && !p->IsBeingTeleported() && Revive(p))
                    {
                        p->CombatStop(true);
                        DenPort(p, DEN_DOOR);
                    }
                r.phase = R_ARRIVE;
                r.until = std::max(now, r.restUntil) + 60;
                return;
            case R_ARRIVE:
            {
                std::vector<Player*> out;
                for (ObjectGuid m : r.members)
                    if (Player* p = ObjectAccessor::FindPlayer(m); p && p != leader && (p->IsBeingTeleported() || !p->IsAlive() || !p->IsInMap(leader)))
                        out.push_back(p);
                if (now < r.restUntil || (!out.empty() && now < r.until))
                {
                    for (Player* p : out)
                        if (!p->IsBeingTeleported() && Revive(p) && !SeenByRealPlayer(p))
                            DenPort(p, DEN_DOOR);
                    return;
                }
                for (Player* p : out)
                {
                    Log(r, p->GetName() + " did not get in, going on without");
                    p->RemoveFromGroup();
                }
                r.denAt = 0;
                DenOnward(r, now);
                Log(r, Acore::StringFormat("{} bots in instance {} after {}, first {}", r.members.size() - out.size(), r.instance, DenTime(r), r.bossName));
                return;
            }
            case R_WALK:
                DenWalk(r, leader, g, now);
                return;
            case R_FIGHT:
            {
                Player* anchor = DenAnchor(r, leader);
                if (!anchor)
                {
                    DenWipe(r, leader, g, now);
                    return;
                }
                Creature* boss = anchor->GetMap()->GetCreature(r.boss);
                if (!boss || !boss->IsAlive())
                {
                    DenKilled(r, r.denIdx, leader, g, now);
                    return;
                }
                if (now - r.pulled > 15 && !boss->IsInCombat())
                {
                    Log(r, Acore::StringFormat("{} evaded at {:.0f} % health after {} s, again", r.bossName, r.bossPct, now - r.pulled));
                    r.phase = R_WALK;
                    r.denStep = DEN_NO_STEP;
                    return;
                }
                r.bossPct = boss->GetHealthPct();
                if (now - r.pulled > 8 * MINUTE)
                    giveUp(Acore::StringFormat("too slow, {} at {:.0f} % health after 8 min", r.bossName, r.bossPct));
                return;
            }
            default:
                if (now >= r.until)
                    Finish(r, "the Den is clear, going home");
                return;
        }
    }

    // A group from anywhere in the world, one faction: 2 tanks, 2 healers, the rest damage; in every role half of the places for VIP3
    // and up, the highest first, the others by lot among the rest.
    bool StartDen(Online const& o, std::string* why = nullptr)
    {
        auto fail = [&](char const* s) { if (why) *why = s; return false; };
        if (!denSize)
            return fail("no row for spawn 48644 in amdwow_bot_raid_target");
        if (std::any_of(raids.begin(), raids.end(), [](Raid const& r) { return r.den; }))
            return fail("a Dragon's Den run is on");
        MapDifficulty const* md = GetMapDifficultyData(DEN_MAP, DUNGEON_DIFFICULTY_NORMAL);
        uint32 cap = md && md->maxPlayers ? md->maxPlayers : sMapStore.LookupEntry(DEN_MAP)->maxPlayers;
        uint32 const size = cap ? std::min<uint32>(denSize, cap) : denSize;   // the core lets no more in
        enum : uint8 { TANK, HEAL, DPS, ROLES };
        uint32 const wantTank = size >= 10 ? 2 : 1, wantHeal = std::max<uint32>(1, size / 5);
        std::vector<Player*> idle[2][ROLES];
        for (Player* p : o.bots)
            if (p->GetLevel() >= 80 && Idle(p) && !Amdwow::Bots::WaitsForMatch(p) && !AmdwowInCityBattle(p) && !AmdwowDuelLabBusy(p) && !AmdwowIsTestBot(p))
            {
                std::string role = RoleOf(p);
                idle[p->GetTeamId() == TEAM_HORDE ? 1 : 0][role == "tank" ? TANK : role == "heal" ? HEAL : DPS].push_back(p);
            }
        // the faction with the better set of tanks and healers
        uint32 best = 0;
        uint8 side = 0;
        for (uint8 t = 0; t < 2; ++t)
        {
            auto const& i = idle[t];
            if (i[TANK].empty() || i[HEAL].empty() || i[TANK].size() + i[HEAL].size() + i[DPS].size() < std::max<uint32>(3, size * 4 / 5))
                continue;
            uint32 s = 10 * (std::min<uint32>(i[TANK].size(), wantTank) + std::min<uint32>(i[HEAL].size(), wantHeal)) + urand(0, 9);
            if (s > best)
            {
                best = s;
                side = t;
            }
        }
        if (!best)
            return fail("not enough idle level-80 bots of one faction with a tank and a healer");
        std::vector<Player*> team;
        auto vip = [](Player* p) { return Amdwow::Bots::KitVipLevel(p); };
        auto take = [&](std::vector<Player*>& from, uint32 n)
        {
            Acore::Containers::RandomShuffle(from);
            std::stable_partition(from.begin(), from.end(), [&](Player* p) { return vip(p) >= 3; });
            auto low = std::find_if(from.begin(), from.end(), [&](Player* p) { return vip(p) < 3; });
            std::stable_sort(from.begin(), low, [&](Player* a, Player* b) { return vip(a) > vip(b); });
            for (uint32 i = 0; i < n && !from.empty() && team.size() < size; ++i)
            {
                auto it = i % 2 ? std::find_if(from.begin(), from.end(), [&](Player* p) { return vip(p) < 3; }) : from.begin();
                if (it == from.end())
                    it = from.begin();
                team.push_back(*it);
                from.erase(it);
            }
        };
        take(idle[side][TANK], wantTank);
        take(idle[side][HEAL], wantHeal);
        take(idle[side][DPS], size);
        take(idle[side][TANK], size);
        take(idle[side][HEAL], size);

        Player* leader = team.front();   // a tank
        Group* g = new Group();
        if (!g->Create(leader))
        {
            delete g;
            return fail("group create failed");
        }
        sGroupMgr->AddGroup(g);
        if (size > 5)
            g->ConvertToRaid();
        Raid r;
        r.id = nextRaidId++;
        r.den = true;
        r.map = DEN_MAP;
        r.leader = leader->GetGUID();
        r.groupId = g->GetGUID().GetCounter();
        r.started = Now();
        r.until = r.started + 20;   // buffs
        for (uint8 i = 0; i < std::size(denBoss); ++i)
        {
            if (sObjectMgr->GetCreatureData(denBoss[i].spawn))
                ++r.denTotal;
            else
                r.denGone |= 1 << i;   // not spawned on this server
        }
        std::string who;
        for (Player* p : team)
        {
            if (p != leader && !g->AddMember(p))
                continue;
            r.members.push_back(p->GetGUID());
            SetMember(p->GetGUID(), true);
            Amdwow::Bots::LeaveQueues(p);
            if (PlayerbotAI* ai = GET_PLAYERBOT_AI(p); ai && p != leader)
                ai->SetMaster(leader);
            who += Acore::StringFormat("{}{} ({} {}, VIP{})", who.empty() ? "" : ", ", p->GetName(), sChrClassesStore.AssertEntry(p->getClass())->name[LOCALE_enUS],
                                       RoleOf(p), uint32(vip(p)));
            AiRaid(p, false);   // the leader walks: no "stay"
        }
        g->SetDungeonDifficulty(DUNGEON_DIFFICULTY_NORMAL);
        DenAim(r, 0);
        ++raidsStarted;
        LOG_INFO("module", "Dragon's Den run starts: {} {} bots, {} bosses, led by {}: {}", r.members.size(), side ? "Horde" : "Alliance", r.denTotal,
                 leader->GetName(), who);
        raids.push_back(std::move(r));
        nextDen = Now() + cfg.denHours * HOUR;
        return true;
    }

    void RaidTick(Raid& r)
    {
        uint32 now = Now();
        Player* leader = ObjectAccessor::FindPlayer(r.leader);
        Group* g = GroupOf(r);
        if (!leader || !g || leader->GetGroup() != g)
        {
            Finish(r, "leader gone");
            ++raidGiveUps;
            return;
        }
        // members that logged out or left: drop them
        r.members.erase(std::remove_if(r.members.begin(), r.members.end(), [&](ObjectGuid m)
        {
            Player* p = ObjectAccessor::FindPlayer(m);
            if (p && p->GetGroup() == g)
                return false;
            SetMember(m, false);
            if (p) Release(p);
            return true;
        }), r.members.end());
        // a real player who accepted the leader's invite counts as joined
        for (GroupReference* ref = g->GetFirstMember(); ref; ref = ref->next())
            if (Player* p = ref->GetSource(); p && !Amdwow::Bots::IsBot(p)
                && std::find(r.joined.begin(), r.joined.end(), p->GetGUID()) == r.joined.end())
            {
                r.joined.push_back(p->GetGUID());
                ++playersJoined;
                Log(r, Acore::StringFormat("{} joined (invite)", p->GetName()));
            }
        if (r.den)
        {
            DenTick(r, leader, g);
            return;
        }
        switch (r.phase)
        {
            case R_FORM:
                if (now < r.until)
                    return;
                SetRecruiting(r, false);
                if (r.members.size() < 3)
                {
                    Finish(r, "too few bots stayed");
                    ++raidGiveUps;
                    return;
                }
                SayParty(leader, g, "raid_go", r.bossName);
                if (r.abBase)
                {
                    // the boss is in sight of the landing: the leader walks, the members follow it (playerbots follow the master)
                    AbWalk(r, leader, r.x, r.y, r.z, now, true);
                    r.phase = R_GO;
                    r.until = now + 120;
                    return;
                }
                // a whole group out of nothing beside a real player who isn't in it: wait until they are gone, then give up
                if (MapEntry const* entry = sMapStore.LookupEntry(r.map); entry && !entry->Instanceable() && Amdwow::Bots::RealPlayerNear(r.map, r.x, r.y, g))
                {
                    r.until = now + 15;
                    if (now - r.started > SEEN_WAIT_S)
                    {
                        Finish(r, "a player stood at the boss all the time");
                        ++raidGiveUps;
                    }
                    return;
                }
                leader->TeleportTo(r.map, r.x, r.y, r.z, r.o);
                r.phase = R_GO;
                r.until = now + 30;
                return;
            case R_GO:   // leader on the boss map: the members follow (instances: they enter the leader's)
            {
                if (r.abBase)
                {
                    if (!leader->IsAlive())
                    {
                        Finish(r, "leader died or was pulled on the way");
                        ++raidGiveUps;
                        return;
                    }
                    // the walk can run into the pack's aggro range before the stand point,
                    // and the fight starts early. Whoever of the raid is fighting the boss or its pack: that is the pull.
                    if (leader->IsInCombat() || std::any_of(r.members.begin(), r.members.end(), [](ObjectGuid m)
                        { Player* p = ObjectAccessor::FindPlayer(m); return p && p->IsInCombat(); }))
                    {
                        Creature* boss = LiveBoss(leader, r.target.spawn);
                        bool engaged = boss && boss->IsAlive() && boss->IsInCombat();
                        if (!engaged)
                            for (uint32 m : r.pack)
                                if (Creature* mc = LiveBoss(leader, m); mc && mc->IsAlive() && mc->IsInCombat())
                                {
                                    engaged = true;
                                    if (!boss || !boss->IsAlive())
                                        boss = mc;
                                }
                        if (engaged && boss && boss->IsAlive())
                        {
                            Log(r, "the pack/boss engaged on the walk: pulling there");
                            Pull(r, leader, boss);
                            return;
                        }
                        // another AB boss pulled the group on the way: like real players, fight what pulled you
                        if (Creature* other = AbAttacker(r, leader))
                        {
                            Log(r, Acore::StringFormat("{} pulled the group on the walk: fighting it instead", other->GetName()));
                            AbRetarget(r, other, leader->GetPositionX(), leader->GetPositionY());
                            Pull(r, leader, other);
                            return;
                        }
                    }
                    if (leader->GetExactDist(r.x, r.y, r.z) > 8.f)
                    {
                        if (now >= r.until) { Finish(r, "could not walk to the boss"); ++raidGiveUps; return; }
                        if (!leader->IsInCombat())
                            AbWalk(r, leader, r.x, r.y, r.z, now);
                        return;
                    }
                    r.phase = R_ARRIVE;
                    r.instance = leader->GetInstanceId();
                    r.until = now + 30;
                    return;
                }
                if (leader->IsBeingTeleported() || leader->GetMapId() != r.map)
                {
                    if (now >= r.until) { Finish(r, "leader could not reach the boss"); ++raidGiveUps; }
                    return;
                }
                // somebody came by meanwhile: then the members land one per tick, like players from the teleporter
                bool const watched = !leader->GetMap()->Instanceable() && Amdwow::Bots::RealPlayerNear(r.map, r.x, r.y, g);
                for (ObjectGuid m : r.members)
                    if (Player* p = ObjectAccessor::FindPlayer(m); p && p != leader && !p->IsBeingTeleported()
                        && (p->GetMapId() != r.map || p->GetExactDist2d(r.x, r.y) > 40.f))
                    {
                        float a = frand(0.f, 2 * float(M_PI));
                        if (p->TeleportTo(r.map, r.x + 3.f * std::cos(a), r.y + 3.f * std::sin(a), r.z + 0.5f, r.o) && watched && now < r.until)
                            return;
                    }
                for (ObjectGuid pg : r.joined)
                    if (Player* p = ObjectAccessor::FindPlayer(pg); p && p->GetGroup() == g)
                        Amdwow::BotLife::WhisperKey(leader, p, "raid_where", r.bossName);
                r.phase = R_ARRIVE;
                r.instance = leader->GetInstanceId();
                r.until = now + (r.joined.empty() ? 30 : 120);   // a real player gets 2 min to come (Lich King teleports)
                return;
            }
            case R_ARRIVE:
            {
                if (PullIfEngaged(r, leader))
                    return;
                bool all = true;
                for (ObjectGuid m : r.members)
                    if (Player* p = ObjectAccessor::FindPlayer(m); p && (p->IsBeingTeleported() || !p->IsInMap(leader) || p->GetExactDist(leader) > 40.f))
                        all = false;
                // after a wipe in a real player's sight, wait (up to botraid_corpse_run_sec) for the dead to run back or be ressed
                if (now < r.runUntil)
                {
                    bool dead = !leader->IsAlive();
                    for (ObjectGuid m : r.members)
                        if (Player* p = ObjectAccessor::FindPlayer(m); p && !p->IsAlive())
                            dead = true;
                    if (dead)
                    {
                        r.until = std::max(r.until, now + 1);
                        return;
                    }
                    r.runUntil = 0;
                    r.until = now + 45;
                    r.restUntil = now + 45;
                    return;
                }
                if (now < r.restUntil)
                    return;
                if (r.runUntil)
                {
                    r.runUntil = 0;
                    if (!Revive(leader))
                    {
                        SayParty(leader, g, "raid_wipe_end", r.bossName);
                        Finish(r, "leader still dead after the corpse-run wait");
                        ++raidGiveUps;
                        return;
                    }
                }
                for (ObjectGuid pg : r.joined)
                    if (Player* p = ObjectAccessor::FindPlayer(pg); p && p->GetGroup() == g && (!p->IsInMap(leader) || p->GetExactDist(leader) > 60.f))
                        all = false;
                if (!all && now < r.until)
                    return;
                if (now < r.until - (r.joined.empty() ? 30 : 120) + 5)   // give the grid a few seconds to load
                    return;
                Creature* boss = LiveBoss(leader, r.target.spawn);
                if (boss && boss->IsAlive() && boss->IsInCombat())
                {
                    // raid members that arrive near the boss attack it themselves (that is what the patch allows),
                    // so "in combat" is mostly the raid itself: then this is the pull
                    for (ObjectGuid m : r.members)
                        if (Player* p = ObjectAccessor::FindPlayer(m); p && p->IsInMap(boss) && (p->IsInCombatWith(boss) || boss->GetVictim() == p))
                        {
                            Pull(r, leader, boss);
                            return;
                        }
                }
                if (boss && !boss->IsAlive() && leader->GetMap()->Instanceable() && boss->GetMap() == leader->GetMap())
                {
                    bool foreign = false;
                    for (auto const& ref : leader->GetMap()->GetPlayers())
                        if (Player* p = ref.GetSource(); p && !Amdwow::Bots::IsBot(p)
                            && std::find(r.joined.begin(), r.joined.end(), p->GetGUID()) == r.joined.end())
                            foreign = true;
                    if (!foreign)
                    {
                        boss->Respawn(true);
                        return;   // next tick
                    }
                }
                if (!boss || !boss->IsAlive() || boss->IsInCombat())
                {
                    if (!boss)
                        leader->GetMap()->LoadGrid(r.x, r.y);
                    if (now < r.until + 15)
                        return;
                    SayParty(leader, g, "raid_boss_gone", r.bossName);
                    Finish(r, boss ? "boss dead or busy on arrival" : "boss not found on arrival");
                    ++raidGiveUps;
                    return;
                }
                Pull(r, leader, boss);
                return;
            }
            case R_FIGHT:
            {
                Player* anchor = RaidAnchor(r);
                Creature* boss = anchor ? anchor->GetMap()->GetCreature(r.boss) : nullptr;
                if (anchor && !r.pack.empty() && (!boss || !boss->IsAlive()))
                {
                    // a pack is down only when all of it is: follow a live member (the pack leader may die first)
                    for (uint32 m : r.pack)
                        if (Creature* mc = LiveBoss(anchor, m); mc && mc->IsAlive())
                        {
                            boss = mc;
                            r.boss = mc->GetGUID();
                            break;
                        }
                }
                if (anchor && (!boss || !boss->IsAlive()))
                {
                    r.killed = true;
                    ++raidKills;
                    killTimes.push_back(now);
                    SayParty(leader, g, "raid_kill", r.bossName);
                    Amdwow::BotSocial::OnBotRaidKill(leader, r.bossName);
                    for (ObjectGuid m : r.members)
                        if (Player* p = ObjectAccessor::FindPlayer(m); p && p != leader && urand(0, 99) < 25)
                            Amdwow::BotLife::SayKey(p, Amdwow::BotLife::SAY_PARTY, "raid_kill_member", nullptr, r.bossName);
                    uint32 dead = 0;
                    for (ObjectGuid m : r.members)
                        if (Player* p = ObjectAccessor::FindPlayer(m); p && !p->IsAlive())
                            ++dead;
                    Log(r, Acore::StringFormat("KILLED in {} s ({} of {} bots dead at the kill, try {})", now - r.pulled, dead, r.members.size(), r.tries + 1));
                    r.phase = R_DONE;
                    r.until = r.abBase ? now + urand(cfg.abLingerMin, std::max(cfg.abLingerMin, cfg.abLingerMax)) : now + urand(30, 90);
                    r.restSaid = false;
                    return;
                }
                bool anyAlive = false;
                if (boss)
                {
                    for (ObjectGuid m : r.members)
                        if (Player* p = ObjectAccessor::FindPlayer(m); p && p->IsAlive() && p->IsInMap(boss))
                            anyAlive = true;
                    for (ObjectGuid pg : r.joined)
                        if (Player* p = ObjectAccessor::FindPlayer(pg); p && p->IsAlive() && p->IsInMap(boss) && p->IsInCombat())
                            anyAlive = true;
                }
                bool evaded = boss && now - r.pulled > 15 && !boss->IsInCombat();
                uint32 cap = r.pack.empty() ? 8 * MINUTE : cfg.abPackCap;
                if (!anyAlive || evaded || now - r.pulled > cap)
                {
                    if (boss && boss->AI() && boss->IsInCombat())
                        boss->AI()->EnterEvadeMode();
                    ++raidWipes;
                    if (++r.tries >= 2)
                    {
                        SayParty(leader, g, "raid_wipe_end", r.bossName);
                        Finish(r, !anyAlive ? "wiped twice" : evaded ? "boss evaded" : r.pack.empty() ? "too slow (8 min)" : "too slow (pack cap)");
                        ++raidGiveUps;
                        return;
                    }
                    SayParty(leader, g, "raid_wipe", r.bossName);
                    Log(r, evaded ? "boss evaded, trying once more" : !anyAlive ? "wipe, trying once more" : "too slow, trying once more");
                    // out of real players' sight the corpse run is skipped: everyone back up at the leader. In sight the
                    // dead stay dead and come back like players (botrelease), and the raid waits longer for them in R_ARRIVE.
                    bool waitRuns = false;
                    auto pullSpotSeen = [&]()
                    {
                        if (leader->GetMapId() == r.map && !leader->IsBeingTeleported())
                            return SeenAt(leader, r.x, r.y, r.z);
                        for (ObjectGuid pg : r.joined)
                            if (Player* j = ObjectAccessor::FindPlayer(pg); j && j->GetMapId() == r.map)
                                return true;
                        return false;
                    };
                    bool const spotSeen = pullSpotSeen();
                    leader->CombatStop(true);
                    if (Revive(leader))
                    {
                        if (leader->GetMapId() == r.map)
                        {
                            if (TeleportUnseen(leader, r.x, r.y, r.z))
                                leader->NearTeleportTo(r.x, r.y, r.z, r.o);
                            else
                                AbWalk(r, leader, r.x, r.y, r.z, now, true);
                        }
                        else if (!SeenByRealPlayer(leader) && !spotSeen)
                        {
                            if (!leader->TeleportTo(r.map, r.x, r.y, r.z, r.o))   // across maps (outside graveyard -> instance)
                            {
                                Finish(r, "wiped, the leader can't get back in");
                                ++raidGiveUps;
                                return;
                            }
                        }
                        else
                        {
                            Finish(r, "wiped, the leader is up outside in sight and can't get back unseen");
                            ++raidGiveUps;
                            return;
                        }
                    }
                    else
                        waitRuns = true;
                    for (ObjectGuid m : r.members)
                        if (Player* p = ObjectAccessor::FindPlayer(m); p && p != leader)
                        {
                            p->CombatStop(true);
                            if (!Revive(p))
                            {
                                waitRuns = true;
                                continue;
                            }
                            if (leader->IsAlive() && (!p->IsInMap(leader) || p->GetExactDist(leader) > 40.f)
                                && !SeenByRealPlayer(p) && !spotSeen
                                && !p->TeleportTo(r.map, r.x + frand(-3.f, 3.f), r.y + frand(-3.f, 3.f), r.z + 0.5f, r.o))
                            {
                                Finish(r, "wiped, a member can't get back in");
                                ++raidGiveUps;
                                return;
                            }
                        }
                    r.phase = R_ARRIVE;
                    r.until = now + 45;   // the boss resets, the bots rebuff
                    r.restUntil = now + 45;
                    r.runUntil = waitRuns ? now + cfg.raidCorpseRunS : 0;
                    return;
                }
                return;
            }
            case R_DONE:
                if (r.abBase && r.killed)
                {
                    // the 1-3 min after a kill: the bots loot, eat/drink and rebuff with their own AI (loot/food strategies), one says so
                    if (!r.restSaid && now + (cfg.abLingerMin / 2) >= r.until)
                    {
                        r.restSaid = true;
                        for (ObjectGuid m : r.members)
                            if (Player* p = ObjectAccessor::FindPlayer(m); p && p->IsAlive() && urand(0, 99) < 50)
                            {
                                Amdwow::BotLife::SayKey(p, Amdwow::BotLife::SAY_PARTY, "raid_rest", nullptr, r.bossName);
                                break;
                            }
                    }
                    if (now < r.until)
                        return;
                    if (AbChain(r, leader, now))
                        return;
                }
                if (now >= r.until)
                    Finish(r, r.killed ? "done, going home" : "ended");
                return;
            case R_HOME:
            {
                // the whole group walks back together (members follow the leader); out of the group the playerbot AI resets them
                // to its own errands at once, so they stay grouped until the landing
                float d = leader->GetExactDist2d(r.hx, r.hy);
                if (d <= 12.f || now >= r.until || leader->GetMapId() != r.map)
                {
                    r.homeDone = true;
                    Finish(r, d <= 12.f ? r.homeWhy : r.homeWhy + " (walk home timed out)");
                    return;
                }
                if (!Revive(leader))
                    return;   // dead in sight, its corpse run first (R_HOME's own time limit still ends the walk)
                if (!leader->IsInCombat())
                    AbWalk(r, leader, r.x, r.y, r.z, now);
                return;
            }
        }
    }

    void RaidPass(Online const& o, uint32 diff)
    {
        HandleJoins();
        for (Raid& r : raids)
            if (r.phase != R_DONE || r.groupId)
                RaidTick(r);
        raids.erase(std::remove_if(raids.begin(), raids.end(), [](Raid const& r) { return r.phase == R_DONE && !r.groupId; }), raids.end());
        uint32 now = Now();
        HomePass(now);
        while (!killTimes.empty() && now - killTimes.front() > HOUR)
            killTimes.pop_front();
        if (cfg.ab && !o.real.empty())
            for (AbBase& b : abBases)
            {
                if (now < b.next || b.bosses.empty())
                    continue;
                size_t running = std::count_if(raids.begin(), raids.end(), [&](Raid const& r) { return r.abBase && r.hx == b.x && r.hy == b.y && r.phase != R_DONE; });
                if (running >= cfg.abPerBase)
                    continue;
                std::string why;
                // a pack too strong for the bots there: a single boss instead this time
                if (StartAbBaseRaid(o, b, &why) || (why.rfind("pack ", 0) == 0 && StartAbBaseRaid(o, b, &why, 2)))
                    b.next = now + urand(cfg.abEvery, std::max(cfg.abEvery, cfg.abEveryMax));
                else
                {
                    b.next = now + 2 * MINUTE;
                    LOG_DEBUG("module", "AMDWoW bot raid: no AB base raid from {}: {}", b.name, why);
                }
            }
        if (!nextDen)
            nextDen = now + 10 * MINUTE;   // the bots log in and dress first
        if (cfg.raid && cfg.den && denSize && !o.real.empty() && now >= nextDen)
        {
            std::string why;
            if (!StartDen(o, &why))
            {
                nextDen = now + 10 * MINUTE;
                LOG_DEBUG("module", "AMDWoW bot raid: no Dragon's Den run: {}", why);
            }
        }
        raidTimer += diff;
        if (raidTimer < cfg.raidEvery * IN_MILLISECONDS)
            return;
        raidTimer = 0;
        if (!cfg.raid || o.real.empty() || raids.size() >= cfg.raidMax || killTimes.size() + raids.size() >= cfg.raidPerHour)
            return;
        StartRaid(o);
    }

    void EndAllRaids()
    {
        for (Raid& r : raids)
            if (r.groupId)
            {
                r.homeDone = true;   // a GM stop ends at once
                if (Player* l = ObjectAccessor::FindPlayer(r.leader))
                    if (Creature* b = r.boss ? l->GetMap()->GetCreature(r.boss) : nullptr)
                        if (b->IsAlive() && b->IsInCombat() && b->AI())
                            b->AI()->EnterEvadeMode();
                Finish(r, "stopped by GM");
            }
        raids.clear();
    }

    // ------------------------------------------------------------------ duels
    struct Duel { ObjectGuid a, b; uint32 until; uint8 phase; size_t hub; };   // phase 0 walking up, 1 asked/fighting
    std::vector<Duel> duels;
    uint32 duelTimer = 0, duelsAsked = 0, duelsFought = 0, duelsPlayers = 0;
    std::unordered_map<uint32, uint32> playerChallenged;   // real player guid -> game time last asked
    constexpr uint32 SPELL_DUEL = 7266;

    // map threads: OnPlayerDuelEnd only queues
    std::mutex duelLock;
    struct DuelEnd { ObjectGuid winner, loser; uint8 type; };
    std::vector<DuelEnd> duelEnds;

    void Cheer(Player* a, Player* b, std::vector<Player*> const& bots)
    {
        uint32 n = 0;
        for (Player* p : bots)
            if (n < 3 && p != a && p != b && p->IsInMap(a) && p->GetExactDist(a) < 25.f && Idle(p) && urand(0, 99) < 30)
            {
                p->SetFacingToObject(a);
                p->HandleEmoteCommand(urand(0, 1) ? EMOTE_ONESHOT_CHEER : EMOTE_ONESHOT_APPLAUD);
                ++n;
            }
    }

    void DuelPass(Online const& o, uint32 diff)
    {
        // results first (queued by the hook)
        std::vector<DuelEnd> ends;
        {
            std::lock_guard l(duelLock);
            ends.swap(duelEnds);
        }
        for (DuelEnd const& e : ends)
        {
            Player* w = ObjectAccessor::FindPlayer(e.winner);
            Player* l = ObjectAccessor::FindPlayer(e.loser);
            duels.erase(std::remove_if(duels.begin(), duels.end(), [&](Duel const& d)
                { return (d.a == e.winner || d.a == e.loser) && (d.b == e.winner || d.b == e.loser); }), duels.end());
            if (e.type != DUEL_WON || o.real.empty())
                continue;
            ++duelsFought;
            if (w && IsRandomBot(w) && urand(0, 99) < 60)
                Amdwow::BotLife::SayKey(w, Amdwow::BotLife::SAY_NEAR, "duel_win", l);
            if (l && IsRandomBot(l) && urand(0, 99) < 60)
                Amdwow::BotLife::SayKey(l, Amdwow::BotLife::SAY_NEAR, "duel_lose", w);
            if (w && l)
                Cheer(w, l, o.bots);
        }
        uint32 now = Now();
        // running challenges: walk up, then ask
        for (auto it = duels.begin(); it != duels.end();)
        {
            Player* a = ObjectAccessor::FindPlayer(it->a);
            Player* b = ObjectAccessor::FindPlayer(it->b);
            bool drop = !a || !b || !a->IsInMap(b) || now >= it->until
                || (it->phase == 0 && !IsRandomBot(b) && !CanAsk(a, b));   // a real player who went stealth/invisible meanwhile
            if (!drop && it->phase == 0)
            {
                if (a->GetExactDist(b) <= 6.f)
                {
                    a->StopMoving();
                    a->GetMotionMaster()->Clear();
                    a->SetFacingToObject(b);
                    a->SetSelection(b->GetGUID());
                    if (a->CastSpell(b, SPELL_DUEL, true) == SPELL_CAST_OK)
                    {
                        ++duelsAsked;
                        it->phase = 1;
                        it->until = now + 150;   // a duel the server did not report ending is forgotten after 2.5 min
                        if (PlayerbotAI* ai = GET_PLAYERBOT_AI(a))
                            ai->SetNextCheckDelay(0);
                    }
                    else
                        drop = true;
                }
                else if (!a->isMoving())
                    a->GetMotionMaster()->MovePoint(0, b->GetPositionX() + frand(-2.f, 2.f), b->GetPositionY() + frand(-2.f, 2.f), b->GetPositionZ());
            }
            else if (!drop && it->phase == 1 && !a->duel && now > it->until - 140)
                drop = true;   // refused (low health) or over
            if (drop)
                it = duels.erase(it);
            else
                ++it;
        }
        duelTimer += diff;
        if (duelTimer < cfg.duelEvery * IN_MILLISECONDS)
            return;
        duelTimer = 0;
        if (!cfg.duel || o.real.empty() || urand(0, 99) >= cfg.duelChance)
            return;
        // a hub that a real player can see
        std::vector<size_t> seen;
        for (Player* p : o.real)
            if (int h = HubOf(p); h >= 0 && std::find(seen.begin(), seen.end(), size_t(h)) == seen.end())
                seen.push_back(size_t(h));
        if (seen.empty())
            return;
        size_t hub = seen[urand(0, seen.size() - 1)];
        if (uint32(std::count_if(duels.begin(), duels.end(), [&](Duel const& d) { return d.hub == hub; })) >= cfg.duelMax)
            return;
        std::vector<Player*> idle;
        for (Player* p : o.bots)
            if (p->GetLevel() >= 80 && HubOf(p) == int(hub) && Idle(p) && p->GetHealthPct() >= 90.f && PersonalityOf(p) != PERS_SILENT
                && !std::any_of(duels.begin(), duels.end(), [&](Duel const& d) { return d.a == p->GetGUID() || d.b == p->GetGUID(); }))
                idle.push_back(p);
        // optional: a PvP bot asks a real player (off unless botduel_players = 1)
        if (cfg.duelPlayers && urand(0, 99) < 20)
            for (Player* real : o.real)
            {
                if (HubOf(real) != int(hub) || real->duel || real->IsInCombat() || real->isMoving() || real->GetGroup())
                    continue;
                uint32& last = playerChallenged[real->GetGUID().GetCounter()];
                if (last && now - last < HOUR)
                    continue;
                for (Player* p : idle)
                    if (p->GetTeamId() == real->GetTeamId() && PersonalityOf(p) == PERS_PVP && p->GetExactDist(real) < 30.f && CanAsk(p, real))
                    {
                        last = now;
                        duels.push_back({ p->GetGUID(), real->GetGUID(), now + 25, 0, hub });
                        ++duelsPlayers;
                        return;
                    }
            }
        if (idle.size() < 2)
            return;
        Acore::Containers::RandomShuffle(idle);
        for (size_t i = 0; i < idle.size(); ++i)
        {
            Player* a = idle[i];
            if (a->isMoving())   // the challenger starts from a standstill; a moving bot can still be asked
                continue;
            uint8 pa = PersonalityOf(a);
            if (pa != PERS_PVP && pa != PERS_CHATTY && urand(0, 99) < 60)
                continue;
            for (size_t j = 0; j < idle.size(); ++j)
            {
                Player* b = idle[j];
                if (a == b || a->GetTeamId() != b->GetTeamId() || a->GetExactDist(b) > 40.f)
                    continue;
                duels.push_back({ a->GetGUID(), b->GetGUID(), now + 25, 0, hub });
                if (urand(0, 99) < 50)
                    Amdwow::BotLife::SayKey(a, Amdwow::BotLife::SAY_NEAR, "duel_ask", b);
                return;
            }
        }
    }
}

// ---------------------------------------------------------------------- public (amdwow_botplay.h)
namespace Amdwow::BotPlay
{
    bool InHubDuel(Player const* p)
    {
        ObjectGuid g = p->GetGUID();
        return std::any_of(duels.begin(), duels.end(), [&](Duel const& d) { return d.a == g || d.b == g; });
    }

    bool OfferJoin(Player* leader, Player* from, std::string const& msg)
    {
        if (!leader || !from)
            return false;
        {
            std::lock_guard l(joinLock);
            if (!recruitingLeaders.contains(leader->GetGUID().GetRawValue()))
                return false;
        }
        std::string m;
        for (char c : msg)
            m += char(std::tolower(static_cast<unsigned char>(c)));
        bool ask = m == "+" || m == "1" || m.find("inv") != std::string::npos || m.find("me") != std::string::npos
            || m.find("join") != std::string::npos || m.starts_with("lf") || m.find("can i") != std::string::npos;
        if (!ask)
            return false;
        std::lock_guard l(joinLock);
        if (joinQueue.size() < 50)
            joinQueue.push_back({ leader->GetGUID(), from->GetGUID() });
        return true;
    }

    bool CbTactics() { return cfg.cb; }
}

bool AmdwowInBotRaid(Player const* bot)
{
    if (!bot)
        return false;
    std::shared_lock l(raidSetLock);
    return raidMembers.contains(bot->GetGUID().GetCounter());
}

// ---------------------------------------------------------------------- scripts
class amdwow_botplay_player : public PlayerScript
{
public:
    amdwow_botplay_player() : PlayerScript("amdwow_botplay_player", { PLAYERHOOK_ON_DUEL_END, PLAYERHOOK_ON_PLAYER_JUST_DIED,
        PLAYERHOOK_ON_PLAYER_RESURRECT }) { }

    void OnPlayerJustDied(Player* p) override
    {
        if (!AmdwowInBotRaid(p))
            return;
        bool seen = SeenByRealPlayer(p);
        std::lock_guard l(diedLock);
        diedSeen[p->GetGUID().GetCounter()] = seen;
    }

    void OnPlayerResurrect(Player* p, float /*restore*/, bool& /*sickness*/) override
    {
        std::lock_guard l(diedLock);
        diedSeen.erase(p->GetGUID().GetCounter());
    }

    void OnPlayerDuelEnd(Player* winner, Player* loser, DuelCompleteType type) override
    {
        if (!winner || !loser || (!Amdwow::Bots::IsBot(winner) && !Amdwow::Bots::IsBot(loser)))
            return;
        std::lock_guard l(duelLock);
        if (duelEnds.size() < 100)
            duelEnds.push_back({ winner->GetGUID(), loser->GetGUID(), uint8(type) });
    }
};

class amdwow_botplay_world : public WorldScript
{
public:
    amdwow_botplay_world() : WorldScript("amdwow_botplay_world", { WORLDHOOK_ON_STARTUP, WORLDHOOK_ON_UPDATE, WORLDHOOK_ON_SHUTDOWN }) { }

    void OnStartup() override { LoadAll(); }
    void OnShutdown() override { EndAllRaids(); }

    void OnUpdate(uint32 diff) override
    {
        timer += diff;
        if (timer < 2 * IN_MILLISECONDS)
            return;
        uint32 step = timer;
        timer = 0;
        if (raids.empty() && homers.empty() && !cfg.raid && !cfg.duel)
            return;
        Online o = Collect();
        RaidPass(o, step);
        DuelPass(o, step);
    }

private:
    uint32 timer = 0;
};

class amdwow_botplay_commandscript : public CommandScript
{
public:
    amdwow_botplay_commandscript() : CommandScript("amdwow_botplay_commandscript") { }

    ChatCommandTable GetCommands() const override
    {
        static ChatCommandTable sub = {
            { "reload", HandleReload, SEC_GAMEMASTER, Console::Yes },
            { "raid",   HandleRaid,   SEC_GAMEMASTER, Console::Yes },
            { "stop",   HandleStop,   SEC_GAMEMASTER, Console::Yes },
            { "den",    HandleDen,    SEC_GAMEMASTER, Console::Yes },
            { "abraid", HandleAbRaid, SEC_GAMEMASTER, Console::Yes },
            { "",       HandleStats,  SEC_GAMEMASTER, Console::Yes },
        };
        static ChatCommandTable root = { { "botplay", sub } };
        return root;
    }

    static bool HandleStats(ChatHandler* handler)
    {
        handler->PSendSysMessage("Bot raids {} (max {}, {}/h budget, {} targets): {} running, {} started, {} kills ({} in the last hour), {} wipes, {} given up, {} players joined, {} player invites ({} %).",
            cfg.raid ? "on" : "off", cfg.raidMax, cfg.raidPerHour, targets.size(), raids.size(), raidsStarted, raidKills, killTimes.size(),
            raidWipes, raidGiveUps, playersJoined, raidInvitesSent, cfg.raidInvitePct);
        static char const* const phases[] = { "forming", "travelling", "arriving", "fighting", "done", "walking home", "walking the dungeon" };
        for (Raid const& r : raids)
            handler->PSendSysMessage("  #{} {}: {} bots{}, {} for {} s", r.id, r.bossName, r.members.size(),
                r.joined.empty() ? "" : Acore::StringFormat(" + {} players", r.joined.size()), phases[r.phase], Now() - r.started);
        for (std::string const& s : lastRaids)
            handler->PSendSysMessage("  log: {}", s);
        handler->PSendSysMessage("Duels {} (players {}): {} running, {} asked, {} fought, {} real players challenged.",
            cfg.duel ? "on" : "off", cfg.duelPlayers ? "on" : "off", duels.size(), duelsAsked, duelsFought, duelsPlayers);
        return true;
    }

    static bool HandleReload(ChatHandler* handler)
    {
        LoadAll();
        handler->PSendSysMessage("Bot play settings reloaded: {} raid targets.", targets.size());
        return true;
    }

    static bool HandleDen(ChatHandler* handler)
    {
        std::string why;
        if (StartDen(Collect(), &why))
            handler->PSendSysMessage("Dragon's Den run #{} formed ({} bots).", raids.back().id, raids.back().members.size());
        else
            handler->PSendSysMessage("No Dragon's Den run: {}.", why);
        return true;
    }

    static bool HandleRaid(ChatHandler* handler, Optional<uint32> spawn)
    {
        if (spawn && *spawn == DEN_ROW)
            return HandleDen(handler);
        std::string why;
        Online o = Collect();
        if (StartRaid(o, spawn.value_or(0), &why))
            handler->PSendSysMessage("Bot raid #{} formed for {} ({} bots).", raids.back().id, raids.back().bossName, raids.back().members.size());
        else
            handler->PSendSysMessage("No bot raid: {}.", why);
        return true;
    }

    static bool HandleAbRaid(ChatHandler* handler, std::string name, Optional<std::string> mode)
    {
        int want = !mode ? 0 : *mode == "pack" ? 1 : *mode == "single" ? 2 : 0;
        for (AbBase& b : abBases)
            if (b.name == name)
            {
                std::string why;
                if (StartAbBaseRaid(Collect(), b, &why, want))
                    handler->PSendSysMessage("AB base raid #{} formed from {} for {} ({} bots).", raids.back().id, name, raids.back().bossName, raids.back().members.size());
                else
                    handler->PSendSysMessage("No AB base raid from {}: {}.", name, why);
                return true;
            }
        handler->SendSysMessage("Landing: ab_horde or ab_alliance, then optionally pack or single.");
        return true;
    }

    static bool HandleStop(ChatHandler* handler)
    {
        size_t n = raids.size();
        EndAllRaids();
        handler->PSendSysMessage("{} bot raids ended.", n);
        return true;
    }
};

void AddAmdwowBotPlayScripts()
{
    new amdwow_botplay_player();
    new amdwow_botplay_world();
    new amdwow_botplay_commandscript();
}
