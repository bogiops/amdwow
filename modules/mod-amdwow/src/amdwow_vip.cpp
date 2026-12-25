#include "amdwow_vip.h"
#include "amdwow_bots.h"
#include "amdwow_displayguard.h"
#include "amdwow_itemmenu.h"
#include "Chat.h"
#include "ChatCommand.h"
#include "CommandScript.h"
#include "CharacterCache.h"
#include "DatabaseEnv.h"
#include "DBCStores.h"
#include "Containers.h"
#include "GameTime.h"
#include "ObjectMgr.h"
#include "Player.h"
#include "ScriptMgr.h"
#include "Random.h"
#include "ScriptedGossip.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include <functional>
#include "AmdwowCoreHooks.h"
#include "StringFormat.h"
#include "WorldSession.h"
#include "WorldSessionMgr.h"
#include "Guild.h"
#include "Item.h"
#include "Log.h"
#include "Mail.h"
#include <unordered_map>
#include <sstream>
#include "ObjectAccessor.h"
#include "World.h"


using namespace Acore::ChatCommands;

namespace Amdwow
{
    constexpr uint8 VIP_MAX = 6;
    char const* const TEXT_COL[VIP_MAX + 1] = { "ffffff", "0080ff", "b48cff", "ffa500", "ffa500", "ffa500", "ffa500" };
    // login line: name colour and tag colour (VIP1: name blue, tag teal, XBFk 0:45; VIP2 lavender; VIP3 red-orange, YjZK 3:08)
    char const* const LOGIN_NAME_COL[VIP_MAX + 1] = { "ffffff", "0080ff", "b48cff", "ff6000", "ff6000", "ff6000", "ff6000" };
    char const* const LOGIN_TAG_COL[VIP_MAX + 1]  = { "ffffff", "00c8c8", "b48cff", "ff6000", "ff6000", "ff6000", "ff6000" };
    constexpr uint32 TALENT_BONUS[VIP_MAX + 1] = { 0, 5, 10, 15, 20, 25, 30 };
    constexpr float  HONOR_MULT[VIP_MAX + 1]   = { 1.f, 1.f, 1.5f, 2.f, 3.f, 4.f, 5.f };

    std::unordered_map<uint32, uint8> vipByAccount;
    std::unordered_map<uint32, uint8> itemNeedVip;  // world.amdwow_vip_item
    constexpr int RECIPE_ITEMS = 5;                  // need_item1-5 (4th + need_honor: Christmas Lvl 1; 5th: Strengthen T10 II/III)
    struct Recipe { uint32 item[RECIPE_ITEMS]; uint32 count[RECIPE_ITEMS]; uint32 wp; uint32 honor; uint32 arena; };   // arena: Wrathful sigil
    std::unordered_map<uint32, Recipe> recipes;      // world.amdwow_vip_item need_item*/need_wp/need_honor (VIP update / Christmas upgrades)
    bool itemsLoaded = false;

    uint8 GetVipLevel(Player const* player)
    {
        if (!player || !player->GetSession())
            return 0;
        auto it = vipByAccount.find(player->GetSession()->GetAccountId());
        return it == vipByAccount.end() ? 0 : it->second;
    }

    float VipDropFactor(uint8 vipLevel) { return HONOR_MULT[std::min<uint8>(vipLevel, VIP_MAX)]; }
    float VipDropFactor(Player const* player) { return VipDropFactor(GetVipLevel(player)); }

    void SetVipLevel(uint32 accountId, uint8 level)
    {
        level = std::min<uint8>(level, VIP_MAX);
        CharacterDatabase.Execute("REPLACE INTO amdwow_vip (account, level) VALUES ({}, {})", accountId, level);
        vipByAccount[accountId] = level;
    }

    std::string VipColour(uint8 level) { return TEXT_COL[std::min<uint8>(level, VIP_MAX)]; }

    uint8 LoadVip(uint32 accountId)
    {
        uint8 lvl = 0;
        if (QueryResult r = CharacterDatabase.Query("SELECT level FROM amdwow_vip WHERE account={}", accountId))
            lvl = std::min<uint8>(r->Fetch()[0].Get<uint8>(), VIP_MAX);
        vipByAccount[accountId] = lvl;
        return lvl;
    }

    uint8 GetCharVip(uint32 guid)
    {
        if (QueryResult r = CharacterDatabase.Query("SELECT level FROM amdwow_vip_char WHERE guid={}", guid))
            return std::min<uint8>(r->Fetch()[0].Get<uint8>(), VIP_MAX);
        return 0;
    }

    // A purchase/grant of VIP n for one character: the character's package level rises to n, the account to n if it was lower. Never lowers.
    void BuyVip(uint32 accountId, uint32 guid, uint8 level)
    {
        level = std::min<uint8>(level, VIP_MAX);
        if (!level)
            return;
        CharacterDatabase.DirectExecute("INSERT INTO amdwow_vip_char (guid, level) VALUES ({}, {}) ON DUPLICATE KEY UPDATE level = GREATEST(level, {})", guid, level, level);
        auto it = vipByAccount.find(accountId);
        uint8 cur = it == vipByAccount.end() ? LoadVip(accountId) : it->second;
        if (level > cur)
            SetVipLevel(accountId, level);
    }

    void LoadItems()
    {
        itemNeedVip.clear(); recipes.clear();
        if (QueryResult r = WorldDatabase.Query("SELECT entry, need_vip, need_item1, need_count1, need_item2, need_count2, need_item3, need_count3, "
                                                "need_item4, need_count4, need_item5, need_count5, need_wp, need_honor, need_arena FROM amdwow_vip_item"))
            do
            {
                Field* f = r->Fetch();
                uint32 e = f[0].Get<uint32>();
                itemNeedVip[e] = f[1].Get<uint8>();
                Recipe rc{};
                bool any = false;
                for (int i = 0; i < RECIPE_ITEMS; ++i)
                {
                    rc.item[i] = f[2 + i * 2].Get<uint32>();
                    rc.count[i] = f[3 + i * 2].Get<uint32>();
                    any |= rc.item[i] != 0;
                }
                rc.wp = f[2 + RECIPE_ITEMS * 2].Get<uint32>();
                rc.honor = f[3 + RECIPE_ITEMS * 2].Get<uint32>();
                rc.arena = f[4 + RECIPE_ITEMS * 2].Get<uint32>();
                if (any || rc.wp || rc.honor || rc.arena)
                    recipes[e] = rc;
            } while (r->NextRow());
        itemsLoaded = true;   // only once filled; loaded at startup by amdwow_free_profession_gems
    }

    uint8 ItemNeedVip(uint32 entry)
    {
        if (!itemsLoaded) LoadItems();
        auto it = itemNeedVip.find(entry);
        return it == itemNeedVip.end() ? 0 : it->second;
    }

    uint32 GetWp(Player* p)
    {
        if (QueryResult r = CharacterDatabase.Query("SELECT points FROM amdwow_wp_point WHERE guid={}", p->GetGUID().GetCounter()))
            return r->Fetch()[0].Get<uint32>();
        return 0;
    }

    void Red(Player* p, std::string const& s) { ChatHandler(p->GetSession()).PSendSysMessage("|cffff2020{}|r", s); }

    std::string StripColours(std::string const& in)
    {
        std::string out; out.reserve(in.size());
        for (size_t i = 0; i < in.size(); )
        {
            if (in[i] == '|' && i + 1 < in.size() && (in[i + 1] == 'c' || in[i + 1] == 'C') && i + 10 <= in.size()) { i += 10; continue; }
            if (in[i] == '|' && i + 1 < in.size() && (in[i + 1] == 'r' || in[i + 1] == 'R')) { i += 2; continue; }
            out += in[i++];
        }
        return out;
    }

    void ColourRecipe(WorldSession* session, ItemTemplate const* proto, std::string& desc)
    {
        Player* p = session ? session->GetPlayer() : nullptr;
        if (!p || desc.find("NeedItems") == std::string::npos)
            return;
        if (!itemsLoaded) LoadItems();
        auto it = recipes.find(proto->ItemId);
        Recipe const* rc = it == recipes.end() ? nullptr : &it->second;
        // filmed layout (Easter / T10 tooltips): label or item name coloured, the number after it in the description's own gold
        auto label = [](std::string const& line) { size_t c = line.find_first_of(": "); return c == std::string::npos ? "|cffff2020" + line + "|r" : "|cffff2020" + line.substr(0, c) + "|r" + line.substr(c); };
        std::string text = StripColours(desc), out, line;
        int itemIdx = 0;
        size_t start = 0;
        while (start <= text.size())
        {
            size_t nl = text.find('\n', start);
            line = text.substr(start, nl == std::string::npos ? std::string::npos : nl - start);
            std::string res = line;
            bool isLabel = false;
            for (char const* l : { "NeedItems", "NeedWP", "NeedHonor", "NeedArena", "NeedVIPLevel", "Honor", "Arena", "VIPLevel", "Chance" })
                if (line.rfind(l, 0) == 0) { isLabel = true; break; }
            if (isLabel)
                res = label(line);   // requirement labels are red on every filmed tooltip, met or not
            else if (line.size() > 1 && line.back() == 'A' && line.find_last_of(' ') != std::string::npos && std::isdigit((unsigned char)line[line.size() - 2]))
            {
                bool ok = false;
                // filmed: item lines are green, also a gear piece the viewer no longer has (Mcknight vip12 tooltips: "vip11 ... 1A" green on the
                // worn vip12 piece); only gear with a custom name colour (red Easter, lavender Christmas) shows in that colour when missing
                std::string missCol = "|cff1eff00";
                while (rc && itemIdx < RECIPE_ITEMS && !rc->item[itemIdx]) ++itemIdx;
                if (rc && itemIdx < RECIPE_ITEMS)
                {
                    ok = p->HasItemCount(rc->item[itemIdx], rc->count[itemIdx]);
                    if (ItemTemplate const* need = sObjectMgr->GetItemTemplate(rc->item[itemIdx]))
                    {
                        // filmed: material lines (Dragon Ball, Emblem of Frost, Upgrading Materials, coupons...) are always green;
                        // a missing custom-coloured gear piece (red Easter / lavender Christmas) shows in its own name colour
                        if (need->Class != ITEM_CLASS_ARMOR && need->Class != ITEM_CLASS_WEAPON)
                            ok = true;
                        else if (need->Name1.size() >= 10 && need->Name1[0] == '|' && (need->Name1[1] == 'c' || need->Name1[1] == 'C'))
                            missCol = need->Name1.substr(0, 10);
                    }
                    ++itemIdx;
                }
                size_t sp = line.find_last_of(' ');
                std::string name = line.substr(0, sp);
                res = (ok ? "|cff1eff00" + name + "|r" : missCol + name + "|r") + line.substr(sp);   // green = you have enough
            }
            out += res;
            if (nl == std::string::npos) break;
            out += '\n';
            start = nl + 1;
        }
        desc = out;
    }
}

