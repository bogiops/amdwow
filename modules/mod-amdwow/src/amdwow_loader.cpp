#include <algorithm>
#include <mutex>
#include "Chat.h"
#include "Log.h"
#include "WorldSession.h"
#include "DatabaseEnv.h"
#include "ChatCommand.h"
#include "CommandScript.h"
#include "Player.h"
#include "ScriptMgr.h"
#include "ScriptedCreature.h"
#include "QuestDef.h"
#include "SmartAI.h"
#include "ScriptedGossip.h"
#include "ObjectAccessor.h"
#include "NPCPackets.h"
#include "Trainer.h"
#include "amdwow_killrank.h"
#include "SpellMgr.h"
#include "SpellInfo.h"
#include <unordered_map>
#include "GameTime.h"
#include "StringFormat.h"
#include "ConditionMgr.h"
#include "ObjectMgr.h"
#include "amdwow_vip.h"
#include "amdwow_hub.h"
#include "amdwow_glow_names.h"
#include "amdwow_itemmenu.h"
#include "DBCStores.h"
#include "Random.h"

using namespace Acore::ChatCommands;

// .st : original AMDWoW command available to everyone, returns you to your faction hub (revives if dead).
class amdwow_st_commandscript : public CommandScript
{
public:
    amdwow_st_commandscript() : CommandScript("amdwow_st_commandscript") { }

    ChatCommandTable GetCommands() const override
    {
        static ChatCommandTable commandTable = { { "st", HandleSt, SEC_PLAYER, Console::No } };
        return commandTable;
    }

    static bool HandleSt(ChatHandler* handler)
    {
        Player* p = handler->GetSession()->GetPlayer();
        if (!p || !Amdwow::ItemMenuCanLeave(p))
        {
            handler->SendSysMessage("You can't use .st right now.");
            return true;
        }
        if (!p->IsAlive())
        {
            p->ResurrectPlayer(1.0f);
            p->SpawnCorpseBones();
        }
        // FILMED green line, typo included: "Telporting Mcknightty to draenei starting location." (YjZK 6:16), "...to tauren..." (YjZK 2:16),
        // "...to bloodelf..." (Bptl 4:47). ArcEmu's .start text (GreenSystemMessage); race names in its lowercase form.
        static char const* const RACE[] = { "", "human", "orc", "dwarf", "nightelf", "undead", "tauren", "gnome", "troll", "", "bloodelf", "draenei" };
        uint8 r = p->getRace();
        handler->PSendSysMessage("|cff00ff00Telporting {} to {} starting location.|r", p->GetName(), r < 12 ? RACE[r] : "");
        if (p->GetTeamId() == TEAM_ALLIANCE)
            p->TeleportTo(0, -9039.288f, 455.31033f, 93.055984f, 0.3506471f);
        else
            p->TeleportTo(1, 1374.397f, -4361.235f, 26.1346f, 0.153f);
        return true;
    }
};

// LEVEL 70 TASK reward: 1,000,000 XP (quest XP tables can't express it)
class amdwow_player_script : public PlayerScript
{
public:
    amdwow_player_script() : PlayerScript("amdwow_player_script") { }

    // Hearthstone returns players to their faction hub by default: bind them there when the character is created.
    void OnPlayerFirstLogin(Player* player) override
    {
        if (player->GetTeamId() == TEAM_ALLIANCE)
            player->SetHomebind(WorldLocation(0, -9039.288f, 455.31f, 93.06f, 0.351f), 1519);
        else
            player->SetHomebind(WorldLocation(1, 1374.397f, -4361.235f, 26.13f, 0.153f), 14);
    }

    void OnPlayerLogin(Player* player) override { GiveArmorProficiencies(player); }

    void OnPlayerLevelChanged(Player* player, uint8 /*oldLevel*/) override { GiveArmorProficiencies(player); }   // .level / grade / XP while online

    static void GiveArmorProficiencies(Player* player)
    {
        player->LearnDefaultSkills();                    // class/race weapon proficiencies they would have trained by level 75
        player->UpdateSkillsToMaxSkillsForLevel();
        // Keep this a vector: a std::initializer_list assigned from a braced list inside the switch points to an array that dies at the
        // end of that statement, so the loop would read freed stack memory (paladins would miss Plate Mail and classes would learn
        // whatever spell ids lie there). A vector owns its data.
        std::vector<uint32> spells;
        switch (player->getClass())
        {
            case CLASS_WARRIOR:      spells = { 750u, 8737u, 9116u }; break;   // Plate Mail, Mail, Shield
            case CLASS_PALADIN:      spells = { 750u, 8737u, 9116u }; break;
            case CLASS_DEATH_KNIGHT: spells = { 750u, 8737u }; break;
            case CLASS_HUNTER:       spells = { 8737u }; break;
            case CLASS_SHAMAN:       spells = { 8737u, 9116u }; break;
            default: return;
        }
        if (player->GetLevel() < 40)                     // Plate Mail and Mail are level 40 trainer spells
            spells.erase(std::remove_if(spells.begin(), spells.end(), [](uint32 sp) { return sp != 9116u; }), spells.end());
        // The proficiency spells alone were not saved (they are skill-line spells), so at the next login the inventory loaded before them and
        // plate/mail pieces were mailed away ("can't be loaded into inventory ... reason 8"). Giving the skill line makes it persistent:
        // skills load before the inventory and re-teach the spell. Plate 293, Mail 413, Shield 433.
        for (uint32 sp : spells)
        {
            uint32 skill = sp == 750u ? 293u : sp == 8737u ? 413u : 433u;
            if (!player->HasSkill(skill))
                player->SetSkill(skill, 0, 1, 1);
            if (!player->HasSpell(sp))
                player->learnSpell(sp);
        }
    }

    void OnPlayerCompleteQuest(Player* player, Quest const* quest) override
    {
        // custom XP rewards (quest XP tables can't express them): LEVEL 70 TASK 100,000,000 (5Bfi s_0155-0161 turn-in: "Experience gained: 100000000"); New mounts tasks 100,000
        uint32 xp = 0;
        switch (quest->GetQuestId())
        {
            case 900170: xp = 100000000; break;   // LEVEL 70 TASK
            case 900102: xp = 100000; break;
            default: return;
        }
        if (player->GetLevel() < 80)
            player->GiveXP(xp, nullptr);
    }
};

