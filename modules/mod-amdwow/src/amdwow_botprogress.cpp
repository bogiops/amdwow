#include "amdwow_botlife.h"
#include "amdwow_botplay.h"
#include "amdwow_bots.h"
#include "amdwow_botsetup.h"
#include "Chat.h"
#include "ChatCommand.h"
#include "CommandScript.h"
#include "Creature.h"
#include "DatabaseEnv.h"
#include "DBCStores.h"
#include "GameTime.h"
#include "Item.h"
#include "Log.h"
#include "MotionMaster.h"
#include "ObjectAccessor.h"
#include "ObjectMgr.h"
#include "Player.h"
#include "Random.h"
#include "ScriptMgr.h"
#include "StringFormat.h"
#include "World.h"
#include "Playerbots.h"
#include <unordered_map>
#include "PlayerbotAI.h"
#include "PlayerbotFactory.h"
#include "RandomPlayerbotMgr.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <mutex>
#include <unordered_map>
#include <unordered_set>
#include <vector>

bool AmdwowDuelLabBusy(Player* p);

using namespace Acore::ChatCommands;
using namespace Amdwow::BotLife;

namespace
{
    constexpr uint8 MAX_STAGE = 6;
    bool progressOn = true, errandsOn = true;
    std::array<uint32, MAX_STAGE + 1> stageAt = { 0, 120, 400, 900, 1700, 3000, 5000 };
    enum Mix : uint8 { MIX_STOCK, MIX_T7_LOW, MIX_T7_4, MIX_T7_5, MIX_T7_6, MIX_T9, MIX_XMAS, MIX_EASTER, MIX_COUNT };
    bool startAtPick = false;
    std::array<uint32, MIX_COUNT> mixWeights = { 0, 0, 0, 0, 0, 0, 0, 0 };   // stock epics, $$-$$$, $$$$, $$$$$, $$$$$$ T7, Extreme T9, Christmas, Easter
    bool mixOn = false;       // any mix weight set (LoadSettings)
    uint32 holidayPct = 30;
    uint32 errandsDone = 0, errandsTele = 0, dressed = 0, glows = 0;

    uint32 Hash(uint32 guid, uint32 salt)
    {
        uint32 h = guid * 2654435761u ^ (salt * 0x9E3779B9u + 0x1234567u);
        h ^= h >> 15; h *= 0x85EBCA6Bu; h ^= h >> 13; h *= 0xC2B2AE35u; h ^= h >> 16;
        return h;
    }

    // The bot's VIP gear tier: the one definition in amdwow_bots.cpp (weights 'bot_vip0'..'bot_vip7'). 0 = no VIP kit: VIP0, or a VIP's second character.
    uint8 GearTier(uint32 guidLow) { return Amdwow::Bots::KitTier(guidLow); }

    // ------------------------------------------------------------------ progress store
    struct Prog { double points = 0; double wp = 0; bool dirty = false; uint8 dressedStage = 255; };
    // World thread, except that a City Battle kill (AmdwowBotWpChange) and a gear reset (DressAgain) come from map threads while the world
    // thread waits for them: progLock guards the lookups and inserts those can run at the same time. References stay valid across inserts.
    std::unordered_map<uint32, Prog> prog;
    std::mutex progLock;
    bool progLoaded = false;

    uint8 MixOf(uint32 g)   // fixed per character
    {
        uint32 sum = 0;
        for (uint32 w : mixWeights) sum += w;
        if (!sum)
            return MIX_COUNT;   // mix off
        uint32 roll = Hash(g, 31) % sum;
        uint8 m = 0;
        while (m + 1 < MIX_COUNT && roll >= mixWeights[m]) roll -= mixWeights[m++];
        return m;
    }

    uint8 PickStage(uint32 g);
    uint8 Ceiling(uint32 g) { return Amdwow::Bots::VipAlt(g) ? std::max<uint8>(PickStage(g), 3) : PickStage(g); }
    uint8 PickStage(uint32 g)
    {
        if (!mixOn)   // before the mix: by personality (pvp, collector, helper, chatty, silent), +-1 per bot
        {
            static int const base[PERS_COUNT] = { 5, 6, 5, 4, 4 };
            int c = base[PersonalityOfGuid(g)] + int(Hash(g, 21) % 3) - 1;
            return uint8(std::clamp(c, 3, int(MAX_STAGE)));
        }
        switch (MixOf(g))
        {
            case MIX_STOCK: return 0;
            case MIX_T7_LOW: return uint8(1 + Hash(g, 32) % 2);   // $$ or $$$
            case MIX_T7_4: return 3;
            case MIX_T7_5: return 4;
            case MIX_T7_6: return 5;
            case MIX_XMAS: return uint8(2 + Hash(g, 32) % 4);     // Christmas base, Lvl 1, Lvl 2 or Lvl 3
            default: return MAX_STAGE;                            // Extreme T9, Easter Day
        }
    }

    uint8 StageOf(uint32 g, Prog const& p)
    {
        uint8 s = 0;
        for (uint8 i = 1; i <= MAX_STAGE; ++i)
            if (p.points >= stageAt[i]) s = i;
        return std::min(s, Ceiling(g));
    }