using namespace Amdwow;

namespace Package
{
    uint32 SetIndex(uint8 cls)   // darkness 0, earth 1, death 2, Cenarius 3, wind 4, storm 5, flame 6, light 7, ice 8
    {
        switch (cls)
        {
            case CLASS_PALADIN: return 0; case CLASS_WARRIOR: case CLASS_DEATH_KNIGHT: return 1; case CLASS_ROGUE: return 2;
            case CLASS_DRUID: return 3; case CLASS_HUNTER: return 4; case CLASS_SHAMAN: return 5; case CLASS_WARLOCK: return 6;
            case CLASS_PRIEST: return 7; default: return 8;
        }
    }
    uint32 OffSetIndex(uint8 cls, uint8 spec)
    {
        switch (cls)
        {
            case CLASS_WARRIOR: case CLASS_DEATH_KNIGHT: return 1;                       // plate off-pieces (earth)
            case CLASS_PALADIN: return (spec == 1 || spec == 2) ? 1 : 0;
            case CLASS_ROGUE: return 2;                                                 // death off-pieces
            case CLASS_DRUID: return 3;
            case CLASS_PRIEST: case CLASS_MAGE: case CLASS_WARLOCK: return 7;
            default: return SetIndex(cls);
        }
    }
    uint32 OffSetIndex(Player* p) { return OffSetIndex(p->getClass(), p->GetMostPointsTalentTree()); }
    uint32 ArmorTier(uint8 vipLevel)
    {
        if (vipLevel >= 6 && sObjectMgr->GetItemTemplate(921402))
            return 14;
        return std::min<uint8>(vipLevel, 5) + 7;
    }
    uint32 WeaponType(uint8 cls)   // 0 2H sword, 1 2H mace, 3 dagger, 4 main-hand mace, 5 staff, 5 Cenarius' power staves (Druid), 9 Enchant crazy man Malygos staves (casters), 10 bow
    {
        switch (cls)
        {
            case CLASS_WARRIOR: case CLASS_DEATH_KNIGHT: return 0; case CLASS_PALADIN: return 1; case CLASS_ROGUE: return 3;
            case CLASS_SHAMAN: return 4; case CLASS_DRUID: return 9; case CLASS_HUNTER: return 10; default: return 5;
        }
    }

    std::vector<std::pair<uint32, uint8>> WeaponKit(uint8 cls, uint8 level)
    {
        uint8 vip = std::min<uint8>(level, 5);
        auto W = [vip](uint32 type) { return 922000 + (vip - 1) * 20 + type; };
        uint32 acc = level <= 3 ? 921830 : level == 4 ? 921640 : 921650;
        uint32 wand = level <= 3 ? 921835 : level == 4 ? 921670 : 921680;
        auto R = [](uint32 k) -> uint32 { return 921700 + k; };
        uint32 const bow = 922250;
        uint8 const B = NULL_SLOT, MH = EQUIPMENT_SLOT_MAINHAND, OH = EQUIPMENT_SLOT_OFFHAND, RG = EQUIPMENT_SLOT_RANGED;
        switch (cls)
        {
            case CLASS_WARRIOR:      return { {W(0), MH}, {W(2), B}, {W(7), B}, {acc, B}, {bow, RG} };          // arms 2H sword; fury Titan's Grip + 2H axe; prot 1H sword + shield; bow
            case CLASS_PALADIN:      return { {W(0), MH}, {W(6), B}, {W(7), B}, {acc, B}, {R(1), RG} };       // ret 2H sword; holy 1H mace + shield; prot 1H sword + shield; libram
            case CLASS_DEATH_KNIGHT: return { {W(0), MH}, {W(7), B}, {W(8), B}, {R(3), RG} };                 // blood/unholy 2H sword; frost 1H sword + 1H axe; sigil
            case CLASS_ROGUE:        return { {W(3), MH}, {W(3), OH}, {W(7), B}, {W(8), B}, {bow, RG} };        // assassination/sub 2 daggers; combat 1H sword + 1H axe; bow
            case CLASS_HUNTER:       return { {W(10), RG}, {W(2), MH} };                                         // bow + 2H axe (stat stick)
            case CLASS_SHAMAN:       return { {W(4), MH}, {acc, OH}, {W(8), B}, {W(8), B}, {R(0), RG} };      // ele/resto main-hand mace + shield; enh 2x 1H axe; totem
            case CLASS_DRUID:        return { {W(5), MH}, {W(1), B}, {R(2), RG} };                             // balance/resto staff; feral 2H mace; idol
            default:                 return { {W(9), MH}, {wand, RG} };                                          // priest / mage / warlock: staff + wand
        }
    }

    void Send(Player* p, uint8 level)
    {
        uint8 cls = p->getClass();
        uint8 vip = std::min<uint8>(level, 5);
        uint32 tier = ArmorTier(level);   // VIP1 -> vip8 ... VIP5 -> vip12, VIP6 -> vip14
        std::vector<uint32> items;
        for (uint32 slot = 0; slot < 8; ++slot)
            items.push_back(920000 + tier * 100 + (slot < 5 ? SetIndex(cls) : OffSetIndex(p)) * 10 + slot);
        std::vector<std::pair<uint32, uint32>> stacks;
        stacks.push_back({ 920021 + (vip - 1), 1 });
        CharacterDatabaseTransaction trans = CharacterDatabase.BeginTransaction();
        {
            MailDraft draft(Acore::StringFormat("VIP{} credentials", level), "Trade this at the VIP Gear Preview for the weapon you want.");
            for (auto const& [id, count] : stacks)
                if (sObjectMgr->GetItemTemplate(id))
                    if (Item* it = Item::CreateItem(id, count, p))
                    {
                        it->SaveToDB(trans);
                        draft.AddItem(it);
                    }
            draft.SendMailTo(trans, MailReceiver(p, p->GetGUID().GetCounter()), MailSender(MAIL_NORMAL, 0, MAIL_STATIONERY_GM));
        }
        for (size_t i = 0; i < items.size(); i += MAX_MAIL_ITEMS)
        {
            MailDraft draft(Acore::StringFormat("VIP{} package", level), "Thank you for supporting AMDWoW. Your VIP items are attached.");
            for (size_t j = i; j < items.size() && j < i + MAX_MAIL_ITEMS; ++j)
                if (sObjectMgr->GetItemTemplate(items[j]))
                    if (Item* it = Item::CreateItem(items[j], 1, p))
                    {
                        it->SaveToDB(trans);
                        draft.AddItem(it);
                    }
            draft.SendMailTo(trans, MailReceiver(p, p->GetGUID().GetCounter()), MailSender(MAIL_NORMAL, 0, MAIL_STATIONERY_GM));
        }
        trans->Append("INSERT INTO amdwow_wp_point (guid, points) VALUES ({}, {}) ON DUPLICATE KEY UPDATE points = points + {}", p->GetGUID().GetCounter(), 100 * level, 100 * level);
        trans->Append("INSERT IGNORE INTO amdwow_vip_package_char (guid, level) VALUES ({}, {})", p->GetGUID().GetCounter(), level);
        CharacterDatabase.CommitTransaction(trans);
    }

    uint8 SendVipPackage(Player* p)
    {
        uint32 guid = p->GetGUID().GetCounter();
        uint8 vip = GetCharVip(guid);
        if (!vip)
            return 0;
        if (CharacterDatabase.Query("SELECT 1 FROM amdwow_vip_package_char WHERE guid={} AND level={}", guid, vip))
            return 0;
        // marked sent synchronously first (Send's own row is in an async transaction): a fast second click found no row and sent it again
        CharacterDatabase.DirectExecute("INSERT IGNORE INTO amdwow_vip_package_char (guid, level) VALUES ({}, {})", guid, vip);
        Send(p, vip);
        for (uint8 lvl = 1; lvl < vip; ++lvl)
            CharacterDatabase.Execute("INSERT IGNORE INTO amdwow_vip_package_char (guid, level) VALUES ({}, {})", guid, lvl);
        return vip;
    }
}

// Grants (characters.amdwow_grant): what a donation, vote or GM gift gives an account. The original recorded these on
// amdwow.com and the player collected them in game with the Gem's red [Get items online] (xfire 2a4ada 3:58, 2fbba3 0:50). Here a GM writes them
// (.grant vip/item/wp/vote <character>), or a shop script inserts the row (account, kind, value, count). No player command: VIP status applies at the next login,
// items/WP/vote tokens come with [Get items online].
namespace Grants
{
    constexpr uint32 VOTE_TOKEN = 924950;   // "VOTE REWARD" (news Mar 2009: a vote gave a "VOTE REWARD" item collected in game)

    std::string KindName(std::string const& k, uint32 value, uint32 count)
    {
        if (k == "vip")  return Acore::StringFormat("VIP{}", value);
        if (k == "wp")   return Acore::StringFormat("{} WP.point", value);
        if (k == "vote") return Acore::StringFormat("{} VOTE REWARD", value);
        ItemTemplate const* t = sObjectMgr->GetItemTemplate(value);
        return Acore::StringFormat("{} x{}", t ? t->Name1 : std::to_string(value), count);
    }

    void ApplyVipOnLogin(Player* p)
    {
        uint32 account = p->GetSession()->GetAccountId();
        // Only grants for THIS character or for no character (guid NULL: GM .grant / old rows). The original donation form asked for the
        // character ("You must use the CHAR which you enter to get the Rewards", mybest.damagewow.com/donaters.php 2012; pvp.amdwow.com/pay 2009).
        uint32 guid = p->GetGUID().GetCounter();
        QueryResult r = CharacterDatabase.Query("SELECT MAX(value) FROM amdwow_grant WHERE account={} AND (guid IS NULL OR guid={}) AND kind='vip' AND collected_at IS NULL", account, guid);
        if (!r || r->Fetch()[0].IsNull())
            return;
        uint8 vipTo = uint8(std::min<uint32>(r->Fetch()[0].Get<uint32>(), VIP_MAX));
        CharacterDatabase.DirectExecute("UPDATE amdwow_grant SET collected_at = NOW(), collected_guid = {} WHERE account={} AND (guid IS NULL OR guid={}) AND kind='vip' AND collected_at IS NULL",
                                        guid, account, guid);
        BuyVip(account, p->GetGUID().GetCounter(), vipTo);   // for this character; the account only ever goes up
        uint8 acc = GetVipLevel(p);
        ChatHandler(p->GetSession()).PSendSysMessage("|cff{}{} has VIP{}{}. Open the Gem and click [Get items online] to get the VIP{} items.|r",
                                                     VipColour(acc), p->GetName(), vipTo, acc > vipTo ? Acore::StringFormat(" (your account stays VIP{})", acc) : "", vipTo);
    }

