#include "amdwow_bots.h"
#include "amdwow_botsetup.h"
#include "amdwow_botplay.h"
#include "amdwow_citybattle.h"
#include "amdwow_worldfight.h"
#include "amdwow_vip.h"
#include "amdwow_displayguard.h"
#include "BattlegroundMgr.h"
#include "Chat.h"
#include "ChatCommand.h"
#include "CommandScript.h"
#include "Config.h"
#include "DatabaseEnv.h"
#include "DBCStores.h"
#include "InstanceSaveMgr.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "GameObject.h"
#include "GameTime.h"
#include "Item.h"
#include "Spell.h"
#include "Log.h"
#include "Map.h"
#include "MapMgr.h"
#include "ObjectAccessor.h"
#include "ObjectMgr.h"
#include "PathGenerator.h"
#include "Player.h"
#include "Random.h"
#include "ScriptMgr.h"
#include "StringFormat.h"
#include "Tokenize.h"
#include "World.h"
#include "Realm.h"   // realm.Id for the realmlist population fix
#include "StringConvert.h"
#include "Containers.h"
#include "GameGraveyard.h"
#include "Playerbots.h"
#include "PlayerbotAI.h"
#include "PlayerbotFactory.h"
#include "RandomPlayerbotMgr.h"
#include "amdwow_talentvariants.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <atomic>
#include <mutex>
#include <shared_mutex>
#include <unordered_map>
#include <unordered_set>
#include <vector>

using namespace Acore::ChatCommands;

bool AmdwowInCityBattle(Player const* player);   // amdwow_citybattle.cpp
bool AmdwowDuelLabBusy(Player* p);

namespace
{
    void LoadShowItems();   // Equipment Show items barred from bots (defined below)
    void LoadHubZones();
    float SpotRange(struct Spot const& s);
    std::shared_mutex accountLock;
    std::unordered_set<uint32> botAccounts;

    struct Spot
    {
        std::string name;
        uint32 map = 0;
        float x = 0, y = 0, z = 0, radius = 15;
        uint8 team = 2;          // 0 Alliance, 1 Horde, 2 both
        uint32 target = 0;       // bots per faction
        uint8 minLevel = 80;
        bool pvp = false;
        uint32 goEntry = 0;
        bool enabled = false;
        std::string comment;
        float patrol = 0;        // > 0: idle bots near the spot walk between random points within this many yards of it
    };
    std::vector<Spot> spots;
    std::array<std::vector<uint32>, 2> due;   // per side and spot: bots still to come before the next SpotPass (DripPass)

    constexpr uint8 MAXED = 7;
    std::vector<uint32> vipWeights = { 35, 17, 14, 12, 10, 7, 4, 1 };
    std::vector<uint32> jewelWeights = { 0, 0, 0, 0, 0, 0, 0 };
    uint32 upgradeArmorPct = 0;     // 'bot_upgrade_armor_pct': share of VIP1-VIP5 bots with armor pieces of the next armor tier (0 = off, the code default)
    uint32 upgradeArmorMax = 3;     // 'bot_upgrade_armor_max': such a bot has 1..max of them (never the chest or belt: the kit markers)
    enum WeaponChoiceId : uint8 { WC_OWN, WC_NEXT, WC_GOLD, WC_ARES, WC_ANGEL, WC_DESTROY, WC_COUNT };
    std::array<std::array<uint32, WC_COUNT>, 7> wpnWeights = { {
        { 0, 0, 0, 0, 0, 0 }, { 0, 0, 0, 0, 0, 0 }, { 0, 0, 0, 0, 0, 0 }, { 0, 0, 0, 0, 0, 0 },
        { 0, 0, 0, 0, 0, 0 }, { 0, 0, 0, 0, 0, 0 }, { 0, 0, 0, 0, 0, 0 } } };   // index = VIP tier 1..6
    uint32 vipAltPct = 0;           // 0 = off, the code default
    bool worldEnabled = true;                                        // 'bot_world' = 0 switches gear + spots off
    uint32 hubShopPct = 18, hubStrollMin = 10, hubStrollMax = 45, hubJumpPct = 2, hubFacePct = 10, hubGuildPct = 33;
    uint32 hideHelmPct = 25, hideCloakPct = 10;
    std::atomic<bool> vipTalents{ false };                           // 'bot_vip_talents' = 1: bots get their gear tier's VIP talent points
    std::mutex labTalentLock;
    std::unordered_map<uint32, uint8> labTalentVip;
    // talent spell repair: guid -> {login time, game time of the last check}, see TalentPass()
    std::unordered_map<uint32, std::pair<time_t, uint32>> talentChecked;
    uint32 talentRepairTotal = 0;
    std::mutex finishLock;
    std::vector<uint32> toFinish;                                    // bots whose bags or gear playerbots has just changed (AmdwowFinishesGear)
    std::unordered_map<uint32, uint32> gearTried;                    // guid -> game time of the last kit attempt
    std::unordered_map<uint32, uint32> freeTried;                    // the same for the FreePieces of a bot without a package
    std::unordered_map<uint32, uint32> morphUntil;                   // VIP bot guid -> game time its gem morph ends
    std::vector<uint32> morphDisplays;                               // same pool as the gem's Change Display (humanoid/undead, normal rank)
    struct ShopBuff { uint32 spell; uint32 price; uint8 roles; };
    std::vector<ShopBuff> shopBuffs;
    uint32 kitStripped = 0;                                           // non-VIP bots cleared of VIP kit pieces this run
    std::unordered_map<uint32, uint32> regearTried;                  // the same for MisGeared: playerbots fills empty slots with tank pieces now and then
    bool shopBuffsLoaded = false;

    void LoadBotAccounts()
    {
        std::string prefix = sConfigMgr->GetOption<std::string>("Playerbots.RandomBotAccountPrefix", "rndbot");
        std::transform(prefix.begin(), prefix.end(), prefix.begin(), ::toupper);
        std::unordered_set<uint32> ids;
        if (QueryResult r = LoginDatabase.Query("SELECT id FROM account WHERE username LIKE '{}%'", prefix))
            do ids.insert(r->Fetch()[0].Get<uint32>()); while (r->NextRow());
        std::unique_lock lock(accountLock);
        botAccounts.swap(ids);
    }

    // world thread: after 'bot_vip_talents' changes, every online level-80 bot's talent points are counted again. A bot that lost points
    // it had spent has its talents reset by the core; the talent-variant pass (amdwow_talentvariants.cpp) then learns its build and
    // spends the extras again (talvar_batch bots every talvar_secs).
    void RecalcBotTalentPoints()
    {
        std::vector<Player*> bots;
        {
            std::shared_lock lock(*HashMapHolder<Player>::GetLock());
            for (auto const& [guid, p] : ObjectAccessor::GetPlayers())
                if (p && p->IsInWorld() && p->GetLevel() >= 80 && Amdwow::Bots::IsBot(p))
                    bots.push_back(p);
        }
        for (Player* p : bots)
            p->InitTalentForLevel();
        LOG_INFO("module", "AMDWoW bots: talent points counted again for {} online level-80 bots", bots.size());
    }

    void LoadSettings()
    {
        Amdwow::BotSetup::Load();
        spots.clear();
        for (std::vector<uint32>& d : due)
            d.clear();
        if (QueryResult r = WorldDatabase.Query("SELECT name, map, x, y, z, radius, team, target, min_level, pvp, go_entry, enabled, comment, patrol FROM amdwow_bot_spot"))
            do
            {
                Field* f = r->Fetch();
                Spot s;
                s.name = f[0].Get<std::string>(); s.map = f[1].Get<uint32>();
                s.x = f[2].Get<float>(); s.y = f[3].Get<float>(); s.z = f[4].Get<float>(); s.radius = f[5].Get<float>();
                s.team = f[6].Get<uint8>(); s.target = f[7].Get<uint32>(); s.minLevel = f[8].Get<uint8>(); s.pvp = f[9].Get<uint8>();
                s.goEntry = f[10].Get<uint32>(); s.enabled = f[11].Get<uint8>(); s.comment = f[12].Get<std::string>(); s.patrol = f[13].Get<float>();
                spots.push_back(s);
            } while (r->NextRow());
        LoadHubZones();
        if (float x, y, z; Amdwow::CityBattle::Flag(x, y, z))   // reloaded while a battle runs, see CityBattle::Start
        {
            Amdwow::Bots::SetSpotEnabled("city_battle", true);
            Amdwow::Bots::SetSpotEnabled("wpvp_city_battle", false);
        }
        bool talentsSetting = false;
        if (QueryResult r = WorldDatabase.Query("SELECT name, value FROM amdwow_setting WHERE name LIKE 'bot\\_%'"))
            do
            {
                std::string name = r->Fetch()[0].Get<std::string>();
                int32 value = r->Fetch()[1].Get<int32>();
                if (name == "bot_world")
                    worldEnabled = value != 0;
                else if (name == "bot_vip_talents")
                    talentsSetting = value != 0;
                else if (name == "bot_hub_shop_pct")
                    hubShopPct = uint32(std::clamp(value, 0, 100));
                else if (name == "bot_hub_stroll_min")
                    hubStrollMin = uint32(std::max(value, 1));
                else if (name == "bot_hub_stroll_max")
                    hubStrollMax = uint32(std::max(value, 1));
                else if (name == "bot_hub_jump_pct")
                    hubJumpPct = uint32(std::clamp(value, 0, 100));
                else if (name == "bot_hub_face_pct")
                    hubFacePct = uint32(std::clamp(value, 0, 100));
                else if (name == "bot_hub_guild_pct")
                    hubGuildPct = uint32(std::clamp(value, 0, 100));
                else if (name == "bot_hide_helm_pct")
                    hideHelmPct = uint32(std::clamp(value, 0, 100));
                else if (name == "bot_hide_cloak_pct")
                    hideCloakPct = uint32(std::clamp(value, 0, 100));
                else if (name.size() == 8 && name.starts_with("bot_vip") && name[7] >= '0' && name[7] <= '7')
                    vipWeights[name[7] - '0'] = std::max(0, value);
                else if (name.size() == 10 && name.starts_with("bot_jewel") && name[9] >= '0' && name[9] <= '6')
                    jewelWeights[name[9] - '0'] = std::max(0, value);
                else if (name == "bot_vip_alt_pct")
                    vipAltPct = uint32(std::clamp(value, 0, 100));
                else if (name == "bot_upgrade_armor_pct")
                    upgradeArmorPct = uint32(std::clamp(value, 0, 100));
                else if (name == "bot_upgrade_armor_max")
                    upgradeArmorMax = uint32(std::clamp(value, 1, 6));
                else if (name.size() > 9 && name.starts_with("bot_wpn") && name[7] >= '1' && name[7] <= '6' && name[8] == '_')
                {
                    static char const* const choice[WC_COUNT] = { "own", "next", "gold", "ares", "angel", "destroy" };
                    for (uint8 c = 0; c < WC_COUNT; ++c)
                        if (name.compare(9, std::string::npos, choice[c]) == 0)
                            wpnWeights[name[7] - '0'][c] = uint32(std::max(0, value));
                }
            } while (r->NextRow());
        hubStrollMax = std::max(hubStrollMax, hubStrollMin);
        std::string w;
        for (uint32 v : vipWeights) w += (w.empty() ? "" : "/") + std::to_string(v);
        std::string jw;
        for (uint32 v : jewelWeights) jw += (jw.empty() ? "" : "/") + std::to_string(v);
        LOG_INFO("module", "AMDWoW bots: {} spots, VIP weights {}, VIP jewelry weights none/vip1..6 {}, world {}, VIP talent points {}", spots.size(), w, jw,
                 worldEnabled ? "on" : "off", talentsSetting ? "on" : "off");
        std::string ww;
        for (uint8 t = 1; t <= 6; ++t)
        {
            ww += Acore::StringFormat("{}VIP{}", t > 1 ? ", " : "", t);
            for (uint32 v : wpnWeights[t]) ww += " " + std::to_string(v);
        }
        LOG_INFO("module", "AMDWoW bots: next-tier armor pieces on {} % of VIP1-5 bots (1-{} pieces); weapon lines own/next/gold/ares/angel/destroy: {}",
                 upgradeArmorPct, upgradeArmorMax, ww);
        LOG_INFO("module", "AMDWoW bots: {} % of the VIP1-6 bots are second characters without a VIP package", vipAltPct);
        LoadShowItems();
        if (vipTalents.exchange(talentsSetting) != talentsSetting)
            RecalcBotTalentPoints();   // switched at runtime: online bots get (or lose) the points now; talvar respends them

    }

    // Random bots only (not addclass bots, which a player controls and dresses). World thread only.
    bool IsRandomBot(Player* p)
    {
        return p && sRandomPlayerbotMgr.IsRandomBot(p);
    }

    uint8 VipTierFor(uint32 guidLow)
    {
        uint32 sum = 0;
        for (uint32 w : vipWeights) sum += w;
        if (!sum) return 0;
        uint32 roll = ((guidLow * 2654435761u) >> 8) % sum;   // fixed per character
        for (uint8 i = 0; i < vipWeights.size(); ++i)
        {
            if (roll < vipWeights[i]) return i;
            roll -= vipWeights[i];
        }
        return 0;
    }

    uint8 JewelTierFor(uint32 guidLow, uint8 vipLevel)
    {
        uint32 sum = 0;
        for (uint32 w : jewelWeights) sum += w;
        if (!sum) return std::min<uint8>(vipLevel, 6);   // no weights: the bot's own tier, as before
        uint32 h = guidLow * 2246822519u + 0x9E3779B9u;
        h ^= h >> 15; h *= 2654435761u; h ^= h >> 13;
        uint32 roll = h % sum;
        for (uint8 i = 0; i < jewelWeights.size(); ++i)
        {
            if (roll < jewelWeights[i]) return i < std::min<uint8>(vipLevel, 3) ? 3 : i;
            roll -= jewelWeights[i];
        }
        return 0;
    }

    // A fixed, well-mixed number per character and purpose (salt), for the per-bot gear choices below.
    uint32 Mix(uint32 guidLow, uint32 salt)
    {
        uint32 h = guidLow * 2654435761u ^ (salt * 0x9E3779B9u + 0x7F4A7C15u);
        h ^= h >> 15; h *= 0x85EBCA6Bu; h ^= h >> 13; h *= 0xC2B2AE35u; h ^= h >> 16;
        return h;
    }

    // A VIP bot without a package (vipAltPct), fixed per character. A maxed-out bot has bought everything, so it is never one.
    bool IsVipAlt(uint32 guidLow)
    {
        uint8 const vip = VipTierFor(guidLow);
        return vip && vip < MAXED && Mix(guidLow, 0xC7) % 100 < vipAltPct;
    }
    // The VIP kit a bot wears: its VIP tier, 0 without a kit (no VIP, or a second character).
    uint8 KitTierFor(uint32 guidLow) { return IsVipAlt(guidLow) ? 0 : VipTierFor(guidLow); }

    // Armor pieces a VIP1-VIP5 bot wears from the NEXT armor tier: a bit per KitFor armor index (0 head, 1 shoulders, 3 hands,
    // 4 legs, 6 feet, 7 wrists). Never the chest (2) or the belt (5): those two mark the bot's own tier and off-piece set for the
    // "kit complete" check and the chat colour. 0 = none.
    uint32 ArmorUpgradeMask(uint32 guidLow, uint8 vipLevel)
    {
        if (vipLevel < 1 || vipLevel > 5 || Mix(guidLow, 0xA1) % 100 >= upgradeArmorPct)
            return 0;
        std::array<uint8, 6> idx = { 0, 1, 3, 4, 6, 7 };
        uint32 n = 1 + Mix(guidLow, 0xA2) % std::min<uint32>(upgradeArmorMax, idx.size());
        uint32 mask = 0;
        for (uint32 i = 0; i < n; ++i)   // n different pieces
        {
            std::swap(idx[i], idx[i + Mix(guidLow, 0xA3 + i) % (idx.size() - i)]);
            mask |= 1u << idx[i];
        }
        return mask;
    }

    // The weapon line this VIP bot carries (see wpnWeights). Fixed per character.
    uint8 WeaponChoice(uint32 guidLow, uint8 vipLevel)
    {
        if (vipLevel < 1 || vipLevel > 6)
            return WC_OWN;
        auto const& w = wpnWeights[vipLevel];
        uint32 sum = 0;
        for (uint32 v : w) sum += v;
        if (!sum)   // no weights for this tier: the rule from before the weights (1 in 4 VIP5/6 bots: Angel, Destroy or Ares)
        {
            uint32 h = (guidLow * 40503u + 0x9E37u) >> 4;
            if (vipLevel < 5 || h % 4)
                return WC_OWN;
            static uint8 const line[3] = { WC_ANGEL, WC_DESTROY, WC_ARES };
            return line[(h / 4) % 3];
        }
        uint32 roll = Mix(guidLow, 0xB1) % sum;
        uint8 c = 0;
        while (c + 1 < WC_COUNT && roll >= w[c]) roll -= w[c++];
        return c == WC_NEXT && vipLevel >= 5 ? uint8(WC_OWN) : c;   // the VIP weapon lines end at GOLD'S
    }

    uint32 GoldFor(uint32 vipWeapon, uint32 dollars, uint8 cls)
    {
        if (vipWeapon < 922000 || vipWeapon >= 922100)
            return 0;
        char const* kind = nullptr;
        switch ((vipWeapon - 922000) % 20)
        {
            case 0: case 2: kind = "War Edge"; break;   // no Gold % axe: the sword of the same size
            case 3: kind = "Dagger"; break;
            case 5: case 9: kind = "Wand"; break;
            case 7: case 8: kind = cls == CLASS_SHAMAN ? "Dagger" : "Sword"; break;
            default: return 0;
        }
        return Amdwow::Bots::GoldWeapon(kind, dollars);
    }

    uint32 ChestFor(uint8 cls, uint8 vip)   // the marker piece: vip(n+7) class chest
    {
        return 920000 + Package::ArmorTier(vip) * 100 + Package::SetIndex(cls) * 10 + 2;
    }

    // Equips `id` in `slot`, destroying what the bot wore there (bots do not need the old piece). Returns false if the bot cannot wear it.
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

    constexpr uint32 VIP3_BOW = 922250, VIP3_WAND = 921835, VIP3_SHIELD = 921830;   // Vault of Archavon, for anyone with VIP status
    constexpr uint32 VIP_TABARD = 910101;   // Vault of Archavon / 15,000 WP for players
    constexpr uint32 YOGG_SHIRT = 46104;   // Shirt of the Yogg-Slayer
    constexpr uint32 MAGIC_RISE_SHIRT = 910103;   // caster shirt: spell power from Strength and attack power
    constexpr uint32 SHIRT_UBER_AURA = 63388;   // the Yogg-Slayer's on-use: Shirt of Uber Aura

