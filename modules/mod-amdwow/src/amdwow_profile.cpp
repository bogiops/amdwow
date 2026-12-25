// ".gmprofile [name]" (game masters; the AMDWoW Tools addon calls it): what there is to know about one character, online or offline, player or
// bot. Without a name it takes the selected player, or yourself. It only reads: nothing about the character is changed. The IP address and
// the email address are left out on purpose. Every line starts with "gmprofile:" and carries one record, fields split by ';', for the addon.
#include "amdwow_bots.h"
#include "amdwow_killrank.h"
#include "amdwow_vip.h"
#include "AccountMgr.h"
#include "ArenaTeamMgr.h"
#include "Chat.h"
#include "ChatCommand.h"
#include "CommandScript.h"
#include "DBCStores.h"
#include "DatabaseEnv.h"
#include "GuildMgr.h"
#include "Item.h"
#include "ObjectMgr.h"
#include "Player.h"
#include "Realm.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "StringConvert.h"
#include "Tokenize.h"
#include "World.h"
#include "WorldSession.h"
#include <array>

using namespace Acore::ChatCommands;

namespace
{
    constexpr uint32 CURRENCIES[] = { 920002, 49426, 47241, 45624, 40753, 40752, 29434, 920003, 920014, 920015, 920020, 3100002 };

    // names and descriptions go into a line split by ';', and '|' would start a colour code in the client
    std::string Field_(std::string text)
    {
        for (char& c : text)
            if (c == ';' || c == '|' || c == '\n' || c == '\r')
                c = ' ';
        return text;
    }

    std::string EnchantName(ChatHandler* handler, uint32 id)
    {
        SpellItemEnchantmentEntry const* e = id ? sSpellItemEnchantmentStore.LookupEntry(id) : nullptr;
        if (!e)
            return "";
        char const* text = e->description[handler->GetSessionDbcLocale()];
        return text ? Field_(text) : "";
    }

    uint32 GemOf(uint32 enchantId)
    {
        SpellItemEnchantmentEntry const* e = enchantId ? sSpellItemEnchantmentStore.LookupEntry(enchantId) : nullptr;
        return e ? e->GemID : 0;
    }

    void GearLine(ChatHandler* handler, uint8 slot, uint32 item, std::array<uint32, MAX_ENCHANTMENT_SLOT> const& enchant)
    {
        std::string gems;
        for (uint8 s : { uint8(SOCK_ENCHANTMENT_SLOT), uint8(SOCK_ENCHANTMENT_SLOT_2), uint8(SOCK_ENCHANTMENT_SLOT_3), uint8(PRISMATIC_ENCHANTMENT_SLOT) })
            if (uint32 gem = GemOf(enchant[s]))
                gems += (gems.empty() ? "" : ",") + std::to_string(gem);
        handler->PSendSysMessage("gmprofile: gear {};{};{};{}", uint32(slot), item, EnchantName(handler, enchant[PERM_ENCHANTMENT_SLOT]), gems);
        // the numbers an item link is made of, every socket in its place, 0 = empty: the line above drops holes, and gems without
        // a gem item of their own (the Christmas gems) are not in it at all
        handler->PSendSysMessage("gmprofile: sockets {};{};{};{};{};{}", uint32(slot), enchant[PERM_ENCHANTMENT_SLOT], enchant[SOCK_ENCHANTMENT_SLOT],
                                 enchant[SOCK_ENCHANTMENT_SLOT_2], enchant[SOCK_ENCHANTMENT_SLOT_3], enchant[PRISMATIC_ENCHANTMENT_SLOT]);
    }

    // points per talent tree from a list of talent spells
    void CountTalent(uint32 spell, std::array<uint32, 3>& points)
    {
        TalentSpellPos const* pos = GetTalentSpellPos(spell);
        TalentEntry const* talent = pos ? sTalentStore.LookupEntry(pos->talent_id) : nullptr;
        TalentTabEntry const* tab = talent ? sTalentTabStore.LookupEntry(talent->TalentTab) : nullptr;
        if (tab && tab->tabpage < 3)
            points[tab->tabpage] += pos->rank + 1;
    }

    std::string GlyphName(ChatHandler* handler, uint32 glyph)
    {
        GlyphPropertiesEntry const* g = glyph ? sGlyphPropertiesStore.LookupEntry(glyph) : nullptr;
        SpellInfo const* spell = g ? sSpellMgr->GetSpellInfo(g->SpellId) : nullptr;
        return spell ? Field_(spell->SpellName[handler->GetSessionDbcLocale()]) : "";
    }
}

class amdwow_profile_commandscript : public CommandScript
{
public:
    amdwow_profile_commandscript() : CommandScript("amdwow_profile_commandscript") { }

    ChatCommandTable GetCommands() const override
    {
        static ChatCommandTable root = { { "gmprofile", HandleProfile, SEC_GAMEMASTER, Console::Yes } };
        return root;
    }