    // [Get items online]: collects every open grant of the account. Returns the number collected.
    uint32 Collect(Player* p)
    {
        uint32 account = p->GetSession()->GetAccountId();
        QueryResult r = CharacterDatabase.Query("SELECT id, kind, value, count FROM amdwow_grant WHERE account={} AND (guid IS NULL OR guid={}) AND collected_at IS NULL ORDER BY id",
                                                account, p->GetGUID().GetCounter());   // a website purchase names its character (see ApplyVipOnLogin)
        if (!r)
            return 0;
        std::vector<std::pair<uint32, uint32>> stacks;   // item, count
        std::vector<uint32> ids;
        uint32 wp = 0;
        uint8 vipTo = 0;
        do
        {
            Field* f = r->Fetch();
            uint32 id = f[0].Get<uint32>(); std::string kind = f[1].Get<std::string>(); uint32 value = f[2].Get<uint32>(), count = f[3].Get<uint32>();
            if (kind == "vip") vipTo = std::max<uint8>(vipTo, uint8(std::min<uint32>(value, VIP_MAX)));
            else if (kind == "wp") wp += value;
            else if (kind == "vote") stacks.emplace_back(VOTE_TOKEN, value);
            else if (sObjectMgr->GetItemTemplate(value)) stacks.emplace_back(value, std::max<uint32>(count, 1));
            else { LOG_ERROR("module", "amdwow_grant {}: item {} does not exist, left uncollected", id, value); continue; }
            ids.push_back(id);
            ChatHandler(p->GetSession()).PSendSysMessage("|cff00ff00Received: {}|r", KindName(kind, value, count));
        } while (r->NextRow());
        if (ids.empty())
            return 0;

        std::string idList;
        for (uint32 id : ids) idList += (idList.empty() ? "" : ",") + std::to_string(id);
        // marked collected synchronously BEFORE anything is made: with the mark inside the async transaction below, a second click
        // before it committed read the same rows and mailed everything twice
        CharacterDatabase.DirectExecute("UPDATE amdwow_grant SET collected_at = NOW(), collected_guid = {} WHERE id IN ({}) AND collected_at IS NULL", p->GetGUID().GetCounter(), idList);
        CharacterDatabaseTransaction trans = CharacterDatabase.BeginTransaction();
        std::vector<Item*> made;
        for (auto const& [entry, total] : stacks)
        {
            ItemTemplate const* t = sObjectMgr->GetItemTemplate(entry);
            uint32 maxStack = std::max<uint32>(t->GetMaxStackSize(), 1);
            for (uint32 left = total; left; )
            {
                uint32 n = std::min(left, maxStack);
                if (Item* it = Item::CreateItem(entry, n, p)) { it->SaveToDB(trans); made.push_back(it); }
                left -= n;
            }
        }
        for (size_t i = 0; i < made.size(); i += MAX_MAIL_ITEMS)
        {
            MailDraft draft("Get items online", "Thank you for supporting AMDWoW. Your items are attached.");
            for (size_t j = i; j < made.size() && j < i + MAX_MAIL_ITEMS; ++j)
                draft.AddItem(made[j]);
            draft.SendMailTo(trans, MailReceiver(p, p->GetGUID().GetCounter()), MailSender(MAIL_NORMAL, 0, MAIL_STATIONERY_GM));
        }
        if (wp)
            trans->Append("INSERT INTO amdwow_wp_point (guid, points) VALUES ({}, {}) ON DUPLICATE KEY UPDATE points = points + {}", p->GetGUID().GetCounter(), wp, wp);
        CharacterDatabase.CommitTransaction(trans);
        if (vipTo)
        {
            uint8 before = GetVipLevel(p);
            BuyVip(account, p->GetGUID().GetCounter(), vipTo);
            if (GetVipLevel(p) > before)
            {
                p->InitTalentForLevel();   // VIP talent bonus
                ChatHandler(p->GetSession()).PSendSysMessage("|cff{}Your account is now VIP{}.|r", VipColour(vipTo), vipTo);
            }
        }
        return uint32(ids.size());
    }

}

namespace Package
{
    // [Get items online]: open grants (donations, votes, GM gifts), then the VIP package of the account's level if it was not sent yet
    void Claim(Player* p)
    {
        uint32 got = Grants::Collect(p);
        uint8 pkg = SendVipPackage(p);
        if (pkg)
            ChatHandler(p->GetSession()).PSendSysMessage("|cff00ff00Your VIP{} package was sent to your mailbox, plus {} WP.point.|r", pkg, 100 * pkg);
        else if (got)
            ChatHandler(p->GetSession()).SendSysMessage("|cff00ff00Items were sent to your mailbox.|r");
        else if (GetCharVip(p->GetGUID().GetCounter()))
            ChatHandler(p->GetSession()).SendSysMessage("This character has already received the items of its VIP level.");
        else if (GetVipLevel(p))
            ChatHandler(p->GetSession()).SendSysMessage("No VIP package was bought for this character. Your account's VIP status still counts here.");
        else
            Red(p, "You have no items waiting.");
    }
}

// .vip : show your VIP level. .vip set <character> <1-6> (GM): a VIP purchase for that character (account only goes up). .vip setaccount <character> <0-6>: exact account level.
class amdwow_vip_commandscript : public CommandScript
{
public:
    amdwow_vip_commandscript() : CommandScript("amdwow_vip_commandscript") { }

    ChatCommandTable GetCommands() const override
    {
        static ChatCommandTable vipTable = {
            { "set",  HandleVipSet,  SEC_GAMEMASTER, Console::Yes },
            { "setaccount", HandleVipSetAccount, SEC_GAMEMASTER, Console::Yes },
            { "kit",  HandleVipKit,  SEC_GAMEMASTER, Console::No },
            { "",     HandleVipShow, SEC_PLAYER,     Console::No },
        };
        static ChatCommandTable wpTable = {
            { "add", HandleWpAdd,  SEC_GAMEMASTER, Console::Yes },
            { "",    HandleWpShow, SEC_PLAYER,     Console::No },
        };
        static ChatCommandTable grantTable = {
            { "vip",  HandleGrantVip,  SEC_GAMEMASTER, Console::Yes },
            { "item", HandleGrantItem, SEC_GAMEMASTER, Console::Yes },
            { "wp",   HandleGrantWp,   SEC_GAMEMASTER, Console::Yes },
            { "vote", HandleGrantVote, SEC_GAMEMASTER, Console::Yes },
            { "list", HandleGrantList, SEC_GAMEMASTER, Console::Yes },
        };
        static ChatCommandTable root = { { "vip", vipTable }, { "wppoint", wpTable }, { "grant", grantTable } };   // ".wp" is the core waypoint command
        return root;
    }

    // ---- grants (namespace Grants above): .grant vip|item|wp|vote <character> ..., .grant list <character>. No player command: VIP applies at the next login, the rest via [Get items online]
    static std::string Who(ChatHandler* handler)
    {
        return handler->GetSession() ? handler->GetSession()->GetPlayerName() : std::string("console");
    }
    static bool AddGrant(ChatHandler* handler, PlayerIdentifier const& target, char const* kind, uint32 value, uint32 count)
    {
        uint32 account = sCharacterCache->GetCharacterAccountIdByGuid(target.GetGUID());
        if (!account)
        {
            handler->SendSysMessage("Character not found.");
            return true;
        }
        CharacterDatabase.DirectExecute("INSERT INTO amdwow_grant (account, kind, value, count, created_by) VALUES ({}, '{}', {}, {}, '{}')",
                                        account, kind, value, count, Who(handler));
        handler->PSendSysMessage("Granted {} to the account of {}. They collect it with the Gem's [Get items online].",
                                 Grants::KindName(kind, value, count), target.GetName());
        if (Player* p = target.GetConnectedPlayer())
            ChatHandler(p->GetSession()).SendSysMessage(std::string(kind) == "vip"
                ? "|cff00ff00Your VIP status is ready: log out and log in again to get it.|r"
                : "|cff00ff00You have items waiting: open the Gem and click [Get items online].|r");
        return true;
    }
    static bool HandleGrantVip(ChatHandler* handler, PlayerIdentifier target, uint8 level)
    {
        if (level < 1 || level > VIP_MAX) { handler->PSendSysMessage("VIP level must be 1-{}.", VIP_MAX); return true; }
        return AddGrant(handler, target, "vip", level, 1);
    }
    static bool HandleGrantItem(ChatHandler* handler, PlayerIdentifier target, uint32 item, Optional<uint32> count)
    {
        if (!sObjectMgr->GetItemTemplate(item)) { handler->PSendSysMessage("Item {} does not exist.", item); return true; }
        return AddGrant(handler, target, "item", item, std::max<uint32>(count.value_or(1), 1));
    }
    static bool HandleGrantWp(ChatHandler* handler, PlayerIdentifier target, uint32 amount)
    {
        return AddGrant(handler, target, "wp", amount, 1);
    }
    static bool HandleGrantVote(ChatHandler* handler, PlayerIdentifier target, Optional<uint32> count)
    {
        return AddGrant(handler, target, "vote", std::max<uint32>(count.value_or(1), 1), 1);
    }
    static bool HandleGrantList(ChatHandler* handler, PlayerIdentifier target)
    {
        uint32 account = sCharacterCache->GetCharacterAccountIdByGuid(target.GetGUID());
        QueryResult r = CharacterDatabase.Query("SELECT kind, value, count, created_by, created_at FROM amdwow_grant WHERE account={} AND collected_at IS NULL ORDER BY id", account);
        if (!r) { handler->PSendSysMessage("Nothing waiting for the account of {}.", target.GetName()); return true; }
        handler->PSendSysMessage("Waiting for the account of {}:", target.GetName());
        do
        {
            Field* f = r->Fetch();
            handler->PSendSysMessage("  {} (by {}, {})", Grants::KindName(f[0].Get<std::string>(), f[1].Get<uint32>(), f[2].Get<uint32>()),
                                     f[3].Get<std::string>(), f[4].Get<std::string>());
        } while (r->NextRow());
        return true;
    }
    static bool HandleVipShow(ChatHandler* handler)
    {
        Player* p = handler->GetSession()->GetPlayer();
        uint8 v = GetVipLevel(p);
        if (v)
            handler->PSendSysMessage("Your account is |cff{}VIP{}|r.", VipColour(v), v);
        else
            handler->SendSysMessage("Your account has no VIP status.");
        if (uint8 c = GetCharVip(p->GetGUID().GetCounter()))
            handler->PSendSysMessage("VIP bought for this character: VIP{} (its package comes from the Gem's [Get items online]).", c);
        return true;
    }