    // Donation line of the bot's weapons: 0 none, 1 Angel, 2 Destroy, 3 Ares (see WeaponChoice).
    uint8 PremiumLine(uint32 guidLow, uint8 vipLevel)
    {
        if (vipLevel >= MAXED)   // maxed out: the strongest line, Destroy (DB: 2H 168-189k, 1H 160-181k vs Angel 126-155k, Ares 94-118k)
            return 2;
        switch (WeaponChoice(guidLow, vipLevel))
        {
            case WC_ANGEL: return 1;
            case WC_DESTROY: return 2;
            case WC_ARES: return 3;
            default: return 0;
        }
    }

    // VIP weapon (922000 + (vip-1)*20 + type) -> the same weapon type in a donation line; 0 = that line has no such type (keep the VIP one).
    // Types: 0 2H sword, 1 2H mace, 2 2H axe, 3 dagger, 4 main-hand mace, 5/9 staves (Angel/Destroy Wand, Ares Majesty), 6 1H mace, 7 1H sword, 8 1H axe, 10 bow.
    uint32 PremiumFor(uint32 vipWeapon, uint8 line, uint8 cls)
    {
        if (vipWeapon < 922000 || vipWeapon >= 922100)
            return 0;
        uint32 type = (vipWeapon - 922000) % 20;
        static std::array<uint32, 11> const angel   = { 921906, 921900, 921907, 921905, 921902, 0, 921902, 921901, 921904, 0, 921903 };
        static std::array<uint32, 11> const destroy = { 921910, 921917, 921911, 921914, 921916, 0, 921916, 921915, 921915, 0, 921913 };   // no one-hand axe: the sword
        if (type > 10)
            return 0;
        if (cls == CLASS_SHAMAN && type == 8)
            return line == 3 ? 910104 : angel[type];
        if (line == 3 && (type == 2 || type == 8))
            type = type == 2 ? 0 : 7;   // no axes: the sword of the same size
        if (line == 3 && (type == 0 || type == 3 || type == 5 || type == 7 || type == 9))
            return type == 0 ? 910105 : type == 3 ? 910104 : type == 7 ? 910102 : 910106;
        if (line == 3)
            return 0;   // Ares has only those four kinds: any other weapon kind stays the bot's VIP weapon
        // casters (Cenarius'/caster staff): the one-hand Angel Wand / Destroy Wand staves
        if ((type == 5 || type == 9) && (line == 1 || line == 2))
            return line == 1 ? 921908 : 921912;
        if (line == 2 && destroy[type])
            return destroy[type];
        return angel[type];   // Angel line, and the fallback for types the other lines lack
    }

    using Pieces = std::vector<std::pair<uint32, uint8>>;   // (item, slot)

    Pieces PackageWeapons(Player* p, uint8 vipLevel)
    {
        Pieces w;
        for (uint8 slot : { EQUIPMENT_SLOT_MAINHAND, EQUIPMENT_SLOT_OFFHAND, EQUIPMENT_SLOT_RANGED })
            if (uint32 const id = Amdwow::BotSetup::Piece(p, vipLevel, slot))
                w.push_back({ id, slot });
        return w;
    }

    // The bot's weapon line (WeaponChoice) takes the place of the package weapon. A caster holds the 5-$ Scepter instead of the package's staff, so there a
    // donation staff takes the Scepter's place, and it is a Gold % weapon already.
    Pieces SpecWeapons(Player* p, uint8 vipLevel)
    {
        constexpr uint32 SCEPTER = 922434, PACKAGE_STAFF = 922009;
        uint32 const g = p->GetGUID().GetCounter();
        uint8 const choice = WeaponChoice(g, vipLevel), line = PremiumLine(g, vipLevel);
        Pieces w = PackageWeapons(p, vipLevel);
        if (choice == WC_NEXT)   // wear rule: a weapon line a player of this VIP tier cannot equip stays the bot's own line
        {
            Pieces next = PackageWeapons(p, vipLevel + 1);
            if (std::ranges::none_of(next, [vipLevel](auto const& piece) { return Amdwow::ItemNeedVip(piece.first) > vipLevel; }))
                w = next;
        }
        for (auto& [id, slot] : w)
        {
            uint32 const donated = line ? PremiumFor(id == SCEPTER && p->getClass() != CLASS_HUNTER ? PACKAGE_STAFF : id, line, p->getClass())
                : choice == WC_GOLD ? GoldFor(id, 5 + Mix(g, 0xB2) % 3, p->getClass()) : 0;
            if (donated)
                id = donated;
        }
        return w;
    }

    void AddJewelry(Pieces& k, Player* p, uint8 jt)
    {
        for (uint8 slot : { EQUIPMENT_SLOT_NECK, EQUIPMENT_SLOT_FINGER1, EQUIPMENT_SLOT_FINGER2, EQUIPMENT_SLOT_TRINKET1, EQUIPMENT_SLOT_TRINKET2, EQUIPMENT_SLOT_BACK })
        {
            uint32 id = Amdwow::BotSetup::Piece(p, jt || slot == EQUIPMENT_SLOT_BACK ? 3 : Amdwow::BotSetup::NO_PACKAGE, slot);
            if (jt && id >= 921530 && id <= 921539)
                id += (jt - 3) * 10;
            if (id)
                k.push_back({ id, slot });
        }
    }

    Pieces KitFor(Player* p, uint8 vipLevel)
    {
        Pieces k;
        uint8 const armorSlot[8] = { EQUIPMENT_SLOT_HEAD, EQUIPMENT_SLOT_SHOULDERS, EQUIPMENT_SLOT_CHEST, EQUIPMENT_SLOT_HANDS,
                                     EQUIPMENT_SLOT_LEGS, EQUIPMENT_SLOT_WAIST, EQUIPMENT_SLOT_FEET, EQUIPMENT_SLOT_WRISTS };
        uint32 const upMask = ArmorUpgradeMask(p->GetGUID().GetCounter(), vipLevel);   // pieces from the next armor tier
        for (uint32 s = 0; s < 8; ++s)
        {
            uint32 id = Amdwow::BotSetup::Piece(p, (upMask >> s) & 1 ? vipLevel + 1 : vipLevel, armorSlot[s]);
            if (Amdwow::ItemNeedVip(id) > vipLevel)   // wear rule: not a piece a player of this VIP tier could equip (vip14 on VIP5)
                id = Amdwow::BotSetup::Piece(p, vipLevel, armorSlot[s]);
            if (id)
                k.push_back({ id, armorSlot[s] });
        }
        for (auto const& w : SpecWeapons(p, vipLevel))
            k.push_back(w);
        AddJewelry(k, p, vipLevel >= MAXED ? 8 : JewelTierFor(p->GetGUID().GetCounter(), vipLevel));   // maxed: vip8 (the highest)
        k.push_back({ VIP_TABARD, EQUIPMENT_SLOT_TABARD });
        return k;
    }

    Pieces FreePieces(Player* p)
    {
        uint32 const g = p->GetGUID().GetCounter();
        bool const alt = IsVipAlt(g);
        Pieces k;
        AddJewelry(k, p, alt ? JewelTierFor(g, VipTierFor(g)) : 0);
        if (uint32 const id = Amdwow::BotSetup::Piece(p, Amdwow::BotSetup::NO_PACKAGE, EQUIPMENT_SLOT_WRISTS))
            k.push_back({ id, EQUIPMENT_SLOT_WRISTS });
        Item* mh = p->GetItemByPos(INVENTORY_SLOT_BAG_0, EQUIPMENT_SLOT_MAINHAND);
        bool const twoHand = mh && mh->GetTemplate()->InventoryType == INVTYPE_2HWEAPON;
        for (uint8 slot : { EQUIPMENT_SLOT_OFFHAND, EQUIPMENT_SLOT_RANGED })
        {
            uint32 id = Amdwow::BotSetup::Piece(p, Amdwow::BotSetup::NO_PACKAGE, slot);
            if (alt)
                if (uint32 const vip3 = Amdwow::BotSetup::Piece(p, 3, slot); vip3 == VIP3_BOW || vip3 == VIP3_WAND || vip3 == VIP3_SHIELD)
                    id = vip3;
            if (alt && p->getClass() == CLASS_HUNTER && slot == EQUIPMENT_SLOT_RANGED)
                id = VIP3_BOW;
            ItemTemplate const* t = sObjectMgr->GetItemTemplate(id);
            bool const shield = t && t->InventoryType == INVTYPE_SHIELD;
            if (!t || (slot == EQUIPMENT_SLOT_OFFHAND ? !shield || twoHand : id != VIP3_BOW && Amdwow::Bots::HasGoldBow(p)))
                continue;   // weapons come with the stage
            k.push_back({ id, slot });
        }
        k.push_back({ VIP_TABARD, EQUIPMENT_SLOT_TABARD });
        return k;
    }

    bool Wears(Player* p, Pieces const& k)
    {
        return std::ranges::all_of(k, [p](auto const& piece)
        {
            Item* it = p->GetItemByPos(INVENTORY_SLOT_BAG_0, piece.second);
            return it && it->GetEntry() == piece.first;
        });
    }

    // A piece in the off hand beside a kit without one: left from another build
    bool SpareOffHand(Player* p, Pieces const& k)
    {
        return p->GetItemByPos(INVENTORY_SLOT_BAG_0, EQUIPMENT_SLOT_OFFHAND)
            && std::ranges::none_of(k, [](auto const& piece) { return piece.second == EQUIPMENT_SLOT_OFFHAND; });
    }

    void PutAll(Player* p, Pieces const& k)
    {
        // other rings and trinkets first: one that can be worn once may sit in the wrong one of the two slots
        for (auto const& [id, slot] : k)
            if (slot >= EQUIPMENT_SLOT_FINGER1 && slot <= EQUIPMENT_SLOT_TRINKET2)
                if (Item* it = p->GetItemByPos(INVENTORY_SLOT_BAG_0, slot); it && it->GetEntry() != id && sObjectMgr->GetItemTemplate(id))
                    p->DestroyItem(INVENTORY_SLOT_BAG_0, slot, true);
        for (auto const& [id, slot] : k)
        {
            Item* it = p->GetItemByPos(INVENTORY_SLOT_BAG_0, slot);
            ItemTemplate const* t = sObjectMgr->GetItemTemplate(id);
            if (t && t->MaxCount == 1 && !(it && it->GetEntry() == id))   // one in a bag forbids putting on another
                if (uint32 const n = p->GetItemCount(id))
                    p->DestroyItemCount(id, n, true);
            Put(p, id, slot);
        }
    }

    void DressBot(Player* p, uint8 vipLevel)
    {
        Pieces const k = KitFor(p, vipLevel);
        if (k.size() < 10)
            return;   // no setup in the database (BotSetup::Load says so)
        if (SpareOffHand(p, k))
            p->DestroyItem(INVENTORY_SLOT_BAG_0, EQUIPMENT_SLOT_OFFHAND, true);
        PutAll(p, k);
        Put(p, Amdwow::Bots::ShirtFor(p), EQUIPMENT_SLOT_BODY);
        p->UpdateAllStats();
        p->SetFullHealth();
    }

    void Gem(Player* p);
    void DressFree(Player* p)
    {
        PutAll(p, FreePieces(p));
        Gem(p);   // the pieces are new: no gems, no enchants
    }

    // Equipment Show 1-6 items (see amdwow_bots.h IsShowItem)
    std::unordered_set<uint32> showItems;
    std::shared_mutex showLock;
    uint32 showStripped = 0;   // bots cleared of Equipment Show pieces this run

    void LoadShowItems()
    {
        std::unordered_set<uint32> s;
        if (QueryResult r = WorldDatabase.Query("SELECT DISTINCT v.item FROM npc_vendor v JOIN creature_template t ON t.entry = v.entry "
                                                "WHERE t.name LIKE 'Equipment Show %'"))
            do s.insert(r->Fetch()[0].Get<uint32>()); while (r->NextRow());
        size_t n = s.size();
        {
            std::unique_lock l(showLock);
            showItems.swap(s);
        }
        LOG_INFO("module", "AMDWoW bots: {} Equipment Show items barred from bots", n);
    }

    bool ShowItem(uint32 e)
    {
        std::shared_lock l(showLock);
        return showItems.count(e) != 0;
    }

    // A VIP kit item of any tier (armor vip8-12 and vip14, jewelry, VIP weapons, shields, wands, relics, donation lines); not the tabard.
    bool IsKitItem(uint32 e)
    {
        return (e >= 920800 && e <= 921299) || (e >= 921400 && e <= 921488) || (e >= 921500 && e <= 921589) || (e >= 922000 && e <= 922099) || (e >= 922200 && e <= 922250) || (e >= 921700 && e <= 921711)
            || (e >= 921900 && e <= 921917) || e == 921640 || e == 921650 || e == 921670 || e == 921680 || e == 921830 || e == 921835
            || e == 910102 || e == 910104 || e == 910105 || e == 910106;
    }

    std::vector<uint8> ForeignKitSlots(Player* p, uint8 vip)
    {
        std::vector<uint8> out;
        std::array<uint32, EQUIPMENT_SLOT_END> want{};
        for (auto const& [id, slot] : vip ? KitFor(p, vip) : FreePieces(p))
            if (slot < EQUIPMENT_SLOT_END)
                want[slot] = id;
        for (uint8 slot = EQUIPMENT_SLOT_START; slot < EQUIPMENT_SLOT_END; ++slot)
            if (Item* it = p->GetItemByPos(INVENTORY_SLOT_BAG_0, slot))
                if ((IsKitItem(it->GetEntry()) && it->GetEntry() != want[slot]) || ShowItem(it->GetEntry()))   // Show items: never wanted
                    out.push_back(slot);
        return out;
    }

    bool Idle(Player* p)
    {
        return p->IsInWorld() && p->IsAlive() && !p->IsInCombat() && !p->IsBeingTeleported() && !p->GetGroup() && !p->duel
            && !AmdwowDuelLabBusy(p)
            && !p->InBattleground() && !p->InArena() && !Amdwow::Bots::WaitsForMatch(p) && !p->GetMap()->Instanceable() && !p->IsInFlight();
    }

    bool Near(Player* p, Spot const& s, float range)
    {
        return p->GetMapId() == s.map && p->GetExactDist2d(s.x, s.y) <= range;
    }

    bool Near2d(Spot const& s, uint32 map, float x, float y) { return s.map == map && std::hypot(s.x - x, s.y - y) <= s.radius; }

    constexpr float HUB_R = 40.f, HUB_LANE_YD = 6.f, HUB_GAP_YD = 5.f, HUB_ZONE_CAP = 1.25f;
    struct HubZone { std::string name; float x, y, r, weight; };
    std::unordered_map<std::string, std::vector<HubZone>> hubZones;   // spot name -> zones
    struct HubPoint { float x, y, z; bool lane; uint8 zone; bool raised; };   // raised: a floor (WMO/vmap) above the terrain there
    struct HubGrid { uint32 map = 0; float cx = 0, cy = 0, cz = 0, reach = HUB_R; bool built = false; std::vector<HubPoint> pts;
                     std::vector<HubZone> zones; std::vector<std::vector<uint32>> zonePts; std::vector<uint32> zoneNow, zoneWant;
                     uint32 lane = 0, plaza = 0, lastLane = 0, lastPlaza = 0, lastOut = 0, lastClose = 0, moves = 0, landings = 0;
                     uint32 raised = 0, edges = 0, lifts = 0, lastBelow = 0, straight = 0, pathed = 0, refused = 0;
                     float lastNnMedian = 0;
                     uint32 lastShop = 0, lastShopMoving = 0, lastLounge = 0, lastStroll = 0, lastDuel = 0, strolls = 0, lastWalking = 0, jumps = 0, faces = 0, guildMoves = 0; };
    std::unordered_map<std::string, HubGrid> hubGrids;

    struct HubRole { bool shopper = false; bool lounging = false; uint32 until = 0; uint32 nextStroll = 0; };
    std::unordered_map<ObjectGuid, HubRole> hubRoles;

    bool IsHubSpot(Spot const& s) { return s.enabled && s.name.size() > 4 && s.name.compare(s.name.size() - 4, 4, "_hub") == 0; }

    void LoadHubZones()
    {
        hubZones.clear();
        hubGrids.clear();   // rebuilt on the next pass with the new zones
        if (QueryResult r = WorldDatabase.Query("SELECT spot, zone, x, y, radius, weight FROM amdwow_hub_zone ORDER BY spot, sort"))
            do
            {
                Field* f = r->Fetch();
                hubZones[f[0].Get<std::string>()].push_back({ f[1].Get<std::string>(), f[2].Get<float>(), f[3].Get<float>(), f[4].Get<float>(),
                                                               std::max(0.f, f[5].Get<float>()) });
            } while (r->NextRow());
    }

    // how far from the spot centre its bots may stand (zones), for counting a hub's bots
    float SpotRange(Spot const& s)
    {
        float range = std::max(60.f, s.radius * 3);
        if (auto it = hubZones.find(s.name); it != hubZones.end())
            for (HubZone const& z : it->second)
                range = std::max(range, std::hypot(z.x - s.x, z.y - s.y) + z.r + 5.f);
        return range;
    }

