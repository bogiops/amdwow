#include "DatabaseEnv.h"
#include "Field.h"
#include "QueryResult.h"
#include "ItemTemplate.h"
#include "Log.h"
#include "ScriptMgr.h"
#include <array>
#include <mutex>
#include <unordered_map>

namespace
{
    struct Stock
    {
        int32 armor = 0;
        float dmgSum = -1.f;   // stock dmg_min1 + dmg_max1 (-1: not a weapon row)
        std::array<int32, MAX_ITEM_PROTO_STATS> stat{};
        std::array<uint8, MAX_ITEM_PROTO_STATS> type{};
    };
    std::unordered_map<uint32, Stock> gStock;
    std::once_flag gOnce;

    void Load()
    {
        auto read = [](char const* sql, bool weapon)
        {
            QueryResult r = WorldDatabase.Query(sql);
            if (!r)
                return;
            do
            {
                Field* f = r->Fetch();
                Stock s;
                uint32 c = 0;
                s.armor = f[1].Get<int32>();
                if (weapon)
                {
                    s.dmgSum = f[2].Get<float>() + f[3].Get<float>();
                    c = 4;
                }
                else
                    c = 2;
                for (uint32 i = 0; i < MAX_ITEM_PROTO_STATS; ++i)
                {
                    s.type[i] = f[c + 2 * i].IsNull() ? 0 : f[c + 2 * i].Get<uint8>();
                    s.stat[i] = f[c + 2 * i + 1].IsNull() ? 0 : f[c + 2 * i + 1].Get<int32>();
                }
                gStock[f[0].Get<uint32>()] = s;
            } while (r->NextRow());
        };
        std::string stats;
        for (uint32 i = 1; i <= MAX_ITEM_PROTO_STATS; ++i)
            stats += ", `stat_type" + std::to_string(i) + "`, `stat_value" + std::to_string(i) + "`";
        read(("SELECT `entry`, `armor`, `dmg_min1`, `dmg_max1`" + stats + " FROM `amdwow_item_stock`").c_str(), true);
        read(("SELECT `entry`, `armor`" + stats + " FROM `amdwow_t9_base`").c_str(), false);
        if (gStock.empty())
            LOG_WARN("module", "AMDWoW item stock: 0 items read from amdwow_item_stock / amdwow_t9_base: bot gear scoring uses live values");
        else
            LOG_INFO("module", "AMDWoW item stock: {} scaled items known for bot gear scoring", gStock.size());
    }

    Stock const* Find(ItemTemplate const* proto)
    {
        std::call_once(gOnce, Load);
        auto it = proto ? gStock.find(proto->ItemId) : gStock.end();
        return it == gStock.end() ? nullptr : &it->second;
    }
}

// the stock value of the item's stat line `index` (the live value when the item is not scaled or the line changed type)
int32 AmdwowStockItemStat(ItemTemplate const* proto, uint32 index, int32 live)
{
    Stock const* s = Find(proto);
    if (!s || index >= MAX_ITEM_PROTO_STATS || s->type[index] != proto->ItemStat[index].ItemStatType)
        return live;
    return s->stat[index];
}

// the stock armor (the live value when not scaled)
uint32 AmdwowStockItemArmor(ItemTemplate const* proto, uint32 live)
{
    Stock const* s = Find(proto);
    return s ? uint32(std::max(0, s->armor)) : live;
}

// stock / live weapon damage (1 when not scaled)
float AmdwowStockItemDamageFactor(ItemTemplate const* proto)
{
    Stock const* s = Find(proto);
    if (!s || s->dmgSum < 0.f)
        return 1.f;
    float live = proto->Damage[0].DamageMin + proto->Damage[0].DamageMax;
    return live > 0.f ? s->dmgSum / live : 1.f;
}

class amdwow_itemstock_world : public WorldScript
{
public:
    amdwow_itemstock_world() : WorldScript("amdwow_itemstock_world", { WORLDHOOK_ON_STARTUP }) { }
    void OnStartup() override { std::call_once(gOnce, Load); }
};

void AddAmdwowItemStockScripts()
{
    new amdwow_itemstock_world();
}
