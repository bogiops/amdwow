#include "Chat.h"
#include "ChatCommand.h"
#include "CommandScript.h"
#include "DatabaseEnv.h"
#include "GameTime.h"
#include "Item.h"
#include "Log.h"
#include "Map.h"
#include "ObjectAccessor.h"
#include "Player.h"
#include "ScriptMgr.h"
#include "StringFormat.h"
#include "World.h"
#include "Group.h"
#include "Playerbots.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "RandomPlayerbotMgr.h"
#include "PlayerbotFactory.h"
#include "AiFactory.h"
#include "amdwow_bots.h"
#include "amdwow_talentspells.h"
#include "amdwow_talentvariants.h"
#include "DBCStores.h"
#include "amdwow_botplay.h"
#include <algorithm>
#include <array>
#include <map>
#include <unordered_map>
#include <unordered_set>
#include <vector>

bool AmdwowDuelLabBusy(Player* p);

using namespace Acore::ChatCommands;

namespace
{
    constexpr std::array<std::array<uint8, 3>, MAX_CLASSES> LAB_BUILD = { {
        {}, { 3, 4, 5 }, { 3, 4, 5 }, { 3, 4, 5 }, { 3, 4, 5 }, { 3, 4, 5 }, { 4, 5, 6 }, { 3, 4, 5 }, { 4, 5, 6 }, { 3, 4, 5 }, {}, { 4, 5, 6 } } };

    struct Share { uint8 build; uint32 share; };
    std::array<std::vector<Share>, MAX_CLASSES> shares;   // world.amdwow_bot_spec; world thread only

    bool on = true;
    uint32 batch = 3, secs = 20;
    uint32 done = 0, failed = 0;
    std::unordered_map<uint32, uint8> forced;   // guid -> index, until restart (.talvar force)

    std::string const& NameOf(uint8 cls, uint8 idx) { return sPlayerbotAIConfig.PremadeSpecName[cls][idx]; }

    bool HealTree(uint8 cls, uint8 tree)
    {
        switch (cls)
        {
            case CLASS_PALADIN: return tree == 0;
            case CLASS_PRIEST:  return tree < 2;
            case CLASS_SHAMAN:
            case CLASS_DRUID:   return tree == 2;
            default:            return false;
        }
    }

    std::array<uint32, 3> LinkTabs(uint8 cls, uint8 idx)
    {
        std::array<uint32, 3> t{};
        std::string const& l = sPlayerbotAIConfig.PremadeSpecLink[cls][idx][80];
        uint8 tab = 0;
        for (char ch : l)
        {
            if (ch == '-') { if (++tab > 2) break; continue; }
            if (ch >= '0' && ch <= '9') t[tab] += uint32(ch - '0');
        }
        return t;
    }

    bool HealerBuild(uint8 cls, uint8 idx)
    {
        std::array<uint32, 3> const pts = LinkTabs(cls, idx);
        return HealTree(cls, uint8(std::ranges::max_element(pts) - pts.begin()));
    }

    // the build this bot should have, -1 if its class has none in the table
    int32 Desired(Player* p)
    {
        uint32 const g = p->GetGUID().GetCounter();
        if (auto it = forced.find(g); it != forced.end())
            return it->second;
        uint8 const cls = p->getClass();
        bool const healer = sRandomPlayerbotMgr.GetValue(g, "amdwowHealer") != 0;
        std::vector<Share> own;
        std::ranges::copy_if(shares[cls], std::back_inserter(own), [cls, healer](Share const& s) { return !healer || HealerBuild(cls, s.build); });
        uint32 sum = 0;
        for (Share const& s : own)
            sum += s.share;
        if (!sum)
            return -1;
        // A multiple of the golden ratio: guids an equal step apart (playerbots makes ten characters per account, one of each class) spread evenly, so
        // the shares come out to within a bot or two. A random-looking hash left specs up to half away from their share with 50 bots per class.
        uint32 roll = uint32(uint64(uint32(g * 2654435769u)) * sum >> 32);
        for (Share const& s : own)
        {
            if (roll < s.share)
                return s.build;
            roll -= s.share;
        }
        return -1;
    }