    Prog& Get(uint32 g)
    {
        std::lock_guard<std::mutex> guard(progLock);
        auto [it, fresh] = prog.try_emplace(g);
        if (fresh)
        {
            static uint32 const share[MAX_STAGE + 1] = { 20, 20, 18, 15, 12, 9, 6 };
            uint32 r = Hash(g, 22) % 100, s = 0;
            while (s < MAX_STAGE && r >= share[s]) r -= share[s++];
            uint32 lo = stageAt[s], hi = s < MAX_STAGE ? stageAt[s + 1] : stageAt[s] + 1000;
            it->second.points = lo + (Hash(g, 23) % std::max<uint32>(1, hi - lo));
            it->second.dirty = true;
        }
        if (startAtPick && mixOn)
            if (uint32 need = stageAt[Ceiling(g)]; it->second.points < need)
            {
                it->second.points = need;
                it->second.dirty = true;
            }
        return it->second;
    }

    void LoadProgress()
    {
        prog.clear();
        if (QueryResult r = CharacterDatabase.Query("SELECT guid, points, wp FROM amdwow_bot_progress"))
            do
            {
                Prog p;
                p.points = r->Fetch()[1].Get<uint32>();
                p.wp = r->Fetch()[2].Get<uint32>();
                prog[r->Fetch()[0].Get<uint32>()] = p;
            } while (r->NextRow());
        progLoaded = true;
    }

    void SaveProgress()
    {
        std::string values;
        uint32 n = 0;
        for (auto& [g, p] : prog)
        {
            if (!p.dirty)
                continue;
            p.dirty = false;
            values += Acore::StringFormat("{}({},{},{})", n++ ? "," : "", g, uint32(p.points), uint32(p.wp));
            if (n >= 200)
            {
                CharacterDatabase.Execute("REPLACE INTO amdwow_bot_progress (guid, points, wp) VALUES " + values);
                values.clear(); n = 0;
            }
        }
        if (n)
            CharacterDatabase.Execute("REPLACE INTO amdwow_bot_progress (guid, points, wp) VALUES " + values);
    }

    void LoadSettings()
    {
        progressOn = errandsOn = true;
        if (QueryResult r = WorldDatabase.Query("SELECT name, value FROM amdwow_setting WHERE name LIKE 'botprog%'"))
            do
            {
                std::string n = r->Fetch()[0].Get<std::string>();
                int32 v = r->Fetch()[1].Get<int32>();
                if (n == "botprog") progressOn = v != 0;
                else if (n == "botprog_errands") errandsOn = v != 0;
                else if (n == "botprog_start_at_pick") startAtPick = v != 0;
                else if (n == "botprog_holiday") holidayPct = uint32(std::clamp(v, 0, 100));
                else if (n.size() == 12 && n.starts_with("botprog_mix") && n[11] >= '0' && n[11] < '0' + MIX_COUNT) mixWeights[n[11] - '0'] = uint32(std::max(0, v));
                else if (n.size() == 10 && n.starts_with("botprog_h") && n[9] >= '1' && n[9] <= '6') stageAt[n[9] - '0'] = uint32(std::max(0, v));
            } while (r->NextRow());
        mixOn = false;
        for (uint32 w : mixWeights) mixOn = mixOn || w;
        for (uint8 i = 1; i <= MAX_STAGE; ++i)   // keep the thresholds rising
            stageAt[i] = std::max(stageAt[i], stageAt[i - 1] + 1);
    }

    // ------------------------------------------------------------------ gear
    enum Role : uint8 { R_MELEE = 1, R_CASTER = 2, R_TANK = 4 };

    uint8 RoleOf(Player* p)
    {
        uint8 spec = p->GetMostPointsTalentTree();
        switch (p->getClass())
        {
            case CLASS_WARRIOR:      return spec == 2 ? R_TANK : R_MELEE;
            case CLASS_PALADIN:      return spec == 0 ? R_CASTER : spec == 1 ? R_TANK : R_MELEE;
            case CLASS_DEATH_KNIGHT: return spec == 0 ? R_TANK : R_MELEE;
            case CLASS_SHAMAN:       return spec == 1 ? R_MELEE : R_CASTER;
            case CLASS_DRUID:        return spec == 1 ? R_MELEE : R_CASTER;
            case CLASS_ROGUE: case CLASS_HUNTER: return R_MELEE;
            default:                 return R_CASTER;
        }
    }

    int32 Fit(ItemTemplate const* t, uint8 role)
    {
        int32 s = 0;
        for (uint32 i = 0; i < t->StatsCount && i < MAX_ITEM_PROTO_STATS; ++i)
        {
            switch (t->ItemStat[i].ItemStatType)
            {
                case ITEM_MOD_INTELLECT: case ITEM_MOD_SPIRIT: case ITEM_MOD_SPELL_POWER: case ITEM_MOD_MANA_REGENERATION:
                    s += role == R_CASTER ? 3 : -3; break;
                case ITEM_MOD_STRENGTH: case ITEM_MOD_AGILITY: case ITEM_MOD_ATTACK_POWER: case ITEM_MOD_ARMOR_PENETRATION_RATING:
                case ITEM_MOD_EXPERTISE_RATING:
                    s += role == R_CASTER ? -3 : 2; break;
                case ITEM_MOD_DEFENSE_SKILL_RATING: case ITEM_MOD_DODGE_RATING: case ITEM_MOD_PARRY_RATING: case ITEM_MOD_BLOCK_RATING:
                    s += role == R_TANK ? 4 : -2; break;
                default: break;
            }
        }
        return s;
    }