// WOW HELPER (NPC 900000): teleports are SmartAI/DB; these menu options need C++.
// Footage (iZcW 0:29-0:58 Nov 2011, 5Bfi 2:55-3:05 Oct 2011):
//  - "Weapon skill training" opens a trainer window ("<name>, ?") with the class's weapon skills at 1 copper each.
//  - "<class> skill training" opens the class trainer window (stock spells, stock prices) with the same greeting.
//  - "Learn Mount Skill Add Your Skill to Max" teaches riding, maxes every skill and shows a page whose only line is "Your skill is full!".
//  - "Trade skill training" opens "What are you looking for?" (menu 900006); picking a profession closes the window.
// Both trainer windows come from one trainer (id 900000); amdwow_trainer_filter shows only the half that was asked for.
namespace WowHelper
{
    enum Mode : uint8 { MODE_CLASS = 0, MODE_WEAPON = 1 };
    std::unordered_map<ObjectGuid::LowType, uint8> mode;
    // With more than one map thread (AC_MAP_UPDATE_THREADS), gossip / item scripts / player events run on
    // the map thread of the player's map, so two players on different maps can touch these per-player maps at the same time.
    // One lock for mode, wpClock and glowPreview (short critical sections, no calls out while it is held).
    std::mutex gLock;

    // 3.3.5 weapon skills: 1H/2H axes, bows, crossbows, daggers, fist, guns, 1H/2H maces, polearms, staves, 1H/2H swords, thrown, wands
    constexpr uint32 WEAPON_SPELLS[] = { 196, 197, 264, 5011, 1180, 15590, 266, 198, 199, 200, 227, 201, 202, 2567, 5009 };
    bool IsWeaponSpell(uint32 s) { for (uint32 w : WEAPON_SPELLS) if (w == s) return true; return false; }
    bool ClassCanUse(uint8 cls, uint32 s)
    {
        switch (cls)
        {
            case CLASS_WARRIOR:      return s != 5009;
            case CLASS_PALADIN:
            case CLASS_DEATH_KNIGHT: return s == 196 || s == 197 || s == 198 || s == 199 || s == 200 || s == 201 || s == 202;
            case CLASS_HUNTER:       return s == 196 || s == 197 || s == 264 || s == 5011 || s == 1180 || s == 15590 || s == 266 || s == 200 || s == 227 || s == 201 || s == 202 || s == 2567;
            case CLASS_ROGUE:        return s == 196 || s == 264 || s == 5011 || s == 1180 || s == 15590 || s == 266 || s == 198 || s == 201 || s == 2567;
            case CLASS_PRIEST:       return s == 1180 || s == 198 || s == 227 || s == 5009;
            case CLASS_SHAMAN:       return s == 196 || s == 197 || s == 1180 || s == 15590 || s == 198 || s == 199 || s == 227;
            case CLASS_MAGE:
            case CLASS_WARLOCK:      return s == 1180 || s == 227 || s == 201 || s == 5009;
            case CLASS_DRUID:        return s == 1180 || s == 15590 || s == 198 || s == 199 || s == 200 || s == 227;
            default:                 return false;
        }
    }
    uint32 ClassFamily(uint8 cls)
    {
        switch (cls)
        {
            case CLASS_WARRIOR: return SPELLFAMILY_WARRIOR;   case CLASS_PALADIN: return SPELLFAMILY_PALADIN; case CLASS_HUNTER: return SPELLFAMILY_HUNTER;
            case CLASS_ROGUE: return SPELLFAMILY_ROGUE;       case CLASS_PRIEST: return SPELLFAMILY_PRIEST;   case CLASS_DEATH_KNIGHT: return SPELLFAMILY_DEATHKNIGHT;
            case CLASS_SHAMAN: return SPELLFAMILY_SHAMAN;     case CLASS_MAGE: return SPELLFAMILY_MAGE;       case CLASS_WARLOCK: return SPELLFAMILY_WARLOCK;
            case CLASS_DRUID: return SPELLFAMILY_DRUID;       default: return 0;
        }
    }
    // the spell's class family; for "learn X" trainer spells, the family of the spell they teach
    uint32 SpellFamilyOf(uint32 spellId)
    {
        SpellInfo const* si = sSpellMgr->GetSpellInfo(spellId);
        if (!si) return 0;
        if (si->SpellFamilyName) return si->SpellFamilyName;
        for (SpellEffectInfo const& e : si->GetEffects())
            if (e.Effect == SPELL_EFFECT_LEARN_SPELL)
                if (SpellInfo const* t = sSpellMgr->GetSpellInfo(e.TriggerSpell))
                    return t->SpellFamilyName;
        return 0;
    }
    constexpr uint32 DK_NO_FAMILY[] = { 53428, 50977, 53323, 53331, 53341, 53342, 53343, 53344, 54446, 54447, 62158, 70164 };
    bool IsDkNoFamilySpell(uint32 s) { for (uint32 d : DK_NO_FAMILY) if (d == s) return true; return false; }
    // menu 900006 order: mining, forge, progect, peeling, leatherworking, herb, gold metallurgy, Enchanting, tailor, jewe, Scribe, cooking, fishing, First aid
    // {Grand Master spell, skill line}
    constexpr uint32 TRADE[14][2] = { {50310,186}, {51300,164}, {51306,202}, {50305,393}, {51302,165}, {50300,182}, {51304,171},
                                      {51313,333}, {51309,197}, {51311,755}, {45363,773}, {51296,185}, {51294,356}, {45542,129} };
    constexpr uint32 WP_DRAW_SECONDS = 3600, WP_PER_DRAW = 1;
    std::unordered_map<ObjectGuid::LowType, time_t> wpClock;
    // source = the NPC or the item whose menu is open; sender/action let an item script recognise the row (NPC: SmartAI closes it)
    void ShowOneLine(Player* player, ObjectGuid source, uint32 menuId, std::string const& line, uint32 sender = GOSSIP_SENDER_MAIN, uint32 action = 0)
    {
        ClearGossipMenuFor(player);
        player->PlayerTalkClass->GetGossipMenu().SetMenuId(menuId);
        AddGossipItemFor(player, GOSSIP_ICON_CHAT, line, sender, action);
        SendGossipMenuFor(player, 910000, source);   // header "What can I do for ya?"
    }
    void DrawWpPoint(Player* player, ObjectGuid source, uint32 sender = GOSSIP_SENDER_MAIN, uint32 action = 0)
    {
        ObjectGuid::LowType g = player->GetGUID().GetCounter();
        time_t now = GameTime::GetGameTime().count();
        uint32 waited;
        {
            std::lock_guard<std::mutex> l(gLock);
            waited = uint32(now - wpClock.try_emplace(g, now).first->second);
        }
        if (waited < WP_DRAW_SECONDS)
        {
            ShowOneLine(player, source, 900016, Acore::StringFormat("failure draw!need{} Second!", WP_DRAW_SECONDS - waited), sender, action);
            return;
        }
        { std::lock_guard<std::mutex> l(gLock); wpClock[g] = now; }
        CharacterDatabase.Execute("INSERT INTO amdwow_wp_point (guid, points) VALUES ({}, {}) ON DUPLICATE KEY UPDATE points = points + {}", g, WP_PER_DRAW, WP_PER_DRAW);
        ShowOneLine(player, source, 900017, Acore::StringFormat("success draw!get{} WP.point!", WP_PER_DRAW), sender, action);
    }

