#include "amdwow_citybattle.h"
#include "amdwow_vip.h"
#include "Chat.h"
#include "CommandScript.h"
#include "Creature.h"
#include "DatabaseEnv.h"
#include "Log.h"
#include "LootMgr.h"
#include "ObjectAccessor.h"
#include "ObjectMgr.h"
#include "Player.h"
#include "ScriptMgr.h"
#include <algorithm>
#include <map>
#include <memory>
#include <mutex>
#include <tuple>
#include <vector>

using namespace Acore::ChatCommands;

namespace
{
    // entry (creature loot id, 0 = any reference list), item, reference, group, loot mode, min, max, chance
    using LineKey = std::tuple<uint32, uint32, int32, uint8, uint16, uint8, uint8, float>;
    using Rooms = std::map<LineKey, float>;

    std::shared_ptr<Rooms const> rooms;     // swapped as a whole by the reload command, read by the map threads
    std::mutex roomsLock;

    // the reload command and the test roll run on the world thread, the hook on the map threads
    struct TestRoll { bool on = false; uint32 lootId = 0; float bonus = 1.f; };
    thread_local TestRoll test;

    std::shared_ptr<Rooms const> GetRooms()
    {
        std::lock_guard<std::mutex> guard(roomsLock);
        return rooms;
    }

    void LoadTable(char const* table, bool reference, Rooms& out)
    {
        QueryResult r = WorldDatabase.Query("SELECT Entry, Item, Reference, Chance, LootMode, GroupId, MinCount, MaxCount FROM {} WHERE GroupId > 0", table);
        if (!r)
            return;
        struct Group { float sum = 0.f; bool equalPart = false; std::vector<LineKey> lines; };
        std::map<std::pair<uint32, uint8>, Group> groups;
        do
        {
            Field* f = r->Fetch();
            uint32 entry = f[0].Get<uint32>();
            float chance = f[3].Get<float>();
            uint8 groupId = f[5].Get<uint8>();
            Group& g = groups[{ entry, groupId }];
            g.sum += chance;
            g.equalPart |= chance <= 0.f;
            g.lines.emplace_back(reference ? 0 : entry, f[1].Get<uint32>(), f[2].Get<int32>(), groupId,
                std::max<uint16>(f[4].Get<uint16>(), 1), f[6].Get<uint8>(), f[7].Get<uint8>(), chance);
        } while (r->NextRow());
        for (auto const& [id, g] : groups)
        {
            float room = g.equalPart || g.sum >= 100.f ? 1.f : 100.f / g.sum;
            for (LineKey const& line : g.lines)   // the same line in two reference lists: the smaller room, so that neither runs over
                if (auto [it, fresh] = out.emplace(line, room); !fresh)
                    it->second = std::min(it->second, room);
        }
    }

    std::size_t LoadRooms()
    {
        auto fresh = std::make_shared<Rooms>();
        LoadTable("creature_loot_template", false, *fresh);
        LoadTable("reference_loot_template", true, *fresh);
        std::size_t n = fresh->size();
        std::lock_guard<std::mutex> guard(roomsLock);
        rooms = std::move(fresh);
        return n;
    }

    // how far the chances of the line's group can grow together; 1 (no bonus) for a line that isn't known
    float RoomOf(LootStoreItem const* item, uint32 lootId)
    {
        std::shared_ptr<Rooms const> all = GetRooms();
        if (!all)
            return 1.f;
        LineKey key(lootId, item->itemid, item->reference, item->groupid, item->lootmode, item->mincount, item->maxcount, item->chance);
        auto it = lootId ? all->find(key) : all->end();
        if (it == all->end())   // not a line of the creature itself: one of a reference list
        {
            std::get<0>(key) = 0;
            it = all->find(key);
        }
        return it == all->end() ? 1.f : it->second;
    }

    uint32 LootIdOf(Player const* player, Loot const& loot)
    {
        Creature const* c = loot.sourceWorldObjectGUID.IsCreatureOrVehicle() ? ObjectAccessor::GetCreature(*player, loot.sourceWorldObjectGUID) : nullptr;
        return c ? c->GetCreatureTemplate()->lootid : 0;
    }
}

class amdwow_loot_bonus : public GlobalScript
{
public:
    amdwow_loot_bonus() : GlobalScript("amdwow_loot_bonus") { }