    // armor tier sources: [tier] -> item ids (tier 1..5 = $$..$$$$$$ T7 ladder 990001 + (k-2)*95; tier 6 = "Extreme <T9>" 923xxx)
    std::array<std::vector<uint32>, MAX_STAGE + 1> armorIds;
    std::array<std::vector<uint32>, MAX_STAGE + 1> holidayIds;    // stage 6 = Easter Lvl 1
    std::vector<uint32> easter2Ids;                                // Easter Lvl 2 (half of the stage-6 holiday bots)
    bool gearLoaded = false;

    void LoadGear()
    {
        for (auto& v : armorIds) v.clear();
        for (uint32 k = 2; k <= 6; ++k)
            for (uint32 j = 0; j < 95; ++j)
                if (sObjectMgr->GetItemTemplate(990001 + (k - 2) * 95 + j))
                    armorIds[k - 1].push_back(990001 + (k - 2) * 95 + j);
        for (uint32 e = 923000; e < 924000; ++e)
            if (ItemTemplate const* t = sObjectMgr->GetItemTemplate(e))
                if (t->Name1.starts_with("Extreme ") && t->Class == ITEM_CLASS_ARMOR)
                    armorIds[6].push_back(e);
        for (auto& v : holidayIds) v.clear();
        easter2Ids.clear();
        for (uint32 slot = 0; slot < 6; ++slot)   // Christmas: base 924000-5, Lvl N 924000 + 10 * (N + 1) + slot; Easter Day Lvl 1/2: 924050-5 / 924060-5
        {
            uint32 const ids[6] = { 924000 + slot, 924020 + slot, 924030 + slot, 924040 + slot, 924050 + slot, 924060 + slot };
            for (uint32 k = 0; k < 6; ++k)
                if (ItemTemplate const* t = sObjectMgr->GetItemTemplate(ids[k]); t && t->Class == ITEM_CLASS_ARMOR)
                    (k < 5 ? holidayIds[k + 2] : easter2Ids).push_back(ids[k]);
        }
        constexpr uint32 CHRISTMAS_BELT_3 = 924043;
        if (sObjectMgr->GetItemTemplate(CHRISTMAS_BELT_3))
            for (auto* v : { &holidayIds[6], &easter2Ids })
                v->push_back(CHRISTMAS_BELT_3);
        gearLoaded = true;
        LOG_INFO("module", "AMDWoW bot progress: holiday sets {}/{}/{}/{}/{}+{} pieces; non-VIP mix stock/T7 low/$$$$/$$$$$/$$$$$$/T9/Christmas/Easter {}/{}/{}/{}/{}/{}/{}/{}",
                 holidayIds[2].size(), holidayIds[3].size(), holidayIds[4].size(), holidayIds[5].size(), holidayIds[6].size(), easter2Ids.size(),
                 mixWeights[0], mixWeights[1], mixWeights[2], mixWeights[3], mixWeights[4], mixWeights[5], mixWeights[6], mixWeights[7]);
        LOG_INFO("module", "AMDWoW bot progress: armor tiers {}/{}/{}/{}/{}/{}",
                 armorIds[1].size(), armorIds[2].size(), armorIds[3].size(), armorIds[4].size(), armorIds[5].size(), armorIds[6].size());
    }

    bool Put(Player* p, uint32 id, uint8 slot)
    {
        ItemTemplate const* proto = sObjectMgr->GetItemTemplate(id);
        if (!proto)
            return false;
        if (Item* cur = p->GetItemByPos(INVENTORY_SLOT_BAG_0, slot))
            if (cur->GetEntry() == id)
                return true;
        uint16 dest;
        if (p->CanEquipNewItem(slot, dest, id, true) != EQUIP_ERR_OK)
            return false;
        if (slot == EQUIPMENT_SLOT_MAINHAND && proto->InventoryType == INVTYPE_2HWEAPON && !p->CanTitanGrip()
            && p->GetItemByPos(INVENTORY_SLOT_BAG_0, EQUIPMENT_SLOT_OFFHAND))
            p->DestroyItem(INVENTORY_SLOT_BAG_0, EQUIPMENT_SLOT_OFFHAND, true);
        if (p->GetItemByPos(INVENTORY_SLOT_BAG_0, slot))
            p->DestroyItem(INVENTORY_SLOT_BAG_0, slot, true);
        bool on = p->EquipNewItem(dest, id, true) != nullptr;
        p->UpdateTitansGrip();   // EquipNewItem leaves it to its caller: 10 % less damage with two two-handers
        return on;
    }