    void BuildHubGrid(HubGrid& g, Map* m, std::string const& spot)
    {
        g.built = true;
        g.pts.clear();
        g.zones.clear();
        if (auto it = hubZones.find(spot); it != hubZones.end())
            g.zones = it->second;
        if (g.zones.empty())
            g.zones.push_back({ "disc", g.cx, g.cy, HUB_R, 1.f });
        float minX = 1e9f, maxX = -1e9f, minY = 1e9f, maxY = -1e9f;
        g.reach = 0;
        for (HubZone const& z : g.zones)
        {
            minX = std::min(minX, z.x - z.r); maxX = std::max(maxX, z.x + z.r);
            minY = std::min(minY, z.y - z.r); maxY = std::max(maxY, z.y + z.r);
            g.reach = std::max(g.reach, std::hypot(z.x - g.cx, z.y - g.cy) + z.r);
        }
        std::vector<std::pair<float, float>> service, any;
        if (QueryResult r = WorldDatabase.Query("SELECT c.position_x, c.position_y, t.npcflag FROM creature c JOIN creature_template t ON t.entry = c.id "
            "WHERE c.map = {} AND ABS(c.position_z - {}) < 10 AND c.position_x BETWEEN {} AND {} AND c.position_y BETWEEN {} AND {}",
            g.map, g.cz, minX - 5, maxX + 5, minY - 5, maxY + 5))
            do
            {
                Field* f = r->Fetch();
                any.emplace_back(f[0].Get<float>(), f[1].Get<float>());
                if (f[2].Get<uint32>())
                    service.emplace_back(f[0].Get<float>(), f[1].Get<float>());
            } while (r->NextRow());
        g.zonePts.assign(g.zones.size(), {});
        // a 2 yd lattice anchored on the spot centre, so the old points stay where they were
        for (float x = g.cx + std::floor((minX - g.cx) / 2.f) * 2.f; x <= maxX; x += 2.f)
            for (float y = g.cy + std::floor((minY - g.cy) / 2.f) * 2.f; y <= maxY; y += 2.f)
            {
                int zone = -1;
                for (size_t i = 0; i < g.zones.size() && zone < 0; ++i)
                    if ((x - g.zones[i].x) * (x - g.zones[i].x) + (y - g.zones[i].y) * (y - g.zones[i].y) <= g.zones[i].r * g.zones[i].r)
                        zone = int(i);
                if (zone < 0)
                    continue;
                float z = m->GetHeight(PHASEMASK_NORMAL, x, y, g.cz + 5.f, true, 10.f);
                if (z <= INVALID_HEIGHT || std::fabs(z - g.cz) > 5.5f || m->IsInWater(PHASEMASK_NORMAL, x, y, z, 2.f))
                    continue;
                bool edge = false;
                for (int k = 0; k < 8 && !edge; ++k)
                {
                    float a = float(k) * float(M_PI) / 4.f;
                    float nz = m->GetHeight(PHASEMASK_NORMAL, x + 1.5f * std::cos(a), y + 1.5f * std::sin(a), z + 2.f, true, 4.f);
                    edge = nz <= INVALID_HEIGHT || std::fabs(nz - z) > 0.6f;
                }
                if (edge)
                {
                    ++g.edges;
                    continue;
                }
                float terrain = m->GetHeight(PHASEMASK_NORMAL, x, y, g.cz + 5.f, false, 50.f);
                bool raised = terrain > INVALID_HEIGHT && z - terrain > 0.5f;
                bool blocked = false, lane = false;
                for (auto const& [ax, ay] : any)
                    if ((ax - x) * (ax - x) + (ay - y) * (ay - y) < 1.5f * 1.5f) { blocked = true; break; }
                if (blocked)
                    continue;
                for (auto const& [ax, ay] : service)
                    if ((ax - x) * (ax - x) + (ay - y) * (ay - y) <= HUB_LANE_YD * HUB_LANE_YD) { lane = true; break; }
                g.zonePts[zone].push_back(uint32(g.pts.size()));
                g.pts.push_back({ x, y, z + 0.1f, lane, uint8(zone), raised });
                g.raised += raised;
            }
        g.lane = uint32(std::count_if(g.pts.begin(), g.pts.end(), [](HubPoint const& h) { return h.lane; }));
        g.plaza = uint32(g.pts.size()) - g.lane;
        g.zoneNow.assign(g.zones.size(), 0);
        g.zoneWant.assign(g.zones.size(), 0);
        std::string per;
        for (size_t i = 0; i < g.zones.size(); ++i)
            per += Acore::StringFormat("{}{} {}", per.empty() ? "" : ", ", g.zones[i].name, g.zonePts[i].size());
        LOG_INFO("module", "AMDWoW bots: hub spread grid {} at map {} ({:.0f}, {:.0f}), reach {:.0f} yd: {} standing points ({} at the NPCs, {} open; {} on a raised floor, {} left out at a step/edge), {} service NPCs; zones: {}",
                 spot, g.map, g.cx, g.cy, g.reach, g.pts.size(), g.lane, g.plaza, g.raised, g.edges, service.size(), per);
    }

    HubGrid* GridFor(uint32 mapId, float x, float y, Map* m)
    {
        for (Spot const& s : spots)
            if (IsHubSpot(s) && s.map == mapId && std::fabs(s.x - x) < 1.f && std::fabs(s.y - y) < 1.f)
            {
                HubGrid& g = hubGrids[s.name];
                if (!g.built && m)
                {
                    g.map = s.map; g.cx = s.x; g.cy = s.y; g.cz = s.z;
                    BuildHubGrid(g, m, s.name);
                }
                return g.built ? &g : nullptr;
            }
        return nullptr;
    }

    // zone weight x standing points: a zone's share of the hub's bots
    float ZoneShare(HubGrid const& g, size_t i)
    {
        float sum = 0;
        for (size_t k = 0; k < g.zones.size(); ++k)
            sum += g.zones[k].weight * float(g.zonePts[k].size());
        return sum > 0 ? g.zones[i].weight * float(g.zonePts[i].size()) / sum : 0.f;
    }

    // a zone picked at random by its share
    int RandomZone(HubGrid const& g)
    {
        float roll = frand(0.f, 1.f), acc = 0;
        for (size_t i = 0; i < g.zones.size(); ++i)
            if (!g.zonePts[i].empty() && (acc += ZoneShare(g, i)) >= roll)
                return int(i);
        for (size_t i = g.zones.size(); i-- > 0;)
            if (!g.zonePts[i].empty())
                return int(i);
        return -1;
    }

    // a free standing point in `zone`, HUB_GAP_YD from every position in `taken`
    HubPoint const* PickHubPoint(HubGrid const& g, int zone, std::vector<std::pair<float, float>> const& taken)
    {
        if (zone < 0 || size_t(zone) >= g.zonePts.size() || g.zonePts[zone].empty())
            return nullptr;
        std::vector<uint32> const& idx = g.zonePts[zone];
        for (int tries = 0; tries < 60; ++tries)
        {
            HubPoint const& h = g.pts[idx[urand(0, uint32(idx.size()) - 1)]];
            bool clear = true;
            for (auto const& [x, y] : taken)
                if ((x - h.x) * (x - h.x) + (y - h.y) * (y - h.y) < HUB_GAP_YD * HUB_GAP_YD) { clear = false; break; }
            if (clear)
                return &h;
        }
        return nullptr;
    }

    // the zone a position belongs to: its nearest standing point within 3 yd, else the first zone circle around it; -1 = outside
    int ZoneAt(HubGrid const& g, float x, float y, bool* lane = nullptr)
    {
        float best = 9.f; int zone = -1;
        for (HubPoint const& h : g.pts)
            if (float d = (h.x - x) * (h.x - x) + (h.y - y) * (h.y - y); d < best)
            {
                best = d; zone = h.zone;
                if (lane) *lane = h.lane;
            }
        if (zone >= 0)
            return zone;
        if (lane) *lane = true;   // no standing point within 3 yd: on/among the NPCs
        for (size_t i = 0; i < g.zones.size(); ++i)
            if ((x - g.zones[i].x) * (x - g.zones[i].x) + (y - g.zones[i].y) * (y - g.zones[i].y) <= g.zones[i].r * g.zones[i].r)
                return int(i);
        return -1;
    }

    // the hub spot a position is in (zones), or null
    Spot const* HubSpotAt(uint32 mapId, float x, float y)
    {
        for (Spot const& s : spots)
            if (IsHubSpot(s) && s.map == mapId && std::hypot(x - s.x, y - s.y) <= SpotRange(s))
                return &s;
        return nullptr;
    }

    bool FloorLine(Player* p, HubPoint const& h)
    {
        Map* m = p->GetMap();
        float sx = p->GetPositionX(), sy = p->GetPositionY(), prev = p->GetPositionZ();
        float d = p->GetExactDist2d(h.x, h.y);
        uint32 steps = std::max<uint32>(1, uint32(std::ceil(d)));
        for (uint32 i = 1; i <= steps; ++i)
        {
            float t = float(i) / float(steps);
            float fz = m->GetHeight(p->GetPhaseMask(), sx + (h.x - sx) * t, sy + (h.y - sy) * t, prev + 2.f, true, 4.f);
            if (fz <= INVALID_HEIGHT || std::fabs(fz - prev) > 0.7f)
                return false;
            prev = fz;
        }
        return std::fabs(prev - h.z) <= 0.7f && m->isInLineOfSight(sx, sy, p->GetPositionZ() + 1.5f, h.x, h.y, h.z + 1.5f, p->GetPhaseMask(),
                                                                       LINEOFSIGHT_ALL_CHECKS, VMAP::ModelIgnoreFlags::Nothing);
    }

    HubGrid* GridOf(Player* p);

    bool WalkToHubPoint(Player* p, HubPoint const& h)
    {
        HubGrid* g = GridOf(p);
        if (FloorLine(p, h))
        {
            p->GetMotionMaster()->Clear();
            p->GetMotionMaster()->MovePoint(0, h.x, h.y, h.z, FORCED_MOVEMENT_NONE, 0.f, 0.f, false);
            if (g) ++g->straight;
        }
        else
        {
            // a path only between points on the terrain itself, and only when it really ends at the point's height
            bool raisedHere = p->GetPositionZ() - p->GetMap()->GetHeight(p->GetPhaseMask(), p->GetPositionX(), p->GetPositionY(), p->GetPositionZ() + 2.f, false, 50.f) > 0.5f;
            PathGenerator path(p);
            path.CalculatePath(h.x, h.y, h.z);
            if (h.raised || raisedHere || (path.GetPathType() & (PATHFIND_NOPATH | PATHFIND_INCOMPLETE | PATHFIND_SHORT))
                || path.getPathLength() > p->GetExactDist2d(h.x, h.y) * 2.f + 6.f || path.GetPath().empty() || std::fabs(path.GetPath().back().z - h.z) > 1.f)
            {
                if (g) ++g->refused;
                return false;   // only places the bot can simply walk to
            }
            p->GetMotionMaster()->Clear();
            p->GetMotionMaster()->MovePoint(0, h.x, h.y, h.z);
            if (g) ++g->pathed;
        }
        if (PlayerbotAI* ai = GET_PLAYERBOT_AI(p))
            ai->SetNextCheckDelay(urand(20, 40) * IN_MILLISECONDS);   // it stays there a while before the AI picks a new errand
        return true;
    }

    HubGrid* GridOf(Player* p)
    {
        for (auto& [name, g] : hubGrids)
            if (g.built && g.map == p->GetMapId() && p->GetExactDist2d(g.cx, g.cy) <= g.reach + 5.f)
                return &g;
        return nullptr;
    }

    uint32 LiftBelowFloor(HubGrid& g, std::vector<Player*> const& bots)
    {
        uint32 below = 0;
        for (Player* p : bots)
        {
            if (p->isMoving() || p->IsFlying() || p->IsFalling() || p->IsInWater() || p->GetTransport() || p->GetVehicle() || p->IsBeingTeleported())
                continue;
            float floorZ = p->GetMap()->GetHeight(p->GetPhaseMask(), p->GetPositionX(), p->GetPositionY(), p->GetPositionZ() + 4.f, true, 4.f);
            if (floorZ <= INVALID_HEIGHT || floorZ < p->GetPositionZ() + 1.f)
                continue;
            ++below;
            HubPoint const* best = nullptr; float bd = 1e9f;
            for (HubPoint const& h : g.pts)
                if (float d = p->GetExactDist2dSq(h.x, h.y); d < bd) { bd = d; best = &h; }
            if (!best || bd > 30.f * 30.f)
                continue;
            p->GetMotionMaster()->Clear();
            p->NearTeleportTo(best->x, best->y, best->z + 0.3f, p->GetOrientation());
            ++g.lifts;
            LOG_INFO("module", "AMDWoW bots: hub bot {} was {:.1f} yd under the floor at ({:.1f}, {:.1f}), put on ({:.1f}, {:.1f}, {:.1f})",
                     p->GetName(), floorZ - p->GetPositionZ(), p->GetPositionX(), p->GetPositionY(), best->x, best->y, best->z);
        }
        return below;
    }

    std::unordered_set<ObjectGuid> hubSeen;   // random bots inside a hub this pass

    // a free standing point of `zone` between minD and maxD yd from (cx, cy), HUB_GAP_YD from everyone but the bot itself
    HubPoint const* PickHubPointNear(HubGrid const& g, int zone, std::vector<std::pair<float, float>> const& taken, Player* p, float minD, float maxD,
                                     float cx = 0, float cy = 0, bool around = false)
    {
        if (!around)
            cx = p->GetPositionX(), cy = p->GetPositionY();
        if (zone < 0 || size_t(zone) >= g.zonePts.size())
            return nullptr;
        HubPoint const* pick = nullptr; uint32 seen = 0;
        for (uint32 i : g.zonePts[zone])
        {
            HubPoint const& h = g.pts[i];
            float d = std::hypot(h.x - cx, h.y - cy);
            if (d < minD || d > maxD || p->GetExactDist2d(h.x, h.y) < 4.f)
                continue;
            bool clear = true;
            for (auto const& [x, y] : taken)
                if ((x - h.x) * (x - h.x) + (y - h.y) * (y - h.y) < HUB_GAP_YD * HUB_GAP_YD && (std::fabs(x - p->GetPositionX()) > 0.01f || std::fabs(y - p->GetPositionY()) > 0.01f))
                { clear = false; break; }
            if (clear && urand(0, seen++) == 0)   // reservoir: every candidate equally likely
                pick = &h;
        }
        return pick;
    }

    void HubActivity(HubGrid& g, std::vector<Player*> const& hubBots, std::vector<Player*> const& idle, std::vector<std::pair<float, float>>& taken)
    {
        uint32 now = GameTime::GetGameTime().count();
        std::vector<std::pair<Player*, PlayerbotAI*>> bots;   // free hub bots: no group, nobody leads them
        for (Player* p : hubBots)
            if (PlayerbotAI* ai = GET_PLAYERBOT_AI(p); ai && !p->GetGroup() && (!ai->GetMaster() || ai->GetMaster() == p))
                bots.emplace_back(p, ai);
        uint32 target = uint32(std::lround(float(bots.size()) * float(hubShopPct) / 100.f));
        uint32 shoppers = 0;
        for (auto const& [p, ai] : bots)
            if (auto it = hubRoles.find(p->GetGUID()); it != hubRoles.end() && it->second.shopper && it->second.until > now)
                ++shoppers;
        g.lastShop = g.lastShopMoving = g.lastLounge = g.lastStroll = g.lastWalking = 0;
        for (auto const& [p, ai] : bots)
        {
            if (p->IsWalking())   // no RP walking at the hubs: run like a player
            {
                ++g.lastWalking;
                p->SetWalk(false);
            }
            HubRole& r = hubRoles[p->GetGUID()];
            if (r.until <= now)   // new to the hub, or its role ran out: shopper while the hub is short of them
            {
                r.shopper = shoppers < target;
                if (r.shopper)
                    ++shoppers;
                r.until = now + (r.shopper ? urand(90, 240) : urand(240, 600));
                if (!r.nextStroll)
                    r.nextStroll = now + urand(0, hubStrollMax);
            }
            if (r.shopper)
            {
                if (r.lounging)
                {
                    ai->ResetStrategies(false);
                    r.lounging = false;
                }
                ++g.lastShop;
                g.lastShopMoving += p->isMoving();
                continue;
            }
            if (ai->HasStrategy("new rpg", BOT_STATE_NON_COMBAT) || ai->HasStrategy("rpg", BOT_STATE_NON_COMBAT)
                || ai->HasStrategy("grind", BOT_STATE_NON_COMBAT) || ai->HasStrategy("travel", BOT_STATE_NON_COMBAT))
                ai->ChangeStrategy("-new rpg,-rpg,-grind,-travel,-move random,-quest,-gather", BOT_STATE_NON_COMBAT);
            r.lounging = true;
            ++g.lastLounge;
            if (p->isMoving())
            {
                ++g.lastStroll;
                continue;
            }
            bool free = std::find(idle.begin(), idle.end(), p) != idle.end() && !Amdwow::BotPlay::InHubDuel(p);
            if (free && now < r.nextStroll)
            {
                // standing about: now and then a hop on the spot, or turning to someone close by (like inspecting / talking)
                if (urand(0, 99) < hubJumpPct)
                {
                    // a hop 1.5 yd ahead on the same floor (a jump with no distance has no flight time)
                    float x = p->GetPositionX() + 1.5f * std::cos(p->GetOrientation()), y = p->GetPositionY() + 1.5f * std::sin(p->GetOrientation());
                    float z = p->GetMap()->GetHeight(p->GetPhaseMask(), x, y, p->GetPositionZ() + 2.f, true, 4.f);
                    if (z > INVALID_HEIGHT && std::fabs(z - p->GetPositionZ()) < 0.7f)
                    {
                        p->GetMotionMaster()->MoveJump(x, y, z, 7.f, 6.f);
                        ++g.jumps;
                    }
                }
                else if (urand(0, 99) < hubFacePct)
                {
                    Player* nearOne = nullptr; float nd = 8.f * 8.f;
                    for (Player* o : hubBots)
                        if (o != p && p->GetExactDist2dSq(o) < nd)
                            nd = p->GetExactDist2dSq(o), nearOne = o;
                    if (nearOne)
                    {
                        p->SetFacingToObject(nearOne);
                        ++g.faces;
                    }
                }
                continue;
            }
            if (!free)
                continue;
            r.nextStroll = now + urand(hubStrollMin, hubStrollMax);
            int zone = ZoneAt(g, p->GetPositionX(), p->GetPositionY());
            HubPoint const* h = nullptr;
            if (p->GetGuildId() && urand(0, 99) < hubGuildPct)   // join a guildmate standing in the hub (filmed: guild groups at the LK)
            {
                std::vector<Player*> mates;
                for (Player* o : hubBots)
                    if (o != p && o->GetGuildId() == p->GetGuildId() && p->GetExactDist2d(o) > 10.f && p->GetExactDist2d(o) < 50.f)
                        mates.push_back(o);
                if (!mates.empty())
                {
                    Player* m = mates[urand(0, uint32(mates.size()) - 1)];
                    int mz = ZoneAt(g, m->GetPositionX(), m->GetPositionY());
                    if ((h = PickHubPointNear(g, mz, taken, p, HUB_GAP_YD, 9.f, m->GetPositionX(), m->GetPositionY(), true)))
                        ++g.guildMoves;
                }
            }
            if (!h && urand(0, 5) == 0)
            {
                int other = RandomZone(g);
                if (other >= 0 && other != zone)
                    h = PickHubPointNear(g, other, taken, p, 8.f, 45.f);
            }
            if (!h && zone >= 0)
                h = PickHubPointNear(g, zone, taken, p, 8.f, 20.f);
            if (!h)
                continue;
            if (!WalkToHubPoint(p, *h))
                continue;
            taken.emplace_back(h->x, h->y);
            r.nextStroll += uint32(p->GetExactDist2d(h->x, h->y) / 7.f);   // the run itself (~7 yd/s)
            ++g.strolls;
            ++g.lastStroll;
        }
    }

    // a bot that left every hub (teleported to a spot, battleground, logged out) gets its normal strategies back
    void HubRoleCleanup()
    {
        for (auto it = hubRoles.begin(); it != hubRoles.end();)
        {
            if (hubSeen.count(it->first))
            {
                ++it;
                continue;
            }
            if (it->second.lounging)
                if (Player* p = ObjectAccessor::FindPlayer(it->first); p && p->IsInWorld() && !AmdwowDuelLabBusy(p) && !p->GetGroup())
                    if (PlayerbotAI* ai = GET_PLAYERBOT_AI(p); ai && (!ai->GetMaster() || ai->GetMaster() == p))
                        ai->ResetStrategies(false);
            it = hubRoles.erase(it);
        }
    }

