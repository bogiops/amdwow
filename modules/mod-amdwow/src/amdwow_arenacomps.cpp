
#include "ArenaTeam.h"
#include "ArenaTeamMgr.h"
#include "CharacterCache.h"
#include "WorldPacket.h"
#include "Group.h"
#include "BattlegroundQueue.h"
#include "BattlegroundMgr.h"
#include "Chat.h"
#include "CommandScript.h"
#include "DatabaseEnv.h"
#include "Log.h"
#include "ObjectAccessor.h"
#include "Player.h"
#include "Random.h"
#include "ScriptMgr.h"
#include "StringFormat.h"
#include "Playerbots.h"
#include "RandomPlayerbotMgr.h"
#include "amdwow_bots.h"
#include "amdwow_talentvariants.h"
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <map>
#include <vector>

using namespace Acore::ChatCommands;
namespace TV = Amdwow::TalentVariants;

namespace
{
    bool on = true;
    uint32 secs = 60;
    uint32 heal2 = 65, heal3 = 90, heal5two = 50;
    std::map<uint8, uint32> classWeight = { { CLASS_PALADIN, 30 }, { CLASS_PRIEST, 30 }, { CLASS_SHAMAN, 25 }, { CLASS_DRUID, 15 } };

    void LoadSettings()
    {
        if (QueryResult r = WorldDatabase.Query("SELECT name, value FROM amdwow_setting WHERE name LIKE 'botarena\\_comps%' OR name LIKE 'botarena\\_heal\\_%' OR name LIKE 'botarena\\_healw\\_%'"))
            do
            {
                std::string n = r->Fetch()[0].Get<std::string>();
                int32 v = std::max(0, r->Fetch()[1].Get<int32>());
                if (n == "botarena_comps") on = v != 0;
                else if (n == "botarena_comps_secs") secs = std::clamp<uint32>(v, 10, 3600);
                else if (n == "botarena_heal_2v2") heal2 = std::min<uint32>(v, 100);
                else if (n == "botarena_heal_3v3") heal3 = std::min<uint32>(v, 100);
                else if (n == "botarena_heal_5v5_two") heal5two = std::min<uint32>(v, 100);
                else if (n == "botarena_healw_paladin") classWeight[CLASS_PALADIN] = v;
                else if (n == "botarena_healw_priest") classWeight[CLASS_PRIEST] = v;
                else if (n == "botarena_healw_shaman") classWeight[CLASS_SHAMAN] = v;
                else if (n == "botarena_healw_druid") classWeight[CLASS_DRUID] = v;
            } while (r->NextRow());
    }

    uint32 Roll(uint32 teamId) { return (teamId * 2654435761u >> 7) % 100; }   // stable per team

    uint32 WantedHealers(ArenaTeam const* t)
    {
        uint32 r = Roll(t->GetId());
        switch (t->GetType())
        {
            case ARENA_TYPE_2v2: return r < heal2 ? 1 : 0;
            case ARENA_TYPE_3v3: return r < heal3 ? 1 : 0;
            case ARENA_TYPE_5v5: return r < heal5two ? 2 : 1;
            default: return 0;
        }
    }

    bool InArenaQueue(Player* p)
    {
        return p->InBattlegroundQueueForBattlegroundQueueType(BATTLEGROUND_QUEUE_2v2)
            || p->InBattlegroundQueueForBattlegroundQueueType(BATTLEGROUND_QUEUE_3v3)
            || p->InBattlegroundQueueForBattlegroundQueueType(BATTLEGROUND_QUEUE_5v5);
    }

    bool HasArenaTeam(Player* p)
    {
        for (uint8 s = ARENA_SLOT_2v2; s <= ARENA_SLOT_5v5; ++s)
            if (p->GetArenaTeamId(s) || sCharacterCache->GetCharacterArenaTeamIdByGuid(p->GetGUID(), s))
                return true;
        return false;
    }

    BattlegroundQueueTypeId const ARENA_QUEUES[3] = { BATTLEGROUND_QUEUE_2v2, BATTLEGROUND_QUEUE_3v3, BATTLEGROUND_QUEUE_5v5 };