    static bool HandleProfile(ChatHandler* handler, Optional<PlayerIdentifier> target)
    {
        if (!target)
            target = PlayerIdentifier::FromTargetOrSelf(handler);
        if (!target)
        {
            handler->SendSysMessage("gmprofile: .gmprofile <name>, or select a player.");
            return true;
        }
        if (handler->HasLowerSecurity(nullptr, target->GetGUID()))   // says so itself
            return true;

        uint32 const guid = target->GetGUID().GetCounter();
        // the saved row; for someone online the live values below take the place of what may be minutes old
        QueryResult row = CharacterDatabase.Query("SELECT account, race, class, level, money, totaltime, logout_time, zone, totalHonorPoints, "
                                                  "arenaPoints, totalKills, activeTalentGroup FROM characters WHERE guid={}", guid);
        if (!row)
        {
            handler->SendSysMessage("gmprofile: no such character.");
            return true;
        }
        Field* f = row->Fetch();
        uint32 const account = f[0].Get<uint32>();
        Player* p = target->GetConnectedPlayer();
        uint32 const level = p ? p->GetLevel() : f[3].Get<uint8>();
        uint32 const zone = p ? p->GetZoneId() : f[7].Get<uint16>();

        handler->PSendSysMessage("gmprofile: begin {}", target->GetName());
        handler->PSendSysMessage("gmprofile: char {};{};{};{}", level, uint32(f[1].Get<uint8>()), uint32(f[2].Get<uint8>()), p ? 1 : 0);
        AreaTableEntry const* area = sAreaTableStore.LookupEntry(zone);
        handler->PSendSysMessage("gmprofile: where {}", area ? Field_(area->area_name[handler->GetSessionDbcLocale()]) : std::string());
        handler->PSendSysMessage("gmprofile: money {}", p ? p->GetMoney() : f[4].Get<uint32>());
        handler->PSendSysMessage("gmprofile: played {};{}", p ? p->GetTotalPlayedTime() : f[5].Get<uint32>(), p ? 0 : f[6].Get<uint32>());

        std::string accountName;
        AccountMgr::GetName(account, accountName);
        // the addon needs it to take a GM rank away (".account set gmlevel" refuses that with realm -1)
        handler->PSendSysMessage("gmprofile: realm {}", realm.Id.Realm);
        uint32 vip = 0, charVip = 0, wp = 0;
        if (QueryResult r = CharacterDatabase.Query("SELECT level FROM amdwow_vip WHERE account={}", account))
            vip = r->Fetch()[0].Get<uint8>();
        if (QueryResult r = CharacterDatabase.Query("SELECT level FROM amdwow_vip_char WHERE guid={}", guid))
            charVip = r->Fetch()[0].Get<uint8>();
        if (QueryResult r = CharacterDatabase.Query("SELECT points FROM amdwow_wp_point WHERE guid={}", guid))
            wp = r->Fetch()[0].Get<uint32>();
        handler->PSendSysMessage("gmprofile: account {};{};{};{}", Field_(accountName), AccountMgr::GetSecurity(account), vip, charVip);
        handler->PSendSysMessage("gmprofile: points {};{};{};{}", wp, p ? p->GetHonorPoints() : f[8].Get<uint32>(),
                                 p ? p->GetArenaPoints() : f[9].Get<uint32>(),
                                 p ? p->GetUInt32Value(PLAYER_FIELD_LIFETIME_HONORABLE_KILLS) : f[10].Get<uint32>());
        // place on the [Rank] board (bots left out); 0 while there is nothing to rank
        uint32 need = 0;
        bool const fought = (p ? p->GetUInt32Value(PLAYER_FIELD_LIFETIME_HONORABLE_KILLS) : f[10].Get<uint32>()) > 0
            || CharacterDatabase.Query("SELECT 1 FROM amdwow_kill_rank WHERE guid={} AND killing_blows>0", guid);
        handler->PSendSysMessage("gmprofile: killrank {}", fought && !Amdwow::Bots::IsBotAccount(account) ? KillRank::Place(guid, need) : 0);
        if (QueryResult r = CharacterDatabase.Query("SELECT g.name FROM guild_member m JOIN guild g ON g.guildid = m.guildid WHERE m.guid={}", guid))
            handler->PSendSysMessage("gmprofile: guild {}", Field_(r->Fetch()[0].Get<std::string>()));

        uint8 const group = p ? p->GetActiveSpec() : f[11].Get<uint8>();
        std::array<uint32, 3> trees = { 0, 0, 0 };
        std::string glyphs;
        auto addGlyph = [&](uint32 glyph)
        {
            std::string const name = GlyphName(handler, glyph);
            if (!name.empty())
                glyphs += (glyphs.empty() ? "" : ";") + name;
        };
        if (p)
        {
            for (uint32 id : CURRENCIES)
                if (uint32 n = p->GetItemCount(id, true))
                    handler->PSendSysMessage("gmprofile: currency {};{}", id, n);
            for (uint8 slot = EQUIPMENT_SLOT_START; slot < EQUIPMENT_SLOT_END; ++slot)
                if (Item* item = p->GetItemByPos(INVENTORY_SLOT_BAG_0, slot))
                {
                    std::array<uint32, MAX_ENCHANTMENT_SLOT> enchant{};
                    for (uint8 e = 0; e < MAX_ENCHANTMENT_SLOT; ++e)
                        enchant[e] = item->GetEnchantmentId(EnchantmentSlot(e));
                    GearLine(handler, slot, item->GetEntry(), enchant);
                }
            for (auto const& [spell, talent] : p->GetTalentMap())
                if (talent->State != PLAYERSPELL_REMOVED && (talent->specMask & p->GetActiveSpecMask()))
                    CountTalent(spell, trees);
            for (uint8 g = 0; g < MAX_GLYPH_SLOT_INDEX; ++g)
                addGlyph(p->GetGlyph(g));
        }
        else
        {
            std::string ids;
            for (uint32 id : CURRENCIES)
                ids += (ids.empty() ? "" : ",") + std::to_string(id);
            // "ids" is built from the constants above only
            if (QueryResult r = CharacterDatabase.Query("SELECT i.itemEntry, CAST(SUM(i.count) AS UNSIGNED) FROM character_inventory c "
                                                        "JOIN item_instance i ON i.guid = c.item WHERE c.guid={} AND i.itemEntry IN ({}) GROUP BY i.itemEntry", guid, ids))
                do
                {
                    Field* c = r->Fetch();
                    handler->PSendSysMessage("gmprofile: currency {};{}", c[0].Get<uint32>(), c[1].Get<uint64>());
                } while (r->NextRow());
            if (QueryResult r = CharacterDatabase.Query("SELECT c.slot, i.itemEntry, i.enchantments FROM character_inventory c "
                                                        "JOIN item_instance i ON i.guid = c.item WHERE c.guid={} AND c.bag=0 AND c.slot<{} ORDER BY c.slot",
                                                        guid, uint32(EQUIPMENT_SLOT_END)))
                do
                {
                    Field* c = r->Fetch();
                    std::string const saved = c[2].Get<std::string>();   // "id duration charges" for every enchantment slot
                    std::vector<std::string_view> const parts = Acore::Tokenize(saved, ' ', false);
                    std::array<uint32, MAX_ENCHANTMENT_SLOT> enchant{};
                    for (uint8 e = 0; e < MAX_ENCHANTMENT_SLOT && e * 3u < parts.size(); ++e)
                        enchant[e] = Acore::StringTo<uint32>(parts[e * 3]).value_or(0);
                    GearLine(handler, c[0].Get<uint8>(), c[1].Get<uint32>(), enchant);
                } while (r->NextRow());
            if (QueryResult r = CharacterDatabase.Query("SELECT spell FROM character_talent WHERE guid={} AND (specMask & {}) <> 0", guid, 1u << group))
                do
                    CountTalent(r->Fetch()[0].Get<uint32>(), trees);
                while (r->NextRow());
            if (QueryResult r = CharacterDatabase.Query("SELECT glyph1, glyph2, glyph3, glyph4, glyph5, glyph6 FROM character_glyphs "
                                                        "WHERE guid={} AND talentGroup={}", guid, uint32(group)))
                for (uint8 g = 0; g < MAX_GLYPH_SLOT_INDEX; ++g)
                    addGlyph(r->Fetch()[g].Get<uint16>());
        }
        handler->PSendSysMessage("gmprofile: talents {};{};{}", trees[0], trees[1], trees[2]);
        handler->PSendSysMessage("gmprofile: glyphs {}", glyphs);

        if (QueryResult r = CharacterDatabase.Query("SELECT t.type, t.name, t.rating, m.personalRating FROM arena_team_member m "
                                                    "JOIN arena_team t ON t.arenaTeamId = m.arenaTeamId WHERE m.guid={} ORDER BY t.type", guid))
            do
            {
                Field* a = r->Fetch();
                handler->PSendSysMessage("gmprofile: arena {};{};{};{}", uint32(a[0].Get<uint8>()), Field_(a[1].Get<std::string>()),
                                         uint32(a[2].Get<uint16>()), uint32(a[3].Get<uint16>()));
            } while (r->NextRow());
        // name, level, class, race, VIP bought for it, online, last logout (the addon's Alts tab)
        if (QueryResult r = CharacterDatabase.Query("SELECT c.name, c.level, c.class, c.race, CAST(IFNULL(v.level,0) AS UNSIGNED), c.online, c.logout_time FROM characters c "
                                                    "LEFT JOIN amdwow_vip_char v ON v.guid = c.guid WHERE c.account={} AND c.guid<>{} ORDER BY c.name LIMIT 20", account, guid))
            do
            {
                Field* c = r->Fetch();
                handler->PSendSysMessage("gmprofile: alt {};{};{};{};{};{};{}", c[0].Get<std::string>(), uint32(c[1].Get<uint8>()), uint32(c[2].Get<uint8>()),
                                         uint32(c[3].Get<uint8>()), uint32(c[4].Get<uint64>()), uint32(c[5].Get<uint8>()), c[6].Get<uint32>());
            } while (r->NextRow());
        handler->SendSysMessage("gmprofile: end");
        return true;
    }
};

void AddAmdwowProfileScripts() { new amdwow_profile_commandscript(); }