    struct Extra { uint8 variant; uint32 talentId; uint8 ranks; };
    std::map<std::pair<uint8, uint8>, std::vector<Extra>> extras;   // (class, main tree) -> picks; world thread only
    uint32 extraSpent = 0;

    TalentEntry const* TalentBySpell(uint32 spell)
    {
        for (uint32 i = 0; i < sTalentStore.GetNumRows(); ++i)
            if (TalentEntry const* t = sTalentStore.LookupEntry(i))
                if (t->RankID[0] == spell)
                    return t;
        return nullptr;
    }

    void LoadExtras()
    {
        extras.clear();
        uint32 n = 0, bad = 0;
        if (QueryResult r = WorldDatabase.Query("SELECT class, tree, variant, spell, ranks FROM amdwow_talent_extra ORDER BY class, tree, ord"))
            do
            {
                Field* f = r->Fetch();
                TalentEntry const* t = TalentBySpell(f[3].Get<uint32>());
                if (!t) { ++bad; LOG_ERROR("module", "AMDWoW talent extras: spell {} is no first-rank talent", f[3].Get<uint32>()); continue; }
                extras[{ f[0].Get<uint8>(), f[1].Get<uint8>() }].push_back({ f[2].Get<uint8>(), t->TalentID, f[4].Get<uint8>() });
                ++n;
            } while (r->NextRow());
        LOG_INFO("module", "AMDWoW talent extras: {} picks ({} bad)", n, bad);
    }

    void LoadShares()
    {
        for (std::vector<Share>& v : shares)
            v.clear();
        if (QueryResult r = WorldDatabase.Query("SELECT class, build, share FROM amdwow_bot_spec ORDER BY class, build"))
            do
            {
                Field* f = r->Fetch();
                uint8 const cls = f[0].Get<uint8>(), build = f[1].Get<uint8>();
                if (cls >= MAX_CLASSES || build >= MAX_SPECNO || sPlayerbotAIConfig.PremadeSpecLink[cls][build][80].empty())
                    LOG_ERROR("module", "AMDWoW talent variants: amdwow_bot_spec names build {}.{}, playerbots.conf has no level-80 link for it", uint32(cls), uint32(build));
                else
                    shares[cls].push_back({ build, f[2].Get<uint32>() });
            } while (r->NextRow());
    }

    uint8 MaxRank(TalentEntry const* t)
    {
        uint8 m = 0;
        while (m < MAX_TALENT_RANK && t->RankID[m]) ++m;
        return m;
    }

    uint8 RankOf(Player* p, TalentEntry const* t)
    {
        for (int8 r = MAX_TALENT_RANK - 1; r >= 0; --r)
            if (t->RankID[r] && p->HasTalent(t->RankID[r], p->GetActiveSpec()))
                return uint8(r + 1);
        return 0;
    }

    // one rank at a time up to `ranks`; Player::LearnTalent checks points, the tree's tier and the talent it depends on
    uint32 LearnUpTo(Player* p, TalentEntry const* t, uint8 ranks)
    {
        uint32 spent = 0;
        uint8 want = std::min(ranks, MaxRank(t));
        for (uint8 have = RankOf(p, t); have < want && p->GetFreeTalentPoints(); )
        {
            p->LearnTalent(t->TalentID, have);
            uint8 now = RankOf(p, t);
            if (now <= have)
                break;   // not learnable yet (tier, dependency)
            spent += now - have;
            have = now;
        }
        return spent;
    }

    // the class's talents of one tree (tab page 0-2), lowest row first
    std::vector<TalentEntry const*> TreeTalents(Player* p, uint8 page)
    {
        std::vector<TalentEntry const*> v;
        for (uint32 i = 0; i < sTalentStore.GetNumRows(); ++i)
            if (TalentEntry const* t = sTalentStore.LookupEntry(i))
                if (TalentTabEntry const* tab = sTalentTabStore.LookupEntry(t->TalentTab))
                    if ((tab->ClassMask & p->getClassMask()) && tab->tabpage == page)
                        v.push_back(t);
        std::sort(v.begin(), v.end(), [](TalentEntry const* a, TalentEntry const* b) { return a->Row != b->Row ? a->Row < b->Row : a->Col < b->Col; });
        return v;
    }