    bool TeamUsable(ArenaTeam* t, std::vector<Player*>& members, bool& queued, std::string& why)
    {
        queued = false;
        if (t->GetMembersSize() < t->GetType())
        {
            why = "team not full";
            return false;
        }
        for (ArenaTeamMember const& m : t->GetMembers())
        {
            if (!sRandomPlayerbotMgr.IsRandomBot(m.Guid.GetCounter()))
            {
                why = "has a real player";
                return false;
            }
            Player* p = ObjectAccessor::FindConnectedPlayer(m.Guid);
            if (!p || !p->IsInWorld())
            {
                why = Acore::StringFormat("member {} offline", m.Name);
                return false;
            }
            if (p->InBattleground() || p->InArena())
            {
                why = Acore::StringFormat("{} in a battleground/arena", p->GetName());
                return false;
            }
            for (BattlegroundQueueTypeId q : ARENA_QUEUES)
                if (p->InBattlegroundQueueForBattlegroundQueueType(q))
                {
                    GroupQueueInfo gi;
                    if (sBattlegroundMgr->GetBattlegroundQueue(q).GetPlayerGroupInfoData(p->GetGUID(), &gi) && gi.IsInvitedToBGInstanceGUID)
                    {
                        why = Acore::StringFormat("{} invited to a match", p->GetName());
                        return false;
                    }
                    queued = true;
                }
            members.push_back(p);
        }
        return true;
    }

    void Dequeue(std::vector<Player*> const& members, Player* leaving)
    {
        for (Player* p : members)
            for (BattlegroundQueueTypeId q : ARENA_QUEUES)
                if (p->InBattlegroundQueueForBattlegroundQueueType(q))
                {
                    uint32 idx = p->GetBattlegroundQueueIndex(q);
                    p->RemoveBattlegroundQueueId(q);
                    sBattlegroundMgr->GetBattlegroundQueue(q).RemovePlayer(p->GetGUID(), true);
                    WorldPacket data;
                    sBattlegroundMgr->BuildBattlegroundStatusPacket(&data, nullptr, uint8(idx), STATUS_NONE, 0, 0, 0, TEAM_NEUTRAL);
                    p->SendDirectMessage(&data);
                }
        if (leaving && leaving->GetGroup())
            leaving->GetGroup()->RemoveMember(leaving->GetGUID());
    }

    struct Counts { uint32 teams = 0, withHealer = 0, healers = 0, twoHealers = 0; };

    std::map<uint32, Counts> Census()
    {
        std::map<uint32, Counts> c;
        for (auto const& [id, t] : sArenaTeamMgr->GetArenaTeams())
        {
            bool allBots = true;
            uint32 h = 0;
            for (ArenaTeamMember const& m : t->GetMembers())
            {
                if (!sRandomPlayerbotMgr.IsRandomBot(m.Guid.GetCounter())) { allBots = false; break; }
                if (Player* p = ObjectAccessor::FindConnectedPlayer(m.Guid))
                    if (TV::IsHealerSpec(p)) ++h;
            }
            if (!allBots || t->GetMembersSize() == 0)
                continue;
            Counts& k = c[t->GetType()];
            ++k.teams; k.healers += h;
            if (h) ++k.withHealer;
            if (h >= 2) ++k.twoHealers;
        }
        return c;
    }

    Player* FindNewcomer(TeamId faction, uint8 tier, uint32* seen = nullptr)
    {
        for (int gap = 0; gap <= 1; ++gap)
        {
            std::vector<Player*> c;
            uint32 sum = 0;
            {
                std::shared_lock lock(*HashMapHolder<Player>::GetLock());
                for (auto const& [guid, p] : ObjectAccessor::GetPlayers())
                {
                    if (!p || p->GetLevel() < 80 || p->GetTeamId() != faction || !TV::CanHeal(p) || !sRandomPlayerbotMgr.IsRandomBot(p))
                        continue;
                    uint8 v = Amdwow::Bots::KitVipLevel(p);
                    if (std::abs(int(v) - int(tier)) != gap || InArenaQueue(p) || !TV::IsIdle(p) || HasArenaTeam(p))
                        continue;
                    if (uint32 w = classWeight[p->getClass()]) { c.push_back(p); sum += w; }
                    if (seen) ++*seen;
                }
            }
            if (c.empty() || !sum)
                continue;
            uint32 r = urand(0, sum - 1);
            for (Player* p : c)
            {
                uint32 w = classWeight[p->getClass()];
                if (r < w) return p;
                r -= w;
            }
        }
        return nullptr;
    }