    constexpr uint32 GLOW_SENDER = 0xB0, GLOW_MENU = 900030, GLOW_ENCHANT0 = 60000, GLOW_COUNT = 100, GLOW_PER_PAGE = 20;
    constexpr uint32 GLOW_PRICE_WP = 200;
    constexpr uint32 GLOW_PAGE = 1000;      // action GLOW_PAGE + n = show page n
    constexpr uint32 GLOW_KEEP = 2000;      // action GLOW_KEEP + n = buy glow n (1..100)
    constexpr uint32 GLOW_UNDO = 3000;      // remove the preview
    constexpr Milliseconds GLOW_PREVIEW_TIME = 60s;
    std::unordered_map<ObjectGuid::LowType, uint32> glowPreview;   // guid -> preview counter (an older timer ignores a newer preview)
    uint32 Wp(Player* player)
    {
        if (QueryResult r = CharacterDatabase.Query("SELECT points FROM amdwow_wp_point WHERE guid = {}", player->GetGUID().GetCounter()))
            return r->Fetch()[0].Get<uint32>();
        return 0;
    }
    // alternate 900030/900031: the core re-reads the selected row from the menu that is open after this script ran, and skips it
    // only when the menu id changed (Player::OnGossipSelect)
    void NewGlowMenu(Player* player)
    {
        uint32 menu = player->PlayerTalkClass->GetGossipMenu().GetMenuId() == GLOW_MENU ? GLOW_MENU + 1 : GLOW_MENU;
        ClearGossipMenuFor(player);
        player->PlayerTalkClass->GetGossipMenu().SetMenuId(menu);
    }
    void EndGlowPreview(Player* player)
    {
        size_t had;
        { std::lock_guard<std::mutex> l(gLock); had = glowPreview.erase(player->GetGUID().GetCounter()); }
        if (had)
            player->SetVisibleItemSlot(EQUIPMENT_SLOT_MAINHAND, player->GetItemByPos(INVENTORY_SLOT_BAG_0, EQUIPMENT_SLOT_MAINHAND));
    }
    void ShowGlowPage(Player* player, ObjectGuid source, uint32 page)
    {
        uint32 pages = (GLOW_COUNT + GLOW_PER_PAGE - 1) / GLOW_PER_PAGE;
        if (page >= pages) page = 0;
        NewGlowMenu(player);
        AddGossipItemFor(player, GOSSIP_ICON_CHAT, Acore::StringFormat("|cffff00ffAncinet imperial weapon Endurance+50000|r: {} WP.point (you have {}), main-hand weapon. "
                         "Click a glow to try it on for free. Page {}/{}", GLOW_PRICE_WP, Wp(player), page + 1, pages), GLOW_SENDER, GLOW_PAGE + page);
        for (uint32 i = page * GLOW_PER_PAGE; i < std::min(GLOW_COUNT, (page + 1) * GLOW_PER_PAGE); ++i)
            AddGossipItemFor(player, GOSSIP_ICON_INTERACT_1, Acore::StringFormat("Glow {}: {}", i + 1, ImperialGlow::NAMES[i]), GLOW_SENDER, i + 1);
        AddGossipItemFor(player, GOSSIP_ICON_CHAT, "Next page", GLOW_SENDER, GLOW_PAGE + (page + 1) % pages);
        AddGossipItemFor(player, GOSSIP_ICON_CHAT, "Previous page", GLOW_SENDER, GLOW_PAGE + (page + pages - 1) % pages);
        SendGossipMenuFor(player, 910000, source);   // "What can I do for ya?"
    }
    void PreviewGlow(Player* player, ObjectGuid source, uint32 n)
    {
        ChatHandler ch(player->GetSession());
        Item* weapon = player->GetItemByPos(INVENTORY_SLOT_BAG_0, EQUIPMENT_SLOT_MAINHAND);
        if (!weapon) { CloseGossipMenuFor(player); ch.SendSysMessage("|cffff2020You need a main-hand weapon equipped.|r"); return; }
        uint32 enchant = GLOW_ENCHANT0 + n - 1;
        if (!sSpellItemEnchantmentStore.LookupEntry(enchant)) { CloseGossipMenuFor(player); ch.SendSysMessage("|cffff2020This glow is not available.|r"); return; }
        player->SetUInt16Value(PLAYER_VISIBLE_ITEM_1_ENCHANTMENT + (EQUIPMENT_SLOT_MAINHAND * 2), 0, uint16(enchant));
        uint32 token;
        { std::lock_guard<std::mutex> l(gLock); token = ++glowPreview[player->GetGUID().GetCounter()]; }
        // the event belongs to the player (m_Events): it is dropped with the player, so the captured pointer cannot outlive it
        player->m_Events.AddEventAtOffset([player, token]()
        {
            bool mine;
            {
                std::lock_guard<std::mutex> l(gLock);
                auto it = glowPreview.find(player->GetGUID().GetCounter());
                mine = it != glowPreview.end() && it->second == token;
            }
            if (mine)
                EndGlowPreview(player);
        }, GLOW_PREVIEW_TIME);
        ch.PSendSysMessage("|cffff00ffPreviewing glow {}: {}|r (free, 60 sec). Keep it for {} WP.point, try another, or remove it.", n, ImperialGlow::NAMES[n - 1], GLOW_PRICE_WP);
        NewGlowMenu(player);
        AddGossipItemFor(player, GOSSIP_ICON_MONEY_BAG, Acore::StringFormat("Keep glow {}: {} ({} WP.point, you have {})", n, ImperialGlow::NAMES[n - 1], GLOW_PRICE_WP, Wp(player)), GLOW_SENDER, GLOW_KEEP + n);
        AddGossipItemFor(player, GOSSIP_ICON_CHAT, "Try another", GLOW_SENDER, GLOW_PAGE + (n - 1) / GLOW_PER_PAGE);
        AddGossipItemFor(player, GOSSIP_ICON_CHAT, "Remove", GLOW_SENDER, GLOW_UNDO);
        SendGossipMenuFor(player, 910000, source);
    }
    // returns true when the action belonged to the glow pages
    bool GlowSelect(Player* player, ObjectGuid source, uint32 action)
    {
        if (action == GLOW_UNDO) { EndGlowPreview(player); CloseGossipMenuFor(player); return true; }
        if (action >= GLOW_PAGE && action < GLOW_KEEP) { ShowGlowPage(player, source, action - GLOW_PAGE); return true; }
        if (action >= 1 && action <= GLOW_COUNT) { PreviewGlow(player, source, action); return true; }
        if (action <= GLOW_KEEP || action > GLOW_KEEP + GLOW_COUNT) return false;
        uint32 n = action - GLOW_KEEP;
        ChatHandler ch(player->GetSession());
        CloseGossipMenuFor(player);
        EndGlowPreview(player);
        Item* weapon = player->GetItemByPos(INVENTORY_SLOT_BAG_0, EQUIPMENT_SLOT_MAINHAND);
        if (!weapon) { ch.SendSysMessage("|cffff2020You need a main-hand weapon equipped.|r"); return true; }
        uint32 have = Wp(player);
        if (have < GLOW_PRICE_WP) { ch.PSendSysMessage("|cffff2020You need {} WP.point (you have {}).|r", GLOW_PRICE_WP, have); return true; }
        uint32 enchant = GLOW_ENCHANT0 + n - 1;
        if (!sSpellItemEnchantmentStore.LookupEntry(enchant)) { ch.SendSysMessage("|cffff2020This glow is not available.|r"); return true; }
        CharacterDatabase.DirectExecute("UPDATE amdwow_wp_point SET points = points - {} WHERE guid = {} AND points >= {}", GLOW_PRICE_WP, player->GetGUID().GetCounter(), GLOW_PRICE_WP);
        player->ApplyEnchantment(weapon, PERM_ENCHANTMENT_SLOT, false);   // as Spell::EffectEnchantItemPerm
        weapon->SetEnchantment(PERM_ENCHANTMENT_SLOT, enchant, 0, 0, player->GetGUID());
        player->ApplyEnchantment(weapon, PERM_ENCHANTMENT_SLOT, true);
        player->SetVisibleItemSlot(EQUIPMENT_SLOT_MAINHAND, weapon);
        ch.PSendSysMessage("|cffff00ffAncinet imperial weapon Endurance+50000|r (glow {}: {}) put on {}. -{} WP.point", n, ImperialGlow::NAMES[n - 1],
                           weapon->GetTemplate()->Name1, GLOW_PRICE_WP);
        return true;
    }