    // .vip kit <1-6> (GM): puts the VIP-level gear on the selected player (or you): class armor set for that tier (VIP n -> vip n+7,
    // VIP6 -> vip14), the class weapon of that tier, vip n jewelry (neck, trinket, ring, band, class cloak) and the vip tabard.
    // Items already worn in those slots are moved to the bags (or mailed if the bags are full); nothing is deleted.
    static void EquipForced(Player* p, uint32 id, uint8 slot)
    {
        ItemTemplate const* proto = sObjectMgr->GetItemTemplate(id);
        if (!proto) return;
        if (slot == NULL_SLOT) slot = p->FindEquipSlot(proto, NULL_SLOT, true);
        if (slot == NULL_SLOT) { p->StoreNewItemInBestSlots(id, 1); return; }
        if (Item* old = p->GetItemByPos(INVENTORY_SLOT_BAG_0, slot))
        {
            ItemPosCountVec dest;
            if (p->CanStoreItem(NULL_BAG, NULL_SLOT, dest, old, false) == EQUIP_ERR_OK)
            {
                p->RemoveItem(INVENTORY_SLOT_BAG_0, slot, true);
                p->StoreItem(dest, old, true);
            }
            else
            {
                p->RemoveItem(INVENTORY_SLOT_BAG_0, slot, true);
                CharacterDatabaseTransaction trans = CharacterDatabase.BeginTransaction();
                old->DeleteFromInventoryDB(trans);
                old->SaveToDB(trans);
                MailDraft("Unequipped item", "Your bags were full.").AddItem(old).SendMailTo(trans, MailReceiver(p, p->GetGUID().GetCounter()), MailSender(MAIL_NORMAL, 0, MAIL_STATIONERY_GM));
                CharacterDatabase.CommitTransaction(trans);
            }
        }
        uint16 pos = (INVENTORY_SLOT_BAG_0 << 8) | slot;
        if (!p->EquipNewItem(pos, id, true))
            p->StoreNewItemInBestSlots(id, 1);
        p->UpdateTitansGrip();   // EquipNewItem leaves it to its caller
    }

    static bool HandleVipKit(ChatHandler* handler, uint8 level)
    {
        Player* p = handler->getSelectedPlayerOrSelf();
        if (!p || level < 1 || level > VIP_MAX)
        {
            handler->SendSysMessage("Usage: .vip kit <1-6> (select a player, or yourself)");
            return true;
        }
        uint8 cls = p->getClass();
        uint32 tier = Package::ArmorTier(level);
        uint8 const armorSlot[8] = { EQUIPMENT_SLOT_HEAD, EQUIPMENT_SLOT_SHOULDERS, EQUIPMENT_SLOT_CHEST, EQUIPMENT_SLOT_HANDS,
                                     EQUIPMENT_SLOT_LEGS, EQUIPMENT_SLOT_WAIST, EQUIPMENT_SLOT_FEET, EQUIPMENT_SLOT_WRISTS };
        for (uint32 s = 0; s < 8; ++s)
            EquipForced(p, 920000 + tier * 100 + (s < 5 ? Package::SetIndex(cls) : Package::OffSetIndex(p)) * 10 + s, armorSlot[s]);
        for (auto const& [id, slot] : Package::WeaponKit(cls, level))
        {
            if (slot == NULL_SLOT) p->StoreNewItemInBestSlots(id, 1);
            else EquipForced(p, id, slot);
        }
        uint32 j = 921500 + level * 10;   // jewelry lines: 0 neck, 1 card, 2 ring, 3 band, 4 caster cloak, 5 melee cloak
        EquipForced(p, j + 0, EQUIPMENT_SLOT_NECK);
        EquipForced(p, j + 1, EQUIPMENT_SLOT_TRINKET1);
        EquipForced(p, j + 1, EQUIPMENT_SLOT_TRINKET2);   // two Bad man cards (not Unique)
        EquipForced(p, j + 2, EQUIPMENT_SLOT_FINGER1);
        EquipForced(p, j + 3, EQUIPMENT_SLOT_FINGER2);
        bool melee = cls == CLASS_WARRIOR || cls == CLASS_ROGUE || cls == CLASS_DEATH_KNIGHT || cls == CLASS_HUNTER;
        EquipForced(p, j + (melee ? 5 : 4), EQUIPMENT_SLOT_BACK);
        EquipForced(p, 910101, EQUIPMENT_SLOT_TABARD);
        handler->PSendSysMessage("VIP{} gear put on {} (vip{} armor). Use .vip set {} {} for the VIP status itself.", level, p->GetName(), tier, p->GetName(), level);
        return true;
    }

    // .wppoint : your WP.point balance. .wppoint add <character> <amount> (GM, negative takes points away)
    static bool HandleWpShow(ChatHandler* handler)
    {
        handler->PSendSysMessage("You have {} WP.point.", GetWp(handler->GetSession()->GetPlayer()));
        return true;
    }
    static bool HandleWpAdd(ChatHandler* handler, PlayerIdentifier target, int32 amount)
    {
        uint32 g = target.GetGUID().GetCounter();
        CharacterDatabase.DirectExecute("INSERT INTO amdwow_wp_point (guid, points) VALUES ({}, GREATEST(0, {})) ON DUPLICATE KEY UPDATE points = GREATEST(0, CAST(points AS SIGNED) + {})", g, amount, amount);
        uint32 now = 0;
        if (QueryResult r = CharacterDatabase.Query("SELECT points FROM amdwow_wp_point WHERE guid={}", g))
            now = r->Fetch()[0].Get<uint32>();
        handler->PSendSysMessage("{} now has {} WP.point.", target.GetName(), now);
        return true;
    }

    static bool HandleVipSet(ChatHandler* handler, PlayerIdentifier target, uint8 level)
    {
        if (level < 1 || level > VIP_MAX)
        {
            handler->PSendSysMessage("VIP level must be 1-{}. To change the account level itself use .vip setaccount <character> <0-{}>.", VIP_MAX, VIP_MAX);
            return true;
        }
        uint32 account = sCharacterCache->GetCharacterAccountIdByGuid(target.GetGUID());
        if (!account)
        {
            handler->SendSysMessage("Character not found.");
            return true;
        }
        uint8 before = vipByAccount.count(account) ? vipByAccount[account] : LoadVip(account);
        BuyVip(account, target.GetGUID().GetCounter(), level);
        uint8 now = vipByAccount[account];
        handler->PSendSysMessage("{} has VIP{} (package on the Gem's [Get items online]). Account: VIP{}{}.", target.GetName(), GetCharVip(target.GetGUID().GetCounter()),
                                 now, now > before ? Acore::StringFormat(" (was VIP{})", before) : " (unchanged)");
        if (Player* p = target.GetConnectedPlayer())
        {
            if (now > before)
                p->InitTalentForLevel();   // VIP talent bonus
            ChatHandler(p->GetSession()).PSendSysMessage("|cff{}You have VIP{} on this character. Open the Gem and click [Get items online] for its items.|r", VipColour(now), level);
        }
        return true;
    }

    // .vip setaccount <character> <0-6> (GM fix): sets the ACCOUNT's VIP status exactly, also lower. Per-character purchases above it are capped.
    static bool HandleVipSetAccount(ChatHandler* handler, PlayerIdentifier target, uint8 level)
    {
        if (level > VIP_MAX)
        {
            handler->PSendSysMessage("VIP level must be 0-{}.", VIP_MAX);
            return true;
        }
        uint32 account = sCharacterCache->GetCharacterAccountIdByGuid(target.GetGUID());
        if (!account)
        {
            handler->SendSysMessage("Character not found.");
            return true;
        }
        SetVipLevel(account, level);
        CharacterDatabase.DirectExecute("UPDATE amdwow_vip_char v JOIN characters c ON c.guid = v.guid SET v.level = {} WHERE c.account = {} AND v.level > {}", level, account, level);
        handler->PSendSysMessage("Account of {} is now VIP{}.", target.GetName(), level);
        if (Player* p = target.GetConnectedPlayer())
        {
            p->InitTalentForLevel();   // VIP talent bonus
            ChatHandler(p->GetSession()).PSendSysMessage("Your account is now |cff{}VIP{}|r.", VipColour(level), level);
        }
        return true;
    }
};

// WP Weapon Shop (900016) "[disposable items]" vanish at logout: forum t9318 (Dec 2009, staff reply), "Disposable / One Time Use /
// Disappear on Logout"; the item text itself says "One-time items". Removed from bags, equipped slots and bank at logout, and again at
// login in case the server stopped before a clean logout. Not covered: copies sitting in mail, the auction house or a guild bank.
namespace Disposable
{
    std::vector<uint32> const& Items()
    {
        static std::vector<uint32> items;
        static bool loaded = false;
        if (!loaded)
        {
            loaded = true;
            if (QueryResult r = WorldDatabase.Query("SELECT DISTINCT v.item FROM npc_vendor v JOIN item_template i ON i.entry = v.item "
                    "WHERE v.entry = 900016 AND i.name LIKE '%[disposable items]%'"))
                do items.push_back(r->Fetch()[0].Get<uint32>()); while (r->NextRow());
        }
        return items;
    }
    void Remove(Player* p, bool update)
    {
        for (uint32 entry : Items())
            if (uint32 n = p->GetItemCount(entry, true))
                p->DestroyItemCount(entry, n, update);
    }
}

// The upgrade purchase decided in OnPlayerBeforeBuyItemFromVendor and paid in OnPlayerBeforeStoreOrEquipNewItem (see amdwow_vip_player).
// At namespace scope: a nested struct with default member initializers can't be used by a static member of the same class.
namespace VipBuy
{
    struct PendingCost { ObjectGuid player; uint32 item = 0; uint32 credential = 0; Recipe const* recipe = nullptr; };
    thread_local PendingCost pending;

    // "<tier> weapon change credential" (920021 vip4 .. 920025 GOLD'S) that pays for one package weapon (922000 + tier * 20 ..); 0 for any other item
    uint32 PackageCredential(uint32 item)
    {
        return item >= 922000 && item <= 922099 ? 920021 + (item - 922000) / 20 : 0;
    }
}