    ItemTemplate const* HeldWeapon(Player* p)
    {
        Item* held = p->GetItemByPos(INVENTORY_SLOT_BAG_0, EQUIPMENT_SLOT_MAINHAND);
        return held && held->GetTemplate()->Class == ITEM_CLASS_WEAPON ? held->GetTemplate() : nullptr;
    }

    // Talent.dbc, Arms, row 4 (counted from 0): Poleaxe Specialization column 0, Mace 2, Sword 3; and their first ranks
    constexpr std::array<std::pair<uint32, uint32>, 3> SPECIALIZATIONS = { { { 0, 12700 }, { 2, 12284 }, { 3, 12281 } } };
    uint32 SpecializationColumn(uint8 cls, ItemTemplate const* weapon)
    {
        if (cls != CLASS_WARRIOR || !weapon)
            return 0;
        switch (weapon->SubClass)
        {
            case ITEM_SUBCLASS_WEAPON_SWORD:
            case ITEM_SUBCLASS_WEAPON_SWORD2: return 3;
            case ITEM_SUBCLASS_WEAPON_MACE:
            case ITEM_SUBCLASS_WEAPON_MACE2:  return 2;
            default:                          return 0;
        }
    }

    // a pick of one of the three goes to the one of the weapon; every other pick stays
    TalentEntry const* ForWeapon(TalentEntry const* t, uint8 cls, ItemTemplate const* weapon)
    {
        if (cls != CLASS_WARRIOR || !weapon || std::ranges::none_of(SPECIALIZATIONS, [t](auto const& x) { return x.second == t->RankID[0]; }))
            return t;
        auto const it = std::ranges::find(SPECIALIZATIONS, SpecializationColumn(cls, weapon), &std::pair<uint32, uint32>::first);
        return TalentBySpell(it->second);
    }

    uint32 SpendExtras(Player* p, int32 buildIdx = -1, ItemTemplate const* weapon = nullptr)
    {
        if (!p->GetFreeTalentPoints())
            return 0;
        std::map<uint8, uint32> pts = AiFactory::GetPlayerSpecTabs(p);
        std::array<uint8, 3> order = { 0, 1, 2 };   // trees by points spent, most first
        std::stable_sort(order.begin(), order.end(), [&](uint8 a, uint8 b) { return pts[a] > pts[b]; });
        uint32 spent = 0;
        // 1) the class/spec list first (this variant's rows and the tree's common rows, in list order), so the per-build picks own
        //    the extra points (finishing the build's part-way talents first could spend all of VIP1's points before the list);
        //    twice, since a pick can open the tier of an earlier one
        uint32 variant = buildIdx >= 0 ? uint32(buildIdx) + 1 : sRandomPlayerbotMgr.GetValue(p->GetGUID().GetCounter(), "amdwowSpec");
        auto listPass = [&]()
        {
            if (auto it = extras.find({ p->getClass(), order[0] }); it != extras.end())
                for (Extra const& e : it->second)
                    if (e.variant == 255 || uint32(e.variant) + 1 == variant)
                        if (TalentEntry const* t = sTalentStore.LookupEntry(e.talentId))
                            spent += LearnUpTo(p, ForWeapon(t, p->getClass(), weapon), e.ranks);
        };
        listPass();
        listPass();
        // 2) then finish what the build left part-way, main tree first
        for (uint8 page : order)
            for (TalentEntry const* t : TreeTalents(p, page))
                if (uint8 r = RankOf(p, t); r && r < MaxRank(t))
                    spent += LearnUpTo(p, t, MaxRank(t));
        listPass();
        // 3) whatever is left: second tree, then the third, lowest row first, full ranks
        for (uint8 k = 1; k < 3 && p->GetFreeTalentPoints(); ++k)
            for (int pass = 0; pass < 3 && p->GetFreeTalentPoints(); ++pass)
                for (TalentEntry const* t : TreeTalents(p, order[k]))
                    spent += LearnUpTo(p, t, MaxRank(t));
        if (spent)
        {
            p->SendTalentsInfoData(false);
            extraSpent += spent;
        }
        return spent;
    }