    // one change at most; returns a line for the log / GM, empty when nothing was done. dry: change nothing, put one line per team
    // that wants a healer (or is blocked) into `why` (.arenacomps why)
    std::string Pass(bool dry = false, std::vector<std::string>* why = nullptr)
    {
        std::vector<ArenaTeam*> teams;
        for (auto const& [id, t] : sArenaTeamMgr->GetArenaTeams())
            teams.push_back(t);
        std::sort(teams.begin(), teams.end(), [](ArenaTeam* a, ArenaTeam* b) { return a->GetId() < b->GetId(); });
        auto Why = [&](ArenaTeam* t, uint32 have, uint32 want, std::string const& r)
        {
            if (why)
                why->push_back(Acore::StringFormat("{}v{} id {} '{}': healers {}/{}: {}", t->GetType(), t->GetType(), t->GetId(), t->GetName(), have, want, r));
        };

        std::string gearLine;
        for (ArenaTeam* t : teams)
        {
            bool allBots = true;
            for (ArenaTeamMember const& m : t->GetMembers())
                if (!sRandomPlayerbotMgr.IsRandomBot(m.Guid.GetCounter())) allBots = false;
            if (!allBots)
                continue;   // teams with a real player are never touched (not listed)
            uint32 want = WantedHealers(t);
            std::vector<Player*> members;
            bool queued = false;
            std::string blocked;
            if (!TeamUsable(t, members, queued, blocked))
            {
                Why(t, 0, want, "skipped: " + blocked);
                continue;
            }
            uint32 have = 0;
            for (Player* p : members)
                if (TV::IsHealerSpec(p)) ++have;

            // 3) wrong-spec gear on a VIP0 healer (cheap check, one per pass)
            if (gearLine.empty() && !dry)
                for (Player* p : members)
                    if (TV::IsHealerSpec(p) && TV::IsIdle(p) && TV::FixHealerGear(p))
                    {
                        gearLine = Acore::StringFormat("{} ({}v{} '{}') regeared for its healer spec", p->GetName(), t->GetType(), t->GetType(), t->GetName());
                        break;
                    }
            if (have >= want)
                continue;

            // 1) re-spec a member who can heal (a queued team keeps its place: talents change, the queue does not)
            Player* respec = nullptr;
            for (Player* p : members)
                if (TV::CanHeal(p) && !TV::IsHealerSpec(p) && TV::IsIdle(p)) { respec = p; break; }
            if (respec)
            {
                if (dry) { Why(t, have, want, Acore::StringFormat("would re-spec {} to healer", respec->GetName())); continue; }
                bool ok = TV::MakeHealer(respec);
                return Acore::StringFormat("{}v{} '{}' (id {}): {} re-specced to healer{}", t->GetType(), t->GetType(), t->GetName(), t->GetId(),
                    respec->GetName(), ok ? "" : " (MISMATCH, the talent pass finishes it)");
            }
            if (std::any_of(members.begin(), members.end(), [](Player* p) { return TV::CanHeal(p); }))
            {
                Why(t, have, want, "a healing-class member is busy (combat, dungeon ...): next pass");
                continue;
            }

            // 2) swap a DPS member for a healer of the same faction and gear tier
            std::map<uint8, uint32> perClass;
            for (Player* p : members) ++perClass[p->getClass()];
            Player* out = nullptr;
            for (Player* p : members)
                if (p->GetGUID() != t->GetCaptain() && TV::IsIdle(p)
                    && (!out || perClass[p->getClass()] > perClass[out->getClass()]))
                    out = p;
            if (!out)
            {
                Why(t, have, want, "no idle non-captain member to swap out (combat, dungeon ...)");
                continue;
            }
            uint32 seen = 0;
            Player* in = FindNewcomer(out->GetTeamId(), Amdwow::Bots::KitVipLevel(out), &seen);
            if (!in)
            {
                Why(t, have, want, Acore::StringFormat("no idle teamless healer-class bot of {}'s faction and VIP{} +-1", out->GetName(),
                    uint32(Amdwow::Bots::KitVipLevel(out))));
                continue;
            }
            if (dry)
            {
                Why(t, have, want, Acore::StringFormat("would swap {} out for {} (class {}, VIP{}){}; {} candidates", out->GetName(), in->GetName(),
                    uint32(in->getClass()), uint32(Amdwow::Bots::KitVipLevel(in)), queued ? ", after taking the team out of its arena queue" : "", seen));
                continue;
            }
            if (queued)
                Dequeue(members, out);
            else if (out->GetGroup())
                out->GetGroup()->RemoveMember(out->GetGUID());
            std::string outName = out->GetName();
            t->DelMember(out->GetGUID(), true);
            if (!t->AddMember(in->GetGUID()))
            {
                t->AddMember(out->GetGUID());   // put it back as it was
                t->SetRatingForAll(t->GetRating());
                t->SaveToDB(true);
                continue;
            }
            t->SetRatingForAll(t->GetRating());   // as playerbots does when a team fills; the team rating stays
            for (ArenaTeamMember& m : t->GetMembers())
            {
                m.MatchMakerRating = m.PersonalRating;
                m.MaxMMR = std::max(m.MaxMMR, m.PersonalRating);
            }
            t->SaveToDB(true);
            bool ok = TV::IsHealerSpec(in) || TV::MakeHealer(in);
            return Acore::StringFormat("{}v{} '{}' (id {}): {} left, {} (class {}, VIP{}) joined as healer{}{}", t->GetType(), t->GetType(), t->GetName(),
                t->GetId(), outName, in->GetName(), uint32(in->getClass()), uint32(Amdwow::Bots::KitVipLevel(in)),
                queued ? " (team taken out of its arena queue first)" : "", ok ? "" : " (MISMATCH, the talent pass finishes it)");
        }
        return gearLine;
    }