    // sure lines (100 %) and quest items are left alone
    bool OnItemRoll(Player const* player, LootStoreItem const* item, float& chance, Loot& loot, LootStore const& store) override
    {
        if ((!player && !test.on) || &store != &LootTemplates_Creature || item->needs_quest || chance <= 0.f || chance >= 100.f)
            return true;
        float bonus = test.on ? test.bonus : Amdwow::VipDropFactor(player) * Amdwow::CityBattle::LootFactor(player);
        if (bonus <= 1.f)
            return true;
        if (item->groupid)
        {
            uint32 lootId = test.on ? test.lootId : LootIdOf(player, loot);
            if (!test.on && !lootId)
                return true;   // no creature to look the list up by: no bonus rather than a wrong one
            bonus = std::min(bonus, RoomOf(item, lootId));
        }
        chance = std::min(100.f, chance * bonus);
        return true;
    }
};

class amdwow_loot_bonus_world : public WorldScript
{
public:
    amdwow_loot_bonus_world() : WorldScript("amdwow_loot_bonus_world") { }
    void OnStartup() override
    {
        LOG_INFO("module", "AMDWoW: loot bonus knows {} grouped loot lines", LoadRooms());
    }
};

class amdwow_loot_bonus_command : public CommandScript
{
public:
    amdwow_loot_bonus_command() : CommandScript("amdwow_loot_bonus_command") { }

    ChatCommandTable GetCommands() const override
    {
        static ChatCommandTable sub =
        {
            { "roll",   HandleRoll,   SEC_ADMINISTRATOR, Console::Yes },
            { "reload", HandleReload, SEC_ADMINISTRATOR, Console::Yes },
        };
        static ChatCommandTable root = { { "lootbonus", sub } };
        return root;
    }

    static bool HandleReload(ChatHandler* handler)
    {
        handler->PSendSysMessage("Loot bonus: {} grouped loot lines read.", LoadRooms());
        return true;
    }

    // rolls a creature loot id, or a reference list if no creature has that id, through the core and counts what drops; nobody gets anything
    static bool HandleRoll(ChatHandler* handler, uint32 lootId, uint32 vip, bool winner, uint32 times)
    {
        LootTemplate const* own = LootTemplates_Creature.GetLootFor(lootId);
        LootTemplate const* tab = own ? own : LootTemplates_Reference.GetLootFor(lootId);
        if (!tab || vip > 6 || !times || times > 100000)
        {
            handler->SendSysMessage("Usage: .lootbonus roll <loot id> <vip 0-6> <city battle winner 0/1> <times, up to 100000>");
            return true;
        }
        test = { true, own ? lootId : 0, Amdwow::VipDropFactor(uint8(vip)) * (winner ? Amdwow::CityBattle::LootFactor() : 1.f) };
        std::map<uint32, uint32> drops;   // item -> in how many rolls it dropped
        for (uint32 i = 0; i < times; ++i)
        {
            Loot loot;
            tab->Process(loot, LootTemplates_Creature, LOOT_MODE_DEFAULT, nullptr);
            for (LootItem const& it : loot.items)
                ++drops[it.itemid];
        }
        float bonus = test.bonus;
        test = {};
        std::vector<std::pair<uint32, uint32>> sorted(drops.begin(), drops.end());
        std::stable_sort(sorted.begin(), sorted.end(), [](auto const& a, auto const& b) { return a.second > b.second; });
        handler->PSendSysMessage("{} {} rolled {} times, bonus x{:.3f}, {} different items (the 40 most frequent, per 100 rolls):",
            own ? "Creature loot" : "Reference list", lootId, times, bonus, sorted.size());
        for (std::size_t i = 0; i < sorted.size() && i < 40; ++i)
        {
            ItemTemplate const* t = sObjectMgr->GetItemTemplate(sorted[i].first);
            handler->PSendSysMessage("  {} {}: {:.2f}", sorted[i].first, t ? t->Name1 : "?", 100.0 * sorted[i].second / times);
        }
        return true;
    }
};

void AddAmdwowLootBonusScripts()
{
    new amdwow_loot_bonus();
    new amdwow_loot_bonus_world();
    new amdwow_loot_bonus_command();
}