    // One number for what the build is made of (talent string, bonus list, points to spend, glyph row) and what the bot has now (every
    // talent, every glyph). Apply() stores it. Comparing only the points per tree would let a bot keep other talents
    // than its build's as long as the sums fit, and would not look at glyphs.
    uint32 Fingerprint(Player* p, uint8 idx)
    {
        uint8 const cls = p->getClass();
        uint32 h = 2166136261u;   // FNV-1a
        auto add = [&h](uint32 v)
        {
            for (uint8 i = 0; i < 4; ++i, v >>= 8)
                h = (h ^ (v & 0xFF)) * 16777619u;
        };
        add(idx);
        for (char c : sPlayerbotAIConfig.PremadeSpecLink[cls][idx][80])
            add(uint8(c));
        for (uint8 tree = 0; tree < 3; ++tree)
            if (auto it = extras.find({ cls, tree }); it != extras.end())
                for (Extra const& e : it->second)
                    if (e.variant == 255 || e.variant == idx)
                    {
                        add(e.talentId);
                        add(e.ranks);
                    }
        add(p->CalculateTalentsPoints());
        for (uint32 item : sPlayerbotAIConfig.ParsedSpecGlyph[cls][idx])
            add(item);
        add(SpecializationColumn(p->getClass(), HeldWeapon(p)));   // a warrior who changes the kind of weapon learns that one's specialization
        std::vector<uint32> has;
        for (auto const& [spell, t] : p->GetTalentMap())
            if (t && t->State != PLAYERSPELL_REMOVED && t->IsInSpec(p->GetActiveSpec()))
                has.push_back(spell);
        std::ranges::sort(has);
        for (uint32 spell : has)
            add(spell);
        for (uint8 slot = 0; slot < MAX_GLYPH_SLOT_INDEX; ++slot)
            add(p->GetGlyph(slot));
        h &= 0x7FFFFFFF;    // the value's column is a signed INT: a larger number would be lost at the next restart
        return h ? h : 1;   // playerbots drops a value of 0
    }

    bool Matches(Player* p, uint8 idx)
    {
        uint32 g = p->GetGUID().GetCounter();
        if (sRandomPlayerbotMgr.GetValue(g, "amdwowSpec") != uint32(idx) + 1 || sRandomPlayerbotMgr.GetValue(g, "amdwowBuild") != Fingerprint(p, idx))
            return false;
        std::map<uint8, uint32> have = AiFactory::GetPlayerSpecTabs(p);
        std::array<uint32, 3> want = LinkTabs(p->getClass(), idx);
        // at least the build in every tree: points beyond it are the VIP extras (SpendExtras); none may be left unspent
        for (uint8 t = 0; t < 3; ++t)
            if (have[t] < want[t])
                return false;
        return p->GetFreeTalentPoints() == 0;
    }

    bool GroupedWithPlayer(Player* p)
    {
        Group* grp = p->GetGroup();
        if (!grp) return false;
        for (GroupReference* r = grp->GetFirstMember(); r; r = r->next())
            if (Player* m = r->GetSource())
                if (!Amdwow::Bots::IsBot(m))
                    return true;
        return false;
    }

    bool Idle(Player* p)
    {
        return p->IsInWorld() && !p->IsBeingTeleported() && p->IsAlive() && !p->IsInCombat() && !p->duel && !p->InBattleground()
            && !p->InArena() && !p->IsInFlight() && p->GetMapId() != 37 && !(p->GetMap() && p->GetMap()->IsDungeon())
            && !GroupedWithPlayer(p) && !AmdwowDuelLabBusy(p) && !AmdwowInBotRaid(p);
    }