    void ShowProperties(Player* player)
    {
        ChatHandler ch(player->GetSession());
        uint32 g = player->GetGUID().GetCounter();
        uint64 kb = 0; uint32 hk = 0;
        if (QueryResult me = CharacterDatabase.Query("SELECT CAST(IFNULL(k.killing_blows,0) AS UNSIGNED), c.totalKills FROM characters c "
                                                     "LEFT JOIN amdwow_kill_rank k ON k.guid = c.guid WHERE c.guid = {}", g))
        {
            kb = me->Fetch()[0].Get<uint64>(); hk = me->Fetch()[1].Get<uint32>();
        }
        uint32 need = 0;
        uint32 const rank = KillRank::Place(g, need);   // the board's rule, as the login line: bot accounts left out
        bool pk = false;
        if (QueryResult r = CharacterDatabase.Query("SELECT enabled FROM amdwow_wp_pk WHERE guid={}", g))
            pk = r->Fetch()[0].Get<uint8>();
        uint32 played = player->GetTotalPlayedTime();
        ch.PSendSysMessage("|cff6a3fc0==== My custom properties ====|r");
        ch.PSendSysMessage("VIP level: VIP{}", uint32(Amdwow::GetVipLevel(player)));
        ch.PSendSysMessage("WP.point: {}", Wp(player));
        ch.PSendSysMessage("Kill rank: {} ({} killing blows, {} honorable kills)", rank, kb, hk);
        ch.PSendSysMessage("Realm attributes: 5000%");
        ch.PSendSysMessage("Online time: {}h {}m", played / 3600, (played % 3600) / 60);
        ch.PSendSysMessage("WP.point PK: {}", pk ? "ON" : "OFF");
    }

    void LearnMountAndMaxSkills(Player* player)
    {
        for (uint32 spell : { 33388u, 33391u, 34090u, 34091u, 54197u })  // riding 75/150, flying 225/300, cold weather flying
            if (!player->HasSpell(spell))
                player->learnSpell(spell);
        player->UpdateSkillsToMaxSkillsForLevel();
    }

    // Every weapon skill the class can train, without the trainer (".gmready", amdwow_gmtools.cpp).
    void LearnWeaponSkills(Player* player)
    {
        for (uint32 spell : WEAPON_SPELLS)
            if (ClassCanUse(player->getClass(), spell) && !player->HasSpell(spell))
                player->learnSpell(spell);
    }
}

namespace Walkman { void OpenTrainer(Player* player, uint8 mode); void OpenBank(Player* player); void OpenAuction(Player* player); }

class npc_wow_helper : public CreatureScript
{
public:
    npc_wow_helper() : CreatureScript("npc_wow_helper") { }

    struct npc_wow_helperAI : public SmartAI
    {
        explicit npc_wow_helperAI(Creature* c) : SmartAI(c) { }

        void sGossipSelect(Player* player, uint32 menuId, uint32 gossipListId) override
        {
            SmartAI::sGossipSelect(player, menuId, gossipListId);
            if (menuId == 900006 && gossipListId < 14)
            {
                player->learnSpell(WowHelper::TRADE[gossipListId][0]);
                player->SetSkill(WowHelper::TRADE[gossipListId][1], 6, 450, 450);
                CloseGossipMenuFor(player);
                return;
            }
            if (menuId == WowHelper::GLOW_MENU || menuId == WowHelper::GLOW_MENU + 1)
            {
                if (player->PlayerTalkClass->GetGossipOptionSender(gossipListId) == WowHelper::GLOW_SENDER)
                    WowHelper::GlowSelect(player, me->GetGUID(), player->PlayerTalkClass->GetGossipOptionAction(gossipListId));
                return;
            }
            if (menuId != 900000)
                return;
            // The windows open on the Lich King himself (the client needs a visible unit in range to keep them open); his template
            // carries the gossip/trainer/banker/auctioneer npcflags, so the stock interaction checks pass.
            if (gossipListId == 8 || (gossipListId >= 10 && gossipListId <= 19))   // Weapon skill training / <class> skill training
            {
                { std::lock_guard<std::mutex> l(WowHelper::gLock); WowHelper::mode[player->GetGUID().GetCounter()] = gossipListId == 8 ? WowHelper::MODE_WEAPON : WowHelper::MODE_CLASS; }
                player->GetSession()->SendTrainerList(me);
                return;
            }
            if (gossipListId == 4) { player->GetSession()->SendShowBank(me->GetGUID()); return; }             // My bank
            if (gossipListId == 5) { player->GetSession()->SendAuctionHello(me->GetGUID(), me); return; }   // Int'l auction function
            switch (gossipListId)
            {
                case 6:   // Get online WP.point
                    WowHelper::DrawWpPoint(player, me->GetGUID());
                    return;
                case 7:   // My custom properties (the DB row closes the window; the lines go to chat)
                    CloseGossipMenuFor(player);
                    WowHelper::ShowProperties(player);
                    return;
                case 20:  // Learn Mount Skill Add Your Skill to Max -> "Your skill is full!" page (menu 900007)
                    WowHelper::LearnMountAndMaxSkills(player);
                    player->PrepareGossipMenu(me, 900007, false);
                    player->SendPreparedGossip(me);
                    return;
                case 21:  // Reset your talent
                    player->resetTalents(true);
                    player->SendTalentsInfoData(false);
                    break;
                case 24:  // Ancinet imperial weapon (weapon glow pages)
                    WowHelper::ShowGlowPage(player, me->GetGUID(), 0);
                    return;
                case 22:  // [score battlefield] -> "[Battlefield broadcast] Currently your Rank N in the server..." chat line (amdwow_killrank.cpp)
                    CloseGossipMenuFor(player);
                    KillRank::Broadcast(player);
                    return;
                case 23:  // [Rank] Hole server killing rank -> battleground scoreboard window (amdwow_killrank.cpp)
                    CloseGossipMenuFor(player);
                    KillRank::Show(player);
                    return;
                default:
                    return;
            }
            CloseGossipMenuFor(player);
        }
    };