class amdwow_vip_player : public PlayerScript
{
public:
    amdwow_vip_player() : PlayerScript("amdwow_vip_player", {
        PLAYERHOOK_ON_LOGIN, PLAYERHOOK_ON_BEFORE_SEND_CHAT_MESSAGE, PLAYERHOOK_ON_CALCULATE_TALENTS_POINTS,
        PLAYERHOOK_ON_VICTIM_REWARD_AFTER, PLAYERHOOK_CAN_EQUIP_ITEM, PLAYERHOOK_ON_BEFORE_BUY_ITEM_FROM_VENDOR, PLAYERHOOK_ON_SEND_LIST_INVENTORY, PLAYERHOOK_CAN_PLAYER_USE_GUILD_CHAT,
        PLAYERHOOK_CAN_PLAYER_USE_CHAT, PLAYERHOOK_CAN_PLAYER_USE_PRIVATE_CHAT,
        PLAYERHOOK_ON_BEFORE_STORE_OR_EQUIP_NEW_ITEM, PLAYERHOOK_ON_AFTER_STORE_OR_EQUIP_NEW_ITEM, PLAYERHOOK_ON_BEFORE_LOGOUT }) { }

    // The cost of an upgrade is checked in OnPlayerBeforeBuyItemFromVendor but only TAKEN in OnPlayerBeforeStoreOrEquipNewItem,
    // which the core calls after all of its own checks passed (bags, money, vendor, range, alive). Taking it in the first hook
    // lost the materials/WP whenever the purchase then failed, e.g. with full bags.
    // Both hooks run in the same Player::BuyItemFromVendorSlot call on the same thread, so a thread_local carries the decision
    // (VipBuy::pending, declared above the class).

    // update must be true: with false, Player::DestroyItem keeps the item in the world but marks it ITEM_REMOVED, and the logout
    // save then deletes it and the server aborts ("Object::~Object - Item deleted but still in world").
    // The player is still in the world here, so the normal removal path works.
    void OnPlayerBeforeLogout(Player* player) override { Disposable::Remove(player, true); }

    void OnPlayerLogin(Player* player) override
    {
        bool bot = Amdwow::Bots::IsBot(player);
        if (!bot)
            LoadVip(player->GetSession()->GetAccountId());
        Disposable::Remove(player, true);
        if (!bot)
            Grants::ApplyVipOnLogin(player);   // a bought/granted VIP arrives here, no command (SetVipLevel updates the cache)
        uint8 v = GetVipLevel(player);
        player->InitTalentForLevel();
        if (!v)
            return;
        std::string line = Acore::StringFormat("Welcome |cff{}[{}]|r|cff{}(VIP{})|r entered the World of Warcraft.", LOGIN_NAME_COL[v], player->GetName(), LOGIN_TAG_COL[v], v);
        ChatHandler(player->GetSession()).SendGlobalSysMessage(line.c_str());
    }

    void OnPlayerBeforeSendChatMessage(Player* player, uint32& type, uint32& lang, std::string& msg) override
    {
        if (lang == LANG_ADDON || msg.empty())
            return;
        Colour(player, type, msg);
        // "/o" was the server-wide chat on the original: many players from different guilds (and none) talk in [Officer] in every 2011-12 video
        // (iZcW 9:40 Aboowtroll/Immaculate/Band/Kaneezz, YjZK 0:37 Mcclovme, iZcW 11:03 Trivi). Everyone online receives it; the guild
        // officer broadcast itself is suppressed in OnPlayerCanUseChat below.
        if (type == CHAT_MSG_OFFICER)
        {
            WorldPacket data;
            ChatHandler::BuildChatPacket(data, CHAT_MSG_OFFICER, LANG_UNIVERSAL, player, nullptr, msg);
            sWorldSessionMgr->SendGlobalMessage(&data);
        }
    }

    bool OnPlayerCanUseChat(Player* player, uint32 type, uint32 lang, std::string& msg, Guild* /*guild*/) override
    {
        BotColour(player, type, lang, msg);
        return type != CHAT_MSG_OFFICER;   // already sent to everyone
    }

    bool OnPlayerCanUseChat(Player* player, uint32 type, uint32 lang, std::string& msg) override
    {
        BotColour(player, type, lang, msg);
        return true;
    }
    bool OnPlayerCanUseChat(Player* player, uint32 type, uint32 lang, std::string& msg, Player* /*receiver*/) override
    {
        BotColour(player, type, lang, msg);
        return true;
    }

    static void BotColour(Player* player, uint32 type, uint32 lang, std::string& msg)
    {
        if (lang == LANG_ADDON || msg.empty() || !Bots::IsBot(player) || msg.starts_with("|cff"))
            return;   // real players are coloured in OnPlayerBeforeSendChatMessage
        Colour(player, type, msg);
    }
public:
    static void ColourForBot(Player* player, uint32 type, std::string& msg) { BotColour(player, type, LANG_UNIVERSAL, msg); }
private:

    static void Colour(Player* player, uint32 type, std::string& msg)
    {
        uint8 v = GetVipLevel(player);
        if (!v)
            v = Bots::ChatVipLevel(player);
        if (!v)
            return;
        switch (type)
        {
            case CHAT_MSG_SAY: case CHAT_MSG_YELL: case CHAT_MSG_PARTY: case CHAT_MSG_PARTY_LEADER: case CHAT_MSG_RAID: case CHAT_MSG_RAID_LEADER:
            case CHAT_MSG_RAID_WARNING: case CHAT_MSG_GUILD: case CHAT_MSG_OFFICER: case CHAT_MSG_CHANNEL: case CHAT_MSG_BATTLEGROUND: case CHAT_MSG_BATTLEGROUND_LEADER:
            case CHAT_MSG_WHISPER:
                break;
            default:
                return;   // emotes keep their colour
        }
        if (msg.size() + 12 > 255)
            return;
        msg = "|cff" + std::string(TEXT_COL[v]) + msg + "|r";
    }

    void OnPlayerCalculateTalentsPoints(Player const* player, uint32& points) override
    {
        if (player->GetLevel() >= 10)
            points += TALENT_BONUS[std::max(GetVipLevel(player), Amdwow::Bots::TalentVipLevel(player))];
    }

    void OnPlayerVictimRewardAfter(Player* player, Player* /*victim*/, uint32& /*title*/, int32& /*rank*/, float& honor) override
    {
        honor *= HONOR_MULT[GetVipLevel(player)];
    }

    // VIP update (900017) and vip items Shopping Center (900018) show one list per class (905100+class / 905200+class):
    // a vendor window holds at most 150 entries, and the original also showed each class only its own pages.
    void OnPlayerSendListInventory(Player* player, ObjectGuid vendorGuid, uint32& vendorEntry) override
    {
        PickList(player, vendorGuid, vendorEntry);
        // re-send the recipe items' tooltip text coloured for this player (the client updates its item cache from an unsolicited response)
        if (VendorItemData const* items = sObjectMgr->GetNpcVendorItemList(vendorEntry ? vendorEntry : vendorGuid.GetEntry()))
        {
            if (!itemsLoaded) LoadItems();
            for (VendorItem const* vi : items->m_items)
                if (vi && recipes.count(vi->item))
                    player->GetSession()->SendItemQueryResponse(vi->item);
        }
    }

    void PickList(Player* player, ObjectGuid vendorGuid, uint32& vendorEntry)
    {
        if (vendorEntry >= 905401 && vendorEntry <= 905406)   // VIP Gear Preview "Donate VipN Set and Weps display": the viewer's class list
        {
            vendorEntry = 906000 + (vendorEntry - 905400) * 20 + player->getClass();
            return;
        }
        if (vendorEntry)
            return;
        if (vendorGuid.GetEntry() == 900017)
            vendorEntry = 905100 + player->getClass();
        else if (vendorGuid.GetEntry() == 900018)
            vendorEntry = 905200 + player->getClass();
        else if (vendorGuid.GetEntry() == 900040 || vendorGuid.GetEntry() == 900041)
        {
            bool horde = vendorGuid.GetEntry() == 900040;
            uint32 merged = (horde ? 905380 : 905440) + player->getClass();
            VendorItemData const* m = sObjectMgr->GetNpcVendorItemList(merged);
            vendorEntry = (m && !m->Empty()) ? merged : (horde ? 905300 : 905320) + player->getClass();
        }
        else if (vendorGuid.GetEntry() == 900098)   // Extreme T9 upgrade--Tribal: $$Extreme..$$$$$$$$$Extreme, Horde names
            vendorEntry = 905340 + player->getClass();
        else if (vendorGuid.GetEntry() == 900099)   // Extreme T9 upgrade --Alliance: the same tiers, Alliance names
            vendorEntry = 905360 + player->getClass();
        else if (vendorGuid.GetEntry() == 900019)   // Strengthen T10 gears Vendor
            vendorEntry = 905600 + player->getClass();
        else if (vendorGuid.GetEntry() == 900046)   // Upgrade equipment: the $$$..$$$$$$ Extreme T7 ladder of the viewer's class
            vendorEntry = 905700 + player->getClass();
    }

    bool OnPlayerCanEquipItem(Player* player, uint8 /*slot*/, uint16& /*dest*/, Item* item, bool /*swap*/, bool notLoading) override
    {
        if (!notLoading || !item)
            return true;
        if (Amdwow::Bots::IsBot(player))   // (by session, not by account name alone) playerbots wear their VIP kit without VIP status (amdwow_bots.cpp)
            return true;
        uint8 need = ItemNeedVip(item->GetEntry());
        if (need <= GetVipLevel(player))
            return true;
        uint32 inv = item->GetTemplate()->InventoryType;
        if (inv == INVTYPE_CLOAK || inv == INVTYPE_TABARD)
            return true;
        Red(player, Acore::StringFormat("You have to get vip{} status to wear this item.", need));
        return false;
    }