    bool Apply(Player* p, uint8 idx)
    {
        uint8 cls = p->getClass();
        if (sPlayerbotAIConfig.PremadeSpecLink[cls][idx][80].empty())
            return false;
        ItemTemplate const* weapon = HeldWeapon(p);
        ObjectGuid const offHand = Amdwow::TalentVariants::OffHandGuid(p);
        p->resetTalents(true);
        Amdwow::TalentVariants::DropTalentLeftovers(p);   // while it has no talent at all
        Amdwow::TalentVariants::LearnBuild(p, idx, weapon);
        Amdwow::TalentVariants::AfterTalentChange(p, offHand);
        uint32 g = p->GetGUID().GetCounter();
        sRandomPlayerbotMgr.SetValue(g, "amdwowSpec", uint32(idx) + 1);
        SpendExtras(p, idx, weapon);   // the VIP talent bonus of its gear tier, if any
        PlayerbotFactory factory(p, p->GetLevel());
        factory.InitAvailableSpells();   // trainer spells that need a talent: its higher ranks, Greater Blessing of Sanctuary
        factory.InitGlyphs();            // the build's own row, by the stored "specNo"
        sRandomPlayerbotMgr.SetValue(g, "amdwowBuild", Fingerprint(p, idx));
        Amdwow::Bots::SpecChanged(p);   // another role or weapon
        if (PlayerbotAI* ai = GET_PLAYERBOT_AI(p))
            ai->ResetStrategies(false);
        p->SaveToDB(false, false);
        bool ok = Matches(p, idx);
        ok ? ++done : ++failed;
        LOG_INFO("module", "AMDWoW talent variants: {} ({} {}) -> {}.{} '{}'{}", p->GetName(), uint32(cls), uint32(AiFactory::GetPlayerSpecTab(p)),
                 uint32(cls), uint32(idx), NameOf(cls, idx), ok ? "" : Acore::StringFormat(" MISMATCH (free points {})", p->GetFreeTalentPoints()));
        return ok;
    }

    std::vector<Player*> Level80Bots()
    {
        std::vector<Player*> v;
        std::shared_lock lock(*HashMapHolder<Player>::GetLock());
        for (auto const& [guid, p] : ObjectAccessor::GetPlayers())
            if (p && p->IsInWorld() && p->GetLevel() >= 80 && sRandomPlayerbotMgr.IsRandomBot(p))
                v.push_back(p);
        return v;
    }

    void Pass()
    {
        uint32 n = 0;
        for (Player* p : Level80Bots())
        {
            if (n >= batch) break;
            int32 want = Desired(p);
            if (want < 0 || Matches(p, uint8(want)) || !Idle(p))
                continue;
            Apply(p, uint8(want));
            ++n;
        }
    }

    void LoadSettings()
    {
        LoadExtras();
        LoadShares();
        on = true; batch = 3; secs = 20;
        if (QueryResult r = WorldDatabase.Query("SELECT name, value FROM amdwow_setting WHERE name LIKE 'talvar%'"))
            do
            {
                std::string n = r->Fetch()[0].Get<std::string>();
                int32 v = r->Fetch()[1].Get<int32>();
                if (n == "talvar") on = v != 0;
                else if (n == "talvar_batch") batch = uint32(std::clamp(v, 1, 50));
                else if (n == "talvar_secs") secs = uint32(std::clamp(v, 5, 3600));
            } while (r->NextRow());
    }

    Player* Target(ChatHandler* handler, Optional<std::string> const& name)
    {
        if (name)
            return ObjectAccessor::FindPlayerByName(*name, false);
        return handler->getSelectedPlayer();
    }
}

class amdwow_talentvariants_world : public WorldScript
{
public:
    amdwow_talentvariants_world() : WorldScript("amdwow_talentvariants_world", { WORLDHOOK_ON_STARTUP, WORLDHOOK_ON_UPDATE }) { }

    void OnStartup() override
    {
        LoadSettings();
        size_t builds = 0;
        for (std::vector<Share> const& v : shares)
            builds += v.size();
        LOG_INFO("module", "AMDWoW talent variants: {} builds, {}, {} bots every {} s", builds, on ? "on" : "off", batch, secs);
    }