    void HubSpreadHubs();

    void HubSpreadPass()
    {
        hubSeen.clear();
        HubSpreadHubs();
        HubRoleCleanup();
    }

    void HubSpreadHubs()
    {
        for (Spot const& s : spots)
        {
            if (!IsHubSpot(s))
                continue;
            float range = SpotRange(s);
            std::vector<Player*> idle, hubBots;
            std::vector<std::pair<float, float>> taken;
            Map* m = nullptr;
            uint32 duelling = 0;
            {
                std::shared_lock lock(*HashMapHolder<Player>::GetLock());
                for (auto const& [guid, p] : ObjectAccessor::GetPlayers())
                {
                    if (!p || !p->IsInWorld() || p->GetMapId() != s.map || p->GetExactDist2d(s.x, s.y) > range)
                        continue;
                    taken.emplace_back(p->GetPositionX(), p->GetPositionY());
                    m = p->GetMap();
                    if (IsRandomBot(p))
                    {
                        hubSeen.insert(p->GetGUID());
                        if (p->duel)
                            ++duelling;
                    }
                    if (IsRandomBot(p) && p->IsAlive() && !p->IsInCombat() && !p->duel && !AmdwowDuelLabBusy(p))
                        hubBots.push_back(p);
                    // on a mount too: playerbots mounts every bot that stands idle outdoors, more than half of the hub, and those never move
                    if (!IsRandomBot(p) || !Idle(p) || p->isMoving() || p->IsFlying())
                        continue;
                    PlayerbotAI* ai = GET_PLAYERBOT_AI(p);
                    if (!ai || (ai->GetMaster() && ai->GetMaster() != p))
                        continue;
                    idle.push_back(p);
                }
            }
            if (!m)
                continue;
            HubGrid* g = GridFor(s.map, s.x, s.y, m);
            if (!g || g->pts.empty())
                continue;
            g->lastBelow = LiftBelowFloor(*g, hubBots);
            g->lastDuel = duelling;
            HubActivity(*g, hubBots, idle, taken);
            size_t nz = g->zones.size();
            std::vector<std::vector<Player*>> inZone(nz);
            std::vector<Player*> outside, crowded;
            uint32 lanes = 0;
            std::vector<float> nnAll;
            for (Player* p : idle)
            {
                bool lane = false;
                int z = ZoneAt(*g, p->GetPositionX(), p->GetPositionY(), &lane);
                (z < 0 ? outside : inZone[z]).push_back(p);
                lanes += lane;
                float nn = 1e9f;
                for (auto const& [x, y] : taken)
                    if (float d = p->GetExactDist2dSq(x, y); d > 0.01f && d < nn) nn = d;   // > 0.01: not itself
                nn = std::sqrt(nn);
                nnAll.push_back(nn);
                if (z >= 0 && nn < HUB_GAP_YD)
                    crowded.push_back(p);
            }
            uint32 n = uint32(idle.size());
            g->lastLane = lanes;
            g->lastPlaza = n - lanes;
            g->lastOut = uint32(outside.size());
            g->lastClose = uint32(crowded.size());
            std::sort(nnAll.begin(), nnAll.end());
            g->lastNnMedian = nnAll.empty() ? 0.f : nnAll[nnAll.size() / 2];
            std::vector<float> want(nz);
            for (size_t i = 0; i < nz; ++i)
            {
                want[i] = float(n) * ZoneShare(*g, i);
                g->zoneNow[i] = uint32(inZone[i].size());
                g->zoneWant[i] = uint32(std::lround(want[i]));
            }
            if (n < 3)
                continue;
            std::vector<float> have(nz);
            for (size_t i = 0; i < nz; ++i)
                have[i] = float(inZone[i].size());
            auto neediest = [&]() -> int
            {
                int best = -1; float gap = 0.5f;   // half a bot short at least
                for (size_t i = 0; i < nz; ++i)
                    if (!g->zonePts[i].empty() && want[i] - have[i] > gap) { gap = want[i] - have[i]; best = int(i); }
                return best;
            };
            auto fullest = [&]() -> int
            {
                // over its cap (share x HUB_ZONE_CAP, +1) first, else the most bots above its share
                int best = -1; float over = 0.5f; bool capped = false;
                for (size_t i = 0; i < nz; ++i)
                {
                    if (inZone[i].empty())
                        continue;
                    bool cap = have[i] > std::ceil(want[i] * HUB_ZONE_CAP) + 1.f;
                    float o = have[i] - want[i];
                    if ((cap && !capped) || (cap == capped && o > over))
                        best = int(i), over = o, capped = cap;
                }
                return best;
            };
            uint32 batch = std::max<uint32>(2, n / 6);
            std::vector<std::pair<Player*, int>> moves;   // bot, zone to walk to
            auto planned = [&](Player* p) { return std::any_of(moves.begin(), moves.end(), [p](auto const& mv) { return mv.first == p; }); };
            // 1) bots standing outside every zone come in
            for (Player* p : outside)
            {
                if (moves.size() >= batch)
                    break;
                int to = neediest();
                if (to < 0)
                    to = RandomZone(*g);
                if (to < 0)
                    break;
                moves.push_back({ p, to });
                have[to] += 1;
            }
            // 2) from the fullest zone to the neediest (crowded bots first)
            while (moves.size() < batch)
            {
                int from = fullest(), to = neediest();
                if (from < 0 || to < 0)
                    break;
                Player* pick = nullptr;
                for (Player* p : inZone[from])
                    if (!planned(p) && (!pick || std::find(crowded.begin(), crowded.end(), p) != crowded.end()))
                        pick = p;
                if (!pick)
                    break;
                moves.push_back({ pick, to });
                have[from] -= 1;
                have[to] += 1;
            }
            // 3) bots closer than HUB_GAP_YD to someone step apart within their zone
            for (Player* p : crowded)
            {
                if (moves.size() >= batch)
                    break;
                if (!planned(p))
                    moves.push_back({ p, ZoneAt(*g, p->GetPositionX(), p->GetPositionY()) });
            }
            if (urand(0, 1))
            {
                Player* p = idle[urand(0, n - 1)];
                if (!planned(p))
                    moves.push_back({ p, RandomZone(*g) });
            }
            for (auto const& [p, zone] : moves)
            {
                HubPoint const* h = PickHubPoint(*g, zone, taken);
                if (!h || !WalkToHubPoint(p, *h))
                    continue;
                taken.emplace_back(h->x, h->y);
                ++g->moves;
            }
        }
    }

    // ClumsyPass wanderers (amdwow_botsocial.cpp): walk to a free standing point in a zone that is short of bots
    bool HubWanderTarget(Player* p)
    {
        Spot const* s = HubSpotAt(p->GetMapId(), p->GetPositionX(), p->GetPositionY());
        if (!s)
            return false;
        HubGrid* g = GridFor(s->map, s->x, s->y, p->GetMap());
        if (!g || g->pts.empty())
            return false;
        int zone = -1; float gap = 0;
        for (size_t i = 0; i < g->zones.size(); ++i)
            if (!g->zonePts[i].empty() && float(g->zoneWant[i]) - float(g->zoneNow[i]) > gap)
                gap = float(g->zoneWant[i]) - float(g->zoneNow[i]), zone = int(i);
        if (zone < 0)
            zone = RandomZone(*g);
        std::vector<std::pair<float, float>> taken;
        {
            float range = SpotRange(*s);
            std::shared_lock lock(*HashMapHolder<Player>::GetLock());
            for (auto const& [guid, o] : ObjectAccessor::GetPlayers())
                if (o && o != p && o->IsInWorld() && o->GetMapId() == s->map && o->GetExactDist2d(s->x, s->y) <= range)
                    taken.emplace_back(o->GetPositionX(), o->GetPositionY());
        }
        HubPoint const* h = PickHubPoint(*g, zone, taken);
        if (!h || !WalkToHubPoint(p, *h))
            return false;
        ++g->moves;
        return true;
    }


    std::vector<HubZone> const* WideSpot(Spot const& s)
    {
        auto it = hubZones.find(s.name);
        return s.name.starts_with("wpvp_") && it != hubZones.end() && !it->second.empty() ? &it->second : nullptr;
    }

    // A random dry point of a part picked by weight; false = none there.
    constexpr float WIDE_CLIMB_YD = 25.f;   // our choice: the ground of GM Island's parts lies up to so far above or below the spot
    bool WidePoint(Spot const& s, std::vector<HubZone> const& parts, Map* m, float& x, float& y, float& z)
    {
        std::vector<double> w;
        for (HubZone const& part : parts)
            w.push_back(part.weight);
        if (std::ranges::all_of(w, [](double v) { return v <= 0; }))
            return false;
        HubZone const& part = parts[urandweighted(w.size(), w.data())];
        float const a = frand(0.f, 2 * float(M_PI)), d = part.r * std::sqrt(frand(0.f, 1.f));
        x = part.x + d * std::cos(a);
        y = part.y + d * std::sin(a);
        z = m->GetHeight(PHASEMASK_NORMAL, x, y, s.z + WIDE_CLIMB_YD, true, WIDE_CLIMB_YD * 2.f);
        return z > INVALID_HEIGHT && !m->IsInWater(PHASEMASK_NORMAL, x, y, z, DEFAULT_COLLISION_HEIGHT);
    }

    // The point furthest from the nearest enemy, one yard more or less by chance, out of every real player's sight and not at the graveyard,
    // where players land and revive; false = none. In the middle of the fight many arrivals die at once.
    constexpr float ARRIVE_CLEAR_MAX_YD = 70.f, ARRIVE_GRAVE_YD = 40.f;   // our choice
    constexpr float STRAY_YD = 250.f;   // our choice, see StrayPass: covers the graveyard of Gurubashi, 174 yd from the ring
    bool QuietArrival(Player* bot, Spot const& s, std::vector<HubZone> const& parts, Map* m, float& ox, float& oy, float& oz)
    {
        std::vector<Position> foes, people;
        {
            float const range = SpotRange(s) + std::max(ARRIVE_CLEAR_MAX_YD, Amdwow::Bots::APPEAR_YD);
            std::shared_lock lock(*HashMapHolder<Player>::GetLock());
            for (auto const& [guid, o] : ObjectAccessor::GetPlayers())
                if (o && o != bot && o->IsInWorld() && Near(o, s, range))
                {
                    if (!Amdwow::Bots::IsBot(o))
                        people.push_back(o->GetPosition());
                    if (o->IsAlive() && !o->IsGameMaster() && o->GetTeamId() != bot->GetTeamId())
                        foes.push_back(o->GetPosition());
                }
        }
        GraveyardStruct const* grave = sGraveyard->GetClosestGraveyard(s.map, s.x, s.y, s.z, bot->GetTeamId(), m->GetAreaId(PHASEMASK_NORMAL, s.x, s.y, s.z),
            m->GetZoneId(PHASEMASK_NORMAL, s.x, s.y, s.z), false);
        float best = 0.f;
        for (uint8 i = 0; i < 24; ++i)
        {
            float x, y, z;
            if (!WidePoint(s, parts, m, x, y, z) || (grave && grave->Map == s.map && std::hypot(x - grave->x, y - grave->y) < ARRIVE_GRAVE_YD)
                || std::ranges::any_of(people, [&](Position const& p) { return p.GetExactDist2d(x, y) < Amdwow::Bots::APPEAR_YD; }))
                continue;
            float clear = ARRIVE_CLEAR_MAX_YD;
            for (Position const& f : foes)
                clear = std::min(clear, f.GetExactDist2d(x, y));
            if (clear + frand(0.f, 1.f) <= best)
                continue;
            best = clear;
            ox = x; oy = y; oz = z + 0.5f;
        }
        return best > 0.f;
    }

    // Where the Lich King puts players down: bots may land there before a real player's eyes, one at a time (SendTo), so that no
    // place runs empty while somebody looks on. GM Island: its graveyard. City Battle zone: beside the flag, each side its own. Gurubashi: the platform
    // over the ring; sent to the graveyard instead, both sides would meet there and the fight would go with them.
    // Not faster than one every LANDING_GAP_MS for each side of a place. World thread only.
    constexpr uint32 LANDING_GAP_MS = 10 * IN_MILLISECONDS;   // our choice
    std::map<std::pair<std::string, TeamId>, uint32> lastLanding;
    // Nor among enemies: both sides land on the same platform, so the arrivals would fight each other there.
    // Who holds it walks on into the ring (StrayPass), then the next can come.
    // In the arena everybody is everybody's enemy (free for all), the own side too.
    constexpr float LANDING_CLEAR_YD = 25.f;   // our choice
    constexpr uint32 LANDING_FOES = 2;         // our choice: so many living enemies there are too many
    bool LandingHeld(TeamId team, uint32 mapId, float x, float y)
    {
        std::shared_lock lock(*HashMapHolder<Player>::GetLock());
        return std::ranges::count_if(ObjectAccessor::GetPlayers(), [&](auto const& e)
        {
            Player* o = e.second;
            return o && o->IsInWorld() && o->IsAlive() && !o->IsGameMaster() && (o->GetTeamId() != team || o->IsFFAPvP()) && o->GetMapId() == mapId && o->GetExactDist2d(x, y) < LANDING_CLEAR_YD;
        }) >= LANDING_FOES;
    }

    bool PlayersLanding(Player* bot, Spot const& s, Map* m, float& x, float& y, float& z)
    {
        float fx, fy, fz;
        bool const battle = s.name == "wpvp_city_battle" && Amdwow::CityBattle::Flag(fx, fy, fz);   // BotArrivals has a pace of its own
        auto const last = lastLanding.find({ s.name, bot->GetTeamId() });
        if (!battle && last != lastLanding.end() && getMSTimeDiff(last->second, getMSTime()) < LANDING_GAP_MS)
            return false;
        if (s.name == "wpvp_city_battle")
            Amdwow::CityBattle::Landing(bot->GetTeamId(), x, y, &z);
        else if (s.name == "wpvp_gurubashi")
            x = -13224.779f, y = 229.42162f, z = 33.22934f;
        else
        {
            GraveyardStruct const* grave = sGraveyard->GetClosestGraveyard(s.map, s.x, s.y, s.z, bot->GetTeamId(), m->GetAreaId(PHASEMASK_NORMAL, s.x, s.y, s.z),
                m->GetZoneId(PHASEMASK_NORMAL, s.x, s.y, s.z), false);
            if (!grave || grave->Map != s.map || std::hypot(grave->x - s.x, grave->y - s.y) > STRAY_YD)
                return false;
            x = grave->x, y = grave->y, z = grave->z;
        }
        if (!battle && LandingHeld(bot->GetTeamId(), s.map, x, y))
            return false;
        x += frand(-1.5f, 1.5f);
        y += frand(-1.5f, 1.5f);
        float const ground = m->GetHeight(PHASEMASK_NORMAL, x, y, z + 3.f, true, 6.f);   // the platform isn't level
        z = (ground > INVALID_HEIGHT ? ground : z) + 0.5f;
        lastLanding[{ s.name, bot->GetTeamId() }] = getMSTime();
        return true;
    }

    // force: also when a real player can see it go (battle end, like a battleground port-out). Where it lands: at a hub, the mall, a City Battle landing
    // or in Arathi Basin like a player from the teleporter; at a world-PvP spot out of every real player's sight, else at the landing of the players (false: try again later).
    bool Teleport(Player* p, uint32 mapId, float x, float y, float z, float radius, bool pvp, bool force = false)
    {
        PlayerbotAI* ai = GET_PLAYERBOT_AI(p);
        if (!ai || (!force && ai->HasPlayerNearby(150.0f)))   // never let a real player see a bot blink away (same rule as RandomPlayerbotMgr)
            return false;
        MapEntry const* entry = sMapStore.LookupEntry(mapId);
        bool instanced = entry && entry->Instanceable();
        float a = frand(0.f, 2 * float(M_PI)), d = frand(0.f, instanced ? std::min(radius, 2.f) : radius);
        float tx = x + d * std::cos(a), ty = y + d * std::sin(a), tz = z;
        // hub spread: a hub landing is a standing point (60 % in the open), not anywhere within 18 yd of the lane centre
        HubGrid* hg = instanced ? nullptr : GridFor(mapId, x, y, sMapMgr->CreateBaseMap(mapId));
        HubPoint const* hp = nullptr;
        if (hg)
        {
            std::vector<std::pair<float, float>> taken;
            {
                std::shared_lock lock(*HashMapHolder<Player>::GetLock());
                for (auto const& [guid, o] : ObjectAccessor::GetPlayers())
                    if (o && o != p && o->IsInWorld() && o->GetMapId() == mapId && o->GetExactDist2d(x, y) <= hg->reach + 5.f)
                        taken.emplace_back(o->GetPositionX(), o->GetPositionY());
            }
            hp = PickHubPoint(*hg, RandomZone(*hg), taken);
        }
        if (hp)
        {
            // before a real player's eyes where players land too, and HubSpreadPass has it walk on; else on a point of its own
            if (Amdwow::Bots::RealPlayerNear(mapId, hp->x, hp->y))
                tx = x + frand(-2.f, 2.f), ty = y + frand(-2.f, 2.f), tz = z + 0.5f;
            else
                tx = hp->x, ty = hp->y, tz = hp->z + 0.4f;
            ++hg->landings;
        }
        else if (instanced)
            tz = z + 0.5f;
        else if (Map* m = sMapMgr->CreateBaseMap(mapId))
        {
            // also a spot that is off: a bot on its way back to the City Battle zone when a battle starts must not land at the flag
            auto const spot = std::ranges::find_if(spots, [&](Spot const& s) { return s.name.starts_with("wpvp_") && Near2d(s, mapId, x, y); });
            std::vector<HubZone> const* parts = spot != spots.end() ? WideSpot(*spot) : nullptr;
            if (parts && !QuietArrival(p, *spot, *parts, m, tx, ty, tz) && !PlayersLanding(p, *spot, m, tx, ty, tz))
                return false;
            if (!parts)
            {
                float g = m->GetHeight(PHASEMASK_NORMAL, tx, ty, z + 3.f, true, 20.f);
                if (g > INVALID_HEIGHT && std::fabs(g - z) < 10.f)
                    tz = g + 0.5f;
                else
                    tx = x, ty = y;   // no ground near the spot height there: land on the spot itself
                if (spot != spots.end() && Amdwow::Bots::RealPlayerNear(mapId, tx, ty) && !PlayersLanding(p, *spot, m, tx, ty, tz))
                    return false;
            }
        }
        if (p->IsMounted())
            p->Dismount();
        p->GetMotionMaster()->Clear();
        ai->Reset(true);
        p->RemoveAurasWithInterruptFlags(AURA_INTERRUPT_FLAG_TELEPORTED | AURA_INTERRUPT_FLAG_CHANGE_MAP);
        if (!p->TeleportTo(mapId, tx, ty, tz, frand(0.f, 2 * float(M_PI))))
            return false;
        if (pvp)
            p->UpdatePvP(true, true);
        return true;
    }