    CreatureAI* GetAI(Creature* creature) const override { return new npc_wow_helperAI(creature); }
};

// Trainer window of the WOW HELPER: greeting "<name>, ?" and only the weapon or only the class half of trainer 900000.
class amdwow_trainer_filter : public PlayerScript
{
public:
    amdwow_trainer_filter() : PlayerScript("amdwow_trainer_filter", { PLAYERHOOK_ON_BEFORE_RECEIVE_SPELL_LIST_FROM_TRAINER, PLAYERHOOK_ON_AFTER_TRAIN_SPELL, PLAYERHOOK_ON_LOGIN, PLAYERHOOK_ON_LOGOUT }) { }

    void OnPlayerBeforeReceiveSpellListFromTrainer(Player* player, Creature* trainer, WorldPackets::NPC::TrainerList& list) override
    {
        if (trainer->GetEntry() != 900000)
            return;
        bool weapon;
        {
            std::lock_guard<std::mutex> l(WowHelper::gLock);
            auto it = WowHelper::mode.find(player->GetGUID().GetCounter());
            weapon = it != WowHelper::mode.end() && it->second == WowHelper::MODE_WEAPON;
        }
        list.Greeting = player->GetName() + ", ?";
        uint8 cls = player->getClass();
        uint32 family = WowHelper::ClassFamily(cls);
        std::erase_if(list.Spells, [&](WorldPackets::NPC::TrainerListSpell const& s)
        {
            bool w = WowHelper::IsWeaponSpell(s.SpellID);
            if (weapon)
                return !w || !WowHelper::ClassCanUse(cls, s.SpellID);
            if (!w && cls == CLASS_DEATH_KNIGHT && WowHelper::IsDkNoFamilySpell(s.SpellID))
                return false;
            return w || WowHelper::SpellFamilyOf(s.SpellID) != family;   // class window: only the viewer's own class spells (iZcW 0:40 rogue list)
        });
    }

    // a newly trained weapon skill starts at 1; the original filled skills up right away (footage: "Your skill in Bows has increased to 1", then 375)
    void OnPlayerAfterTrainSpell(Player* player, Creature* trainer, uint32 spellId) override
    {
        if (trainer && trainer->GetEntry() == 900000 && WowHelper::IsWeaponSpell(spellId))
            player->UpdateSkillsToMaxSkillsForLevel();
    }

    void OnPlayerLogin(Player* player) override
    {
        std::lock_guard<std::mutex> l(WowHelper::gLock);
        WowHelper::wpClock[player->GetGUID().GetCounter()] = GameTime::GetGameTime().count();
    }
    void OnPlayerLogout(Player* player) override
    {
        std::lock_guard<std::mutex> l(WowHelper::gLock);
        WowHelper::mode.erase(player->GetGUID().GetCounter());
        WowHelper::wpClock.erase(player->GetGUID().GetCounter());
        WowHelper::glowPreview.erase(player->GetGUID().GetCounter());   // the preview is visual only, nothing to restore
    }
};

class amdwow_hub_snap : public AllCreatureScript
{
public:
    amdwow_hub_snap() : AllCreatureScript("amdwow_hub_snap") { }

    void OnCreatureAddWorld(Creature* creature) override
    {
        uint32 e = creature->GetEntry();
        bool staged = Amdwow::Hub::IsStaged(creature->GetSpawnId());
        if ((!staged && (e < 900001 || (e > 900079 && (e < 900090 || e > 900095)))) || !creature->GetMap())   // 900070-079 VoA NO.x, 900090-095 task Center quest bosses
            return;
        if (Amdwow::Hub::IsHandPlaced(creature->GetSpawnId()))
            return;
        float x = creature->GetPositionX(), y = creature->GetPositionY();
        // search from just above the spawn point: starting 30 yd up found the Stormwind wall top (vip items Shopping Center at Z 120.6, ground 91.7)
        float z = creature->GetMap()->GetHeight(creature->GetPhaseMask(), x, y, creature->GetPositionZ() + 3.0f, true, 50.0f);
        if (z > INVALID_HEIGHT && std::fabs(z - creature->GetPositionZ()) < 15.0f)
            creature->Relocate(x, y, z, creature->GetOrientation());
    }
};


// Walkman magic stone (item 900002). Two menus, picked by world.amdwow_setting 'walkman_menu_year':
//  2010 (default; XBFk 1:13, 27 May 2010, window "Walkman magic stone"): 8 rows, built here.
//  2011 : the WOW HELPER main menu (DB menus 900000-900017) straight from the item, as on the 2011-12 stones.
// Both reuse the WOW HELPER submenus and their SmartAI teleports; nothing visible spawns.
namespace Walkman
{
    constexpr uint32 SENDER = 0xAD;          // DB menus: action = (menuId - 900000) * 256 + option
    constexpr uint32 SENDER_2010 = 0xAF;     // 2010 page: action = row
    char const* const RED = "8b0000"; char const* const BLUE = "2a3fc4";
    struct Row { uint8 icon; char const* text; char const* col; };
    Row const MENU_2010[] = {
        { GOSSIP_ICON_CHAT, "Instance Teleport", RED }, { GOSSIP_ICON_CHAT, " My bank", nullptr }, { GOSSIP_ICON_CHAT, "Get online WP.point", nullptr },
        { GOSSIP_ICON_TALK, "[The Transformers Change Your Mod]", BLUE }, { GOSSIP_ICON_CHAT, "Reset your talent", nullptr },
        { GOSSIP_ICON_CHAT, "[score battlefield]", RED }, { GOSSIP_ICON_INTERACT_1, "Durndholde Keep(harder)", RED },
        { GOSSIP_ICON_TABARD, " [Rank] Hole server killing rank", RED } };