    void OnUpdate(uint32 diff) override
    {
        timer += diff;
        if (timer < secs * IN_MILLISECONDS)
            return;
        timer = 0;
        if (on)
            Pass();
    }

private:
    uint32 timer = 0;
};

class amdwow_talentvariants_commandscript : public CommandScript
{
public:
    amdwow_talentvariants_commandscript() : CommandScript("amdwow_talentvariants_commandscript") { }

    ChatCommandTable GetCommands() const override
    {
        static ChatCommandTable sub = {
            { "reload", HandleReload, SEC_GAMEMASTER, Console::Yes },
            { "show",   HandleShow,   SEC_GAMEMASTER, Console::Yes },
            { "apply",  HandleApply,  SEC_GAMEMASTER, Console::Yes },
            { "force",  HandleForce,  SEC_GAMEMASTER, Console::Yes },
            { "",       HandleStatus, SEC_GAMEMASTER, Console::Yes },
        };
        static ChatCommandTable root = { { "talvar", sub } };
        return root;
    }

    static bool HandleStatus(ChatHandler* handler)
    {
        std::map<std::pair<uint8, uint8>, uint32> have;
        uint32 bots = 0, ok = 0, pending = 0;
        for (Player* p : Level80Bots())
        {
            int32 want = Desired(p);
            if (want < 0) continue;
            ++bots;
            if (Matches(p, uint8(want))) { ++ok; ++have[{ p->getClass(), uint8(want) }]; }
            else ++pending;
        }
        handler->PSendSysMessage("Talent variants {}: {} level-80 random bots online, {} on their build, {} pending ({} bots every {} s). Applied {}, mismatches {}. Extra (VIP) points spent {}.",
                                 on ? "on" : "off", bots, ok, pending, batch, secs, done, failed, extraSpent);
        std::string line;
        for (auto const& [k, n] : have)
            line += Acore::StringFormat("{}.{} {}: {}; ", uint32(k.first), uint32(k.second), NameOf(k.first, k.second), n);
        if (!line.empty()) handler->SendSysMessage(line);
        return true;
    }

    static bool HandleShow(ChatHandler* handler, Optional<std::string> name)
    {
        Player* p = Target(handler, name);
        if (!p) { handler->SendSysMessage("No such player online (or select one)."); return true; }
        int32 want = Desired(p);
        std::map<uint8, uint32> t = AiFactory::GetPlayerSpecTabs(p);
        uint32 g = p->GetGUID().GetCounter();
        handler->PSendSysMessage("{}: class {}, {}wants {} '{}'. Stored amdwowSpec {}, specNo {}. Points {}/{}/{} = {} of {} (VIP talent level {}), free {}. {}",
                                 p->GetName(), uint32(p->getClass()), sRandomPlayerbotMgr.GetValue(g, "amdwowHealer") ? "arena healer, " : "",
                                 want, want >= 0 ? NameOf(p->getClass(), uint8(want)) : std::string("-"),
                                 int32(sRandomPlayerbotMgr.GetValue(g, "amdwowSpec")) - 1, int32(sRandomPlayerbotMgr.GetValue(g, "specNo")) - 1,
                                 t[0], t[1], t[2], t[0] + t[1] + t[2], p->CalculateTalentsPoints(), uint32(Amdwow::Bots::TalentVipLevel(p)),
                                 p->GetFreeTalentPoints(), want >= 0 && Matches(p, uint8(want)) ? "On its build." : "Not on its build yet.");
        return true;
    }

    static bool HandleApply(ChatHandler* handler, Optional<std::string> name)
    {
        Player* p = Target(handler, name);
        if (!p || !sRandomPlayerbotMgr.IsRandomBot(p)) { handler->SendSysMessage("Name or select an online random bot."); return true; }
        int32 want = Desired(p);
        if (want < 0) { handler->SendSysMessage("No variants for this bot's class/spec."); return true; }
        bool ok = Apply(p, uint8(want));
        handler->PSendSysMessage("{} -> {} '{}': {}", p->GetName(), want, NameOf(p->getClass(), uint8(want)), ok ? "done" : "MISMATCH, see Server.log");
        return true;
    }