    // An open place that keeps bots of its own; ab_*, inside an instance, is filled and emptied by itself.
    bool OpenPlace(Spot const& s)
    {
        MapEntry const* map = sMapStore.LookupEntry(s.map);
        return s.enabled && s.target && map && !map->Instanceable() && !s.name.starts_with("ab_");
    }

    // Idle bots that stand at no spot come first. When they aren't enough, the places with more bots than they should have give theirs: battles, boss
    // groups and revives bring bots to the hubs that nobody else takes away again.
    // borrow: the faction's hub gives even more, down to HUB_KEEPS of its target; that is where the players of a battle or a raid come from.
    constexpr float HUB_KEEPS = 0.6f;   // our choice
    uint32 SendTo(uint32 mapId, float x, float y, float z, float radius, TeamId team, uint32 count, uint8 minLevel, bool pvp, bool borrow = false)
    {
        if (!count)
            return 0;
        std::vector<Player*> pool;
        std::vector<std::pair<uint32, std::vector<Player*>>> places(spots.size());   // bots there now, and those that could go
        std::string const hub = team == TEAM_HORDE ? "horde_hub" : "alliance_hub";
        float fx, fy, fz;
        bool const battle = Amdwow::CityBattle::Flag(fx, fy, fz) && mapId == 1 && std::hypot(x - fx, y - fy) < 150.f;   // the City Battle's landings
        {
            std::shared_lock lock(*HashMapHolder<Player>::GetLock());
            for (auto const& [guid, p] : ObjectAccessor::GetPlayers())
            {
                if (!p || p->GetTeamId() != team || !p->IsInWorld() || p->IsBeingTeleported() || !IsRandomBot(p) || AmdwowInCityBattle(p))
                    continue;
                bool const free = p->GetLevel() >= minLevel && Idle(p) && !((battle || pvp) && Amdwow::WorldFight::LandingKilled(p));
                bool placed = false;
                for (size_t i = 0; i < spots.size(); ++i)
                    if (spots[i].enabled && Near(p, spots[i], SpotRange(spots[i])))
                    {
                        placed = true;
                        if (!OpenPlace(spots[i]))
                            continue;
                        ++places[i].first;
                        if (free)
                            places[i].second.push_back(p);
                        break;
                    }
                if (free && !placed)
                    pool.push_back(p);
            }
        }
        Acore::Containers::RandomShuffle(pool);
        for (size_t i = 0; i < spots.size(); ++i)
        {
            auto& [there, idle] = places[i];
            uint32 const keeps = borrow && spots[i].name == hub ? uint32(spots[i].target * HUB_KEEPS) : spots[i].target;
            if (there <= keeps || Near2d(spots[i], mapId, x, y))
                continue;
            Acore::Containers::RandomShuffle(idle);
            idle.resize(std::min<size_t>(idle.size(), there - keeps));
            pool.insert(pool.end(), idle.begin(), idle.end());
        }
        uint32 sent = 0;
        uint8 refused = 0;
        for (Player* p : pool)
        {
            if (sent >= count || refused >= 3)   // refused there: a real player looks on, and the next bot would find the same
                break;
            if (PlayerbotAI* ai = GET_PLAYERBOT_AI(p); !ai || ai->HasPlayerNearby(150.0f))   // the same question as in Teleport, about the old place
                continue;
            if (Teleport(p, mapId, x, y, z, radius, pvp, true))
                ++sent;
            else
                ++refused;
        }
        return sent;
    }


    // A bot that came back beside a world-PvP spot (amdwow_botrelease.cpp) or chased somebody away from it walks back into the fight.
    constexpr int32 WIDE_WALK_PCT = 35;   // our choice: every 10 s, so an idle bot moves on after about half a minute
    // Outside every part a bot walks at once: the landing and the graveyard aren't places to stand.
    bool WalksOn(Player* p, Spot const& s)
    {
        std::vector<HubZone> const* parts = WideSpot(s);
        if (!parts)
            return !Near(p, s, std::max(20.f, s.radius));
        return std::ranges::none_of(*parts, [&](HubZone const& part) { return p->GetExactDist2d(part.x, part.y) <= part.r; }) || roll_chance_i(WIDE_WALK_PCT);
    }

    void StrayPass()
    {
        std::vector<std::pair<Player*, Spot const*>> strays;
        {
            std::shared_lock lock(*HashMapHolder<Player>::GetLock());
            for (auto const& [guid, p] : ObjectAccessor::GetPlayers())
                if (p && IsRandomBot(p) && Idle(p) && !p->isMoving() && !p->IsNonMeleeSpellCast(false) && !p->HasAuraType(SPELL_AURA_MOD_REGEN) && !p->HasAuraType(SPELL_AURA_MOD_POWER_REGEN))
                    for (Spot const& s : spots)
                        if (s.enabled && s.name.starts_with("wpvp_") && Near(p, s, STRAY_YD) && WalksOn(p, s))
                            strays.push_back({ p, &s });
        }
        for (auto const& [p, s] : strays)
        {
            if (std::vector<HubZone> const* parts = WideSpot(*s))
            {
                if (float x, y, z; WidePoint(*s, *parts, p->GetMap(), x, y, z))
                    p->GetMotionMaster()->MovePoint(0, x, y, z);   // with a path
                continue;
            }
            float const a = frand(0.f, 2 * float(M_PI)), d = frand(0.f, s->radius);
            p->GetMotionMaster()->MovePoint(0, s->x + d * std::cos(a), s->y + d * std::sin(a), s->z);   // with a path
        }
    }

    // Two bots that can't kill each other: two healers can fight for an hour, neither below half its health for long. After
    // ENDLESS_S a player gives up, so the one who isn't at home takes the teleporter to its hub. Not while a real player is near (see Teleport).
    constexpr uint32 ENDLESS_S = 5 * MINUTE;
    constexpr uint32 ENDLESS_GAP_S = 30;       // our choice: out of sight or a control for this long is still the same fight
    struct LongFight { uint32 since = 0, seen = 0; };
    std::map<std::pair<ObjectGuid, ObjectGuid>, LongFight> longFights;   // world thread only
    void EndlessPass()
    {
        uint32 const now = GameTime::GetUptime().count();
        std::vector<Player*> tired;
        {
            std::shared_lock lock(*HashMapHolder<Player>::GetLock());
            auto const foe = [](Player* p) -> Player*
            {
                if (!p || !IsRandomBot(p) || !p->IsInWorld() || !p->IsAlive() || !p->IsInCombat() || p->IsBeingTeleported() || p->GetGroup() || p->duel
                    || p->GetMap()->Instanceable() || AmdwowDuelLabBusy(p) || AmdwowInCityBattle(p))
                    return nullptr;
                Unit* t = p->GetVictim() ? p->GetVictim() : ObjectAccessor::GetUnit(*p, p->GetTarget());
                return t && t->IsHostileTo(p) ? t->ToPlayer() : nullptr;
            };
            for (auto const& [guid, p] : ObjectAccessor::GetPlayers())
            {
                Player* e = foe(p);
                if (!e || e->GetGUID() < p->GetGUID() || foe(e) != p)
                    continue;
                LongFight& f = longFights[{ p->GetGUID(), e->GetGUID() }];
                if (!f.since)
                    f.since = now;
                f.seen = now;
                if (now - f.since >= ENDLESS_S)
                    tired.push_back(std::ranges::any_of(spots, [&](Spot const& s) { return IsHubSpot(s) && s.team == p->GetTeamId() && Near(p, s, SpotRange(s)); }) ? e : p);
            }
        }
        std::erase_if(longFights, [&](auto const& f) { return now - f.second.seen > ENDLESS_GAP_S; });
        for (Player* p : tired)
        {
            auto const home = std::ranges::find_if(spots, [&](Spot const& s) { return IsHubSpot(s) && s.team == p->GetTeamId(); });
            if (home != spots.end() && Teleport(p, home->map, home->x, home->y, home->z, home->radius, home->pvp))
                LOG_INFO("module", "AMDWoW bots: {} gave up a fight without an end and went home", p->GetName());
        }
    }

    void PatrolPass()
    {
        std::vector<std::pair<Player*, Spot const*>> walkers;
        {
            std::shared_lock lock(*HashMapHolder<Player>::GetLock());
            for (auto const& [guid, p] : ObjectAccessor::GetPlayers())
            {
                if (!p || !p->IsInWorld() || !p->IsAlive() || p->IsInCombat() || p->GetGroup() || p->isMoving() || !IsRandomBot(p))
                    continue;
                for (Spot const& s : spots)
                    if (s.enabled && s.patrol > 0 && Near(p, s, s.radius * 3))
                    {
                        walkers.push_back({ p, &s });
                        break;
                    }
            }
        }
        StrayPass();
        for (auto const& [p, s] : walkers)
        {
            // stuck under a floor (on the ground beneath the Defiler's Den / Trollbane Hall floors, 2-3 yd down):
            // the live map knows a floor above the bot near the spot's height -> put it back on the spot
            float floorZ = p->GetMap()->GetHeight(p->GetPhaseMask(), p->GetPositionX(), p->GetPositionY(), s->z + 3.f, true, 10.f);
            bool sunk = false;
            if (p->GetExactDist2d(s->x, s->y) <= s->radius * 2 && p->GetPositionZ() < s->z - 1.5f)
            {
                uint32 sides = 0;
                float const px = p->GetPositionX(), py = p->GetPositionY();
                for (auto [dx, dy] : { std::pair{ 2.f, 0.f }, { -2.f, 0.f }, { 0.f, 2.f }, { 0.f, -2.f } })
                {
                    float h = p->GetMap()->GetHeight(p->GetPhaseMask(), px + dx, py + dy, s->z + 2.5f, true, 3.1f);
                    if (h > INVALID_HEIGHT && h >= s->z - 0.6f)
                        ++sides;
                }
                sunk = sides >= 3;
            }
            bool walled = !sunk && p->GetExactDist2d(s->x, s->y) <= s->radius * 2
                && !p->GetMap()->isInLineOfSight(p->GetPositionX(), p->GetPositionY(), p->GetPositionZ() + 1.5f, s->x, s->y, s->z + 1.5f,
                                                 p->GetPhaseMask(), LINEOFSIGHT_ALL_CHECKS, VMAP::ModelIgnoreFlags::Nothing);
            if (sunk || walled || (floorZ > INVALID_HEIGHT && floorZ > p->GetPositionZ() + 1.5f))
            {
                LOG_INFO("module", "AMDWoW bots: {} was {} the {} floor at ({:.1f}, {:.1f}, {:.1f}), put back on the spot", p->GetName(), walled ? "behind a wall of" : "under", s->name,
                         p->GetPositionX(), p->GetPositionY(), p->GetPositionZ());
                p->GetMotionMaster()->Clear();
                p->NearTeleportTo(s->x + frand(-1.5f, 1.5f), s->y + frand(-1.5f, 1.5f), s->z + 0.5f, p->GetOrientation());
                continue;
            }
            if (urand(0, 1))   // not all at once: about every 20 s per bot
                continue;
            Map* m = p->GetMap();
            float a = frand(0.f, 2 * float(M_PI)), d = frand(3.f, s->patrol);
            float tx = s->x + d * std::cos(a), ty = s->y + d * std::sin(a);
            // Walk only on the landing's own floor level, in a straight line: the floors sit 3-5 yd above the ground under them,
            // and a path over the ground (or a point there) puts the bot beneath the floor as seen in the client.
            float g = m->GetHeight(p->GetPhaseMask(), tx, ty, s->z + 2.f, true, 4.f);
            if (g <= INVALID_HEIGHT || std::fabs(g - s->z) > 1.5f || std::fabs(p->GetPositionZ() - s->z) > 1.5f)
                continue;
            auto seen = [&](float x, float y)
            {
                return m->isInLineOfSight(x, y, g + 1.5f, s->x, s->y, s->z + 1.5f, p->GetPhaseMask(), LINEOFSIGHT_ALL_CHECKS,
                                          VMAP::ModelIgnoreFlags::Nothing);
            };
            if (!seen(tx, ty) || !seen(tx + 1.f, ty) || !seen(tx - 1.f, ty) || !seen(tx, ty + 1.f) || !seen(tx, ty - 1.f))
                continue;
            p->GetMotionMaster()->MovePoint(0, tx, ty, g, FORCED_MOVEMENT_NONE, 0.f, 0.f, false);
        }
    }

    void FollowPass()
    {
        std::vector<std::pair<Player*, Player*>> movers;   // bot, master
        {
            std::shared_lock lock(*HashMapHolder<Player>::GetLock());
            for (auto const& [guid, p] : ObjectAccessor::GetPlayers())
            {
                if (!p || !p->IsInWorld() || p->IsBeingTeleported() || !p->GetGroup() || !Amdwow::Bots::IsBot(p))
                    continue;
                PlayerbotAI* ai = GET_PLAYERBOT_AI(p);
                if (!ai)
                    continue;
                Player* master = ai->GetMaster();
                if (!master || master == p || Amdwow::Bots::IsBot(master) || !master->IsInWorld() || master->IsBeingTeleported()
                    || !master->IsAlive() || master->InBattleground() || master->InArena() || master->IsInFlight()
                    || p->InBattleground() || p->InArena() || p->GetGroup() != master->GetGroup())
                    continue;
                if (p->GetMapId() == master->GetMapId() && p->GetExactDist2d(master) < 250.f)
                    continue;
                if (ai->HasStrategy("stay", BOT_STATE_NON_COMBAT))
                    continue;
                movers.push_back({ p, master });
            }
        }
        for (auto const& [p, master] : movers)
        {
            if (p->isDead())
                p->ResurrectPlayer(1.0f);
            p->CombatStop(true);
            if (p->IsMounted())
                p->Dismount();
            p->GetMotionMaster()->Clear();
            p->RemoveAurasWithInterruptFlags(AURA_INTERRUPT_FLAG_TELEPORTED | AURA_INTERRUPT_FLAG_CHANGE_MAP);
            // Instances (dungeons, raids, Arathi Basin, custom instances): land in the master's own copy. Same difficulty as the master,
            // and drop a bot's save to another copy of that map (it would refuse or open a different instance).
            p->SetDungeonDifficulty(master->GetDungeonDifficulty());
            p->SetRaidDifficulty(master->GetRaidDifficulty());
            Map* mm = master->GetMap();
            if (mm && mm->Instanceable())
                if (InstancePlayerBind* b = sInstanceSaveMgr->PlayerGetBoundInstance(p->GetGUID(), mm->GetId(), mm->GetDifficulty()))
                    if (b->save && b->save->GetInstanceId() != mm->GetInstanceId())
                        sInstanceSaveMgr->PlayerUnbindInstance(p->GetGUID(), mm->GetId(), mm->GetDifficulty(), true, p);
            float a = frand(0.f, 2 * float(M_PI));
            p->TeleportTo(master->GetMapId(), master->GetPositionX() + 2.f * std::cos(a), master->GetPositionY() + 2.f * std::sin(a),
                          master->GetPositionZ() + 0.5f, master->GetOrientation());
        }
    }

    void ServicePass()
    {
        uint32 now = GameTime::GetGameTime().count();
        if (morphDisplays.empty())
            if (QueryResult r = WorldDatabase.Query("SELECT DISTINCT m.CreatureDisplayID FROM creature_template_model m JOIN creature_template t ON t.entry = m.CreatureID "
                                                    "WHERE t.type IN (6,7) AND t.`rank` = 0 AND m.Idx = 0 AND m.CreatureDisplayID NOT IN (15331, 15332, 15444, 17116)"))
                do   // crash displays (empty BakeName, amdwow_displayguard.h) and displays missing from the client DBC are skipped
                {
                    uint32 d = r->Fetch()[0].Get<uint32>();
                    if (sCreatureDisplayInfoStore.LookupEntry(d) && Amdwow::IsSafeCreatureDisplay(d))
                        morphDisplays.push_back(d);
                } while (r->NextRow());
        std::vector<Player*> vipBots;
        {
            std::shared_lock lock(*HashMapHolder<Player>::GetLock());
            for (auto const& [guid, p] : ObjectAccessor::GetPlayers())
                if (p && p->IsInWorld() && !p->IsBeingTeleported() && IsRandomBot(p) && Amdwow::Bots::ChatVipLevel(p) >= 1)
                    vipBots.push_back(p);
        }
        for (Player* p : vipBots)
        {
            uint32 g = p->GetGUID().GetCounter();
            bool pvpInstance = p->InBattleground() || p->InArena();
            if (!p->IsAlive())
                continue;
            auto m = morphUntil.find(g);
            if (m != morphUntil.end())
            {
                if (now >= m->second)
                {
                    p->DeMorph();
                    p->SetObjectScale(1.0f);
                    morphUntil.erase(m);
                }
                continue;
            }
            // about once per bot every ~3 hours of idle play: with ~200 VIP bots, one new morph every minute or so
            if (AmdwowDuelLabBusy(p) || p->IsInCombat() || pvpInstance || urand(0, 1999) || !p->HasEnoughMoney(10 * GOLD))
                continue;
            p->ModifyMoney(-int32(10 * GOLD));
            if (urand(0, 1) || morphDisplays.empty())
                p->SetObjectScale(frand(0.3f, 2.5f));
            else
                p->SetDisplayId(Acore::Containers::SelectRandomContainerElement(morphDisplays));
            morphUntil[g] = now + urand(5 * MINUTE, 15 * MINUTE);
        }
    }

    enum BuffRole : uint8 { ROLE_MELEE = 1, ROLE_CASTER = 2, ROLE_TANK = 4 };   // healers use the caster pool (spell power, int, spirit, mp5)