    char const* ClassName(uint8 c)
    {
        static char const* const n[12] = { "?", "Warrior", "Paladin", "Hunter", "Rogue", "Priest", "DK", "Shaman", "Mage", "Warlock", "?", "Druid" };
        return c < 12 ? n[c] : "?";
    }

    // .arenaregroup: see the header. Returns the summary and one line per team that changes or cannot be fixed.
    std::vector<std::string> Regroup(bool apply)
    {
        std::vector<std::string> out;
        std::vector<ArenaTeam*> teams;
        for (auto const& [id, t] : sArenaTeamMgr->GetArenaTeams())
            teams.push_back(t);
        std::sort(teams.begin(), teams.end(), [](ArenaTeam* a, ArenaTeam* b)
            { return a->GetType() != b->GetType() ? a->GetType() < b->GetType() : a->GetId() < b->GetId(); });

        // free bots: online, idle, level 80, random, no arena team, not in an arena queue
        std::vector<Player*> pool;
        {
            std::shared_lock lock(*HashMapHolder<Player>::GetLock());
            for (auto const& [guid, p] : ObjectAccessor::GetPlayers())
                if (p && p->IsInWorld() && p->GetLevel() >= 80 && sRandomPlayerbotMgr.IsRandomBot(p) && !InArenaQueue(p) && TV::IsIdle(p) && !HasArenaTeam(p))
                    pool.push_back(p);
        }
        std::sort(pool.begin(), pool.end(), [](Player* a, Player* b) { return a->GetGUID().GetCounter() < b->GetGUID().GetCounter(); });
        auto Tier = [](Player* p) { return Amdwow::Bots::KitTier(p->GetGUID().GetCounter()); };

        uint32 kept = 0, changed = 0, real = 0, busy = 0, movedOut = 0, movedIn = 0, unfixed = 0;
        for (ArenaTeam* t : teams)
        {
            std::string head = Acore::StringFormat("team {} ({}v{} '{}')", t->GetId(), t->GetType(), t->GetType(), t->GetName());
            bool allBots = t->GetMembersSize() > 0;
            for (ArenaTeamMember const& m : t->GetMembers())
                if (!sRandomPlayerbotMgr.IsRandomBot(m.Guid.GetCounter())) allBots = false;
            if (!allBots)
            {
                ++real;
                out.push_back(head + " left alone: has a member that is not a random bot");
                continue;
            }
            std::vector<Player*> members;
            bool queued = false;
            std::string blocked;
            if (!TeamUsable(t, members, queued, blocked))
            {
                ++busy;
                out.push_back(head + " skipped for now: " + blocked);
                continue;
            }
            std::map<uint8, uint32> cnt;
            for (Player* p : members)
                if (p->GetLevel() >= 80) ++cnt[Tier(p)];
            if (cnt.empty())
            {
                ++busy;
                out.push_back(head + " skipped: no level-80 member");
                continue;
            }
            uint32 top = 0;
            for (auto const& [tier, n] : cnt) top = std::max(top, n);
            uint8 teamTier = 0xFF;
            Player* cap = ObjectAccessor::FindConnectedPlayer(t->GetCaptain());
            if (cap && cap->GetLevel() >= 80 && cnt[Tier(cap)] == top)
                teamTier = Tier(cap);
            else
                for (auto const& [tier, n] : cnt)
                    if (n == top) { teamTier = tier; break; }

            std::vector<Player*> leave;
            for (Player* p : members)
                if (p->GetLevel() < 80 || Tier(p) != teamTier) leave.push_back(p);
            if (leave.empty())
            {
                ++kept;
                continue;
            }
            ++changed;
            TeamId faction = members.front()->GetTeamId();
            std::vector<std::string> parts;
            bool dequeued = false;
            for (Player* o : leave)
            {
                ++movedOut;
                std::string who = Acore::StringFormat("{} ({} lvl {} vip{})", o->GetName(), ClassName(o->getClass()), o->GetLevel(), uint32(Tier(o)));
                if (!TV::IsIdle(o))
                {
                    ++unfixed;
                    parts.push_back(who + " stays for now: busy (combat, dungeon ...)");
                    continue;
                }
                bool healerPlace = TV::IsHealerSpec(o);
                std::map<uint8, uint32> has;
                for (ArenaTeamMember const& m : t->GetMembers())
                    if (m.Guid != o->GetGUID()) ++has[m.Class];
                Player* in = nullptr;
                for (int pass = 0; pass < 2 && !in; ++pass)
                    for (Player* c : pool)
                    {
                        if (c->GetTeamId() != faction || Tier(c) != teamTier)
                            continue;
                        bool ok = pass == 0 ? c->getClass() == o->getClass()
                                            : (healerPlace ? TV::CanHeal(c) : !has[c->getClass()]);
                        if (ok) { in = c; break; }
                    }
                if (!in)
                {
                    ++unfixed;
                    parts.push_back(who + (healerPlace ? " stays: no free healing-class bot of this tier" : " stays: no free bot of this tier that keeps the comp"));
                    continue;
                }
                pool.erase(std::find(pool.begin(), pool.end(), in));
                std::string inWho = Acore::StringFormat("{} ({} vip{}{})", in->GetName(), ClassName(in->getClass()), uint32(Tier(in)),
                    in->getClass() != o->getClass() ? ", class changed" : "");
                if (!apply)
                {
                    ++movedIn;
                    parts.push_back(who + " out, " + inWho + " in");
                    continue;
                }
                if (queued && !dequeued)
                {
                    Dequeue(members, o);
                    dequeued = true;
                }
                else if (o->GetGroup())
                    o->GetGroup()->RemoveMember(o->GetGUID());
                ObjectGuid outGuid = o->GetGUID();
                bool wasCaptain = t->GetCaptain() == outGuid;
                if (wasCaptain)
                    for (ArenaTeamMember const& m : t->GetMembers())
                        if (m.Guid != outGuid) { t->SetCaptain(m.Guid); break; }
                t->DelMember(outGuid, true);
                if (!t->AddMember(in->GetGUID()))
                {
                    t->AddMember(outGuid);   // put it back as it was
                    if (wasCaptain)
                        t->SetCaptain(outGuid);
                    t->SetRatingForAll(t->GetRating());
                    t->SaveToDB(true);
                    ++unfixed;
                    parts.push_back(who + " stays: the server refused " + in->GetName());
                    continue;
                }
                t->SetRatingForAll(t->GetRating());
                for (ArenaTeamMember& m : t->GetMembers())
                {
                    m.MatchMakerRating = m.PersonalRating;
                    m.MaxMMR = std::max(m.MaxMMR, m.PersonalRating);
                }
                t->SaveToDB(true);
                bool specOk = !healerPlace || TV::IsHealerSpec(in) || TV::MakeHealer(in);
                ++movedIn;
                parts.push_back(who + " out, " + inWho + " in" + (healerPlace ? (specOk ? " as healer" : " as healer (MISMATCH, the talent pass finishes it)") : ""));
            }
            std::string line = Acore::StringFormat("{}, {}, tier vip{}: ", head, faction == TEAM_ALLIANCE ? "A" : "H", uint32(teamTier));
            for (size_t i = 0; i < parts.size(); ++i)
                line += (i ? "; " : "") + parts[i];
            out.push_back(line);
        }
        out.insert(out.begin(), Acore::StringFormat("Arena regroup {}: teams {}: already one tier and level 80: {}; {}: {}; left alone (real player): {}; skipped for now (offline, in a match, invited): {}. Members out: {}; replacements {}: {}; places not fixed: {}",
            apply ? "APPLIED" : "dry run (nothing changed)", teams.size(), kept, apply ? "changed" : "would change", changed, real, busy, movedOut,
            apply ? "joined" : "found", movedIn, unfixed));
        return out;
    }