    uint32 MenuYear()
    {
        if (QueryResult r = WorldDatabase.Query("SELECT value FROM amdwow_setting WHERE name='walkman_menu_year'"))
            return r->Fetch()[0].Get<uint32>();
        return 2010;
    }

    constexpr uint32 ACTION_REVIVE = 100;
    void AddReviveRow(Player* player)
    {
        if (Amdwow::ItemMenuCanRevive(player))
            AddGossipItemFor(player, GOSSIP_ICON_TAXI, "Revive", 0xAF, ACTION_REVIVE);
    }

    bool Refused(Player* player)
    {
        if (!player->InBattleground() && !player->InArena())
            return false;
        ChatHandler(player->GetSession()).SendSysMessage("You can't use this here.");
        CloseGossipMenuFor(player);
        return true;
    }

    void ShowMenu(Player* player, Item* item, uint32 menuId)
    {
        ClearGossipMenuFor(player);
        if (menuId == 900000) AddReviveRow(player);
        player->PlayerTalkClass->GetGossipMenu().SetMenuId(menuId);
        GossipMenuItemsMapBounds b = sObjectMgr->GetGossipMenuItemsMapBounds(menuId);
        for (auto it = b.first; it != b.second; ++it)
            if (sConditionMgr->IsObjectMeetToConditions(player, it->second.Conditions))   // faction rows, class-only trainer rows
                AddGossipItemFor(player, it->second.OptionIcon, it->second.OptionText, SENDER, (menuId - 900000) * 256 + it->second.OptionID);
        SendGossipMenuFor(player, menuId + 10000, item->GetGUID());
    }

    void Show2010(Player* player, Item* item)
    {
        ClearGossipMenuFor(player);
        AddReviveRow(player);
        for (uint32 i = 0; i < std::size(MENU_2010); ++i)
            AddGossipItemFor(player, MENU_2010[i].icon, MENU_2010[i].col ? Acore::StringFormat("|cff{}{}|r", MENU_2010[i].col, MENU_2010[i].text) : std::string(MENU_2010[i].text), SENDER_2010, i);
        SendGossipMenuFor(player, 910000, item->GetGUID());   // "What can I do for ya?"
    }

    // The trainer window needs a trainer creature in range: summon an invisible copy of the WOW HELPER (same trainer list, same
    // "WOW HELPER Trainer" title) next to the player for two minutes. amdwow_trainer_filter does the weapon/class split as for the NPC.
    // No CloseGossipMenuFor before the window: the stock order, the client swaps the stone's gossip frame for the window.
    void OpenTrainer(Player* player, uint8 mode)
    {
        if (Refused(player))
            return;
        float o = player->GetOrientation();
        Creature* t = player->SummonCreature(900000, player->GetPositionX() + std::cos(o), player->GetPositionY() + std::sin(o), player->GetPositionZ(), o + float(M_PI), TEMPSUMMON_TIMED_DESPAWN, 120000);
        if (!t)
        {
            CloseGossipMenuFor(player);
            return;
        }
        t->SetDisplayId(11686);   // invisible stalker model
        t->SetObjectScale(1.0f);
        t->SetUnitFlag(UNIT_FLAG_NOT_SELECTABLE);
        t->SetReactState(REACT_PASSIVE);
        t->SetNpcFlag(UNIT_NPC_FLAG_TRAINER);   // the template is gossip-only; buying a spell needs the trainer flag on the copy
        { std::lock_guard<std::mutex> l(WowHelper::gLock); WowHelper::mode[player->GetGUID().GetCounter()] = mode; }
        ObjectGuid tg = t->GetGUID();
        player->m_Events.AddEventAtOffset([player, tg]()
        {
            if (Creature* c = ObjectAccessor::GetCreature(*player, tg))
                player->GetSession()->SendTrainerList(c);
        }, 700ms);
    }

    void OpenBank(Player* player) { if (!Refused(player)) player->GetSession()->SendShowBank(player->GetGUID()); }
    void OpenAuction(Player* player)   // needs an auctioneer to talk to: a short-lived invisible one
    {
        if (Refused(player))
            return;
        uint32 entry = player->GetTeamId() == TEAM_ALLIANCE ? 8671 : 8673;
        if (Creature* a = player->SummonCreature(entry, player->GetPositionX() + std::cos(player->GetOrientation()), player->GetPositionY() + std::sin(player->GetOrientation()), player->GetPositionZ(), 0, TEMPSUMMON_TIMED_DESPAWN, 300000))
        {
            a->SetDisplayId(11686);
            a->SetUnitFlag(UNIT_FLAG_NOT_SELECTABLE);
            ObjectGuid ag = a->GetGUID();   // same delay as OpenTrainer: the client must know the auctioneer first
            player->m_Events.AddEventAtOffset([player, ag]()
            {
                if (Creature* c = ObjectAccessor::GetCreature(*player, ag))
                    player->GetSession()->SendAuctionHello(ag, c);
            }, 700ms);
        }
        else
            CloseGossipMenuFor(player);
    }
    void ResetTalents(Player* player)
    {
        if (Refused(player))
            return;
        player->resetTalents(true);
        player->SendTalentsInfoData(false);
        CloseGossipMenuFor(player);
    }
}