    // Which roles a shop elixir/flask helps, read from its spell's auras.
    uint8 BuffRoles(uint32 spellId)
    {
        SpellInfo const* si = sSpellMgr->GetSpellInfo(spellId);
        if (!si)
            return 0;
        uint8 roles = 0;
        uint32 const tankRatings = (1 << CR_DEFENSE_SKILL) | (1 << CR_DODGE) | (1 << CR_PARRY) | (1 << CR_BLOCK);
        uint32 const meleeRatings = (1 << CR_HIT_MELEE) | (1 << CR_HIT_RANGED) | (1 << CR_CRIT_MELEE) | (1 << CR_CRIT_RANGED)
            | (1 << CR_HASTE_MELEE) | (1 << CR_HASTE_RANGED) | (1 << CR_EXPERTISE) | (1 << CR_ARMOR_PENETRATION);
        uint32 const spellRatings = (1 << CR_HIT_SPELL) | (1 << CR_CRIT_SPELL) | (1 << CR_HASTE_SPELL);
        for (SpellEffectInfo const& e : si->Effects)
        {
            switch (e.ApplyAuraName)
            {
                case SPELL_AURA_MOD_STAT:
                    if (e.MiscValue == STAT_STRENGTH || e.MiscValue == STAT_AGILITY) roles |= ROLE_MELEE;
                    else if (e.MiscValue == STAT_STAMINA) roles |= ROLE_TANK;
                    else if (e.MiscValue == STAT_INTELLECT || e.MiscValue == STAT_SPIRIT) roles |= ROLE_CASTER;
                    else if (e.MiscValue < 0) roles |= ROLE_MELEE | ROLE_CASTER | ROLE_TANK;
                    break;
                case SPELL_AURA_MOD_ATTACK_POWER: case SPELL_AURA_MOD_RANGED_ATTACK_POWER:
                    roles |= ROLE_MELEE; break;
                case SPELL_AURA_MOD_DAMAGE_DONE: case SPELL_AURA_MOD_HEALING_DONE: case SPELL_AURA_MOD_POWER_REGEN:
                    roles |= ROLE_CASTER; break;
                case SPELL_AURA_MOD_RESISTANCE: case SPELL_AURA_MOD_INCREASE_HEALTH: case SPELL_AURA_MOD_BASE_RESISTANCE:
                    roles |= ROLE_TANK; break;
                case SPELL_AURA_MOD_RATING:
                    if (e.MiscValue & tankRatings) roles |= ROLE_TANK;
                    if (e.MiscValue & meleeRatings) roles |= ROLE_MELEE;
                    if (e.MiscValue & spellRatings) roles |= ROLE_CASTER;
                    break;
                default: break;
            }
        }
        return roles;
    }

    // The bot's role from class and talent spec (most points).
    uint8 BotRole(Player* p)
    {
        uint8 spec = p->GetMostPointsTalentTree();
        switch (p->getClass())
        {
            case CLASS_WARRIOR:      return spec == 2 ? ROLE_TANK : ROLE_MELEE;
            case CLASS_PALADIN:      return spec == 0 ? ROLE_CASTER : spec == 1 ? ROLE_TANK : ROLE_MELEE;
            case CLASS_DEATH_KNIGHT: return spec == 0 ? ROLE_TANK : ROLE_MELEE;
            case CLASS_SHAMAN:       return spec == 1 ? ROLE_MELEE : ROLE_CASTER;
            case CLASS_DRUID:        return spec == 1 ? ROLE_MELEE | ROLE_TANK : ROLE_CASTER;
            case CLASS_ROGUE: case CLASS_HUNTER: return ROLE_MELEE;
            default:                 return ROLE_CASTER;   // priest, mage, warlock
        }
    }

    void BuffPass()
    {
        if (!shopBuffsLoaded)
        {
            shopBuffsLoaded = true;
            if (QueryResult r = WorldDatabase.Query(
                    "SELECT DISTINCT it.spellid_1, it.BuyPrice FROM npc_vendor v JOIN item_template it ON it.entry = v.item "
                    "WHERE it.class = 0 AND it.subclass IN (2, 3) AND it.spellid_1 > 0 AND it.RequiredLevel >= 50 AND it.entry < 900000 "
                    "AND it.name NOT LIKE '%Water%' AND it.name NOT LIKE '%Detect%' AND it.name NOT LIKE '%Searching%' AND it.name NOT LIKE '%Camouflage%'"))
                do
                {
                    uint32 spell = r->Fetch()[0].Get<uint32>();
                    if (uint8 roles = BuffRoles(spell))
                        shopBuffs.push_back({ spell, r->Fetch()[1].Get<uint32>(), roles });
                } while (r->NextRow());
            LOG_INFO("module", "AMDWoW bots: {} shop elixirs/flasks for bot buffs", shopBuffs.size());
        }
        std::vector<Player*> bots;
        {
            std::shared_lock lock(*HashMapHolder<Player>::GetLock());
            for (auto const& [guid, p] : ObjectAccessor::GetPlayers())
                if (p && p->IsInWorld() && !p->IsBeingTeleported() && p->IsAlive() && p->GetLevel() >= 70 && IsRandomBot(p))
                    bots.push_back(p);
        }
        for (Player* p : bots)
        {
            if (AmdwowDuelLabBusy(p))
                continue;
            {
                uint32 g = p->GetGUID().GetCounter();
                bool hideHelm = (g * 2654435761u >> 7) % 100 < hideHelmPct;
                bool hideCloak = ((g ^ 0x5bd1e995u) * 2246822519u >> 9) % 100 < hideCloakPct;
                if (hideHelm != p->HasPlayerFlag(PLAYER_FLAGS_HIDE_HELM))
                    hideHelm ? p->SetPlayerFlag(PLAYER_FLAGS_HIDE_HELM) : p->RemovePlayerFlag(PLAYER_FLAGS_HIDE_HELM);
                if (hideCloak != p->HasPlayerFlag(PLAYER_FLAGS_HIDE_CLOAK))
                    hideCloak ? p->SetPlayerFlag(PLAYER_FLAGS_HIDE_CLOAK) : p->RemovePlayerFlag(PLAYER_FLAGS_HIDE_CLOAK);
            }
            for (auto [item, spell] : { std::pair{ 900003u, 23737u }, std::pair{ 900004u, 23768u }, std::pair{ 900005u, 23767u } })
            {
                if (p->HasAura(spell) || p->IsInCombat() || p->IsNonMeleeSpellCast(false))
                    continue;
                Item* it = p->GetItemByEntry(item);
                if (!it && p->AddItem(item, 1))
                    it = p->GetItemByEntry(item);
                if (!it)
                    continue;
                SpellCastTargets targets;
                targets.SetUnitTarget(p);
                p->CastItemUseSpell(it, targets, 1, 0);
            }
            if (shopBuffs.empty() || p->IsInCombat() || urand(0, 5))   // about one purchase per bot every few minutes while unbuffed
                continue;
            bool buffed = false;
            for (ShopBuff const& b : shopBuffs)
                if (p->HasAura(b.spell)) { buffed = true; break; }
            if (buffed)
                continue;
            uint8 role = BotRole(p);
            std::vector<ShopBuff const*> fitting;
            for (ShopBuff const& b : shopBuffs)
                if (b.roles & role)
                    fitting.push_back(&b);
            if (fitting.empty())
                continue;
            ShopBuff const* b = Acore::Containers::SelectRandomContainerElement(fitting);
            if (!p->HasEnoughMoney(b->price))
                continue;
            p->ModifyMoney(-int32(b->price));
            p->CastSpell(p, b->spell, true);
        }
    }

    bool MisGeared(Player* p);   // below

    uint32 EmptyGearSlots(Player* p, bool armorOnly = false)
    {
        static uint8 const slots[] = { EQUIPMENT_SLOT_HEAD, EQUIPMENT_SLOT_NECK, EQUIPMENT_SLOT_SHOULDERS, EQUIPMENT_SLOT_CHEST,
            EQUIPMENT_SLOT_WAIST, EQUIPMENT_SLOT_LEGS, EQUIPMENT_SLOT_FEET, EQUIPMENT_SLOT_WRISTS, EQUIPMENT_SLOT_HANDS,
            EQUIPMENT_SLOT_BACK, EQUIPMENT_SLOT_FINGER1, EQUIPMENT_SLOT_FINGER2, EQUIPMENT_SLOT_TRINKET1, EQUIPMENT_SLOT_TRINKET2 };
        uint32 n = 0;
        for (size_t i = 0; i < (armorOnly ? 10 : std::size(slots)); ++i)
        {
            uint8 s = slots[i];
            if (!p->GetItemByPos(INVENTORY_SLOT_BAG_0, s))
                ++n;
        }
        return n;
    }

    // No main hand, or a one-hander with nothing beside it. Not for hunters: their kits leave the off hand empty, and a stock two-hander
    // can outscore a cheap Gold % Sword in playerbots' eyes, so filling the hand could start over every 10 minutes.
    bool EmptyHand(Player* p)
    {
        Item* main = p->GetItemByPos(INVENTORY_SLOT_BAG_0, EQUIPMENT_SLOT_MAINHAND);
        return !main || (p->getClass() != CLASS_HUNTER && main->GetTemplate()->InventoryType != INVTYPE_2HWEAPON
            && !p->GetItemByPos(INVENTORY_SLOT_BAG_0, EQUIPMENT_SLOT_OFFHAND));
    }

    uint32 EmptySockets(Player* p)
    {
        uint32 n = 0;
        for (uint8 slot = EQUIPMENT_SLOT_START; slot < EQUIPMENT_SLOT_END; ++slot)
        {
            Item* it = p->GetItemByPos(INVENTORY_SLOT_BAG_0, slot);
            if (!it)
                continue;
            ItemTemplate const* t = it->GetTemplate();
            for (uint8 i = 0; i < MAX_ITEM_PROTO_SOCKETS; ++i)
                if (t->Socket[i].Color && !it->GetEnchantmentId(EnchantmentSlot(SOCK_ENCHANTMENT_SLOT + i)))
                    ++n;
        }
        return n;
    }

    uint32 gemBots = 0, gemSockets = 0;
    std::unordered_map<uint32, uint32> unfilled;   // guid (below 80) -> sockets nothing fits in; searched again only when their number changes
    void FixGems(Player* p)
    {
        if (p->GetLevel() < 80)   // playerbots' own gems, but it never switches a socket bonus on
        {
            for (uint8 slot = EQUIPMENT_SLOT_START; slot < EQUIPMENT_SLOT_END; ++slot)
                if (Item* it = p->GetItemByPos(INVENTORY_SLOT_BAG_0, slot))
                    Amdwow::Bots::SetSocketBonus(p, it);
            return;
        }
        uint32 const n = Amdwow::BotSetup::Finish(p);
        if (!n)
            return;
        ++gemBots;
        gemSockets += n;
        LOG_INFO("module", "AMDWoW bots: gems and enchants for {} ({} changed; {} times, {} this run)", p->GetName(), n, gemBots, gemSockets);
    }

    void Gem(Player* p)
    {
        if (p->GetLevel() < 80)
        {
            PlayerbotFactory factory(p, p->GetLevel());
            factory.ApplyEnchantAndGemsNew();
        }
        FixGems(p);
        p->UpdateAllStats();
    }

    // AMDWoW talent spell repair. playerbots.conf has EquipAndSpecPersistence = 1, so a full randomize
    // keeps the talents (no resetTalents) but still runs ClearSpells(): the core keeps a talent spell's character_spell
    // row with specMask 0, and LearnTalent() returns early because the talent rank is already known. The bot then has
    // the talent but HasSpell() is false (e.g. a druid without Moonkin Form/Starfall/Insect Swarm).
    // For each active-spec talent that puts an active spell in the spell book: learn it again if missing, then its higher
    // (trainer) ranks up to the bot's level. Returns the number of spells learned.
    uint32 RepairTalentSpells(Player* p)
    {
        uint32 fixed = 0;
        uint8 spec = p->GetActiveSpec();
        std::vector<uint32> active;
        for (auto const& [spellId, t] : p->GetTalentMap())
        {
            if (!t || t->State == PLAYERSPELL_REMOVED || !t->IsInSpec(spec))
                continue;
            TalentEntry const* te = sTalentStore.LookupEntry(t->talentID);
            SpellInfo const* si = sSpellMgr->GetSpellInfo(spellId);
            if (!te || !si || !te->addToSpellBook || si->HasAttribute(SPELL_ATTR0_PASSIVE) || si->HasEffect(SPELL_EFFECT_LEARN_SPELL))
                continue;
            active.push_back(spellId);
        }
        for (uint32 spellId : active)   // learnSpell changes m_spells only, but copy first anyway
        {
            if (!p->HasSpell(spellId))
            {
                p->learnSpell(spellId, false);
                ++fixed;
            }
            for (uint32 next = sSpellMgr->GetNextSpellInChain(spellId); next; next = sSpellMgr->GetNextSpellInChain(next))
            {
                SpellInfo const* ni = sSpellMgr->GetSpellInfo(next);
                if (!ni || GetTalentSpellPos(next) || ni->SpellLevel > p->GetLevel())
                    break;
                if (!p->HasSpell(next))
                {
                    p->learnSpell(next, false);
                    ++fixed;
                }
            }
        }
        return fixed;
    }

    // Each random bot is checked once per login and again every 10 min (that catches a randomize), 25 bots per pass: talent spells
    // and gems. Filling empty sockets runs playerbots' whole gem and enchant search, so only two bots per pass do that.
    void TalentPass()
    {
        uint32 now = GameTime::GetGameTime().count();
        {
            std::lock_guard<std::mutex> l(finishLock);
            for (uint32 g : toFinish)
                talentChecked.erase(g);
            toFinish.clear();
        }
        std::vector<Player*> todo;
        {
            std::shared_lock lock(*HashMapHolder<Player>::GetLock());
            for (auto const& [guid, p] : ObjectAccessor::GetPlayers())
            {
                if (todo.size() >= 25)
                    break;
                if (!p || !p->IsInWorld() || p->IsBeingTeleported() || p->IsDuringRemoveFromWorld() || !IsRandomBot(p) || AmdwowDuelLabBusy(p) || p->IsInCombat())
                    continue;
                auto it = talentChecked.find(p->GetGUID().GetCounter());
                if (it != talentChecked.end() && it->second.first == p->m_logintime && now - it->second.second < 600)
                    continue;
                todo.push_back(p);
            }
        }
        uint32 spells = 0, bots = 0, filled = 0;
        std::string names;
        for (Player* p : todo)
        {
            uint32 const g = p->GetGUID().GetCounter();
            uint32 const empty = p->GetLevel() < 80 ? EmptySockets(p) : 0;
            auto const known = unfilled.find(g);
            if (empty && (known == unfilled.end() || known->second != empty))
            {
                if (++filled > 2)
                    continue;   // not marked as checked: its turn comes in one of the next passes
                Gem(p);
                if (uint32 const left = EmptySockets(p))
                {
                    unfilled[g] = left;
                    LOG_WARN("module", "AMDWoW bots: {} keeps {} empty sockets, no gem fits", p->GetName(), left);
                }
                else
                    unfilled.erase(g);
                LOG_INFO("module", "AMDWoW bots: gems and enchants for {} (empty sockets)", p->GetName());
            }
            else
                FixGems(p);
            talentChecked[p->GetGUID().GetCounter()] = { p->m_logintime, now };
            if (uint32 n = RepairTalentSpells(p))
            {
                spells += n; ++bots; talentRepairTotal += n;
                if (bots <= 8)
                    names += (names.empty() ? "" : ", ") + p->GetName() + " " + std::to_string(n);
            }
        }
        if (spells)
            LOG_INFO("module", "AMDWoW bots: talent spell repair: {} spell(s) on {} bot(s) ({}), {} since start", spells, bots, names, talentRepairTotal);
    }

    uint32 landCursor = 0, landedTotal = 0;
    void LandPass()
    {
        std::vector<Player*> sitting, still;
        {
            std::shared_lock lock(*HashMapHolder<Player>::GetLock());
            uint32 i = 0, last = 0;
            for (auto const& [guid, p] : ObjectAccessor::GetPlayers())
            {
                ++i;
                if (!p || !p->IsInWorld() || !p->IsAlive() || p->IsBeingTeleported() || p->IsDuringRemoveFromWorld() || !IsRandomBot(p))
                    continue;
                if (p->isMoving() || p->IsFlying() || p->IsInWater() || p->IsMounted() || p->GetTransport() || p->GetVehicle() || p->IsInFlight()
                    || p->HasUnitMovementFlag(MOVEMENTFLAG_FALLING) || p->IsInCombat() || AmdwowDuelLabBusy(p))
                    continue;
                if (p->IsSitState())
                {
                    if (sitting.size() < 15)
                        sitting.push_back(p);
                }
                else if (i > landCursor && still.size() < 25)
                {
                    still.push_back(p);
                    last = i;
                }
            }
            landCursor = still.size() < 25 ? 0 : last;   // walk through the whole list, 25 at a time, then start over
        }
        auto land = [&](Player* p)
        {
            float x = p->GetPositionX(), y = p->GetPositionY(), z = p->GetPositionZ();
            float floorZ = p->GetMap()->GetHeight(p->GetPhaseMask(), x, y, z + 0.5f, true, 6.f);
            if (floorZ <= INVALID_HEIGHT || z - floorZ < 0.25f || z - floorZ > 6.f)
                return;
            p->NearTeleportTo(x, y, floorZ + 0.05f, p->GetOrientation());
            if (++landedTotal <= 20 || landedTotal % 50 == 0)
                LOG_INFO("module", "AMDWoW bots: {} stood {:.2f} yd above the floor{}: put down ({} since start)", p->GetName(), z - floorZ,
                    p->IsSitState() ? " (sitting)" : "", landedTotal);
        };
        for (Player* p : sitting) land(p);
        for (Player* p : still) land(p);
    }

    bool RegearDue(Player* p, uint32 now)
    {
        uint32& tried = regearTried[p->GetGUID().GetCounter()];
        if (tried && now - tried < 600)
            return false;
        tried = now;
        return true;
    }