    static bool HandleForce(ChatHandler* handler, std::string name, uint8 idx)
    {
        Player* p = ObjectAccessor::FindPlayerByName(name, false);
        if (!p || !sRandomPlayerbotMgr.IsRandomBot(p)) { handler->SendSysMessage("Name an online random bot."); return true; }
        if (idx >= MAX_SPECNO || sPlayerbotAIConfig.PremadeSpecLink[p->getClass()][idx][80].empty())
        {
            handler->SendSysMessage("That class has no level-80 build at this index.");
            return true;
        }
        forced[p->GetGUID().GetCounter()] = idx;
        bool ok = Apply(p, idx);
        handler->PSendSysMessage("{} pinned to {} '{}' until restart: {}", p->GetName(), uint32(idx), NameOf(p->getClass(), idx), ok ? "done" : "MISMATCH, see Server.log");
        return true;
    }

    static bool HandleReload(ChatHandler* handler)
    {
        LoadSettings();
        handler->PSendSysMessage("Talent variants {}: {} bots every {} s.", on ? "on" : "off", batch, secs);
        return true;
    }
};

void Amdwow::TalentVariants::LearnBuild(Player* p, uint8 idx, ItemTemplate const* mainHand)
{
    PlayerbotFactory::InitTalentsBySpecNo(p, idx, true);   // reset + learn the build; also stores "specNo"
    uint32 const col = SpecializationColumn(p->getClass(), mainHand);
    if (!col)
        return;
    std::vector<std::vector<uint32>> link = sPlayerbotAIConfig.ParsedSpecLinkOrder[p->getClass()][idx][80];
    bool moved = false;
    for (std::vector<uint32>& t : link)   // tree, row, column, ranks
        if (t[0] == 0 && t[1] == 4 && t[2] == 0)
        {
            t[2] = col;
            moved = true;
        }
    if (moved)
        PlayerbotFactory::InitTalentsByParsedSpecLink(p, link, true);
}

int32 Amdwow::TalentVariants::SavedIndex(Player* p)
{
    uint32 m = p ? sRandomPlayerbotMgr.GetValue(p->GetGUID().GetCounter(), "amdwowSpec") : 0;
    return m ? int32(m) - 1 : -1;
}

std::string Amdwow::TalentVariants::BuildName(uint8 cls, int32 idx)
{
    if (idx < 0 || cls >= MAX_CLASSES || idx >= MAX_SPECNO)
        return "";
    return sPlayerbotAIConfig.PremadeSpecName[cls][idx];
}

int32 Amdwow::TalentVariants::PvpIndexFor(uint8 cls, uint8 tree)
{
    return cls < MAX_CLASSES && tree < 3 && LAB_BUILD[cls][tree] ? LAB_BUILD[cls][tree] : -1;
}

uint32 Amdwow::TalentVariants::SpendExtraTalents(Player* player, int32 buildIdx)
{
    return player ? SpendExtras(player, buildIdx) : 0;
}

bool Amdwow::TalentVariants::CanHeal(Player const* p)
{
    return HealTree(p->getClass(), 0) || HealTree(p->getClass(), 2);
}

bool Amdwow::TalentVariants::IsHealerSpec(Player* p)
{
    return HealTree(p->getClass(), AiFactory::GetPlayerSpecTab(p));
}

bool Amdwow::TalentVariants::IsIdle(Player* p) { return p && Idle(p); }

namespace
{
    // healer stats on an item: Intellect, Spirit, spell power, mp5 (+) against Strength, Agility, attack power, ArP, expertise (-)
    int32 HealFit(ItemTemplate const* t)
    {
        int32 s = 0;
        for (uint32 i = 0; i < t->StatsCount && i < MAX_ITEM_PROTO_STATS; ++i)
            switch (t->ItemStat[i].ItemStatType)
            {
                case ITEM_MOD_INTELLECT: case ITEM_MOD_SPIRIT: case ITEM_MOD_SPELL_POWER: case ITEM_MOD_MANA_REGENERATION: ++s; break;
                case ITEM_MOD_STRENGTH: case ITEM_MOD_AGILITY: case ITEM_MOD_ATTACK_POWER: case ITEM_MOD_ARMOR_PENETRATION_RATING:
                case ITEM_MOD_EXPERTISE_RATING: --s; break;
                default: break;
            }
        return s;
    }