    std::string CensusLine()
    {
        std::string s;
        for (auto const& [type, k] : Census())
            s += Acore::StringFormat("{}{}v{}: {} of {} teams with a healer ({} healers, {} teams with two)", s.empty() ? "" : "; ",
                type, type, k.withHealer, k.teams, k.healers, k.twoHealers);
        return s.empty() ? std::string("no bot arena teams") : s;
    }
}

class amdwow_arenacomps_world : public WorldScript
{
public:
    amdwow_arenacomps_world() : WorldScript("amdwow_arenacomps_world", { WORLDHOOK_ON_UPDATE }) { }

    void OnUpdate(uint32 diff) override
    {
        _t += diff;
        if (_t < secs * IN_MILLISECONDS)
            return;
        _t = 0;
        LoadSettings();
        if (!on)
            return;
        std::string line = Pass();
        if (!line.empty())
            LOG_INFO("module", "AMDWoW arena comps: {}", line);
    }

private:
    uint32 _t = 0;
};

class amdwow_arenacomps_commandscript : public CommandScript
{
public:
    amdwow_arenacomps_commandscript() : CommandScript("amdwow_arenacomps_commandscript") { }

    ChatCommandTable GetCommands() const override
    {
        static ChatCommandTable sub = {
            { "run", HandleRun,    SEC_GAMEMASTER, Console::Yes },
            { "why", HandleWhy,    SEC_GAMEMASTER, Console::Yes },
            { "",    HandleCensus, SEC_GAMEMASTER, Console::Yes },
        };
        static ChatCommandTable regroup = {
            { "dry",   HandleRegroupDry,   SEC_GAMEMASTER,    Console::Yes },
            { "apply", HandleRegroupApply, SEC_ADMINISTRATOR, Console::Yes },
        };
        static ChatCommandTable root = { { "arenacomps", sub }, { "arenaregroup", regroup } };
        return root;
    }