    void GearPass()
    {
        uint32 now = GameTime::GetGameTime().count();
        std::vector<std::pair<Player*, uint8>> todo;
        std::vector<Player*> regear;
        std::vector<Player*> incomplete;  // non-VIP bots with an empty slot
        std::vector<Player*> shirtBuff;
        std::vector<Player*> shirtless;
        std::vector<std::pair<Player*, std::vector<uint8>>> stripped;   // non-VIP bots with VIP kit pieces
        std::vector<Player*> free;        // bots without a VIP package that lack one of their FreePieces
        {
            std::shared_lock lock(*HashMapHolder<Player>::GetLock());
            for (auto const& [guid, p] : ObjectAccessor::GetPlayers())
            {
                if (todo.size() >= 10)   // spread the work: 10 bots every 5 s
                    break;
                if (!p || p->GetLevel() < 70 || !p->IsInWorld() || p->IsBeingTeleported() || p->InBattleground() || p->InArena())
                    continue;
                if (!Amdwow::Bots::CanChangeGear(p))
                    continue;   // its turn comes in one of the next passes
                uint8 vip = KitTierFor(p->GetGUID().GetCounter());
                if (!IsRandomBot(p) || AmdwowDuelLabBusy(p))
                    continue;
                if (p->GetLevel() < 80)   // levels 70-79: only the wrong-role gear check below
                {
                    // the VIP kit is level 80 only, so every bot below 80 wears playerbots gear
                    if (regear.size() < 2 && RegearDue(p, now) && MisGeared(p))
                        regear.push_back(p);
                    continue;
                }
                Item* shirt = p->GetItemByPos(INVENTORY_SLOT_BAG_0, EQUIPMENT_SLOT_BODY);
                if (shirt && shirt->GetEntry() == YOGG_SHIRT && !p->HasAura(SHIRT_UBER_AURA) && shirtBuff.size() < 20)
                    shirtBuff.push_back(p);
                if (!vip && (!shirt || shirt->GetEntry() != Amdwow::Bots::ShirtFor(p)) && shirtless.size() < 10)
                    shirtless.push_back(p);
                if (!vip && regear.size() < 2 && RegearDue(p, now) && MisGeared(p))
                    regear.push_back(p);
                if (!vip && stripped.size() < 2 && std::find(regear.begin(), regear.end(), p) == regear.end())
                    if (std::vector<uint8> f = ForeignKitSlots(p, 0); !f.empty())
                        stripped.push_back({ p, f });
                // a non-VIP bot with an empty armor, neck, back or hand slot gets playerbots gear again (VIP bots: the kit below
                // refills them), and amdwow_botprogress its stage's pieces on top. One slot is enough: a bot that leaves a holiday set
                // loses only that set's belt and boots, and a missing weapon is not counted
                if (!vip && incomplete.size() < 2 && (EmptyGearSlots(p, true) || EmptyHand(p))
                    && std::find(regear.begin(), regear.end(), p) == regear.end())
                {
                    auto t = gearTried.find(p->GetGUID().GetCounter());
                    if (t == gearTried.end() || now - t->second >= 600)
                    {
                        gearTried[p->GetGUID().GetCounter()] = now;
                        incomplete.push_back(p);
                    }
                }
                if (!vip)
                {
                    if (free.size() < 10 && !Wears(p, FreePieces(p)))
                        if (uint32& tried = freeTried[p->GetGUID().GetCounter()]; !tried || now - tried >= 600)
                        {
                            tried = now;
                            free.push_back(p);
                        }
                    continue;
                }
                Pieces const kit = KitFor(p, vip);   // of the build it has now: a new talent tree means new gear
                if (Wears(p, kit) && !SpareOffHand(p, kit) && shirt && shirt->GetEntry() == Amdwow::Bots::ShirtFor(p) && ForeignKitSlots(p, vip).empty())
                    continue;
                auto t = gearTried.find(p->GetGUID().GetCounter());
                if (t != gearTried.end() && now - t->second < 600)   // failed recently (e.g. no plate skill yet): wait 10 min
                    continue;
                todo.push_back({ p, vip });
            }
        }
        for (auto const& [p, vip] : todo)
        {
            gearTried[p->GetGUID().GetCounter()] = now;
            DressBot(p, vip);
            Gem(p);   // the kit pieces are new items: no gems, no enchants
        }
        for (Player* p : shirtless)
            Put(p, Amdwow::Bots::ShirtFor(p), EQUIPMENT_SLOT_BODY);
        for (Player* p : shirtBuff)
            p->CastSpell(p, SHIRT_UBER_AURA, true);
        for (auto const& [p, slots] : stripped)
        {
            std::string what;
            bool show = false;
            for (uint8 slot : slots)
                if (Item* it = p->GetItemByPos(INVENTORY_SLOT_BAG_0, slot))
                {
                    show |= ShowItem(it->GetEntry());
                    what += Acore::StringFormat("{}{}", what.empty() ? "" : ",", it->GetEntry());
                    p->DestroyItem(INVENTORY_SLOT_BAG_0, slot, true);
                }
            Amdwow::Bots::GiveStockGear(p, true);
            Gem(p);
            ++kitStripped;
            if (show) ++showStripped;
            LOG_INFO("module", "AMDWoW bots: {} (no VIP kit) wore {} {}: removed, playerbots gear in their place", p->GetName(),
                     show ? "VIP kit / Equipment Show pieces" : "VIP kit pieces", what);
        }
        for (Player* p : incomplete)
        {
            Amdwow::Bots::GiveStockGear(p, true);
            Gem(p);
            LOG_INFO("module", "AMDWoW bots: filled the empty slots of {}", p->GetName());
        }
        for (Player* p : regear)
        {
            // same steps as PlayerbotFactory::AutoGear, with the random-bot quality settings; shirt and tabard stay
            Amdwow::Bots::GiveStockGear(p, false);
            Gem(p);
            p->DurabilityRepairAll(false, 1.0f, false);
            LOG_INFO("module", "AMDWoW bots: re-geared {} (gear for another role)", p->GetName());
        }
        for (Player* p : free)   // last: the three above fill slots with playerbots gear
            DressFree(p);
    }

    // A non-VIP bot wears a stock item for another role: tank stats on a non-tank, spell power on a
    // physical class, or Str/Agi/AP/ArP/expertise/tank stats on a cloth caster. Asked every 10 minutes and after a change of build.
    bool MisGeared(Player* p)
    {
        uint8 role = BotRole(p);
        uint8 cls = p->getClass();
        bool cloth = cls == CLASS_PRIEST || cls == CLASS_MAGE || cls == CLASS_WARLOCK;
        bool physical = cls == CLASS_ROGUE || cls == CLASS_HUNTER || cls == CLASS_WARRIOR || cls == CLASS_DEATH_KNIGHT;
        Pieces const own = p->GetLevel() < 80 ? Pieces() : FreePieces(p);
        for (uint8 slot = EQUIPMENT_SLOT_START; slot < EQUIPMENT_SLOT_END; ++slot)
        {
            Item* it = p->GetItemByPos(INVENTORY_SLOT_BAG_0, slot);
            if (!it || it->GetEntry() >= 900000 || std::ranges::find(own, std::pair(it->GetEntry(), slot)) != own.end())
                continue;
            ItemTemplate const* proto = it->GetTemplate();
            for (uint32 i = 0; i < proto->StatsCount; ++i)
            {
                uint32 s = proto->ItemStat[i].ItemStatType;
                bool tankStat = s == ITEM_MOD_DEFENSE_SKILL_RATING || s == ITEM_MOD_DODGE_RATING || s == ITEM_MOD_PARRY_RATING
                    || s == ITEM_MOD_BLOCK_RATING;
                if (tankStat && !(role & ROLE_TANK))
                    return true;
                if (s == ITEM_MOD_SPELL_POWER && physical)
                    return true;
                if (cloth && (s == ITEM_MOD_STRENGTH || s == ITEM_MOD_AGILITY || s == ITEM_MOD_ATTACK_POWER
                    || s == ITEM_MOD_ARMOR_PENETRATION_RATING || s == ITEM_MOD_EXPERTISE_RATING))
                    return true;
            }
        }
        return false;
    }

    constexpr uint8 HOMELESS_A_PASS = 3;   // per side and minute (our choice)
    std::array<std::vector<uint32>, 2> missing;   // per side: how many bots each spot lacked at the last pass
    constexpr uint32 HUB_FULL_OVER = 10;
    std::array<bool, 2> hubFull{};                // per side: so many more bots at its hub than its number, at the last pass

    // A random open place that lacks bots of this side, by how many; anyPlace: when none does, any of them by size.
    Spot const* PlaceInNeed(TeamId team, bool anyPlace)
    {
        std::vector<double> w(spots.size(), 0.0);
        for (size_t i = 0; i < spots.size() && i < missing[team].size(); ++i)
            w[i] = missing[team][i];
        if (std::all_of(w.begin(), w.end(), [](double v) { return v <= 0; }))
        {
            if (!anyPlace)
                return nullptr;
            for (size_t i = 0; i < spots.size(); ++i)
                if (OpenPlace(spots[i]) && (spots[i].team == 2 || spots[i].team == team))
                    w[i] = spots[i].target;
        }
        if (std::all_of(w.begin(), w.end(), [](double v) { return v <= 0; }))
            return nullptr;
        return &spots[urandweighted(w.size(), w.data())];
    }

    // The bots a place gets this minute come one by one, at any moment of it: else many would land in the same instant, minute after minute.
    constexpr uint32 SPOT_PASS_MS = MINUTE * IN_MILLISECONDS, DRIP_MS = 2 * IN_MILLISECONDS;   // our choice
    void DripPass(uint32 sincePass)
    {
        float const ticks = std::max(1.f, float(SPOT_PASS_MS - std::min(sincePass, SPOT_PASS_MS)) / DRIP_MS);
        for (uint8 t = 0; t < 2; ++t)
            for (size_t i = 0; i < spots.size() && i < due[t].size(); ++i)
                if (due[t][i] && spots[i].enabled && frand(0.f, 1.f) * ticks < due[t][i])
                {
                    --due[t][i];
                    SendTo(spots[i].map, spots[i].x, spots[i].y, spots[i].z, spots[i].radius, TeamId(t), 1, spots[i].minLevel, spots[i].pvp);
                }
    }

    void SpotPass()
    {
        for (std::vector<uint32>& d : due)
            d.assign(spots.size(), 0);
        // count bots per spot and faction in one sweep
        std::vector<std::array<uint32, 2>> have(spots.size(), { 0, 0 });
        std::vector<std::pair<Player*, uint32>> flagUsers;   // bots near a spot's gameobject
        // A restart in the middle of a bot raid leaves its bots at the Arathi Basin landing (they log back in where they were
        // saved and the raid's send-home never runs). Instanced spots send the surplus home.
        std::vector<std::array<std::vector<Player*>, 2>> spare(spots.size());
        {
            std::shared_lock lock(*HashMapHolder<Player>::GetLock());
            for (auto const& [guid, p] : ObjectAccessor::GetPlayers())
            {
                if (!p || !p->IsInWorld() || !IsRandomBot(p))
                    continue;
                for (size_t i = 0; i < spots.size(); ++i)
                {
                    Spot const& s = spots[i];
                    // a bot that left an AB landing for an AB base raid (amdwow_botplay.cpp) still counts there: no refill while it fights
                    bool raiding = AmdwowInBotRaid(p) && p->GetMapId() == s.map && p->GetExactDist2d(s.x, s.y) <= 300.f
                                   && (s.name == "ab_horde" || s.name == "ab_alliance");
                    if (!s.enabled || (!raiding && !Near(p, s, SpotRange(s))))
                        continue;
                    ++have[i][p->GetTeamId() == TEAM_HORDE ? 1 : 0];
                    if (raiding)
                        continue;
                    if (!p->GetGroup() && !p->IsInCombat() && !p->IsBeingTeleported())
                        spare[i][p->GetTeamId() == TEAM_HORDE ? 1 : 0].push_back(p);
                    if (s.goEntry && p->IsAlive() && !p->IsInCombat())
                        flagUsers.push_back({ p, s.goEntry });
                }
            }
        }
        for (size_t i = 0; i < spots.size(); ++i)
        {
            Spot const& s = spots[i];
            if (!s.enabled)
                continue;
            for (uint8 t = 0; t < 2; ++t)
            {
                if (s.team != 2 && s.team != t)
                    continue;
                if (IsHubSpot(s))
                    hubFull[t] = have[i][t] >= s.target + HUB_FULL_OVER;
                if (have[i][t] < s.target)
                    due[t][i] = std::min<uint32>(s.target - have[i][t], have[i][t] * 2 < s.target ? 10 : 4);
                else if (have[i][t] > s.target + 2 && sMapStore.LookupEntry(s.map) && sMapStore.LookupEntry(s.map)->Instanceable())
                {
                    Spot const* home = nullptr;
                    for (Spot const& h : spots)
                        if (h.name == (t ? "horde_hub" : "alliance_hub"))
                            home = &h;
                    uint32 extra = std::min<uint32>(have[i][t] - s.target, 4), sent = 0;
                    for (Player* p : spare[i][t])
                    {
                        if (!home || sent >= extra)
                            break;
                        if (!p->IsAlive())
                            p->ResurrectPlayer(1.0f);
                        if (Teleport(p, home->map, home->x, home->y, home->z, home->radius, false))
                            ++sent;
                    }
                    if (sent)
                        LOG_INFO("module", "AMDWoW bots: {} sent {} surplus {} bots home ({} there, target {})", s.name, sent,
                                 t ? "Horde" : "Alliance", have[i][t], s.target);
                }
            }
        }
        // Bots at no place at all (just logged in, back from a battleground): playerbots no longer sends them anywhere (AmdwowKeepsPlaces), so
        // each goes to one of the open places that lack bots, by how many; when none does, by their size.
        for (uint8 t = 0; t < 2; ++t)
        {
            missing[t].assign(spots.size(), 0);
            for (size_t i = 0; i < spots.size(); ++i)
                if (OpenPlace(spots[i]) && (spots[i].team == 2 || spots[i].team == t) && have[i][t] < spots[i].target)
                    missing[t][i] = spots[i].target - have[i][t];
            for (uint8 n = 0; n < HOMELESS_A_PASS; ++n)
                if (Spot const* s = PlaceInNeed(TeamId(t), true))
                    ++due[t][s - spots.data()];
        }
        for (auto const& [p, entry] : flagUsers)
            if (GameObject* go = p->FindNearestGameObject(entry, 8.0f))
            {
                go->Use(p);
                break;   // one use per minute is enough to start a capture
            }
    }
}

namespace Amdwow::Bots
{
    bool IsShowItem(uint32 entry) { return ShowItem(entry); }

    uint32 ShirtFor(Player const* player)
    {
        bool const caster = player->getClass() == CLASS_DRUID && player->GetMostPointsTalentTree() != 1
            && player->GetStat(STAT_STRENGTH) * 2.0f > player->GetStat(STAT_INTELLECT);
        return caster ? MAGIC_RISE_SHIRT : YOGG_SHIRT;
    }

    uint32 GoldWeapon(char const* kind, uint32 dollars)
    {
        std::string const want = std::string(dollars, '$') + "Gold % " + kind;
        for (uint32 e = 922400; e < 922500; ++e)
            if (ItemTemplate const* t = sObjectMgr->GetItemTemplate(e))
                if (t->Class == ITEM_CLASS_WEAPON && t->Name1 == want)
                    return e;
        return 0;
    }

    // The socket bonus, as in HandleSocketOpcode: on while every gem has the colour of its socket. True when it changed.
    bool SetSocketBonus(Player* player, Item* item)
    {
        uint32 const bonus = item->GemsFitSockets() ? item->GetTemplate()->socketBonus : 0;
        if (item->GetEnchantmentId(BONUS_ENCHANTMENT_SLOT) == bonus)
            return false;
        player->ApplyEnchantment(item, BONUS_ENCHANTMENT_SLOT, false);
        item->SetEnchantment(BONUS_ENCHANTMENT_SLOT, bonus, 0, 0, player->GetGUID());
        player->ApplyEnchantment(item, BONUS_ENCHANTMENT_SLOT, true);
        return true;
    }

    void SetItemEnchant(Player* player, Item* item, EnchantmentSlot slot, uint32 enchant)
    {
        if (!player || !item || item->GetEnchantmentId(slot) == enchant)
            return;
        auto conditional = [](uint32 id)
        {
            SpellItemEnchantmentEntry const* e = sSpellItemEnchantmentStore.LookupEntry(id);
            return e && e->EnchantmentCondition;
        };
        bool const gem = slot >= SOCK_ENCHANTMENT_SLOT && slot < SOCK_ENCHANTMENT_SLOT + MAX_GEM_SOCKETS;
        bool const buckle = slot == PRISMATIC_ENCHANTMENT_SLOT;
        auto buckleGems = [&](bool apply)
        {
            for (uint8 i = 0; i < MAX_GEM_SOCKETS; ++i)
            {
                EnchantmentSlot const socket = EnchantmentSlot(SOCK_ENCHANTMENT_SLOT + i);
                if (!item->GetTemplate()->Socket[i].Color && !conditional(item->GetEnchantmentId(socket)))
                    player->ApplyEnchantment(item, socket, apply);
            }
        };
        if (gem || buckle)
            player->ToggleMetaGemsActive(NULL_SLOT, false);
        if (buckle)
            buckleGems(false);
        if (!gem || !conditional(item->GetEnchantmentId(slot)))
            player->ApplyEnchantment(item, slot, false);
        item->SetEnchantment(slot, enchant, 0, 0, player->GetGUID());
        if (!gem || !conditional(enchant))
            player->ApplyEnchantment(item, slot, true);
        if (buckle)
            buckleGems(true);
        if (gem)
            SetSocketBonus(player, item);
        if (gem || buckle)
            player->ToggleMetaGemsActive(NULL_SLOT, true);
    }
    bool HubWander(Player* p) { return p && p->IsInWorld() && HubWanderTarget(p); }

    bool HubFull(TeamId team) { return hubFull[team] && PlaceInNeed(team, false); }

    int HubAt(Player const* p)
    {
        Spot const* s = HubSpotAt(p->GetMapId(), p->GetPositionX(), p->GetPositionY());
        return s ? int(s->team) : -1;
    }
    bool IsBotAccount(uint32 accountId)
    {
        std::shared_lock lock(accountLock);
        return botAccounts.contains(accountId);
    }

    // A bot is a random-bot account (name prefix) played without a client: playerbots sessions have no socket, and the core gives
    // such a session no socket (WorldSession::IsHeadless). A client on an RNDBOT account is never treated as a bot;
    // amdwow_bots_client_guard kicks it anyway, and the database update makes the accounts unusable from a client.
    bool IsBot(Player const* player)
    {
        WorldSession* s = player ? player->GetSession() : nullptr;
        return s && IsBotAccount(s->GetAccountId()) && s->IsHeadless();
    }

    uint8 KitTier(uint32 guidLow) { return KitTierFor(guidLow); }

    bool CanChangeGear(Player const* p)
    {
        return p->IsAlive() && !p->IsInCombat() && !p->IsNonMeleeSpellCast(false) && !p->HasUnitState(UNIT_STATE_STUNNED);
    }

    void FinishGear(Player* p)
    {
        freeTried.erase(p->GetGUID().GetCounter());   // a shield can go on as soon as the two-hander is gone
        FixGems(p);
    }

    void SpecChanged(Player* p)
    {
        uint32 const g = p->GetGUID().GetCounter();
        for (auto* tried : { &gearTried, &freeTried, &regearTried })   // a tank that now deals damage still wears its old role's pieces
            tried->erase(g);
        talentChecked.erase(g);
        DressAgain(p);
    }
    bool VipAlt(uint32 guidLow) { return IsVipAlt(guidLow); }

    uint8 ChatVipLevel(Player const* p)
    {
        if (!IsBot(p) || p->GetLevel() < 80)
            return 0;
        if (IsVipAlt(p->GetGUID().GetCounter()))   // its marker: the VIP tabard, on with the first dressing
        {
            Item* tabard = p->GetItemByPos(INVENTORY_SLOT_BAG_0, EQUIPMENT_SLOT_TABARD);
            return tabard && tabard->GetEntry() == VIP_TABARD ? VipTierFor(p->GetGUID().GetCounter()) : 0;
        }
        return KitVipLevel(p);
    }

    uint8 KitVipLevel(Player const* p)
    {
        if (!IsBot(p) || p->GetLevel() < 80)
            return 0;
        uint8 tier = KitTierFor(p->GetGUID().GetCounter());
        if (!tier)
            return 0;
        // only while the kit is on (GearPass dresses bots a few minutes after login; addclass bots are never dressed)
        Item* chest = p->GetItemByPos(INVENTORY_SLOT_BAG_0, EQUIPMENT_SLOT_CHEST);
        return chest && chest->GetEntry() == ChestFor(p->getClass(), tier) ? std::min<uint8>(tier, 6) : 0;   // maxed: VIP6 chat colour
    }