    uint8 SlotFor(uint32 invType)
    {
        switch (invType)
        {
            case INVTYPE_HEAD: return EQUIPMENT_SLOT_HEAD;
            case INVTYPE_SHOULDERS: return EQUIPMENT_SLOT_SHOULDERS;
            case INVTYPE_CHEST: case INVTYPE_ROBE: return EQUIPMENT_SLOT_CHEST;
            case INVTYPE_HANDS: return EQUIPMENT_SLOT_HANDS;
            case INVTYPE_LEGS: return EQUIPMENT_SLOT_LEGS;
            case INVTYPE_WAIST: return EQUIPMENT_SLOT_WAIST;   // holiday sets only (the T7 ladder has no belts/boots)
            case INVTYPE_FEET: return EQUIPMENT_SLOT_FEET;
            default: return EQUIPMENT_SLOT_END;
        }
    }

    // best piece per tier slot for this bot (class, armor skill via CanEquipNewItem, role)
    bool Holiday(Player* p, uint8 stage)
    {
        if (!mixOn)   // before the mix: a share of the physical-role bots
            return stage >= 2 && RoleOf(p) != R_CASTER && Hash(p->GetGUID().GetCounter(), 26) % 100 < holidayPct
                && !holidayIds[stage].empty();
        uint8 m = MixOf(p->GetGUID().GetCounter());
        return stage >= 2 && (m == MIX_XMAS || m == MIX_EASTER) && !holidayIds[stage].empty();
    }

    // the armor list this bot wears at this stage: its holiday set or the T7 / T9 ladder (fixed per bot)
    std::vector<uint32> const& ArmorList(Player* p, uint8 stage)
    {
        if (!Holiday(p, stage))
            return armorIds[stage];
        if (stage == MAX_STAGE && !easter2Ids.empty() && Hash(p->GetGUID().GetCounter(), 27) % 2)
            return easter2Ids;
        return holidayIds[stage];
    }

    std::vector<std::pair<uint32, uint8>> ArmorFor(Player* p, uint8 stage)
    {
        std::unordered_map<uint8, std::pair<uint32, int32>> best;   // slot -> item, score
        uint8 role = RoleOf(p);
        uint32 cmask = p->getClassMask();
        for (uint32 id : ArmorList(p, stage))
        {
            ItemTemplate const* t = sObjectMgr->GetItemTemplate(id);
            if (!t || (t->AllowableClass > 0 && !(uint32(t->AllowableClass) & cmask)))
                continue;
            uint8 slot = SlotFor(t->InventoryType);
            if (slot == EQUIPMENT_SLOT_END)
                continue;
            uint16 dest;
            if (p->CanEquipNewItem(slot, dest, id, true) != EQUIP_ERR_OK)
                continue;
            int32 s = Fit(t, role) * 100 + int32(Hash(p->GetGUID().GetCounter() + id, 24) % 50);
            auto it = best.find(slot);
            if (it == best.end() || s > it->second.second)
                best[slot] = { id, s };
        }
        std::vector<std::pair<uint32, uint8>> out;
        for (auto const& [slot, v] : best)
            out.push_back({ v.first, slot });
        return out;
    }

    uint32 GoldDollars(uint32 g, uint8 stage)
    {
        static uint8 const base[MAX_STAGE + 1] = { 5, 5, 5, 6, 6, 7, 8 };   // stock epics, $$ and $$$ T7, $$$$, $$$$$, $$$$$$, Extreme T9 and Easter Day
        uint32 const roll = Hash(g, 33) % 4;
        return std::min(8, base[stage] + (roll == 0 ? -1 : roll == 1 ? 1 : 0));
    }

    std::vector<std::pair<uint32, uint8>> GoldWeapons(Player* p, uint8 stage)
    {
        uint8 const steps = GoldDollars(p->GetGUID().GetCounter(), stage);
        uint8 const main = stage >= MAX_STAGE ? 9 : steps;
        std::vector<std::pair<uint32, uint8>> w;
        for (uint8 slot : { EQUIPMENT_SLOT_MAINHAND, EQUIPMENT_SLOT_OFFHAND })
        {
            ItemTemplate const* t = sObjectMgr->GetItemTemplate(Amdwow::BotSetup::Piece(p, Amdwow::BotSetup::NO_PACKAGE, slot));
            if (!t || t->Class != ITEM_CLASS_WEAPON)   // a shield: amdwow_bots.cpp FreePieces
                continue;
            size_t const kind = t->Name1.find("Gold % ");
            uint8 const dollars = slot == EQUIPMENT_SLOT_OFFHAND ? main - 1 : p->getClass() == CLASS_HUNTER ? std::min<uint8>(main, 5) : main;
            uint32 const id = kind == std::string::npos ? t->ItemId : Amdwow::Bots::GoldWeapon(t->Name1.substr(kind + 7).c_str(), dollars);
            if (id && (slot != EQUIPMENT_SLOT_OFFHAND || t->InventoryType != INVTYPE_2HWEAPON || p->CanTitanGrip()))
                w.push_back({ id, slot });
        }
        if (Amdwow::Bots::HasGoldBow(p))
            w.push_back({ Amdwow::Bots::GoldWeapon("God bow", steps), EQUIPMENT_SLOT_RANGED });
        return w;
    }