    // VIP shops / VIP update: the vendor price is 0; the item needs VIP status and, for upgrades, the previous piece + materials + WP.point
    // (tooltip lines NeedItems / NeedWPpoints / NeedVIPLevel / Chance 100, iZcW 3:23-4:55).
    void OnPlayerBeforeBuyItemFromVendor(Player* player, ObjectGuid /*vendor*/, uint32 slot, uint32& item, uint8 count, uint8 /*bag*/, uint8 /*bagSlot*/) override
    {
        VipBuy::pending = VipBuy::PendingCost();   // a purchase that failed after the last check leaves nothing behind
        uint8 need = ItemNeedVip(item);
        if (!need && recipes.find(item) == recipes.end())
            return;
        if (GetVipLevel(player) < need)
        {
            Red(player, Acore::StringFormat("You need VIP{} for this item.", need));
            item = 0;
            return;
        }
        uint32 const cred = VipBuy::PackageCredential(item);
        if (count != 1 && (cred || recipes.count(item)))
        {
            Red(player, "You can only buy one at a time.");
            item = 0;
            return;
        }
        if (item >= 921570 && item <= 921589)
        {
            Red(player, "This is a donation item. Get it on the website (Buy Items).");
            item = 0;
            return;
        }
        if (item >= 921400 && item <= 921488)
        {
            Red(player, "This item comes with the VIP6 package.");
            item = 0;
            return;
        }
        if (cred && player->HasItemCount(cred, 1))
        {
            VipBuy::pending = { player->GetGUID(), item, cred, nullptr };   // taken in OnPlayerBeforeStoreOrEquipNewItem
            return;
        }
        auto it = recipes.find(item);
        if (it == recipes.end())
        {
            // A VIP item without a recipe and without a price is only on display: the GOLD'S Merciless weapons (one package credential, checked
            // above), the vip3 shield and wand (Vault of Archavon) and the vip1 weapons (Durnholde). The shop must not give them away.
            ItemTemplate const* t = sObjectMgr->GetItemTemplate(item);
            if (need && (!t || !t->BuyPrice))
            {
                ItemTemplate const* c = cred ? sObjectMgr->GetItemTemplate(cred) : nullptr;
                Red(player, c ? Acore::StringFormat("NeedItems: {} x1", c->Name1) : std::string("This item is not for sale. It drops from bosses."));
                item = 0;
            }
            return;
        }
        Recipe const& rc = it->second;
        for (int i = 0; i < RECIPE_ITEMS; ++i)
            if (rc.item[i] && !player->HasItemCount(rc.item[i], rc.count[i]))
            {
                ItemTemplate const* t = sObjectMgr->GetItemTemplate(rc.item[i]);
                Red(player, Acore::StringFormat("NeedItems: {} x{}", t ? t->Name1 : std::to_string(rc.item[i]), rc.count[i]));
                item = 0;
                return;
            }
        uint32 wp = GetWp(player);
        if (wp < rc.wp)
        {
            Red(player, Acore::StringFormat("NeedWPpoints {} (you have {})", rc.wp, wp));
            item = 0;
            return;
        }
        if (rc.honor && player->GetHonorPoints() < rc.honor)
        {
            Red(player, Acore::StringFormat("NeedHonor {} (you have {})", rc.honor, player->GetHonorPoints()));
            item = 0;
            return;
        }
        if (rc.arena && player->GetArenaPoints() < rc.arena)
        {
            Red(player, Acore::StringFormat("NeedArena {} (you have {})", rc.arena, player->GetArenaPoints()));
            item = 0;
            return;
        }
        VipBuy::pending = { player->GetGUID(), item, 0, &rc };   // all requirements met: the cost is taken once the core accepts the purchase
    }

    void OnPlayerBeforeStoreOrEquipNewItem(Player* player, uint32 /*vendorslot*/, uint32& item, uint8 /*count*/, uint8 /*bag*/, uint8 /*slot*/,
                                           ItemTemplate const* /*proto*/, Creature* /*vendor*/, VendorItem const* /*crItem*/, bool /*bStore*/) override
    {
        VipBuy::PendingCost const cost = VipBuy::pending;
        VipBuy::pending = VipBuy::PendingCost();
        if (!cost.item || cost.item != item || cost.player != player->GetGUID())
            return;
        if (cost.credential)
        {
            player->DestroyItemCount(cost.credential, 1, true);
            return;
        }
        Recipe const& rc = *cost.recipe;
        for (int i = 0; i < RECIPE_ITEMS; ++i)
            if (rc.item[i])
                player->DestroyItemCount(rc.item[i], rc.count[i], true);
        // synchronous, so the next purchase's GetWp already sees the new balance (an async UPDATE let two quick buys pass one check)
        if (rc.wp)
            CharacterDatabase.DirectExecute("UPDATE amdwow_wp_point SET points = points - {} WHERE guid = {} AND points >= {}",
                                            rc.wp, player->GetGUID().GetCounter(), rc.wp);
        if (rc.honor)
            player->ModifyHonorPoints(-int32(rc.honor));
        if (rc.arena)
            player->ModifyArenaPoints(-int32(rc.arena));
    }

    // Every purchase through the upgrade system (an amdwow_vip_item row) shows the red centre line
    // "Congratulations for successful upgrade!" (FILMED YjZK 2:41-2:44, FREE ITEMS T7: one line per piece, stacking).
    void OnPlayerAfterStoreOrEquipNewItem(Player* player, uint32 /*vendorslot*/, Item* item, uint8 /*count*/, uint8 /*bag*/, uint8 /*slot*/,
                                          ItemTemplate const* /*proto*/, Creature* /*vendor*/, VendorItem const* /*crItem*/, bool /*bStore*/) override
    {
        if (!item)
            return;
        if (!itemsLoaded) LoadItems();
        if (itemNeedVip.count(item->GetEntry()))
            ChatHandler(player->GetSession()).SendNotification(std::string_view("Congratulations for successful upgrade!"));
    }
};

namespace Gem
{
    constexpr uint32 SENDER = 0xAE;
    enum Page : uint32 { PAGE_MAIN = 0, PAGE_VIP = 1, PAGE_POINT = 2 };
    char const* const PURPLE = "3000b0";
    char const* const RED = "8b0000"; char const* const GREY = "555555";
    struct Row { char const* text; char const* col; };
    Row const MAIN[] = {
        { "[Point change gear]", PURPLE }, { "[Point change EX]", PURPLE }, { "[Point change gold]", PURPLE }, { "[Point change ]", PURPLE },
        { "[Point change grade]", PURPLE }, { "[Point send to friends ]", PURPLE }, { "[Point call friends]", PURPLE },
        { "[Get items online]", RED }, { "[Vip Service]", RED }, { "[Check recently trade]", GREY }, { "[Point account check]", GREY },
        { "[WP.point PK](OFF)", nullptr }, { "[gear fix]", nullptr } };
    constexpr uint32 MAIN_VIP_SERVICE = 8, MAIN_WP_PK = 11, MAIN_ACCOUNT_CHECK = 10;
    constexpr uint32 VIP_ACTION_COST = 10 * GOLD;
    constexpr uint8 REVIVE_MIN_VIP = 3;
    // WP PK: forum guide (amdwow.com, archived 2010-01-02): "obtained 3 integrals from player body" means "you killed a player with Open PvP
    // with WP turned on". The kill transfer (amdwow_citybattle.cpp) needs it ON for both killer and victim. Default OFF.
    bool WpPkOn(Player* p)
    {
        QueryResult r = CharacterDatabase.Query("SELECT enabled FROM amdwow_wp_pk WHERE guid={}", p->GetGUID().GetCounter());
        return r && r->Fetch()[0].Get<uint8>();
    }
    constexpr uint32 MAIN_GEAR = 0, MAIN_EX = 1, MAIN_GOLD = 2, MAIN_GRADE = 4, MAIN_SEND = 5, MAIN_CALL = 6, MAIN_TRADE_LOG = 9;
    constexpr uint32 GOLD_PER_WP = 10;
    constexpr uint32 EX_WP = 10;
    constexpr uint32 GRADE_WP = 20;
    constexpr uint32 CALL_WP = 5;
    enum PointRow : uint32 { PT_GOLD_10 = 0, PT_GOLD_50, PT_GOLD_100, PT_EX_1, PT_EX_5, PT_GRADE_1, PT_BACK = 9 };

    void WpLog(uint32 guid, int32 amount, std::string what)
    {
        CharacterDatabase.EscapeString(what);
        CharacterDatabase.Execute("INSERT INTO amdwow_wp_log (guid, amount, what) VALUES ({}, {}, '{}')", guid, amount, what);
    }
    bool SpendWp(Player* p, uint32 n, std::string const& what)
    {
        if (GetWp(p) < n)
        {
            ChatHandler(p->GetSession()).PSendSysMessage("|cffff2020You need {} WP.point, you have {}.|r", n, GetWp(p));
            return false;
        }
        CharacterDatabase.DirectExecute("UPDATE amdwow_wp_point SET points = points - {} WHERE guid = {} AND points >= {}", n, p->GetGUID().GetCounter(), n);
        WpLog(p->GetGUID().GetCounter(), -int32(n), what);
        return true;
    }

    std::string C(char const* t, char const* col) { return col ? Acore::StringFormat("|cff{}{}|r", col, t) : std::string(t); }

    void Send(Player* p, Item* item) { SendGossipMenuFor(p, 1, item->GetGUID()); }

    void ShowMain(Player* p, Item* item)
    {
        ClearGossipMenuFor(p);
        for (uint32 i = 0; i < std::size(MAIN); ++i)
        {
            std::string text = C(MAIN[i].text, MAIN[i].col);
            if (i == MAIN_WP_PK)
                text = Acore::StringFormat("[WP.point PK]({})", WpPkOn(p) ? "ON" : "OFF");
            if (i == MAIN_SEND)
                AddGossipItemFor(p, GOSSIP_ICON_CHAT, text, SENDER, PAGE_MAIN * 100 + i, "Type: character name, space, WP amount (e.g. Lopo 50)", 0, true);
            else if (i == MAIN_CALL)
                AddGossipItemFor(p, GOSSIP_ICON_CHAT, text, SENDER, PAGE_MAIN * 100 + i,
                    Acore::StringFormat("Type the name of the friend to call. Costs {} WP.point.", CALL_WP), 0, true);
            else
                AddGossipItemFor(p, GOSSIP_ICON_CHAT, text, SENDER, PAGE_MAIN * 100 + i);
        }
        Send(p, item);
    }

    void ShowPoint(Player* p, Item* item, uint32 kind)   // kind = the main row that opened it
    {
        ClearGossipMenuFor(p);
        auto add = [&](std::string const& t, uint32 r) { AddGossipItemFor(p, GOSSIP_ICON_MONEY_BAG, C(t.c_str(), PURPLE), SENDER, PAGE_POINT * 100 + r); };
        if (kind == MAIN_GOLD)
        {
            add(Acore::StringFormat("10 WP.point -> {} gold", 10 * GOLD_PER_WP), PT_GOLD_10);
            add(Acore::StringFormat("50 WP.point -> {} gold", 50 * GOLD_PER_WP), PT_GOLD_50);
            add(Acore::StringFormat("100 WP.point -> {} gold", 100 * GOLD_PER_WP), PT_GOLD_100);
        }
        else if (kind == MAIN_EX)
        {
            add(Acore::StringFormat("{} WP.point -> 10% of a level of experience", EX_WP), PT_EX_1);
            add(Acore::StringFormat("{} WP.point -> 50% of a level of experience", EX_WP * 5), PT_EX_5);
        }
        else if (kind == MAIN_GRADE)
            add(Acore::StringFormat("{} WP.point -> one level", GRADE_WP), PT_GRADE_1);
        AddGossipItemFor(p, GOSSIP_ICON_CHAT, Acore::StringFormat("You have {} WP.point", GetWp(p)), SENDER, PAGE_POINT * 100 + 10 + kind);
        AddGossipItemFor(p, GOSSIP_ICON_CHAT, "Back", SENDER, PAGE_POINT * 100 + PT_BACK);
        Send(p, item);
    }