    uint8 TalentVipLevel(Player const* p)
    {
        if (!p)
            return 0;
        {
            std::lock_guard<std::mutex> l(labTalentLock);
            auto it = labTalentVip.find(p->GetGUID().GetCounter());
            if (it != labTalentVip.end())
                return it->second;
        }
        if (!vipTalents || p->GetLevel() < 80 || !IsBot(p))
            return 0;
        return std::min<uint8>(VipTierFor(p->GetGUID().GetCounter()), 6);   // maxed out (7) = VIP6
    }

    void SetLabTalentBonus(Player* p, int32 vipLevel)
    {
        if (!p)
            return;
        {
            std::lock_guard<std::mutex> l(labTalentLock);
            if (vipLevel < 0)
                labTalentVip.erase(p->GetGUID().GetCounter());
            else
                labTalentVip[p->GetGUID().GetCounter()] = uint8(std::min<int32>(vipLevel, 6));
        }
        p->InitTalentForLevel();
    }

    bool SetSpotEnabled(std::string const& name, bool enabled)
    {
        for (Spot& s : spots)
            if (s.name == name)
            {
                s.enabled = enabled;
                return true;
            }
        return false;
    }

    bool RealPlayerNear(uint32 mapId, float x, float y, Group const* except, float range)
    {
        std::shared_lock lock(*HashMapHolder<Player>::GetLock());
        return std::ranges::any_of(ObjectAccessor::GetPlayers(), [&](auto const& entry)
        {
            Player const* o = entry.second;
            return o && o->IsInWorld() && o->GetMapId() == mapId && o->GetExactDist2d(x, y) < range && !IsBot(o) && (!except || o->GetGroup() != except);
        });
    }

    bool KeepsPlaces(Player* p)
    {
        return worldEnabled && p->GetLevel() >= 75 && IsRandomBot(p);
    }

    uint32 SendBots(uint32 mapId, float x, float y, float z, float radius, TeamId team, uint32 count, uint8 minLevel, bool pvp)
    {
        return SendTo(mapId, x, y, z, radius, team, count, minLevel, pvp, true);
    }

    bool SendBot(Player* p, uint32 mapId, float x, float y, float z, float radius, bool pvp)
    {
        return Teleport(p, mapId, x, y, z, radius, pvp);
    }

    bool SendWhereNeeded(Player* p)
    {
        for (size_t i = 0; i < spots.size() && i < missing[p->GetTeamId()].size(); ++i)
            if (missing[p->GetTeamId()][i] && Near(p, spots[i], SpotRange(spots[i])))
                return false;   // it is needed where it stands
        TeamId const team = p->GetTeamId();
        Spot const* s = PlaceInNeed(team, false);
        if (!s || p->GetLevel() < s->minLevel || !Teleport(p, s->map, s->x, s->y, s->z, s->radius, s->pvp, true))
            return false;
        size_t const i = s - spots.data();   // both lists are filled once a minute: this place now lacks one less
        --missing[team][i];
        if (i < due[team].size() && due[team][i])
            --due[team][i];
        return true;
    }

    void SendHub(Player* p)
    {
        for (Spot const& s : spots)
            if (s.name == (p->GetTeamId() == TEAM_HORDE ? "horde_hub" : "alliance_hub"))
                Teleport(p, s.map, s.x, s.y, s.z, s.radius, false, true);
    }

    uint32 SendHome(uint32 mapId, float x, float y, float z, float range)
    {
        Spot const* home[2] = { nullptr, nullptr };
        for (Spot const& s : spots)
        {
            if (s.name == "alliance_hub") home[0] = &s;
            if (s.name == "horde_hub") home[1] = &s;
        }
        std::vector<Player*> pool;
        {
            std::shared_lock lock(*HashMapHolder<Player>::GetLock());
            for (auto const& [guid, p] : ObjectAccessor::GetPlayers())
                if (p && p->IsInWorld() && p->GetMapId() == mapId && p->GetExactDist(x, y, z) <= range && IsRandomBot(p)
                    && !p->GetGroup() && !p->IsBeingTeleported())
                    pool.push_back(p);
        }
        uint32 sent = 0;
        for (Player* p : pool)
        {
            Spot const* h = home[p->GetTeamId() == TEAM_HORDE ? 1 : 0];
            if (!h)
                continue;
            if (!p->IsAlive())
                p->ResurrectPlayer(1.0f);
            p->CombatStop(true);
            p->UpdatePvP(false, true);
            if (Teleport(p, h->map, h->x, h->y, h->z, h->radius, false, true))
                ++sent;
        }
        return sent;
    }
}

class amdwow_bots_world : public WorldScript
{
public:
    amdwow_bots_world() : WorldScript("amdwow_bots_world", { WORLDHOOK_ON_STARTUP, WORLDHOOK_ON_UPDATE }) { }

    void OnStartup() override
    {
        LoadBotAccounts();
        LoadSettings();
    }

    void OnUpdate(uint32 diff) override
    {
        accountTimer += diff; gearTimer += diff; spotTimer += diff; patrolTimer += diff;
        if (accountTimer >= 5 * MINUTE * IN_MILLISECONDS)   // playerbots creates its accounts after startup
        {
            accountTimer = 0;
            LoadBotAccounts();
        }
        followTimer += diff; serviceTimer += diff; buffTimer += diff; realmPopTimer += diff;
        if (realmPopTimer >= 10 * MINUTE * IN_MILLISECONDS)
        {
            realmPopTimer = 0;
            LoginDatabase.Execute("UPDATE realmlist SET population = 2 WHERE id = {}", realm.Id.Realm);
            realm.PopulationLevel = 2.0f;
        }
        if (followTimer >= 3 * IN_MILLISECONDS)   // independent of bot_world: it is about the player's own party
        {
            followTimer = 0;
            FollowPass();
        }
        if (!worldEnabled)
            return;
        if (buffTimer >= MINUTE * IN_MILLISECONDS)
        {
            buffTimer = 0;
            BuffPass();
        }
        if (serviceTimer >= 5 * IN_MILLISECONDS)
        {
            serviceTimer = 0;
            ServicePass();
        }
        if (gearTimer >= 5 * IN_MILLISECONDS)
        {
            gearTimer = 0;
            GearPass();
        }
        landTimer += diff;
        if (landTimer >= 2 * IN_MILLISECONDS)   // bots left hanging above the floor after a teleport, see LandPass()
        {
            landTimer = 0;
            LandPass();
        }
        talentTimer += diff;
        if (talentTimer >= 5 * IN_MILLISECONDS)   // talent spell repair, see TalentPass()
        {
            talentTimer = 0;
            TalentPass();
        }
        if (spotTimer >= SPOT_PASS_MS)
        {
            spotTimer = 0;
            SpotPass();
        }
        dripTimer += diff;
        if (dripTimer >= DRIP_MS)
        {
            dripTimer = 0;
            DripPass(spotTimer);
        }
        if (patrolTimer >= 10 * IN_MILLISECONDS)
        {
            patrolTimer = 0;
            PatrolPass();
            EndlessPass();
        }
        hubSpreadTimer += diff;
        if (hubSpreadTimer >= 15 * IN_MILLISECONDS)   // hub spread, see HubSpreadPass()
        {
            hubSpreadTimer = 0;
            HubSpreadPass();
        }
    }

private:
    uint32 accountTimer = 5 * MINUTE * IN_MILLISECONDS - 30 * IN_MILLISECONDS;   // first refresh 30 s after startup
    uint32 gearTimer = 0;
    uint32 talentTimer = 0;
    uint32 landTimer = 0;
    uint32 spotTimer = 0;
    uint32 dripTimer = 0;
    uint32 patrolTimer = 0;
    uint32 hubSpreadTimer = 0;
    uint32 followTimer = 0;
    uint32 serviceTimer = 0;
    uint32 buffTimer = 0;
    uint32 realmPopTimer = 10 * MINUTE * IN_MILLISECONDS - 10 * IN_MILLISECONDS;   // first write 10 s after startup
};

class amdwow_bots_commandscript : public CommandScript
{
public:
    amdwow_bots_commandscript() : CommandScript("amdwow_bots_commandscript") { }

    ChatCommandTable GetCommands() const override
    {
        static ChatCommandTable sub = {
            { "reload", HandleReload, SEC_GAMEMASTER, Console::Yes },
            { "spot",   HandleSpot,   SEC_GAMEMASTER, Console::Yes },
            { "gear",   HandleGear,   SEC_GAMEMASTER, Console::No },
            { "",       HandleStats,  SEC_GAMEMASTER, Console::Yes },
        };
        static ChatCommandTable root = { { "botworld", sub } };
        return root;
    }

    static bool HandleStats(ChatHandler* handler)
    {
        uint32 lvl[2][2] = {}, vip[8] = {}, altBots = 0, altDressed = 0, dressed = 0, mixed = 0, mixedLab = 0;
        std::string mixedNames;
        std::vector<std::array<uint32, 2>> at(spots.size(), { 0, 0 });
        {
            std::shared_lock lock(*HashMapHolder<Player>::GetLock());
            for (auto const& [guid, p] : ObjectAccessor::GetPlayers())
            {
                if (!p || !IsRandomBot(p))
                    continue;
                uint8 t = p->GetTeamId() == TEAM_HORDE ? 1 : 0;
                ++lvl[t][p->GetLevel() >= 80 ? 1 : 0];
                if (p->GetLevel() >= 80)
                {
                    uint8 v = VipTierFor(p->GetGUID().GetCounter());
                    ++vip[v];
                    if (IsVipAlt(p->GetGUID().GetCounter()))
                    {
                        ++altBots;
                        altDressed += Amdwow::Bots::ChatVipLevel(p) ? 1 : 0;
                        v = 0;   // no kit
                    }
                    Item* chest = p->GetItemByPos(INVENTORY_SLOT_BAG_0, EQUIPMENT_SLOT_CHEST);
                    if (v && chest && chest->GetEntry() == ChestFor(p->getClass(), v))
                        ++dressed;
                    if (!ForeignKitSlots(p, v).empty())
                    {
                        if (AmdwowDuelLabBusy(p))
                            ++mixedLab;
                        else if (++mixed <= 12)
                            mixedNames += Acore::StringFormat("{}{}", mixedNames.empty() ? "" : ", ", p->GetName());
                    }
                }
                for (size_t i = 0; i < spots.size(); ++i)
                    if (spots[i].enabled && Near(p, spots[i], SpotRange(spots[i])))
                        ++at[i][t];
            }
        }
        handler->PSendSysMessage("Random bots online: Alliance {} (80: {}), Horde {} (80: {}). World features {}.",
            lvl[0][0] + lvl[0][1], lvl[0][1], lvl[1][0] + lvl[1][1], lvl[1][1], worldEnabled ? "on" : "off");
        handler->PSendSysMessage("Level-80 gear tiers VIP0..VIP6 + maxed: {} / {} / {} / {} / {} / {} / {} + {} ({} VIP-tier bots dressed).",
            vip[0], vip[1], vip[2], vip[3], vip[4], vip[5], vip[6], vip[7], dressed);
        handler->PSendSysMessage("VIP bots without a VIP package (second characters, {} % wanted): {}, {} of them dressed.", vipAltPct, altBots, altDressed);
        handler->PSendSysMessage("Mixed-tier gear (VIP kit pieces of another tier): {} bots{}{}, plus {} lent out elsewhere. Cleared this run: {} non-VIP bots.",
            mixed, mixed ? ": " : "", mixedNames, mixedLab, kitStripped);
        handler->PSendSysMessage("Equipment Show items barred from bots: {}; bots cleared of them this run: {}.", showItems.size(), showStripped);
        {   // no display the client cannot draw may be in the morph pool (amdwow_displayguard.h)
            uint32 unsafe = uint32(std::count_if(morphDisplays.begin(), morphDisplays.end(), [](uint32 d) { return !Amdwow::IsSafeCreatureDisplay(d); }));
            handler->PSendSysMessage("Morph pool: {} displays{}, crash displays in it: {} (15331/15332/15444/17116 in pool: {}).", morphDisplays.size(),
                morphDisplays.empty() ? " (not built yet)" : "", unsafe,
                std::any_of(morphDisplays.begin(), morphDisplays.end(), [](uint32 d) { return d == 15331 || d == 15332 || d == 15444 || d == 17116; }) ? "YES" : "no");
        }
        for (auto const& [name, g] : hubGrids)
        {
            handler->PSendSysMessage("Hub spread {}: {} standing points ({} at NPCs, {} open; {} on a raised floor, {} left out at steps/edges), reach {:.0f} yd; idle bots now {} at NPCs, {} open, {} outside the zones, {} closer than {:.0f} yd to someone (median nearest {:.1f} yd); walks {} ({} straight on the floor, {} pathed, {} refused), landings {}; bots under the floor last pass {}, lifted so far {}.",
                name, g.pts.size(), g.lane, g.plaza, g.raised, g.edges, g.reach, g.lastLane, g.lastPlaza, g.lastOut, g.lastClose, HUB_GAP_YD, g.lastNnMedian,
                g.moves, g.straight, g.pathed, g.refused, g.landings, g.lastBelow, g.lifts);
            std::string per;
            for (size_t i = 0; i < g.zones.size() && i < g.zoneNow.size(); ++i)
                per += Acore::StringFormat("{}{} {}/{} ({} pts)", per.empty() ? "" : ", ", g.zones[i].name, g.zoneNow[i], g.zoneWant[i], g.zonePts[i].size());
            handler->PSendSysMessage("  zones (idle bots now/wanted): {}", per);
            handler->PSendSysMessage("  activity: shoppers {} ({} on the move), loungers {} ({} on the move), duelling {}; idle moves so far {}; in walk mode last pass {} (set to run); hops {}, turns to someone {}, moves to a guildmate {}; shop {} %, move pause {}-{} s, hop {} %, turn {} %, guild {} %",
                g.lastShop, g.lastShopMoving, g.lastLounge, g.lastStroll, g.lastDuel, g.strolls, g.lastWalking, g.jumps, g.faces, g.guildMoves,
                hubShopPct, hubStrollMin, hubStrollMax, hubJumpPct, hubFacePct, hubGuildPct);
        }
        for (size_t i = 0; i < spots.size(); ++i)
            handler->PSendSysMessage("Spot {} ({}): Alliance {} Horde {}, target {} per faction{}.", spots[i].name,
                spots[i].enabled ? "on" : "off", at[i][0], at[i][1], spots[i].target, spots[i].goEntry ? ", uses its gameobject" : "");
        return true;
    }

    static bool HandleReload(ChatHandler* handler)
    {
        LoadBotAccounts();
        LoadSettings();
        handler->PSendSysMessage("Bot spots and weights reloaded: {} spots.", spots.size());
        return true;
    }

    static bool HandleSpot(ChatHandler* handler, std::string name, std::string state)
    {
        bool on = state == "on" || state == "1";
        if (!Amdwow::Bots::SetSpotEnabled(name, on))
        {
            handler->PSendSysMessage("No bot spot named {}.", name);
            return true;
        }
        handler->PSendSysMessage("Bot spot {} is now {} (until the next reload/restart; change world.amdwow_bot_spot to keep it).", name, on ? "on" : "off");
        return true;
    }

    static bool HandleGear(ChatHandler* handler)
    {
        Player* p = handler->getSelectedPlayer();
        if (!p || !IsRandomBot(p))
        {
            handler->SendSysMessage("Select a random bot.");
            return true;
        }
        uint8 v = VipTierFor(p->GetGUID().GetCounter());
        if (!v || p->GetLevel() < 80)
        {
            handler->PSendSysMessage("{} is a VIP0 bot (or below 80): it keeps its scaled stock epics.", p->GetName());
            return true;
        }
        if (IsVipAlt(p->GetGUID().GetCounter()))
        {
            DressFree(p);
            handler->PSendSysMessage("{} is a VIP{} bot without a VIP package: vip3 pieces on, the rest is its non-VIP gear.", p->GetName(), v);
            return true;
        }
        DressBot(p, v);
        handler->PSendSysMessage("{} dressed in the {} kit.", p->GetName(), v >= MAXED ? std::string("maxed-out") : Acore::StringFormat("VIP{}", v));
        return true;
    }
};

bool Amdwow::Bots::WaitsForMatch(Player const* p)
{
    return p->IsInvitedForBattlegroundInstance() || p->InBattlegroundQueueForBattlegroundQueueType(BATTLEGROUND_QUEUE_2v2)
        || p->InBattlegroundQueueForBattlegroundQueueType(BATTLEGROUND_QUEUE_3v3) || p->InBattlegroundQueueForBattlegroundQueueType(BATTLEGROUND_QUEUE_5v5);
}

void Amdwow::Bots::LeaveQueues(Player* p)
{
    for (uint8 i = 0; i < PLAYER_MAX_BATTLEGROUND_QUEUES; ++i)
        if (BattlegroundQueueTypeId queue = p->GetBattlegroundQueueTypeId(i); queue != BATTLEGROUND_QUEUE_NONE)
        {
            sBattlegroundMgr->GetBattlegroundQueue(queue).RemovePlayer(p->GetGUID(), true);
            p->RemoveBattlegroundQueueId(queue);
        }
}

bool AmdwowKeepsPlaces(Player* bot) { return Amdwow::Bots::KeepsPlaces(bot); }
bool AmdwowFinishesGear(Player* bot)
{
    if (!bot || bot->GetLevel() < 80 || !IsRandomBot(bot))
        return false;
    std::lock_guard<std::mutex> l(finishLock);   // also asked from map threads ("maintenance", "autogear"): the world thread does it in the next pass
    toFinish.push_back(bot->GetGUID().GetCounter());
    return true;
}
bool AmdwowIsShowItem(uint32 entry) { return Amdwow::Bots::IsShowItem(entry); }   // mod-playerbots BuyAction

// Random-bot accounts are for playerbots only. With RandomBotRandomPassword = 0 their passwords are the account
// name; the database update replaces every RNDBOT verifier with random bytes and the setting is 1, so the
// authserver refuses them. This guard is the second line: a character of a bot account that comes in through a real client is kicked.
class amdwow_bots_client_guard : public PlayerScript
{
public:
    amdwow_bots_client_guard() : PlayerScript("amdwow_bots_client_guard", { PLAYERHOOK_ON_LOGIN }) { }
    void OnPlayerLogin(Player* player) override
    {
        WorldSession* s = player->GetSession();
        if (s && Amdwow::Bots::IsBotAccount(s->GetAccountId()) && !s->IsHeadless())
        {
            LOG_WARN("module", "AMDWoW: client login to bot account {} ({}) from {} refused", s->GetAccountId(), player->GetName(), s->GetRemoteAddress());
            s->KickPlayer("AMDWoW: bot account");
        }
    }
};

void AddAmdwowBotScripts()
{
    new amdwow_bots_client_guard();
    new amdwow_bots_world();
    new amdwow_bots_commandscript();
}