    // equipped pieces with healer stats / with melee stats (weapons, armor, jewelry)
    std::pair<uint32, uint32> HealGearCount(Player* p)
    {
        uint32 good = 0, bad = 0;
        for (uint8 slot = EQUIPMENT_SLOT_START; slot < EQUIPMENT_SLOT_END; ++slot)
            if (Item* it = p->GetItemByPos(INVENTORY_SLOT_BAG_0, slot))
            {
                int32 f = HealFit(it->GetTemplate());
                if (f > 0) ++good; else if (f < 0) ++bad;
            }
        return { good, bad };
    }
}

bool Amdwow::TalentVariants::FixHealerGear(Player* p)
{
    if (!p || Amdwow::Bots::KitVipLevel(p) > 0 || !IsHealerSpec(p) || !Amdwow::Bots::CanChangeGear(p))
        return false;
    Item* mh = p->GetItemByPos(INVENTORY_SLOT_BAG_0, EQUIPMENT_SLOT_MAINHAND);
    if (mh && (HealFit(mh->GetTemplate()) > 0 || (mh->GetEntry() >= 922400 && mh->GetEntry() < 922500)))
        return false;
    uint32 g = p->GetGUID().GetCounter(), now = uint32(GameTime::GetGameTime().count());
    if (uint32 last = sRandomPlayerbotMgr.GetValue(g, "amdwowHealGear"); last && now - last < 86400)
        return false;
    sRandomPlayerbotMgr.SetValue(g, "amdwowHealGear", now);
    Amdwow::Bots::GiveStockGear(p, false);
    p->SaveToDB(false, false);
    Item* nmh = p->GetItemByPos(INVENTORY_SLOT_BAG_0, EQUIPMENT_SLOT_MAINHAND);
    if (!nmh || HealFit(nmh->GetTemplate()) <= 0)
    {
        // fallback: Royal Scepter of Terenas II (50734, stock ilvl-264 one-hand mace, Int + spell power; every healing class can use
        // maces), like the stock epics VIP0 bots wear
        uint16 dest;
        if (p->CanEquipNewItem(EQUIPMENT_SLOT_MAINHAND, dest, 50734, true) == EQUIP_ERR_OK)
        {
            if (nmh)
                p->DestroyItem(INVENTORY_SLOT_BAG_0, EQUIPMENT_SLOT_MAINHAND, true);
            p->EquipNewItem(dest, 50734, true);
            p->SaveToDB(false, false);
            nmh = p->GetItemByPos(INVENTORY_SLOT_BAG_0, EQUIPMENT_SLOT_MAINHAND);
        }
    }
    auto [good, bad] = HealGearCount(p);
    bool ok = nmh && HealFit(nmh->GetTemplate()) > 0;
    LOG_INFO("module", "AMDWoW arena comps: {} (VIP0 healer) regeared by playerbots: main hand {} '{}' {}; {} pieces with healer stats, {} with melee stats",
        p->GetName(), nmh ? nmh->GetEntry() : 0, nmh ? nmh->GetTemplate()->Name1 : std::string("-"), ok ? "OK" : "STILL NO HEALER STATS", good, bad);
    return true;
}

bool Amdwow::TalentVariants::MakeHealer(Player* p)
{
    if (!p || !CanHeal(p))
        return false;
    uint32 const g = p->GetGUID().GetCounter();
    sRandomPlayerbotMgr.SetValue(g, "amdwowHealer", 1);
    int32 const idx = Desired(p);
    if (idx < 0 || !HealerBuild(p->getClass(), uint8(idx)))
        return false;
    Apply(p, uint8(idx));
    FixHealerGear(p);
    return IsHealerSpec(p);
}

void AddAmdwowTalentVariantScripts()
{
    new amdwow_talentvariants_world();
    new amdwow_talentvariants_commandscript();
}