    void PointAction(Player* p, Item* item, uint32 row)
    {
        ChatHandler h(p->GetSession());
        switch (row)
        {
            case PT_GOLD_10: case PT_GOLD_50: case PT_GOLD_100:
            {
                uint32 wp = row == PT_GOLD_10 ? 10 : row == PT_GOLD_50 ? 50 : 100;
                uint32 gold = wp * GOLD_PER_WP;
                if (p->GetMoney() + uint64(gold) * GOLD > MAX_MONEY_AMOUNT) { h.SendSysMessage("|cffff2020You cannot carry more gold.|r"); break; }
                if (!SpendWp(p, wp, Acore::StringFormat("Point change gold ({} gold)", gold))) break;
                p->ModifyMoney(int32(gold * GOLD));
                h.PSendSysMessage("|cff00ff00You get {} gold coins|r", gold);   // echoes the filmed "You get %u gold coins" string
                ShowPoint(p, item, MAIN_GOLD);
                return;
            }
            case PT_EX_1: case PT_EX_5:
            {
                if (p->GetLevel() >= sWorld->getIntConfig(CONFIG_MAX_PLAYER_LEVEL)) { h.SendSysMessage("|cffff2020You are already at the highest level.|r"); break; }
                uint32 mult = row == PT_EX_1 ? 1 : 5;
                if (!SpendWp(p, EX_WP * mult, "Point change EX")) break;
                p->GiveXP(p->GetUInt32Value(PLAYER_NEXT_LEVEL_XP) * mult / 10, nullptr);
                ShowPoint(p, item, MAIN_EX);
                return;
            }
            case PT_GRADE_1:
            {
                if (p->GetLevel() >= sWorld->getIntConfig(CONFIG_MAX_PLAYER_LEVEL)) { h.SendSysMessage("|cffff2020You are already at the highest level.|r"); break; }
                if (!SpendWp(p, GRADE_WP, Acore::StringFormat("Point change grade (level {})", p->GetLevel() + 1))) break;
                p->GiveLevel(p->GetLevel() + 1);
                p->InitTalentForLevel();
                p->SetUInt32Value(PLAYER_XP, 0);
                ShowPoint(p, item, MAIN_GRADE);
                return;
            }
            case PT_BACK: ShowMain(p, item); return;
            default:
                if (row >= 10) { ShowPoint(p, item, row - 10); return; }
                break;
        }
        CloseGossipMenuFor(p);
    }

    void ShowTradeLog(Player* p)
    {
        ChatHandler h(p->GetSession());
        QueryResult r = CharacterDatabase.Query("SELECT DATE_FORMAT(at, '%m-%d %H:%i'), amount, what FROM amdwow_wp_log WHERE guid={} ORDER BY id DESC LIMIT 10",
            p->GetGUID().GetCounter());
        if (!r) { h.SendSysMessage("You have no recent trades."); return; }
        h.SendSysMessage("|cff00ff00Recent WP.point trades:|r");
        do
        {
            Field* f = r->Fetch();
            int32 a = f[1].Get<int32>();
            h.PSendSysMessage("{}  {}{}  {}", f[0].Get<std::string>(), a > 0 ? "+" : "", a, f[2].Get<std::string>());
        } while (r->NextRow());
    }

    void SendToFriend(Player* p, std::string const& code)
    {
        ChatHandler h(p->GetSession());
        std::string name; long long amount = 0;
        {
            std::istringstream in(code);
            in >> name >> amount;
        }
        if (name.empty() || amount <= 0 || amount > 1000000 || !normalizePlayerName(name))
        {
            h.SendSysMessage("|cffff2020Type a character name and an amount, e.g. Lopo 50.|r");
            return;
        }
        CharacterCacheEntry const* e = sCharacterCache->GetCharacterCacheByName(name);
        if (!e) { h.PSendSysMessage("|cffff2020There is no character named {}.|r", name); return; }
        if (e->Guid == p->GetGUID()) { h.SendSysMessage("|cffff2020You cannot send WP.point to yourself.|r"); return; }
        uint32 n = uint32(amount);
        if (!SpendWp(p, n, "Point send to " + e->Name)) return;
        uint32 tg = e->Guid.GetCounter();
        CharacterDatabase.DirectExecute("INSERT INTO amdwow_wp_point (guid, points) VALUES ({}, {}) ON DUPLICATE KEY UPDATE points = points + {}", tg, n, n);
        WpLog(tg, int32(n), "Point from " + p->GetName());
        h.PSendSysMessage("|cff00ff00You sent {} WP.point to {}.|r", n, e->Name);
        if (Player* t = ObjectAccessor::FindConnectedPlayer(e->Guid))
            ChatHandler(t->GetSession()).PSendSysMessage("|cff00ff00{} sent you {} WP.point.|r", p->GetName(), n);
    }

    void CallFriend(Player* p, std::string code)
    {
        ChatHandler h(p->GetSession());
        code.erase(0, code.find_first_not_of(' '));
        code.erase(code.find_last_not_of(' ') + 1);
        if (code.empty() || !normalizePlayerName(code)) { h.SendSysMessage("|cffff2020Type the name of an online character.|r"); return; }
        Player* t = ObjectAccessor::FindPlayerByName(code, false);
        if (!t || !t->IsInWorld()) { h.PSendSysMessage("|cffff2020{} is not online.|r", code); return; }
        if (t == p) { h.SendSysMessage("|cffff2020You cannot call yourself.|r"); return; }
        if (t->GetTeamId() != p->GetTeamId()) { h.SendSysMessage("|cffff2020You can only call friends of your own faction.|r"); return; }
        if (p->InBattleground() || p->InArena() || t->InBattleground() || t->InArena() || p->IsInCombat() || p->GetMap()->Instanceable())
        {
            h.SendSysMessage("|cffff2020You cannot call friends here.|r");
            return;
        }
        if (!SpendWp(p, CALL_WP, "Point call " + t->GetName())) return;
        float x, y, z;
        p->GetPosition(x, y, z);
        t->SetSummonPoint(p->GetMapId(), x, y, z);
        WorldPacket data(SMSG_SUMMON_REQUEST, 8 + 4 + 4);
        data << p->GetGUID();
        data << uint32(p->GetZoneId());
        data << uint32(MAX_PLAYER_SUMMON_DELAY * IN_MILLISECONDS);
        t->SendDirectMessage(&data);
        h.PSendSysMessage("|cff00ff00You called {}.|r", t->GetName());
    }

    std::string GpsArea(Player* p)
    {
        if (QueryResult r = CharacterDatabase.Query("SELECT area FROM amdwow_gps WHERE guid={}", p->GetGUID().GetCounter()))
            if (AreaTableEntry const* a = sAreaTableStore.LookupEntry(r->Fetch()[0].Get<uint32>()))
                return a->area_name[0];
        return "";
    }

    // Change Display pool (humanoid/undead, normal rank), read once instead of ORDER BY RAND() over the table on every click.
    // Displays that crash the 3.3.5 client (empty BakeName, amdwow_displayguard.h) or are missing from its DBC are left out.
    // Item gossip runs on map threads: the pool is a function-local static built by its initializer, which C++ runs exactly once
    // even when two threads get here first at the same time (a flag + push_back here would race).
    uint32 RandomDisplay()
    {
        static std::vector<uint32> const pool = []
        {
            std::vector<uint32> v;
            if (QueryResult r = WorldDatabase.Query("SELECT DISTINCT m.CreatureDisplayID FROM creature_template_model m JOIN creature_template t ON t.entry=m.CreatureID "
                                                    "WHERE t.type IN (6,7) AND t.`rank`=0 AND m.Idx=0 AND m.CreatureDisplayID NOT IN (15331, 15332, 15444, 17116)"))
                do
                {
                    uint32 d = r->Fetch()[0].Get<uint32>();
                    if (sCreatureDisplayInfoStore.LookupEntry(d) && Amdwow::IsSafeCreatureDisplay(d))
                        v.push_back(d);
                } while (r->NextRow());
            return v;
        }();
        return pool.empty() ? 0 : Acore::Containers::SelectRandomContainerElement(pool);
    }

    void ShowVip(Player* p, Item* item)
    {
        ClearGossipMenuFor(p);
        bool vip = GetVipLevel(p) >= 1;
        AddGossipItemFor(p, GOSSIP_ICON_CHAT, "----------VIP----------", SENDER, PAGE_VIP * 100 + 0);
        if (vip)
        {
            if (GetVipLevel(p) >= REVIVE_MIN_VIP && !p->InBattleground() && !p->InArena())   // no revive in battlegrounds or arenas
                AddGossipItemFor(p, GOSSIP_ICON_TAXI, "Revive", SENDER, PAGE_VIP * 100 + 1);
            AddGossipItemFor(p, GOSSIP_ICON_TAXI, "Click Record Gps!", SENDER, PAGE_VIP * 100 + 2);
            AddGossipItemFor(p, GOSSIP_ICON_TAXI, "Back to Gps!:" + GpsArea(p), SENDER, PAGE_VIP * 100 + 3);
            AddGossipItemFor(p, GOSSIP_ICON_TAXI, "Change Scale", SENDER, PAGE_VIP * 100 + 4);
            AddGossipItemFor(p, GOSSIP_ICON_INTERACT_1, "Change Display", SENDER, PAGE_VIP * 100 + 5);
        }
        AddGossipItemFor(p, GOSSIP_ICON_CHAT, "Vip Service", SENDER, PAGE_VIP * 100 + 6);
        Send(p, item);
    }

}

namespace Amdwow
{
    uint32 RandomMorphDisplay() { return Gem::RandomDisplay(); }

    // Called by the mod-playerbots patch for bot lines that skip the chat hooks (party, raid, guild, channels).
    void ColourBotChat(Player* bot, uint32 type, std::string& msg) { amdwow_vip_player::ColourForBot(bot, type, msg); }
}

class item_amd_gem : public ItemScript
{
public:
    item_amd_gem() : ItemScript("item_amd_gem") { }

    bool OnUse(Player* player, Item* item, SpellCastTargets const& /*targets*/) override
    {
        if (!player->IsInCombat())
            Gem::ShowMain(player, item);
        return true;
    }

    void OnGossipSelectCode(Player* p, Item* /*item*/, uint32 sender, uint32 action, char const* code) override
    {
        using namespace Gem;
        CloseGossipMenuFor(p);
        if (sender != SENDER || !code || !Amdwow::ItemMenuUsable(p))   // OnUse's rule also for a menu opened before combat
            return;
        if (action == PAGE_MAIN * 100 + MAIN_SEND) SendToFriend(p, code);
        else if (action == PAGE_MAIN * 100 + MAIN_CALL) CallFriend(p, code);
    }