    std::vector<uint8> OtherGold(Player* p, std::vector<std::pair<uint32, uint8>> const& own)
    {
        std::vector<uint8> v;
        for (uint8 slot : { EQUIPMENT_SLOT_MAINHAND, EQUIPMENT_SLOT_OFFHAND })
            if (Item* it = p->GetItemByPos(INVENTORY_SLOT_BAG_0, slot))
                if (it->GetEntry() >= 922400 && it->GetEntry() < 922500 && std::find(own.begin(), own.end(), std::pair<uint32, uint8>(it->GetEntry(), slot)) == own.end())
                    v.push_back(slot);
        return v;
    }

    bool WeaponsOk(Player* p, uint8 stage)
    {
        std::vector<std::pair<uint32, uint8>> const own = GoldWeapons(p, stage);
        for (auto const& [id, slot] : own)
            if (Item* it = p->GetItemByPos(INVENTORY_SLOT_BAG_0, slot); !it || it->GetEntry() != id)
                return false;
        return OtherGold(p, own).empty();
    }

    // armor of the progression ladders: $$..$$$$$$ T7 (990001-990475), Extreme T9 (923xxx), the holiday sets (924000-924069)
    bool IsLadderArmor(uint32 e)
    {
        return (e >= 990001 && e <= 990475) || (e >= 923000 && e <= 923999) || (e >= 924000 && e <= 924069);
    }

    uint8 const ladderSlots[7] = { EQUIPMENT_SLOT_HEAD, EQUIPMENT_SLOT_SHOULDERS, EQUIPMENT_SLOT_CHEST, EQUIPMENT_SLOT_HANDS,
                                   EQUIPMENT_SLOT_LEGS, EQUIPMENT_SLOT_WAIST, EQUIPMENT_SLOT_FEET };

    // A bot whose pick is "stock epics" (stage 0 for good) but which wears ladder armor from before: the pieces come off, and
    // amdwow_bots.cpp's gear pass (non-VIP bot with an empty slot) puts playerbots gear back on. Returns the count.
    uint32 StripLadder(Player* p)
    {
        uint32 n = 0;
        for (uint8 slot : ladderSlots)
            if (Item* it = p->GetItemByPos(INVENTORY_SLOT_BAG_0, slot))
                if (IsLadderArmor(it->GetEntry()))
                {
                    p->DestroyItem(INVENTORY_SLOT_BAG_0, slot, true);
                    ++n;
                }
        return n;
    }

    void Dress(Player* p, uint8 stage)
    {
        for (auto const& [id, slot] : ArmorFor(p, stage))
            Put(p, id, slot);
        // a bot that is not (or no longer) a holiday bot keeps no holiday piece: the set has a belt and boots the T7 / T9 ladders lack
        if (mixOn && !Holiday(p, stage))
            for (uint8 slot : ladderSlots)
                if (Item* it = p->GetItemByPos(INVENTORY_SLOT_BAG_0, slot))
                    if (it->GetEntry() >= 924000 && it->GetEntry() <= 924069)
                        p->DestroyItem(INVENTORY_SLOT_BAG_0, slot, true);
        std::vector<std::pair<uint32, uint8>> const own = GoldWeapons(p, stage);
        for (auto const& [id, slot] : own)
        {
            // the core refuses a two-hander while the off hand's piece finds no room in the bags
            ItemTemplate const* t = sObjectMgr->GetItemTemplate(id);
            if (t && slot == EQUIPMENT_SLOT_MAINHAND && t->InventoryType == INVTYPE_2HWEAPON && !p->CanTitanGrip() && p->GetItemByPos(INVENTORY_SLOT_BAG_0, EQUIPMENT_SLOT_OFFHAND))
                p->DestroyItem(INVENTORY_SLOT_BAG_0, EQUIPMENT_SLOT_OFFHAND, true);
            Put(p, id, slot);
        }
        for (uint8 slot : OtherGold(p, own))   // amdwow_bots.cpp's gear pass fills the empty hand
            p->DestroyItem(INVENTORY_SLOT_BAG_0, slot, true);
        Amdwow::Bots::FinishGear(p);   // the pieces are new: no gems, no enchants
        p->UpdateAllStats();
        ++dressed;
    }

    bool IsRandomBot(Player* p) { return p && sRandomPlayerbotMgr.IsRandomBot(p); }

    std::vector<Player*> OnlineBots()
    {
        std::vector<Player*> v;
        std::shared_lock lock(*HashMapHolder<Player>::GetLock());
        for (auto const& [guid, p] : ObjectAccessor::GetPlayers())
            if (p && p->IsInWorld() && !p->IsBeingTeleported() && IsRandomBot(p))
                v.push_back(p);
        return v;
    }

    bool Progressing(Player* p) { return p->GetLevel() >= 80 && !GearTier(p->GetGUID().GetCounter()); }