class item_walkman_stone : public ItemScript
{
public:
    item_walkman_stone() : ItemScript("item_walkman_stone") { }
    bool OnUse(Player* player, Item* item, SpellCastTargets const& /*targets*/) override
    {
        if (player->IsInCombat())
            return true;
        if (Walkman::MenuYear() == 2010)
            Walkman::Show2010(player, item);
        else
            Walkman::ShowMenu(player, item, 900000);
        return true;
    }
    void OnGossipSelect(Player* player, Item* item, uint32 sender, uint32 action) override
    {
        // the rules of OnUse hold for every row, also for a menu that was opened before combat (amdwow_itemmenu.h)
        if (!Amdwow::ItemMenuUsable(player))
        {
            CloseGossipMenuFor(player);
            return;
        }
        if (sender == Walkman::SENDER_2010)
        {
            switch (action)
            {
                case Walkman::ACTION_REVIVE:
                    CloseGossipMenuFor(player);
                    if (Amdwow::ItemMenuCanRevive(player)) { player->ResurrectPlayer(1.0f); player->SpawnCorpseBones(); }
                    return;
                case 0: Walkman::ShowMenu(player, item, 900004); return;                       // Instance Teleport (the WOW HELPER category list)
                case 1: Walkman::OpenBank(player); return;
                case 2: WowHelper::DrawWpPoint(player, item->GetGUID(), Walkman::SENDER, (900016 - 900000) * 256); return;
                case 4: Walkman::ResetTalents(player); return;
                case 6:                                                                          // Durnholde Keep, same spot as the WOW HELPER Drop list row
                    CloseGossipMenuFor(player);
                    if (Amdwow::ItemMenuCanLeave(player))
                        player->TeleportTo(0, -483.455f, -1426.23f, 89.19156f, 4.344213f);
                    return;
                case 3:
                    if (uint32 display = Amdwow::RandomMorphDisplay())
                        player->SetDisplayId(display);
                    player->SetObjectScale(frand(0.3f, 2.5f));
                    Walkman::Show2010(player, item);
                    return;
                case 7:   // [Rank] Hole server killing rank: the same scoreboard as the WOW HELPER row (amdwow_killrank.cpp)
                    CloseGossipMenuFor(player);
                    KillRank::Show(player);
                    return;
                case 5:   // [score battlefield]: rank chat line, as on the WOW HELPER
                    CloseGossipMenuFor(player);
                    KillRank::Broadcast(player);
                    return;
                default: CloseGossipMenuFor(player); return;
            }
        }
        if (sender == WowHelper::GLOW_SENDER)
        {
            WowHelper::GlowSelect(player, item->GetGUID(), action);
            return;
        }
        if (sender != Walkman::SENDER)
            return;
        uint32 menuId = 900000 + action / 256, opt = action % 256;
        GossipMenuItemsMapBounds b = sObjectMgr->GetGossipMenuItemsMapBounds(menuId);
        for (auto it = b.first; it != b.second; ++it)
            if (it->second.OptionID == opt && it->second.ActionMenuID)
            {
                Walkman::ShowMenu(player, item, it->second.ActionMenuID);
                return;
            }
        if (menuId == 900006 && opt < 14)   // Trade skill training, as on the NPC
        {
            if (Walkman::Refused(player))
                return;
            player->learnSpell(WowHelper::TRADE[opt][0]);
            player->SetSkill(WowHelper::TRADE[opt][1], 6, 450, 450);
            CloseGossipMenuFor(player);
            return;
        }
        if (menuId == 900000)
        {
            switch (opt)
            {
                case 4: Walkman::OpenBank(player); return;
                case 5: Walkman::OpenAuction(player); return;
                case 6: WowHelper::DrawWpPoint(player, item->GetGUID(), Walkman::SENDER, (900016 - 900000) * 256); return;
                case 7: CloseGossipMenuFor(player); WowHelper::ShowProperties(player); return;   // My custom properties
                case 8: Walkman::OpenTrainer(player, WowHelper::MODE_WEAPON); return;
                case 20:
                    if (Walkman::Refused(player))
                        return;
                    WowHelper::LearnMountAndMaxSkills(player);
                    Walkman::ShowMenu(player, item, 900007);   // "Your skill is full!"
                    return;
                case 21: Walkman::ResetTalents(player); return;
                case 22: CloseGossipMenuFor(player); KillRank::Broadcast(player); return;   // [score battlefield]
                case 23: CloseGossipMenuFor(player); KillRank::Show(player); return;        // [Rank] Hole server killing rank
                case 24: WowHelper::ShowGlowPage(player, item->GetGUID(), 0); return;
                default:
                    if (opt >= 10 && opt <= 19) { Walkman::OpenTrainer(player, WowHelper::MODE_CLASS); return; }
                    break;
            }
        }
        if (QueryResult t = WorldDatabase.Query("SELECT action_param1,target_x,target_y,target_z,target_o FROM smart_scripts WHERE entryorguid=900000 AND source_type=0 AND event_type=62 AND event_param1={} AND event_param2={} AND action_type=62 ORDER BY id", menuId, opt))
        {
            // faction-split rows: Horde row first, Alliance row second
            if (t->GetRowCount() > 1 && player->GetTeamId() == TEAM_ALLIANCE)
                t->NextRow();
            Field* f = t->Fetch();
            CloseGossipMenuFor(player);
            if (!Amdwow::ItemMenuCanLeave(player))   // no teleport out of combat, a battleground or an arena
                return;
            player->TeleportTo(f[0].Get<uint32>(), f[1].Get<float>(), f[2].Get<float>(), f[3].Get<float>(), f[4].Get<float>());
            return;
        }
        CloseGossipMenuFor(player);
    }
};

// An item's gossip menu (Gem, Walkman) is dropped when the player changes map, so a menu opened before a battleground, an arena or an
// instance cannot be picked from inside it (the core keeps the menu until it is replaced).
class amdwow_itemmenu_mapchange : public PlayerScript
{
public:
    amdwow_itemmenu_mapchange() : PlayerScript("amdwow_itemmenu_mapchange", { PLAYERHOOK_ON_MAP_CHANGED }) { }
    void OnPlayerMapChanged(Player* player) override
    {
        if (player->PlayerTalkClass->GetGossipMenu().GetSenderGUID().IsItem())
        {
            player->PlayerTalkClass->SendCloseGossip();
            player->PlayerTalkClass->ClearMenus();
        }
    }
};

// Demon-Stamina / Demon-Damage / Demon-Armor (items 900003-900005) need no script: each item's use spell is the buff itself
// (Sayge's Dark Fortune 23737 / 23768 / 23767).

class item_amd_swift_magic_broom : public ItemScript
{
public:
    item_amd_swift_magic_broom() : ItemScript("item_amd_swift_magic_broom") { }
    bool OnUse(Player* player, Item* /*item*/, SpellCastTargets const& /*targets*/) override
    {
        static constexpr uint32 SPELL_FLYING = 42668;
        if (player->IsMounted())   // second click dismounts, like any mount
        {
            player->RemoveAurasByType(SPELL_AURA_MOUNTED);
            return true;
        }
        SpellInfo const* flying = sSpellMgr->GetSpellInfo(SPELL_FLYING);
        if (!flying || player->GetBaseSkillValue(SKILL_RIDING) < 225 ||
            flying->CheckLocation(player->GetMapId(), player->GetZoneId(), player->GetAreaId(), player) != SPELL_CAST_OK)
            return false;   // the item's own 42683 (ground) is cast as usual
        player->CastSpell(player, SPELL_FLYING, false);
        return true;
    }
};