    void OnGossipSelect(Player* p, Item* item, uint32 sender, uint32 action) override
    {
        using namespace Gem;
        if (sender != SENDER)
            return;
        if (!Amdwow::ItemMenuUsable(p))   // OnUse's rule also for a menu opened before combat (amdwow_itemmenu.h)
        {
            CloseGossipMenuFor(p);
            return;
        }
        uint32 page = action / 100, row = action % 100;
        switch (page)
        {
            case PAGE_MAIN:
                if (row == MAIN_VIP_SERVICE) { ShowVip(p, item); return; }
                if (row == 7) { CloseGossipMenuFor(p); Package::Claim(p); return; }   // [Get items online]
                if (row == MAIN_WP_PK)
                {
                    bool on = !WpPkOn(p);
                    CharacterDatabase.DirectExecute("REPLACE INTO amdwow_wp_pk (guid, enabled) VALUES ({}, {})", p->GetGUID().GetCounter(), on ? 1 : 0);
                    ShowMain(p, item);   // the row now reads (ON) / (OFF)
                    return;
                }
                if (row == MAIN_ACCOUNT_CHECK)   // [Point account check]: shows your WP (forum guides t5813 / t7527: "go to 'point account check' to find out how many WP's")
                {
                    CloseGossipMenuFor(p);
                    ChatHandler(p->GetSession()).PSendSysMessage("|cff00ff00You have {} WP.point.|r", GetWp(p));
                    return;
                }
                if (row == 12)
                {
                    CloseGossipMenuFor(p);
                    p->DurabilityRepairAll(false, 0.0f, false);
                    ChatHandler(p->GetSession()).SendSysMessage("Your gear has been repaired.");
                    return;
                }
                if (row == MAIN_GOLD || row == MAIN_EX || row == MAIN_GRADE) { ShowPoint(p, item, row); return; }
                if (row == MAIN_TRADE_LOG) { CloseGossipMenuFor(p); ShowTradeLog(p); return; }
                if (row == MAIN_GEAR)
                {
                    CloseGossipMenuFor(p);
                    ChatHandler(p->GetSession()).PSendSysMessage("|cff00ff00You have {} WP.point. Spend it on gear and upgrades at the GM Island vendors.|r", GetWp(p));
                    return;
                }
                break;   // [Point change ] (blank label on the original): does nothing
            case PAGE_POINT:
                PointAction(p, item, row);
                return;
            case PAGE_VIP:
                if (row == 1 && p->IsAlive())
                {
                    ChatHandler(p->GetSession()).SendSysMessage("You are not dead.");
                    ShowVip(p, item);
                    return;
                }
                if (row == 1 && !Amdwow::ItemMenuCanRevive(p))
                {
                    ChatHandler(p->GetSession()).SendSysMessage("You can't revive here.");
                    CloseGossipMenuFor(p);
                    return;
                }
                if (row >= 1 && row <= 5
                    && GetVipLevel(p) >= (row == 1 ? REVIVE_MIN_VIP : 1)
                    && (row != 3 || (Amdwow::ItemMenuCanLeave(p)
                        && CharacterDatabase.Query("SELECT 1 FROM amdwow_gps WHERE guid={}", p->GetGUID().GetCounter()))))
                {
                    if (!p->HasEnoughMoney(VIP_ACTION_COST))
                    {
                        ChatHandler(p->GetSession()).SendSysMessage("You don't have %u gold coins,do not bother me in this.");
                        CloseGossipMenuFor(p);
                        return;
                    }
                    p->ModifyMoney(-int32(VIP_ACTION_COST));
                    ChatHandler(p->GetSession()).SendSysMessage("|cffff2020You use the 10 gold coins|r");
                }
                switch (row)
                {
                    case 0: ShowVip(p, item); return;
                    case 1:   // Revive: resurrect in place (dead only; the alive case returned above)
                        if (GetVipLevel(p) < REVIVE_MIN_VIP || !Amdwow::ItemMenuCanRevive(p)) break;
                        p->ResurrectPlayer(1.0f);
                        p->SpawnCorpseBones();
                        break;
                    case 2:
                        if (GetVipLevel(p) < 1) break;
                        CharacterDatabase.Execute("REPLACE INTO amdwow_gps (guid, map, x, y, z, o, area) VALUES ({}, {}, {}, {}, {}, {}, {})",
                            p->GetGUID().GetCounter(), p->GetMapId(), p->GetPositionX(), p->GetPositionY(), p->GetPositionZ(), p->GetOrientation(), p->GetAreaId());
                        ShowVip(p, item);   // the Back row now names the saved area
                        return;
                    case 3:
                        if (GetVipLevel(p) < 1 || !Amdwow::ItemMenuCanLeave(p)) break;
                        if (QueryResult r = CharacterDatabase.Query("SELECT map, x, y, z, o FROM amdwow_gps WHERE guid={}", p->GetGUID().GetCounter()))
                        {
                            Field* f = r->Fetch();
                            CloseGossipMenuFor(p);
                            p->TeleportTo(f[0].Get<uint32>(), f[1].Get<float>(), f[2].Get<float>(), f[3].Get<float>(), f[4].Get<float>());
                            return;
                        }
                        break;
                    case 4:
                        if (GetVipLevel(p) < 1) break;
                        {
                            float scale = frand(0.3f, 2.5f);
                            p->SetObjectScale(scale);
                                                    }
                        ShowVip(p, item);
                        return;
                    case 5:
                        if (GetVipLevel(p) < 1) break;
                        if (uint32 display = Gem::RandomDisplay())
                            p->SetDisplayId(display);
                        ShowVip(p, item);
                        return;
                    case 6: ShowMain(p, item); return;
                }
                break;
        }
        CloseGossipMenuFor(p);
    }
};

class amdwow_free_profession_gems : public WorldScript
{
public:
    amdwow_free_profession_gems() : WorldScript("amdwow_free_profession_gems") { }
    void OnStartup() override
    {
        // Preload every account's VIP level before anyone logs in. The core's Player::LoadFromDB runs InitTalentForLevel (which asks
        // OnPlayerCalculateTalentsPoints for the VIP talent bonus) BEFORE OnPlayerLogin's LoadVip, so on the first login after a restart
        // the bonus was 0 and a non-GM VIP's talents were reset. New grants update the cache via SetVipLevel.
        // Done here, on the world thread before the world opens, so no map thread reads the map while it is filled.
        if (QueryResult r = CharacterDatabase.Query("SELECT account FROM amdwow_vip"))
        {
            uint32 accounts = 0;
            do { Amdwow::LoadVip(r->Fetch()[0].Get<uint32>()); ++accounts; } while (r->NextRow());
            LOG_INFO("module", "AMDWoW: VIP levels preloaded for {} accounts", accounts);
        }
        uint32 n = 0;
        for (uint32 i = 0; i < sSpellItemEnchantmentStore.GetNumRows(); ++i)
            if (SpellItemEnchantmentEntry const* e = sSpellItemEnchantmentStore.LookupEntry(i))
                if (e->requiredSkill == 755 || e->requiredSkill == 202)   // Jewelcrafting, Engineering
                {
                    const_cast<SpellItemEnchantmentEntry*>(e)->requiredSkill = 0;
                    const_cast<SpellItemEnchantmentEntry*>(e)->requiredSkillValue = 0;
                    ++n;
                }
        LOG_INFO("module", "AMDWoW: {} profession gem enchants made usable without the profession", n);
        // the recipe table on the world thread before the world opens: the item-query hook runs on map threads and must only read it
        Amdwow::LoadItems();
        g_AmdwowItemDescriptionHook = [](WorldSession* session, ItemTemplate const* proto, std::string& desc) { Amdwow::ColourRecipe(session, proto, desc); };
        for (uint32 id : { 23737u, 23768u, 23767u })
            if (SpellInfo const* si = sSpellMgr->GetSpellInfo(id))
            {
                const_cast<SpellInfo*>(si)->AttributesEx6 &= ~SPELL_ATTR6_NOT_IN_RAID_INSTANCES;
                const_cast<SpellInfo*>(si)->AttributesEx4 |= SPELL_ATTR4_ALLOW_ENETRING_ARENA;
            }
        // Destroy Bow equip line "+600 melee and ranged attack power" uses Dimensional Siphon (28347), whose 3rd effect is a periodic
        // health drain (aura 89) on the wearer: keep the two attack power auras, drop the drain (no creature uses this spell)
        if (SpellInfo const* si = sSpellMgr->GetSpellInfo(28347))
        {
            SpellEffectInfo& e = const_cast<SpellInfo*>(si)->Effects[EFFECT_2];
            e.Effect = SpellEffects(0); e.ApplyAuraName = AuraType(0);
            const_cast<SpellInfo*>(si)->Attributes |= SPELL_ATTR0_PASSIVE;
        }
    }
};

class npc_amdwow_extreme_t9 : public CreatureScript
{
public:
    npc_amdwow_extreme_t9() : CreatureScript("npc_amdwow_extreme_t9") { }

    bool OnGossipHello(Player* player, Creature* creature) override
    {
        bool horde = creature->GetEntry() == 900040;
        VendorItemData const* m = sObjectMgr->GetNpcVendorItemList((horde ? 905380 : 905440) + player->getClass());
        if (m && !m->Empty())
        {
            player->GetSession()->SendListInventory(creature->GetGUID());   // PickList picks the merged list
            return true;
        }
        ClearGossipMenuFor(player);
        AddGossipItemFor(player, GOSSIP_ICON_VENDOR, "Extreme and $Extreme T9", GOSSIP_SENDER_MAIN, 1);
        AddGossipItemFor(player, GOSSIP_ICON_VENDOR, "$$Extreme to $$$$$$$$$Extreme T9", GOSSIP_SENDER_MAIN, 2);
        SendGossipMenuFor(player, DEFAULT_GOSSIP_MESSAGE, creature->GetGUID());
        return true;
    }

    bool OnGossipSelect(Player* player, Creature* creature, uint32 /*sender*/, uint32 action) override
    {
        // no CloseGossipMenuFor first: the stock order (as for the WOW HELPER), the client swaps the gossip frame for the vendor window
        bool horde = creature->GetEntry() == 900040;
        uint32 list = (action == 2 ? (horde ? 905340 : 905360) : (horde ? 905300 : 905320)) + player->getClass();
        player->GetSession()->SendListInventory(creature->GetGUID(), list);
        return true;
    }
};

void AddAmdwowVipScripts()
{
    new npc_amdwow_extreme_t9();
    new amdwow_free_profession_gems();
    new amdwow_vip_commandscript();
    new amdwow_vip_player();
    new item_amd_gem();
}