    // once a minute: online time -> points and WP
    void AccruePass(std::vector<Player*> const& bots)
    {
        static double const speed[PERS_COUNT] = { 1.1, 1.5, 1.0, 0.8, 1.0 };
        for (Player* p : bots)
        {
            if (!Progressing(p))
                continue;
            uint32 g = p->GetGUID().GetCounter();
            Prog& pr = Get(g);
            pr.points += speed[PersonalityOfGuid(g)] * 10.0 / 60.0;   // tenths of an hour per minute
            pr.wp += 1.0 / 60.0;                                       // 1 WP per online hour (WOW HELPER draw)
            pr.dirty = true;
        }
    }

    // every 5 s: up to 10 bots whose worn stage differs get dressed; stage 6 bots buy a glow with 200 WP
    std::unordered_map<uint32, uint32> weaponFixTried;
    bool MayFixWeapons(uint32 guidLow)   // at most every 10 min per bot (a refused Put)
    {
        uint32 const now = GameTime::GetGameTime().count();
        uint32& tried = weaponFixTried[guidLow];
        if (tried && now - tried < 600)
            return false;
        tried = now;
        return true;
    }
    void DressPass(std::vector<Player*> const& bots)
    {
        uint32 n = 0;
        for (Player* p : bots)
        {
            if (n >= 10)
                break;
            if (!Progressing(p) || !Amdwow::Bots::CanChangeGear(p) || p->InBattleground() || p->InArena() || AmdwowDuelLabBusy(p))
                continue;
            uint32 g = p->GetGUID().GetCounter();
            Prog& pr = Get(g);
            uint8 st = StageOf(g, pr);
            if (st == 0)
            {
                bool const strip = mixOn && pr.dressedStage != 0 && Ceiling(g) == 0 && StripLadder(p);   // once per bot and run; see StripLadder
                pr.dressedStage = 0;
                if (strip || (!WeaponsOk(p, st) && MayFixWeapons(g)))
                {
                    Dress(p, st);   // no ladder armor in this stage, only the weapons
                    ++n;
                }
                continue;
            }
            // re-check the marker (chest) and the weapons too: playerbots may re-gear a bot on its own
            Item* chest = p->GetItemByPos(INVENTORY_SLOT_BAG_0, EQUIPMENT_SLOT_CHEST);
            std::vector<uint32> const& want = ArmorList(p, st);
            bool ok = chest && std::find(want.begin(), want.end(), chest->GetEntry()) != want.end();
            if (ok && !WeaponsOk(p, st) && MayFixWeapons(g))
                ok = false;
            if (pr.dressedStage != st || !ok)
            {
                Dress(p, st);
                pr.dressedStage = st;
                ++n;
            }
            if (st >= 6 && pr.wp >= 200 && p->getClass() != CLASS_DEATH_KNIGHT)   // a death knight keeps its rune
                if (Item* mh = p->GetItemByPos(INVENTORY_SLOT_BAG_0, EQUIPMENT_SLOT_MAINHAND))
                {
                    uint32 cur = mh->GetEnchantmentId(PERM_ENCHANTMENT_SLOT);
                    uint32 ench = 60000 + Hash(g, 25) % 100;   // GLOW_ENCHANT0 (amdwow_loader.cpp)
                    if ((cur < 60000 || cur >= 60100) && sSpellItemEnchantmentStore.LookupEntry(ench))
                    {
                        p->ApplyEnchantment(mh, PERM_ENCHANTMENT_SLOT, false);
                        mh->SetEnchantment(PERM_ENCHANTMENT_SLOT, ench, 0, 0, p->GetGUID());
                        p->ApplyEnchantment(mh, PERM_ENCHANTMENT_SLOT, true);
                        pr.wp -= 200;
                        pr.dirty = true;
                        ++glows;
                    }
                }
        }
    }

    // ------------------------------------------------------------------ errands
    struct Hub { uint32 map; float x, y, z; };
    std::vector<Hub> hubs;
    constexpr uint32 LICH_KING = 900000, ERRANDS_A_HUB = 3, ERRANDS_FULL_HUB = 6;
    uint32 const ERRAND_NPCS[] = { LICH_KING, LICH_KING, LICH_KING, 900004, 900010, 900010, 900011, 900012, 900015 };   // the LK is weighted x3
    struct Errand { ObjectGuid npc; uint32 entry; uint8 phase; uint32 until; size_t hub; };
    std::unordered_map<uint32, Errand> errands;     // bot guid -> errand
    std::unordered_map<uint32, uint32> errandNext;   // bot guid -> earliest next errand

    void LoadHubs()
    {
        hubs.clear();
        if (QueryResult r = WorldDatabase.Query("SELECT map, x, y, z FROM amdwow_bot_spot WHERE name IN ('horde_hub', 'alliance_hub')"))
            do hubs.push_back({ r->Fetch()[0].Get<uint32>(), r->Fetch()[1].Get<float>(), r->Fetch()[2].Get<float>(), r->Fetch()[3].Get<float>() });
            while (r->NextRow());
    }

    int HubOf(Player* p)
    {
        for (size_t i = 0; i < hubs.size(); ++i)
            if (p->GetMapId() == hubs[i].map && p->GetExactDist2d(hubs[i].x, hubs[i].y) <= 70.f)
                return int(i);
        return -1;
    }