// Frost Dragon mounts (item 900006): right-click to learn every Frost Wyrm mount in 3.3.5 (Gladiator frost wyrms and the Frostbrood Vanquishers).
class item_frost_dragon_mounts : public ItemScript
{
public:
    item_frost_dragon_mounts() : ItemScript("item_frost_dragon_mounts") { }
    bool OnUse(Player* player, Item* item, SpellCastTargets const& /*targets*/) override
    {
        for (uint32 spell : { 65439u, 64927u, 67336u, 71810u, 72807u, 72808u })
            if (!player->HasSpell(spell))
                player->learnSpell(spell);
        player->DestroyItemCount(item->GetEntry(), 1, true);
        return true;
    }
};

void AddAmdwowDamageScripts();   // amdwow_damage.cpp
void AddAmdwowBotScripts();      // amdwow_bots.cpp
void AddAmdwowCityBattleScripts();   // amdwow_citybattle.cpp
void AddAmdwowKillRankScripts();     // amdwow_killrank.cpp
void AddAmdwowItemStockScripts();    // amdwow_itemstock.cpp
void AddAmdwowScorePlateScripts();   // amdwow_scoreplate.cpp
void AddAmdwowStaffScripts();        // amdwow_staff.cpp
void AddAmdwowGmToolsScripts();      // amdwow_gmtools.cpp
void AddAmdwowProfileScripts();      // amdwow_profile.cpp
void AddAmdwowAnnounceScripts();     // amdwow_announce.cpp
void AddAmdwowSharedCreditScripts(); // amdwow_shared_credit.cpp
void AddAmdwowWorldPvpScripts();     // amdwow_worldpvp.cpp
void AddAmdwowTestBotScripts();
void AddAmdwowBotLifeScripts();      // amdwow_botlife.cpp
void AddAmdwowBotRetargetScripts();  // amdwow_bot_retarget.cpp
void AddAmdwowBotProgressScripts();  // amdwow_botprogress.cpp
void AddAmdwowBotPlayScripts();      // amdwow_botplay.cpp
void AddAmdwowBotSocialScripts();    // amdwow_botsocial.cpp
void AddAmdwowBotPvpScripts();       // amdwow_botpvp.cpp
void AddAmdwowDuelLabScripts();
void AddAmdwowTalentVariantScripts(); // amdwow_talentvariants.cpp
void AddAmdwowBonesScripts();       // amdwow_bones.cpp
void AddAmdwowBossShieldScripts();  // amdwow_bossshield.cpp (2010 boss rule: no PvP on a player fighting a boss)
void AddAmdwowQuestMarkScripts();   // amdwow_questmarks.cpp
void AddAmdwowArenaCoverScripts(); // amdwow_arenacover.cpp (bot pillar / line-of-sight play in arenas)
void AddAmdwowArenaCompsScripts(); // amdwow_arenacomps.cpp (bot arena team compositions, healers per bracket)
void AddAmdwowLabCrowdScripts();
void AddAmdwowDuelLogScripts();    // amdwow_duellog.cpp (one log file per duel behind amdwow_setting duel_log)
void AddAmdwowArenaLogScripts();   // amdwow_arenalog.cpp (one log file per arena match: snapshots, casts, auras)
void AddAmdwowArenaScripts();      // amdwow_arena.cpp (the bot arena team closest in MMR answers a real player's rated queue)
void AddAmdwowBotReleaseScripts();  // amdwow_botrelease.cpp (party bots of a player release after a while instead of waiting for a res)
void AddAmdwowCrashLogScripts();
void AddAmdwowWorldFightScripts();  // amdwow_worldfight.cpp (who is left alone after coming back, record of deaths and fights)
void AddAmdwowBossSpellScripts();   // amdwow_bossspells.cpp (Surge of Power target rule for custom bosses)
void AddAmdwowLootBonusScripts();      // amdwow_lootbonus.cpp (VIP and City Battle loot bonus, whole lists together)
void AddAmdwowSharedCooldownScripts(); // amdwow_sharedcooldown.cpp (Every Man for Himself and the PvP trinket share 2 minutes)
void AddAmdwowDkRunesScripts();     // amdwow_dkrunes.cpp (death knights: price of an avoided strike)
void AddAmdwowCharDeleteScripts();  // amdwow_chardelete.cpp (module rows of a deleted character are removed with it)
void AddAmdwowWorldWatchDamageScripts();  // developer tool (stub), registered after every script that can change the damage
void AddAmdwowWorldWatchScripts();  // developer tool (amdwow_devtools_stub.cpp)
void AddAmdwowBotVerifyScripts();   // developer tool (amdwow_devtools_stub.cpp)

void Addmod_amdwowScripts()
{
    AddAmdwowWorldWatchScripts();   // first: a chat hook of a later script can end the line before the others see it
    AddAmdwowVipScripts();
    AddAmdwowDamageScripts();
    AddAmdwowBotScripts();
    AddAmdwowCityBattleScripts();
    AddAmdwowScorePlateScripts();
    AddAmdwowKillRankScripts();
    AddAmdwowItemStockScripts();
    AddAmdwowStaffScripts();
    AddAmdwowGmToolsScripts();
    AddAmdwowProfileScripts();
    AddAmdwowCrashLogScripts();
    AddAmdwowAnnounceScripts();
    AddAmdwowSharedCreditScripts();
    AddAmdwowWorldPvpScripts();
    AddAmdwowTestBotScripts();
    AddAmdwowBotLifeScripts();
    AddAmdwowBotRetargetScripts();
    AddAmdwowBotProgressScripts();
    AddAmdwowBotPlayScripts();
    AddAmdwowBotSocialScripts();
    AddAmdwowBotPvpScripts();
    AddAmdwowDuelLabScripts();
    AddAmdwowTalentVariantScripts();
    AddAmdwowBonesScripts();
    AddAmdwowBossShieldScripts();
    AddAmdwowQuestMarkScripts();
    AddAmdwowWorldFightScripts();   // before the bots' release: both listen for a resurrection
    AddAmdwowBotReleaseScripts();
    AddAmdwowBossSpellScripts();
    AddAmdwowLootBonusScripts();
    AddAmdwowSharedCooldownScripts();
    AddAmdwowDkRunesScripts();
    AddAmdwowCharDeleteScripts();
    AddAmdwowArenaScripts();
    AddAmdwowArenaLogScripts();
    AddAmdwowLabCrowdScripts();
    AddAmdwowDuelLogScripts();
    AddAmdwowBotVerifyScripts();
    AddAmdwowArenaCoverScripts();
    AddAmdwowArenaCompsScripts();
    AddAmdwowHubScripts();
    new amdwow_hub_snap();
    new npc_wow_helper();
    new amdwow_trainer_filter();
    new item_walkman_stone();
    new amdwow_itemmenu_mapchange();
    new item_frost_dragon_mounts();
    new item_amd_swift_magic_broom();
    new amdwow_player_script();
    new amdwow_st_commandscript();
    AddAmdwowWorldWatchDamageScripts();   // last, see above
}