    static bool HandleCensus(ChatHandler* handler)
    {
        handler->PSendSysMessage("Arena comps {} (every {} s): {}", on ? "on" : "off", secs, CensusLine());
        return true;
    }

    static bool HandleWhy(ChatHandler* handler)
    {
        LoadSettings();
        std::vector<std::string> why;
        Pass(true, &why);
        if (why.empty())
            handler->SendSysMessage("Arena comps: every all-bot team has the healers it should (or nothing to report).");
        for (std::string const& l : why)
            handler->SendSysMessage(l);
        return true;
    }

    static bool HandleRegroupDry(ChatHandler* handler)
    {
        for (std::string const& l : Regroup(false))
            handler->SendSysMessage(l);
        return true;
    }

    static bool HandleRegroupApply(ChatHandler* handler)
    {
        for (std::string const& l : Regroup(true))
        {
            handler->SendSysMessage(l);
            LOG_INFO("module", "AMDWoW arena regroup: {}", l);
        }
        return true;
    }

    static bool HandleRun(ChatHandler* handler)
    {
        LoadSettings();
        std::string line = Pass();
        handler->PSendSysMessage("Arena comps pass: {}", line.empty() ? std::string("nothing to change") : line);
        if (!line.empty())
            LOG_INFO("module", "AMDWoW arena comps: {}", line);
        return true;
    }
};

void AddAmdwowArenaCompsScripts()
{
    new amdwow_arenacomps_world();
    new amdwow_arenacomps_commandscript();
}