    uint32 Now() { return uint32(GameTime::GetGameTime().count()); }

    void EndErrand(Player* p, PlayerbotAI* ai)
    {
        errands.erase(p->GetGUID().GetCounter());
        errandNext[p->GetGUID().GetCounter()] = Now() + urand(15, 40) * MINUTE;
        if (ai)
            ai->SetNextCheckDelay(0);
    }

    void ErrandPass(std::vector<Player*> const& bots)
    {
        uint32 now = Now();
        std::vector<uint32> perHub(hubs.size(), 0);
        for (auto const& [g, e] : errands)
            if (e.hub < perHub.size()) ++perHub[e.hub];
        for (Player* p : bots)
        {
            uint32 g = p->GetGUID().GetCounter();
            PlayerbotAI* ai = GET_PLAYERBOT_AI(p);
            auto it = errands.find(g);
            if (it != errands.end())
            {
                Errand& e = it->second;
                Creature* npc = ObjectAccessor::GetCreature(*p, e.npc);
                if (!ai || !npc || !p->IsAlive() || p->IsInCombat() || p->GetGroup() || !p->IsInMap(npc))
                {
                    EndErrand(p, ai);
                    continue;
                }
                if (e.phase == 0)   // walking
                {
                    if (p->GetDistance(npc) <= 4.f || now >= e.until)
                    {
                        p->StopMoving();
                        p->GetMotionMaster()->Clear();
                        p->RemoveAurasByType(SPELL_AURA_MOUNTED);
                        p->SetFacingToObject(npc);
                        e.phase = 1;
                        e.until = now + urand(3, 8);
                        ai->SetNextCheckDelay(12 * IN_MILLISECONDS);
                    }
                    continue;
                }
                if (now < e.until)
                    continue;
                bool tele = e.entry == LICH_KING && (Amdwow::Bots::HubFull(p->GetTeamId()) || urand(0, 1));
                EndErrand(p, ai);
                ++errandsDone;
                if (tele && Amdwow::Bots::SendWhereNeeded(p))   // off to a place that lacks bots, like a player at the teleporter
                    ++errandsTele;
                continue;
            }
            if (!errandsOn || !ai || now < errandNext[g] || !p->IsAlive() || p->IsInCombat() || p->GetGroup() || p->isMoving() || p->IsFlying()
                || p->duel || Amdwow::BotPlay::InHubDuel(p) || Amdwow::Bots::WaitsForMatch(p)
                || (ai->GetMaster() && ai->GetMaster() != p))
                continue;
            int h = HubOf(p);
            bool const full = Amdwow::Bots::HubFull(p->GetTeamId());
            if (h < 0 || perHub[h] >= (full ? ERRANDS_FULL_HUB : ERRANDS_A_HUB) || urand(0, 99) >= 4)   // about one start per bot every few minutes while it idles at a hub
                continue;
            uint32 entry = full && urand(0, 2) ? LICH_KING : ERRAND_NPCS[urand(0, std::size(ERRAND_NPCS) - 1)];
            Creature* npc = p->FindNearestCreature(entry, 120.f);
            if (!npc)
            {
                errandNext[g] = now + 5 * MINUTE;
                continue;
            }
            float a = npc->GetOrientation() + frand(-0.6f, 0.6f), d = npc->GetCombatReach() + frand(2.f, 3.5f);
            float tx = npc->GetPositionX() + d * std::cos(a), ty = npc->GetPositionY() + d * std::sin(a), tz = npc->GetPositionZ();
            p->UpdateGroundPositionZ(tx, ty, tz);
            ai->SetNextCheckDelay(45 * IN_MILLISECONDS);   // the AI waits while the bot walks there
            p->GetMotionMaster()->Clear();
            p->GetMotionMaster()->MovePoint(0, tx, ty, tz);
            errands[g] = { npc->GetGUID(), entry, 0, now + 40, size_t(h) };
            ++perHub[h];
        }
    }
}

bool Amdwow::Bots::HasGoldBow(Player const* p)
{
    uint32 const g = p->GetGUID().GetCounter();
    return (p->getClass() == CLASS_HUNTER || p->getClass() == CLASS_WARRIOR || p->getClass() == CLASS_ROGUE) && !Amdwow::Bots::KitTier(g) && !Amdwow::Bots::VipAlt(g);
}

void Amdwow::Bots::DressAgain(Player* p)
{
    std::lock_guard<std::mutex> guard(progLock);
    weaponFixTried.erase(p->GetGUID().GetCounter());
    if (auto it = prog.find(p->GetGUID().GetCounter()); it != prog.end() && it->second.dressedStage)   // 0: a stock bot, nothing to put on
        it->second.dressedStage = 255;
}

void Amdwow::Bots::GiveStockGear(Player* p, bool incremental)
{
    PlayerbotFactory factory(p, p->GetLevel());
    factory.InitEquipment(incremental);
    factory.InitAmmo();
    DressAgain(p);
}

int32 AmdwowBotWpChange(uint32 guid, int32 delta)
{
    if (!progLoaded)
        return -1;
    Prog& pr = Get(guid);
    if (delta < 0 && pr.wp < double(-delta))
        return -1;
    pr.wp += delta;
    pr.dirty = true;
    return int32(pr.wp);
}

class amdwow_botprogress_world : public WorldScript
{
public:
    amdwow_botprogress_world() : WorldScript("amdwow_botprogress_world", { WORLDHOOK_ON_STARTUP, WORLDHOOK_ON_UPDATE, WORLDHOOK_ON_SHUTDOWN }) { }

    void OnStartup() override
    {
        LoadSettings();
        LoadProgress();
        LoadGear();
        LoadHubs();
    }

    void OnShutdown() override { SaveProgress(); }

    void OnUpdate(uint32 diff) override
    {
        fast += diff; minute += diff; save += diff;
        if (fast < 5 * IN_MILLISECONDS)
            return;
        fast = 0;
        std::vector<Player*> bots = OnlineBots();
        if (progressOn && progLoaded && gearLoaded)
        {
            DressPass(bots);
            if (minute >= MINUTE * IN_MILLISECONDS)
            {
                minute = 0;
                AccruePass(bots);
            }
            if (save >= 5 * MINUTE * IN_MILLISECONDS)
            {
                save = 0;
                SaveProgress();
            }
        }
        if (!hubs.empty())
        {
            errandTick = !errandTick;
            if (errandTick)   // every 10 s
                ErrandPass(bots);
        }
    }

private:
    uint32 fast = 0, minute = 0, save = 0;
    bool errandTick = false;
};

class amdwow_botprogress_commandscript : public CommandScript
{
public:
    amdwow_botprogress_commandscript() : CommandScript("amdwow_botprogress_commandscript") { }

    ChatCommandTable GetCommands() const override
    {
        static ChatCommandTable sub = {
            { "reload", HandleReload, SEC_GAMEMASTER, Console::Yes },
            { "set",    HandleSet,    SEC_GAMEMASTER, Console::No },
            { "",       HandleStats,  SEC_GAMEMASTER, Console::Yes },
        };
        static ChatCommandTable root = { { "botprogress", sub } };
        return root;
    }

    static bool HandleStats(ChatHandler* handler)
    {
        uint32 cnt[MAX_STAGE + 1] = {};
        double hp[MAX_STAGE + 1] = {};
        uint32 vipBots = 0;
        double vipHp = 0;
        for (Player* p : OnlineBots())
        {
            if (p->GetLevel() < 80)
                continue;
            if (!Progressing(p)) { ++vipBots; vipHp += p->GetMaxHealth(); continue; }
            uint32 g = p->GetGUID().GetCounter();
            uint8 s = StageOf(g, Get(g));
            ++cnt[s];
            hp[s] += p->GetMaxHealth();
        }
        handler->PSendSysMessage("Bot progress {}, errands {}. Non-VIP level-80 bots per stage (average max health):", progressOn ? "on" : "off", errandsOn ? "on" : "off");
        for (uint8 s = 0; s <= MAX_STAGE; ++s)
            handler->PSendSysMessage("  stage {}: {} bots ({:.2f}M HP)", s, cnt[s], cnt[s] ? hp[s] / cnt[s] / 1e6 : 0.0);
        handler->PSendSysMessage("VIP-kit bots: {} ({:.2f}M HP). Dressed {}, glows bought {}, errands {} ({} teleported away), {} running.",
                                 vipBots, vipBots ? vipHp / vipBots / 1e6 : 0.0, dressed, glows, errandsDone, errandsTele, errands.size());
        if (Player* sel = handler->getSelectedPlayer())
            if (IsRandomBot(sel) && Progressing(sel))
            {
                uint32 g = sel->GetGUID().GetCounter();
                Prog& pr = Get(g);
                handler->PSendSysMessage("Selected {}: stage {} (ceiling {}), {:.1f} online hours, {:.0f} WP.", sel->GetName(), StageOf(g, pr), Ceiling(g), pr.points / 10.0, pr.wp);
            }
        return true;
    }

    static bool HandleSet(ChatHandler* handler, uint8 stage)
    {
        Player* p = handler->getSelectedPlayer();
        if (!p || !IsRandomBot(p) || !Progressing(p) || stage > MAX_STAGE)
        {
            handler->SendSysMessage("Select a non-VIP level-80 random bot; stage 0-6.");
            return true;
        }
        Prog& pr = Get(p->GetGUID().GetCounter());
        pr.points = stageAt[stage] + 1;
        pr.dirty = true;
        pr.dressedStage = 255;
        handler->PSendSysMessage("{} set to stage {} (its ceiling {} still applies).", p->GetName(), stage, Ceiling(p->GetGUID().GetCounter()));
        return true;
    }

    static bool HandleReload(ChatHandler* handler)
    {
        LoadSettings();
        LoadGear();
        LoadHubs();
        for (auto& [g, p] : prog) p.dressedStage = 255;
        handler->SendSysMessage("Bot progress settings, gear tiers and hubs reloaded.");
        return true;
    }
};

void AddAmdwowBotProgressScripts()
{
    new amdwow_botprogress_world();
    new amdwow_botprogress_commandscript();
}
