#include "amdwow_botlife.h"
#include "amdwow_botplay.h"
#include "amdwow_botsocial.h"
#include "amdwow_bots.h"
#include "amdwow_vip.h"
#include "AreaDefines.h"
#include "Channel.h"
#include "ChannelMgr.h"
#include "CharacterCache.h"
#include "Chat.h"
#include "ChatCommand.h"
#include "CommandScript.h"
#include "DatabaseEnv.h"
#include "DBCStores.h"
#include "GameTime.h"
#include "Group.h"
#include "Guild.h"
#include "GuildMgr.h"
#include "Item.h"
#include "Log.h"
#include "ObjectAccessor.h"
#include "ObjectMgr.h"
#include "Player.h"
#include "Random.h"
#include "ScriptMgr.h"
#include "StringFormat.h"
#include "World.h"
#include "WorldPacket.h"
#include "WorldSession.h"
#include "WorldSessionMgr.h"
#include "WorldState.h"
#include "Playerbots.h"
#include "PlayerbotAI.h"
#include "RandomPlayerbotMgr.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <deque>
#include <functional>
#include <map>
#include <mutex>
#include <shared_mutex>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace Amdwow { void ColourBotChat(Player* bot, uint32 type, std::string& msg); }   // amdwow_vip.cpp: VIP chat colour of a dressed bot
bool AmdwowDuelLabBusy(Player* p);

using namespace Acore::ChatCommands;
using namespace Amdwow::BotLife;

namespace
{
    // ------------------------------------------------------------------ settings
    struct Settings
    {
        bool on = true, chat = true, react = true, whisper = true, showoff = true, titles = true, guildNames = true, guildInvite = false;
        uint32 officerSec = 50, generalSec = 150, saySec = 45, guildSec = 150, gmAskMin = 240, showSec = 90, glowPct = 50, repeatMin = 10;
    };
    Settings cfg;
    bool cakeOn = true, cakePay = false;   // Graccu's fruitcake (FruitcakePass)
    std::atomic<uint32> persWeight[PERS_COUNT] = { 20, 25, 15, 15, 25 };

    std::shared_mutex persLock;
    std::unordered_map<uint32, uint8> persOverride;   // guid -> personality (characters.amdwow_bot_profile)

    char const* const PERS_NAMES[PERS_COUNT] = { "pvp", "collector", "helper", "chatty", "silent" };

    uint32 Hash(uint32 guid, uint32 salt)
    {
        uint32 h = guid * 2654435761u ^ (salt * 0x9E3779B9u + 0x7F4A7C15u);
        h ^= h >> 15; h *= 0x85EBCA6Bu; h ^= h >> 13; h *= 0xC2B2AE35u; h ^= h >> 16;
        return h;
    }

    // ------------------------------------------------------------------ text
    struct Line { std::string text; uint32 weight; uint8 pmask; uint8 minVip; };
    std::unordered_map<std::string, std::vector<Line>> texts;
    std::vector<std::pair<std::string, uint8>> guildNames;   // name, team (0 Alliance, 1 Horde, 2 either)

    std::mutex recentLock;
    std::deque<std::pair<uint32, std::string>> recentBosses;   // game time, boss name (kill feed)
    char const* const FALLBACK_BOSSES[] = { "NO.1 BOSS", "NO.3 BOSS", "NO.5 BOSS", "NO.7 BOSS", "Andhaka", "Frigg", "Virupakkha",
                                            "William Wallace", "A very small Panda", "Winnie the Pooh", "God Dogs", "Durnholde BOSS1" };

    // ------------------------------------------------------------------ events (queued from any thread)
    enum EvKind : uint8 { EV_BOSS, EV_LOOT, EV_CB, EV_WHISPER, EV_LINE, EV_SAY };
    enum LineChan : uint8 { CH_OFFICER, CH_GUILD, CH_SAY };
    struct Ev
    {
        uint32 due = 0;
        uint8 kind = 0;
        ObjectGuid a, b;               // EV_BOSS killer / EV_LOOT looter / EV_WHISPER sender, bot / EV_LINE speaker (empty = pick) + target
        std::string s1, s2, s3;        // names, boss, item link, message, key
        TeamId team = TEAM_NEUTRAL;    // EV_CB / EV_LINE speaker team (NEUTRAL = any)
        uint32 n = 0, n2 = 0;          // EV_BOSS 1 = a bot team's kill / EV_CB event / EV_LINE channel; n2 guild id
    };
    std::mutex evLock;
    std::vector<Ev> incoming;   // filled by hooks (map threads)
    std::vector<Ev> pending;    // world thread only
    std::unordered_map<uint32, uint32> lootCooldown;   // player guid -> game time (under evLock)
    std::unordered_map<uint32, uint32> sayCooldown;    // player guid -> game time of his last /say that may get an answer (under evLock)

    uint32 Now() { return uint32(GameTime::GetGameTime().count()); }

    void Queue(Ev&& e)
    {
        std::lock_guard g(evLock);
        if (incoming.size() < 500)
            incoming.push_back(std::move(e));
    }

    // ------------------------------------------------------------------ stats
    std::unordered_map<std::string, uint32> said;   // key -> lines sent since start
    // /say and whisper diagnostics, world thread only
    uint32 sayHeard = 0, sayHidden = 0, sayInRange = 0, saySkipBusy = 0, saySkipSilent = 0, sayNobody = 0, sayRolledOut = 0, sayAnswered = 0;
    uint32 whisperQuietSkips = 0;
    std::unordered_map<uint64, uint32> whisperQuiet;   // bot<<32|player -> game time until which that player's chatter is let go
    // last lines said, shown by .botlife lines
    std::mutex linesLock;
    std::deque<std::string> lastLines;
    void Remember(Player* bot, char const* chan, std::string const& key, std::string const& line, Player* to = nullptr)
    {
        std::lock_guard l(linesLock);
        lastLines.push_back(Acore::StringFormat("[{}] {} {}{} ({}): {}", uint32(GameTime::GetGameTime().count() % 86400), chan, bot->GetName(),
                                                to ? " -> " + to->GetName() : "", key, line));
        if (lastLines.size() > 60)
            lastLines.pop_front();
    }
    uint32 titlesGiven = 0, glowsGiven = 0, guildsRenamed = 0, invitesSent = 0;

    // ------------------------------------------------------------------ titles
    std::array<std::vector<CharTitlesEntry const*>, PERS_COUNT> titlePool;
    std::array<std::vector<CharTitlesEntry const*>, 2> pvpRankPool;   // Alliance, Horde ranks
    std::unordered_set<uint32> titleTried;

    std::unordered_set<uint32> invited;          // real player guids a bot guild already invited
    std::unordered_map<uint32, uint32> firstSeen; // real player guid -> game time seen online (for the invite delay)
    struct BotGuild { uint32 id; ObjectGuid leader; uint8 team; };
    std::vector<BotGuild> botGuilds;              // refreshed by GuildPass
    std::unordered_set<uint32> botGuildIdSet;     // bot-only guilds (GuildPass)
    std::unordered_set<uint32> BotGuildIds() { return botGuildIdSet; }

    std::string Lower(std::string s)
    {
        std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return std::tolower(c); });
        return s;
    }

    std::string NormTitle(char const* raw)
    {
        std::string s = raw ? raw : "";
        size_t p = s.find("%s");
        if (p != std::string::npos)
            s.erase(p, 2);
        while (!s.empty() && (s.front() == ' ' || s.front() == ','))
            s.erase(s.begin());
        while (!s.empty() && s.back() == ' ')
            s.pop_back();
        return s;
    }

    void LoadTitles()
    {
        std::unordered_map<std::string, std::vector<CharTitlesEntry const*>> byName;
        for (uint32 i = 0; i < sCharTitlesStore.GetNumRows(); ++i)
            if (CharTitlesEntry const* t = sCharTitlesStore.LookupEntry(i))
                byName[NormTitle(t->nameMale[0])].push_back(t);
        auto fill = [&](std::vector<CharTitlesEntry const*>& pool, std::initializer_list<char const*> names)
        {
            pool.clear();
            for (char const* n : names)
            {
                auto it = byName.find(n);
                if (it != byName.end())
                    pool.push_back(it->second.front());
            }
        };
        fill(titlePool[PERS_PVP], { "Gladiator", "Duelist", "Rival", "Challenger", "Merciless Gladiator", "Vengeful Gladiator", "Brutal Gladiator",
                                    "Deadly Gladiator", "Furious Gladiator", "Relentless Gladiator", "Wrathful Gladiator", "Conqueror", "Justicar" });
        fill(titlePool[PERS_COLLECTOR], { "the Kingslayer", "Champion of the Frozen Wastes", "of the Nightfall", "Twilight Vanquisher", "the Immortal",
                                          "the Undying", "Starcaller", "the Light of Dawn", "Conqueror of Ulduar", "Champion of Ulduar", "Herald of the Titans" });
        fill(titlePool[PERS_HELPER], { "the Patient", "the Exalted", "Ambassador", "the Diplomat", "Crusader", "the Argent Champion", "Guardian of Cenarius" });
        fill(titlePool[PERS_CHATTY], { "Jenkins", "the Love Fool", "Merrymaker", "the Noble", "Brewmaster", "the Hallowed", "Elder", "the Pilgrim", "the Insane" });
        fill(titlePool[PERS_SILENT], { "the Explorer", "the Seeker", "Loremaster", "Chef", "Salty", "the Malefic" });
        fill(pvpRankPool[0], { "Sergeant", "Master Sergeant", "Knight", "Knight-Lieutenant", "Knight-Captain", "Knight-Champion", "Lieutenant Commander", "Commander" });
        fill(pvpRankPool[1], { "Senior Sergeant", "First Sergeant", "Stone Guard", "Blood Guard", "Legionnaire", "Centurion", "Champion", "Lieutenant General" });
        uint32 n = pvpRankPool[0].size() + pvpRankPool[1].size();
        for (auto const& p : titlePool) n += p.size();
        LOG_INFO("module", "AMDWoW bot life: {} titles found for the bot title pools", n);
    }

    void LoadAll()
    {
        cfg = Settings();
        cakeOn = true; cakePay = false;
        if (QueryResult r = WorldDatabase.Query("SELECT name, value FROM amdwow_setting WHERE name LIKE 'botlife%'"))
            do
            {
                std::string n = r->Fetch()[0].Get<std::string>();
                int32 v = r->Fetch()[1].Get<int32>();
                uint32 u = uint32(std::max(0, v));
                if (n == "botlife") cfg.on = v != 0;
                else if (n == "botlife_chat") cfg.chat = v != 0;
                else if (n == "botlife_react") cfg.react = v != 0;
                else if (n == "botlife_whisper") cfg.whisper = v != 0;
                else if (n == "botlife_showoff") cfg.showoff = v != 0;
                else if (n == "botlife_titles") cfg.titles = v != 0;
                else if (n == "botlife_guild_names") cfg.guildNames = v != 0;
                else if (n == "botlife_guild_invite") cfg.guildInvite = v != 0;
                else if (n == "botlife_cake") cakeOn = v != 0;
                else if (n == "botlife_cake_pay") cakePay = v != 0;
                else if (n == "botlife_officer_sec") cfg.officerSec = std::max<uint32>(5, u);
                else if (n == "botlife_general_sec") cfg.generalSec = std::max<uint32>(10, u);
                else if (n == "botlife_say_sec") cfg.saySec = std::max<uint32>(10, u);
                else if (n == "botlife_guild_sec") cfg.guildSec = std::max<uint32>(10, u);
                else if (n == "botlife_gm_ask_min") cfg.gmAskMin = std::max<uint32>(5, u);
                else if (n == "botlife_show_sec") cfg.showSec = std::max<uint32>(10, u);
                else if (n == "botlife_repeat_min") cfg.repeatMin = std::min<uint32>(120, u);
                else if (n == "botlife_glow_pct") cfg.glowPct = std::min<uint32>(100, u);
                else if (n.size() == 10 && n.starts_with("botlife_p") && n[9] >= '0' && n[9] <= '4')
                    persWeight[n[9] - '0'] = u;
            } while (r->NextRow());

        texts.clear();
        uint32 lines = 0;
        if (QueryResult r = WorldDatabase.Query("SELECT `key`, `text`, `weight`, `pers_mask`, `min_vip` FROM amdwow_bot_text"))
            do
            {
                Field* f = r->Fetch();
                texts[f[0].Get<std::string>()].push_back({ f[1].Get<std::string>(), std::max<uint32>(1, f[2].Get<uint32>()), f[3].Get<uint8>(), f[4].Get<uint8>() });
                ++lines;
            } while (r->NextRow());

        guildNames.clear();
        if (QueryResult r = WorldDatabase.Query("SELECT name, team FROM amdwow_bot_guild_name ORDER BY sort"))
            do guildNames.push_back({ r->Fetch()[0].Get<std::string>(), r->Fetch()[1].Get<uint8>() }); while (r->NextRow());

        {
            std::unordered_map<uint32, uint8> ov;
            if (QueryResult r = CharacterDatabase.Query("SELECT guid, personality FROM amdwow_bot_profile"))
                do ov[r->Fetch()[0].Get<uint32>()] = std::min<uint8>(r->Fetch()[1].Get<uint8>(), PERS_COUNT - 1); while (r->NextRow());
            std::unique_lock lock(persLock);
            persOverride.swap(ov);
        }
        invited.clear();
        if (QueryResult r = CharacterDatabase.Query("SELECT guid FROM amdwow_botlife_invited"))
            do invited.insert(r->Fetch()[0].Get<uint32>()); while (r->NextRow());

        LOG_INFO("module", "AMDWoW bot life: {} ({} chat lines in {} keys, {} guild names, officer {} s, general {} s, say {} s)",
                 cfg.on ? "on" : "off", lines, texts.size(), guildNames.size(), cfg.officerSec, cfg.generalSec, cfg.saySec);
    }

    bool IsRandomBot(Player* p) { return p && sRandomPlayerbotMgr.IsRandomBot(p); }

    // ------------------------------------------------------------------ placeholders
    std::string ItemLink(ItemTemplate const* t)
    {
        if (!t)
            return "";
        uint32 q = std::min<uint32>(t->Quality, MAX_ITEM_QUALITY - 1);
        return Acore::StringFormat("|c{:08x}|Hitem:{}:0:0:0:0:0:0:0:0:80|h[{}]|h|r", ItemQualityColors[q], t->ItemId, t->Name1);
    }

    bool Showy(ItemTemplate const* t) { return t && (t->ItemId >= 900000 || t->Quality >= ITEM_QUALITY_EPIC) && !Amdwow::Bots::IsShowItem(t->ItemId); }

    std::string WeaponLink(Player* p)
    {
        Item* mh = p ? p->GetItemByPos(INVENTORY_SLOT_BAG_0, EQUIPMENT_SLOT_MAINHAND) : nullptr;
        return mh && Showy(mh->GetTemplate()) ? ItemLink(mh->GetTemplate()) : "";
    }

    std::string GearLink(Player* p)
    {
        static uint8 const slots[] = { EQUIPMENT_SLOT_HEAD, EQUIPMENT_SLOT_SHOULDERS, EQUIPMENT_SLOT_CHEST, EQUIPMENT_SLOT_LEGS, EQUIPMENT_SLOT_NECK,
                                       EQUIPMENT_SLOT_TRINKET1, EQUIPMENT_SLOT_MAINHAND, EQUIPMENT_SLOT_RANGED };
        std::vector<ItemTemplate const*> c;
        for (uint8 s : slots)
            if (Item* it = p->GetItemByPos(INVENTORY_SLOT_BAG_0, s))
                if (Showy(it->GetTemplate()))
                    c.push_back(it->GetTemplate());
        return c.empty() ? "" : ItemLink(Acore::Containers::SelectRandomContainerElement(c));
    }

    char const* ClassShort(uint8 cls)
    {
        switch (cls)
        {
            case CLASS_WARRIOR: return "war"; case CLASS_PALADIN: return "pala"; case CLASS_HUNTER: return "hunter"; case CLASS_ROGUE: return "rogue";
            case CLASS_PRIEST: return "priest"; case CLASS_DEATH_KNIGHT: return "dk"; case CLASS_SHAMAN: return "shammy"; case CLASS_MAGE: return "mage";
            case CLASS_WARLOCK: return "lock"; case CLASS_DRUID: return "druid"; default: return "char";
        }
    }

    std::string BossName(std::string const& given)
    {
        if (!given.empty())
            return given;
        {
            std::lock_guard g(recentLock);
            uint32 now = Now();
            while (!recentBosses.empty() && now - recentBosses.front().first > HOUR)
                recentBosses.pop_front();
            if (!recentBosses.empty() && urand(0, 2))
                return recentBosses[urand(0, recentBosses.size() - 1)].second;
        }
        return FALLBACK_BOSSES[urand(0, std::size(FALLBACK_BOSSES) - 1)];
    }

    int32 CbMinutes()   // minutes to the next City Battle, -1 while it runs or unknown
    {
        if (sWorldState->getWorldState(900100))   // CityBattle::WS_RUNNING
            return -1;
        int64 next = int64(sWorldState->getWorldState(900102));   // CityBattle::WS_NEXT_START (unix time)
        int64 now = GameTime::GetGameTime().count();
        if (!next || next < now)
            return -1;
        return int32((next - now + 59) / 60);
    }

    struct Ctx { Player* bot = nullptr; Player* target = nullptr; std::string killer, boss, item, price; };

    bool Replace(std::string& s, std::string const& key, std::function<std::string()> const& value)
    {
        size_t p = s.find(key);
        if (p == std::string::npos)
            return true;
        std::string v = value();
        if (v.empty())
            return false;
        while (p != std::string::npos)
        {
            s.replace(p, key.size(), v);
            p = s.find(key, p + v.size());
        }
        return true;
    }

    // Fills a line; empty = a placeholder had no value (the caller tries another line).
    std::string Fill(std::string s, Ctx const& c)
    {
        Player* b = c.bot;
        bool ok = Replace(s, "%theirweapon", [&] { return WeaponLink(c.target); })
            && Replace(s, "%myweapon", [&] { return WeaponLink(b); })
            && Replace(s, "%myitem", [&] { return GearLink(b); })
            && Replace(s, "%item", [&] { return c.item; })
            && Replace(s, "%price", [&] { return c.price; })
            && Replace(s, "%target", [&] { return c.target ? c.target->GetName() : std::string(); })
            && Replace(s, "%killer", [&] { return c.killer; })
            && Replace(s, "%boss", [&] { return BossName(c.boss); })
            && Replace(s, "%cb_min", [&] { int32 m = CbMinutes(); return m > 0 ? std::to_string(m) : std::string(); })
            && Replace(s, "%faction", [&] { return std::string(b->GetTeamId() == TEAM_HORDE ? "horde" : "alliance"); })
            && Replace(s, "%enemyhub", [&] { return std::string(b->GetTeamId() == TEAM_HORDE ? "sw" : "durotar"); })
            && Replace(s, "%enemy", [&] { return std::string(b->GetTeamId() == TEAM_HORDE ? "ally" : "horde"); })
            && Replace(s, "%vip", [&] { uint8 v = Amdwow::Bots::KitVipLevel(b); return v ? std::to_string(Package::ArmorTier(v)) : std::string(); })
            && Replace(s, "%classshort", [&] { return std::string(ClassShort(b->getClass())); })
            && Replace(s, "%myguild", [&] { Guild* g = b->GetGuild(); return g ? g->GetName() : std::string(); });
        return ok ? s : "";
    }

    std::map<std::pair<uint32, std::string>, uint32> heard;   // map, text -> game time

    bool HeardLately(Player const* bot, std::string const& text)
    {
        auto it = heard.find({ bot->GetMapId(), text });
        return it != heard.end() && Now() - it->second < cfg.repeatMin * MINUTE;
    }

    void Heard(Player const* bot, std::string const& text)
    {
        uint32 now = Now();
        if (heard.size() > 500)
            for (auto it = heard.begin(); it != heard.end();)
                it = now - it->second >= cfg.repeatMin * MINUTE ? heard.erase(it) : std::next(it);
        heard[{ bot->GetMapId(), text }] = now;
    }

    // fresh: leave out what was said here lately (HeardLately); nothing left = the bot says nothing
    std::string Pick(std::string const& key, Ctx const& c, bool fresh = false)
    {
        auto it = texts.find(key);
        if (it == texts.end() || !c.bot)
            return "";
        uint8 pers = PersonalityOf(c.bot);
        uint8 vip = Amdwow::Bots::KitVipLevel(c.bot);
        std::vector<Line const*> fit;
        uint32 sum = 0;
        for (Line const& l : it->second)
            if ((!l.pmask || (l.pmask & (1 << pers))) && vip >= l.minVip && !(fresh && HeardLately(c.bot, l.text)))
            {
                fit.push_back(&l);
                sum += l.weight;
            }
        for (uint32 attempt = 0; attempt < 6 && sum; ++attempt)
        {
            uint32 roll = urand(0, sum - 1);
            for (Line const* l : fit)
            {
                if (roll >= l->weight) { roll -= l->weight; continue; }
                std::string s = Fill(l->text, c);
                if (!s.empty() && !(fresh && HeardLately(c.bot, s)))
                    return s;
                break;
            }
        }
        return "";
    }

    void Awake(Player* bot)
    {
        if (bot->isAFK())
            bot->ToggleAFK();
    }

    void SayOfficer(Player* bot, std::string text)
    {
        Awake(bot);
        Amdwow::ColourBotChat(bot, CHAT_MSG_OFFICER, text);
        WorldPacket data;
        ChatHandler::BuildChatPacket(data, CHAT_MSG_OFFICER, LANG_UNIVERSAL, bot, nullptr, text);
        sWorldSessionMgr->SendGlobalMessage(&data);   // real sessions only (bot sessions are not in WorldSessionMgr)
    }

    bool SayGeneral(Player* bot, uint32 zoneId, std::string text)
    {
        AreaTableEntry const* zone = sAreaTableStore.LookupEntry(zoneId);
        ChannelMgr* cm = ChannelMgr::forTeam(bot->GetTeamId());
        if (!zone || !cm)
            return false;
        Awake(bot);
        std::string name = Acore::StringFormat("General - {}", zone->area_name[sWorld->GetDefaultDbcLocale()]);
        Channel* ch = cm->GetJoinChannel(name, 1);   // ChatChannels.dbc 1 = General
        if (!ch)
            return false;
        ch->JoinChannel(bot, "");   // already a member: the core only tells the bot so (Channel::IsOn is private)
        Amdwow::ColourBotChat(bot, CHAT_MSG_CHANNEL, text);
        ch->Say(bot->GetGUID(), text, LANG_UNIVERSAL);
        return true;
    }

    void SayNear(Player* bot, std::string const& text)
    {
        Awake(bot);
        bot->Say(text, bot->GetTeamId() == TEAM_HORDE ? LANG_ORCISH : LANG_COMMON);   // Player::Say runs the chat hooks (VIP colour)
    }

    bool SayGuild(Player* bot, std::string text)
    {
        Guild* g = bot->GetGuild();
        if (!g)
            return false;
        Awake(bot);
        Amdwow::ColourBotChat(bot, CHAT_MSG_GUILD, text);
        g->BroadcastToGuild(bot->GetSession(), false, text, LANG_UNIVERSAL);
        return true;
    }

    bool Speak(Player* bot, uint8 chan, std::string const& key, Ctx c)
    {
        if (!bot)
            return false;
        c.bot = bot;
        if (chan != CH_OFFICER && chan != CH_GUILD && (bot->HasStealthAura() || bot->HasInvisibilityAura() || bot->HasAuraType(SPELL_AURA_FEIGN_DEATH)))
            return false;
        bool aloud = chan != CH_OFFICER && chan != CH_GUILD;
        // the core lets no dead player use /say (ChatHandler.cpp); Player::Say, which bots use, does not ask
        if (aloud && !bot->IsAlive())
            return false;
        std::string line = Pick(key, c, aloud);
        if (line.empty() && aloud && key.starts_with("say_"))   // an answer to a player: better the same words than none
            line = Pick(key, c);
        if (line.empty())
            return false;
        bool ok = true;
        switch (chan)
        {
            case CH_OFFICER: SayOfficer(bot, line); break;
            case CH_GUILD: ok = SayGuild(bot, line); break;
            default: SayNear(bot, line); Heard(bot, line); break;
        }
        if (ok)
        {
            ++said[key];
            Remember(bot, chan == CH_OFFICER ? "/o" : chan == CH_GUILD ? "/g" : "/s", key, line);
        }
        return ok;
    }

    void TextEmote(Player* bot, uint32 emote, Player* target)
    {
        if (!bot->IsAlive() || bot->HasStealthAura() || bot->HasInvisibilityAura() || bot->HasAuraType(SPELL_AURA_FEIGN_DEATH))
            return;   // unseen bots do not emote either, nor do the dead
        bot->SetFacingToObject(target);
        WorldPacket data(CMSG_TEXT_EMOTE);
        data << uint32(emote) << uint32(0) << target->GetGUID();
        bot->GetSession()->HandleTextEmoteOpcode(data);
    }

    // ------------------------------------------------------------------ who is online
    std::vector<Player*> RealPlayers()
    {
        std::vector<Player*> v;
        for (auto const& [id, s] : sWorldSessionMgr->GetAllSessions())
            if (s && !Amdwow::Bots::IsBotAccount(id))
                if (Player* p = s->GetPlayer())
                    if (p->IsInWorld())
                        v.push_back(p);
        return v;
    }

    std::vector<Player*> OnlineBots()
    {
        std::vector<Player*> v;
        std::shared_lock lock(*HashMapHolder<Player>::GetLock());
        for (auto const& [guid, p] : ObjectAccessor::GetPlayers())
            if (p && p->IsInWorld() && !p->IsBeingTeleported() && IsRandomBot(p) && !AmdwowDuelLabBusy(p))
                v.push_back(p);
        return v;
    }

    uint32 ChatWeight(Player* p)
    {
        switch (PersonalityOf(p))
        {
            case PERS_SILENT: return 0;
            case PERS_CHATTY: return 3;
            default: return 1;
        }
    }

    // weighted by personality among bots that pass `ok`
    template <class F> Player* PickSpeaker(std::vector<Player*> const& bots, F ok)
    {
        uint32 sum = 0;
        std::vector<std::pair<Player*, uint32>> c;
        for (Player* p : bots)
            if (uint32 w = ChatWeight(p); w && ok(p))
            {
                c.push_back({ p, w });
                sum += w;
            }
        if (!sum)
            return nullptr;
        uint32 roll = urand(0, sum - 1);
        for (auto const& [p, w] : c)
        {
            if (roll < w)
                return p;
            roll -= w;
        }
        return nullptr;
    }

    uint32 Vary(uint32 sec) { return std::max<uint32>(3, uint32(sec * frand(0.6f, 1.4f))); }

    // ------------------------------------------------------------------ passes
    uint32 nextOfficer = 0, nextGmAsk = 0;
    std::unordered_map<uint32, uint32> nextGeneral, nextSay, nextGuild, nextShow, botShown;

    void ChatPass(std::vector<Player*> const& real, std::vector<Player*> const& bots)
    {
        uint32 now = Now();
        if (now >= nextOfficer)
        {
            nextOfficer = now + Vary(cfg.officerSec);
            Speak(PickSpeaker(bots, [](Player* p) { return p->GetLevel() >= 75; }), CH_OFFICER, "officer", {});
        }
        bool gmOnline = std::any_of(real.begin(), real.end(), [](Player* p) { return p->GetSession()->GetSecurity() >= SEC_GAMEMASTER; });
        if (!nextGmAsk)
            nextGmAsk = now + Vary(cfg.gmAskMin * MINUTE);
        else if (gmOnline && now >= nextGmAsk)
        {
            nextGmAsk = now + Vary(cfg.gmAskMin * MINUTE);
            Speak(PickSpeaker(bots, [](Player*) { return true; }), CH_OFFICER, "gm_ask", {});
        }
        for (Player* pl : real)
        {
            // General of the player's zone, said by a bot of his faction in that zone
            uint32 zone = pl->GetZoneId();
            uint32 gkey = (uint32(pl->GetTeamId()) << 24) | zone;
            if (now >= nextGeneral[gkey])
            {
                Player* sp = PickSpeaker(bots, [&](Player* p) { return p->GetTeamId() == pl->GetTeamId() && p->GetZoneId() == zone; });
                nextGeneral[gkey] = now + (sp ? Vary(cfg.generalSec) : 60);
                if (sp)
                {
                    Ctx c; c.bot = sp;
                    std::string line = Pick("general", c, true);
                    if (!line.empty() && SayGeneral(sp, zone, line))
                    {
                        ++said["general"];
                        Heard(sp, line);
                    }
                }
            }
            // /say near the player
            uint32 g = pl->GetGUID().GetCounter();
            if (now >= nextSay[g])
            {
                Player* sp = PickSpeaker(bots, [&](Player* p) {
                    return p->GetTeamId() == pl->GetTeamId() && p->IsAlive() && !p->IsInCombat() && p->IsInMap(pl) && p->GetDistance(pl) <= 30.f; });
                nextSay[g] = now + (sp ? Vary(cfg.saySec) : 15);
                if (sp)
                {
                    Ctx c; c.target = pl;
                    Speak(sp, CH_SAY, "say", c);
                }
            }
            // guild chat of the player's guild
            if (uint32 gid = pl->GetGuildId())
                if (now >= nextGuild[gid])
                {
                    Player* sp = PickSpeaker(bots, [&](Player* p) { return p->GetGuildId() == gid; });
                    nextGuild[gid] = now + (sp ? Vary(cfg.guildSec) : 60);
                    if (sp)
                    {
                        Ctx c; c.target = pl;
                        Guild::Member const* m = sp->GetGuild() ? sp->GetGuild()->GetMember(sp->GetGUID()) : nullptr;
                        bool officer = m && m->GetRankId() <= GR_OFFICER;
                        if (!(officer && urand(0, 99) < 40 && Speak(sp, CH_GUILD, "guild_officer", c)))
                            Speak(sp, CH_GUILD, "guild", c);
                    }
                }
        }
    }

    bool PremiumWeapon(Player* p)
    {
        Item* mh = p->GetItemByPos(INVENTORY_SLOT_BAG_0, EQUIPMENT_SLOT_MAINHAND);
        uint32 e = mh ? mh->GetEntry() : 0;
        return (e >= 921900 && e <= 921917) || e == 910102 || e == 910104;   // Angel / Destroy lines, Ares Authority / Ares Dominion
    }

    void ShowPass(std::vector<Player*> const& real, std::vector<Player*> const& bots)
    {
        uint32 now = Now();
        static uint32 const emotes[] = { TEXT_EMOTE_FLEX, TEXT_EMOTE_FLEX, TEXT_EMOTE_CHEER, TEXT_EMOTE_BOW, TEXT_EMOTE_WAVE, TEXT_EMOTE_SALUTE };
        for (Player* pl : real)
        {
            uint32 g = pl->GetGUID().GetCounter();
            if (now < nextShow[g] || !pl->IsAlive() || pl->IsInCombat())
                continue;
            nextShow[g] = now + 15;
            std::vector<Player*> c;
            for (Player* p : bots)
                if (p->GetTeamId() == pl->GetTeamId() && p->IsAlive() && !p->IsInCombat() && !p->GetGroup() && p->IsInMap(pl) && p->GetDistance(pl) <= 20.f && p->CanSeeOrDetect(pl) && pl->CanSeeOrDetect(p)
                    && (Amdwow::Bots::KitVipLevel(p) >= 4 || PremiumWeapon(p)) && now >= botShown[p->GetGUID().GetCounter()])
                    c.push_back(p);
            if (c.empty())
                continue;
            Player* b = Acore::Containers::SelectRandomContainerElement(c);
            botShown[b->GetGUID().GetCounter()] = now + 10 * MINUTE;
            nextShow[g] = now + Vary(cfg.showSec);
            uint32 r = urand(0, 99);
            bool silent = PersonalityOf(b) == PERS_SILENT;
            if (r < 40 || silent)
            {
                TextEmote(b, emotes[urand(0, std::size(emotes) - 1)], pl);
                ++said["emote"];
                continue;
            }
            Ctx ctx; ctx.target = pl;
            b->SetFacingToObject(pl);
            if (r >= 75 && Speak(b, CH_SAY, "compliment", ctx))
                continue;
            Speak(b, CH_SAY, "showoff", ctx);
        }
    }

    void GlowPass(std::vector<Player*> const& bots)
    {
        if (!cfg.glowPct)
            return;
        uint32 done = 0;
        for (Player* p : bots)
        {
            if (done >= 10)
                break;
            uint32 g = p->GetGUID().GetCounter();
            if (p->IsInCombat() || p->InBattleground() || p->InArena() || Amdwow::Bots::KitVipLevel(p) < 4 || Hash(g, 3) % 100 >= cfg.glowPct)
                continue;
            Item* mh = p->GetItemByPos(INVENTORY_SLOT_BAG_0, EQUIPMENT_SLOT_MAINHAND);
            if (!mh)
                continue;
            uint32 cur = mh->GetEnchantmentId(PERM_ENCHANTMENT_SLOT);
            if (cur >= 60000 && cur < 60100)
                continue;
            uint32 ench = 60000 + Hash(g, 4) % 100;   // amdwow_loader.cpp GLOW_ENCHANT0
            if (!sSpellItemEnchantmentStore.LookupEntry(ench))
                continue;
            p->ApplyEnchantment(mh, PERM_ENCHANTMENT_SLOT, false);
            mh->SetEnchantment(PERM_ENCHANTMENT_SLOT, ench, 0, 0, p->GetGUID());
            p->ApplyEnchantment(mh, PERM_ENCHANTMENT_SLOT, true);
            ++glowsGiven;
            ++done;
        }
    }

    constexpr uint32 FRUITCAKE_SPELL = 25990;
    std::unordered_map<uint32, uint32> combatSeen;   // bot guid -> game time last seen in combat
    std::unordered_map<uint32, uint32> cakeNext;     // bot guid -> earliest next decision
    void FruitcakePass(std::vector<Player*> const& bots)
    {
        static uint32 const owns[PERS_COUNT] = { 75, 90, 85, 70, 60 };
        constexpr uint32 FORGET = 20;
        uint32 now = Now(), done = 0;
        for (Player* p : bots)
        {
            uint32 g = p->GetGUID().GetCounter();
            if (p->IsInCombat())
            {
                combatSeen[g] = now;
                continue;
            }
            if (done >= 20 || !p->IsAlive() || p->GetLevel() < 40 || now < cakeNext[g])
                continue;
            auto cs = combatSeen.find(g);
            if (cs != combatSeen.end() && now - cs->second < 3)
                continue;   // give it a moment after the fight, like a player catching breath
            bool lowHp = p->GetHealthPct() < 60.f;
            bool lowMana = p->getPowerType() == POWER_MANA && p->GetMaxPower(POWER_MANA) > 0
                && p->GetPower(POWER_MANA) * 100 < p->GetMaxPower(POWER_MANA) * 40;
            if (!(lowHp || lowMana) || p->HasAura(FRUITCAKE_SPELL) || p->isMoving() || p->IsMounted() || p->IsInFlight() || p->IsInWater()
                || p->IsBeingTeleported())
                continue;
            PlayerbotAI* ai = GET_PLAYERBOT_AI(p);
            if (!ai)
                continue;
            if (Player* master = ai->GetMaster(); master && master != p && !Amdwow::Bots::IsBot(master))
                continue;   // a real player's party bot: playerbots' own food/drink handles it
            cakeNext[g] = now + 60;   // one decision per minute while low
            if (Hash(g, 7) % 100 >= owns[PersonalityOf(p)] || urand(0, 99) < FORGET)
                continue;
            if (cakePay)
            {
                if (!p->HasEnoughMoney(9999999))
                    continue;
                p->ModifyMoney(-9999999);
            }
            p->GetMotionMaster()->Clear();
            p->StopMoving();
            p->SetStandState(UNIT_STAND_STATE_SIT);
            p->CastSpell(p, FRUITCAKE_SPELL, true);
            ai->SetNextCheckDelay(urand(12, 20) * IN_MILLISECONDS);   // stay seated while eating (standing up ends it, as for players)
            cakeNext[g] = now + 25;
            ++said["fruitcake"];
            ++done;
        }
        if (combatSeen.size() > 5000) combatSeen.clear();
        if (cakeNext.size() > 5000) cakeNext.clear();
    }

    void TitlePass(std::vector<Player*> const& bots)
    {
        static uint32 const chance[PERS_COUNT] = { 60, 45, 35, 35, 20 };
        uint32 done = 0;
        for (Player* p : bots)
        {
            if (done >= 10)
                break;
            uint32 g = p->GetGUID().GetCounter();
            if (p->GetLevel() < 80 || titleTried.contains(g))
                continue;
            titleTried.insert(g);
            if (p->GetUInt32Value(PLAYER_CHOSEN_TITLE))
                continue;
            uint8 pers = PersonalityOf(p);
            if (Hash(g, 5) % 100 >= chance[pers])
                continue;
            std::vector<CharTitlesEntry const*> pool = titlePool[pers];
            if (pers == PERS_PVP)   // PvP-hungry: their faction's ranks too, more often than arena titles
            {
                auto const& ranks = pvpRankPool[p->GetTeamId() == TEAM_HORDE ? 1 : 0];
                pool.insert(pool.end(), ranks.begin(), ranks.end());
                pool.insert(pool.end(), ranks.begin(), ranks.end());
            }
            if (pool.empty())
                continue;
            CharTitlesEntry const* t = pool[Hash(g, 6) % pool.size()];
            p->SetTitle(t);
            p->SetCurrentTitle(t);
            ++titlesGiven;
            ++done;
        }
    }

    uint32 rankChanges = 0;
    std::unordered_set<uint32> BotGuildIds();
    void RankPass()
    {
        std::unordered_set<uint32> ids = BotGuildIds();
        struct M { uint32 guid; uint8 rank; uint32 score; };
        std::unordered_map<uint32, std::vector<M>> byGuild;
        if (QueryResult r = CharacterDatabase.Query("SELECT gm.guildid, gm.guid, gm.`rank`, c.level FROM guild_member gm JOIN characters c ON c.guid = gm.guid"))
            do
            {
                Field* f = r->Fetch();
                uint32 gid = f[0].Get<uint32>(), guid = f[1].Get<uint32>();
                if (!ids.contains(gid) || f[2].Get<uint8>() == GR_GUILDMASTER)
                    continue;
                static uint32 const bonus[PERS_COUNT] = { 10, 20, 30, 15, 0 };
                byGuild[gid].push_back({ guid, f[2].Get<uint8>(), f[3].Get<uint8>() * 10u + bonus[PersonalityOfGuid(guid)] + Hash(guid, 11) % 25 });
            } while (r->NextRow());
        for (auto& [gid, ms] : byGuild)
        {
            Guild* g = sGuildMgr->GetGuildById(gid);
            if (!g)
                continue;
            std::sort(ms.begin(), ms.end(), [](M const& a, M const& b) { return a.score > b.score; });
            size_t n = ms.size();
            size_t off = std::clamp<size_t>((n * 12 + 50) / 100, 1, 4), vet = off + (n * 25 + 50) / 100, mem = vet + (n * 45 + 50) / 100;
            for (size_t i = 0; i < n; ++i)
            {
                uint8 want = i < off ? GR_OFFICER : i < vet ? GR_VETERAN : i < mem ? GR_MEMBER : GR_INITIATE;
                if (ms[i].rank != want && g->ChangeMemberRank(ObjectGuid::Create<HighGuid::Player>(ms[i].guid), want))
                    ++rankChanges;
            }
        }
    }

    // Bot guilds: leader on a bot account, no real member. Renamed to the AMDWoW list (filmed names first), each name once.
    void GuildPass()
    {
        std::unordered_set<uint32> realMember;
        if (QueryResult r = CharacterDatabase.Query("SELECT gm.guildid, c.account FROM guild_member gm JOIN characters c ON c.guid = gm.guid"))
            do
                if (!Amdwow::Bots::IsBotAccount(r->Fetch()[1].Get<uint32>()))
                    realMember.insert(r->Fetch()[0].Get<uint32>());
            while (r->NextRow());
        struct G { uint32 id; std::string name; uint32 leader; uint32 account; uint8 race; };
        std::vector<G> gs;
        if (QueryResult r = CharacterDatabase.Query("SELECT g.guildid, g.name, g.leaderguid, c.account, c.race FROM guild g JOIN characters c ON c.guid = g.leaderguid"))
            do
            {
                Field* f = r->Fetch();
                gs.push_back({ f[0].Get<uint32>(), f[1].Get<std::string>(), f[2].Get<uint32>(), f[3].Get<uint32>(), f[4].Get<uint8>() });
            } while (r->NextRow());
        botGuildIdSet.clear();
        for (G const& g : gs)
            if (Amdwow::Bots::IsBotAccount(g.account) && !realMember.contains(g.id))
                botGuildIdSet.insert(g.id);
        std::unordered_set<std::string> used;
        for (G const& g : gs)
            used.insert(Lower(g.name));
        std::unordered_set<std::string> ours;
        for (auto const& [n, t] : guildNames)
            ours.insert(Lower(n));
        botGuilds.clear();
        for (G const& g : gs)
        {
            if (!Amdwow::Bots::IsBotAccount(g.account) || realMember.contains(g.id))
                continue;
            uint8 team = Player::TeamIdForRace(g.race) == TEAM_HORDE ? 1 : 0;
            botGuilds.push_back({ g.id, ObjectGuid::Create<HighGuid::Player>(g.leader), team });
            if (!cfg.guildNames || ours.contains(Lower(g.name)))
                continue;
            Guild* guild = sGuildMgr->GetGuildById(g.id);
            if (!guild)
                continue;
            for (auto const& [n, t] : guildNames)
            {
                if ((t != 2 && t != team) || used.contains(Lower(n)) || sGuildMgr->GetGuildByName(n))
                    continue;
                std::string old = guild->GetName();
                if (guild->SetName(n))
                {
                    used.insert(Lower(n));
                    ++guildsRenamed;
                    LOG_INFO("module", "AMDWoW bot life: bot guild {} '{}' renamed to '{}'", g.id, old, n);
                }
                break;
            }
        }
        RankPass();
    }

    void InvitePass(std::vector<Player*> const& real)
    {
        uint32 now = Now();
        for (Player* pl : real)
        {
            uint32 g = pl->GetGUID().GetCounter();
            auto [it, fresh] = firstSeen.try_emplace(g, now);
            if (pl->GetGuildId() || pl->GetLevel() < 70 || invited.contains(g) || now - it->second < 3 * MINUTE)
                continue;
            uint8 team = pl->GetTeamId() == TEAM_HORDE ? 1 : 0;
            for (BotGuild const& bg : botGuilds)
            {
                if (bg.team != team)
                    continue;
                Player* leader = ObjectAccessor::FindPlayer(bg.leader);
                Guild* guild = sGuildMgr->GetGuildById(bg.id);
                if (!leader || !leader->IsInWorld() || !guild)
                    continue;
                guild->HandleInviteMember(leader->GetSession(), pl->GetName());
                invited.insert(g);
                CharacterDatabase.Execute("INSERT IGNORE INTO amdwow_botlife_invited (guid) VALUES ({})", g);
                ++invitesSent;
                break;
            }
        }
    }

    // ------------------------------------------------------------------ events
    void Later(std::string const& key, uint8 chan, uint32 delay, TeamId team, Ctx const& c, ObjectGuid speaker = ObjectGuid::Empty, uint32 guildId = 0)
    {
        Ev e;
        e.kind = EV_LINE;
        e.due = Now() + delay;
        e.s1 = key;
        e.s2 = c.killer;
        e.s3 = c.boss.empty() ? c.item : c.boss;
        e.n = chan;
        e.n2 = guildId;
        e.team = team;
        e.a = speaker;
        e.b = c.target ? c.target->GetGUID() : ObjectGuid::Empty;
        pending.push_back(std::move(e));
    }

    // the text without colour codes: VIP players' chat arrives wrapped in |cffRRGGBB ... |r (amdwow_vip.cpp)
    std::string Plain(std::string const& raw)
    {
        std::string m;
        for (size_t i = 0; i < raw.size(); ++i)
        {
            if (raw[i] == '|' && i + 1 < raw.size() && (raw[i + 1] == 'c' || raw[i + 1] == 'C')) { i += 9; continue; }
            if (raw[i] == '|' && i + 1 < raw.size() && (raw[i + 1] == 'r' || raw[i + 1] == 'R')) { i += 1; continue; }
            m += raw[i];
        }
        return m;
    }

    std::string Topic(std::string const& raw)
    {
        std::string m;
        for (size_t i = 0; i < raw.size(); ++i)   // strip colour codes (VIP players' text arrives wrapped)
        {
            if (raw[i] == '|' && i + 1 < raw.size() && (raw[i + 1] == 'c' || raw[i + 1] == 'C')) { i += 9; continue; }
            if (raw[i] == '|' && i + 1 < raw.size() && (raw[i + 1] == 'r' || raw[i + 1] == 'R')) { i += 1; continue; }
            m += char(std::tolower(static_cast<unsigned char>(raw[i])));
        }
        std::unordered_set<std::string> words;
        std::string w;
        for (char ch : m + " ")
        {
            if (std::isalnum(static_cast<unsigned char>(ch))) w += ch;
            else if (!w.empty()) { words.insert(w); w.clear(); }
        }
        auto has = [&](std::initializer_list<char const*> subs, std::initializer_list<char const*> exact)
        {
            for (char const* s : subs) if (m.find(s) != std::string::npos) return true;
            for (char const* s : exact) if (words.contains(s)) return true;
            return false;
        };
        if (has({ "guild", "ginv", "g inv" }, {}) || (words.contains("join") && !has({ "group", "party", "raid" }, { "lfg", "lf", "voa", "ab", "cb" })))
            return "whisper_ginvite";
        if (has({ "archavon", "vault" }, { "voa" })) return "whisper_voa";
        if (has({ "donat" }, { "vip" })) return "whisper_vip";
        if (has({ "city battle", "citybattle", "raceway" }, { "cb", "flag" })) return "whisper_cb";
        if (has({ "arathi", "extreme", "upgrade", "$" }, { "ab" })) return "whisper_ab";
        if (has({ "score plate", "scoreplate", "point" }, { "wp" })) return "whisper_wp";
        if (has({ "gurubashi", "neutra" }, { "arena" })) return "whisper_gurubashi";
        if (has({ "free item" }, { "t7", "free" })) return "whisper_t7";
        if (has({ "gold", "money" }, { "g" })) return "whisper_gold";
        if (has({ "duel" }, {})) return "whisper_duel";
        if (has({ "invite", "group" }, { "inv", "join", "party", "lfg", "lf" })) return "whisper_inv";
        if (has({ "hello" }, { "hi", "hey", "yo", "sup", "hii", "hallo", "zdravo", "cao" })) return "whisper_hi";
        return "whisper_other";
    }

    bool OwnedTopic(std::string const& key) { return key != "whisper_inv"; }   // chatter ("whisper_other") is answered too

    // "can I join / ginv / inv to guild": the bot invites (or its guild leader if the bot may not), now and then refuses by personality.
    void GuildAsk(Player* bot, Player* from)
    {
        Ctx c; c.bot = bot; c.target = from;
        auto answer = [&](char const* key) { std::string l = Pick(key, c); if (!l.empty()) { Awake(bot); bot->Whisper(l, LANG_UNIVERSAL, from); ++said[key]; Remember(bot, "/w", key, l, from); } };
        Guild* g = bot->GetGuild();
        if (!g) { answer("whisper_ginvite_noguild"); return; }
        if (from->GetGuildId() == g->GetId() || from->GetGuildId()) { answer("whisper_ginvite_already"); return; }
        if (from->GetTeamId() != bot->GetTeamId()) { answer("whisper_ginvite_no"); return; }
        static uint32 const refuse[PERS_COUNT] = { 15, 10, 0, 5, 30 };
        if (urand(0, 99) < refuse[PersonalityOf(bot)]) { answer("whisper_ginvite_no"); return; }
        g->HandleInviteMember(bot->GetSession(), from->GetName());   // works if the bot is the guild master or an officer
        if (from->GetGuildIdInvited() != g->GetId())   // a plain member: an online officer or the guild master sends it
            for (Player* o : OnlineBots())
            {
                Guild::Member const* m = o->GetGuildId() == g->GetId() ? g->GetMember(o->GetGUID()) : nullptr;
                if (!m || m->GetRankId() > GR_OFFICER || o == bot)
                    continue;
                g->HandleInviteMember(o->GetSession(), from->GetName());
                if (from->GetGuildIdInvited() == g->GetId())
                    break;
            }
        if (from->GetGuildIdInvited() == g->GetId())
        {
            answer("whisper_ginvite_ok");
            ++invitesSent;
        }
        else
            answer("whisper_ginvite_leader_off");
    }

    void Handle(Ev const& e, std::vector<Player*> const& bots)
    {
        if (e.kind == EV_LINE)
        {
            Player* sp = e.a.IsEmpty() ? nullptr : ObjectAccessor::FindPlayer(e.a);
            if (!sp)
                sp = PickSpeaker(bots, [&](Player* p) {
                    return (e.team == TEAM_NEUTRAL || p->GetTeamId() == e.team) && (!e.n2 || p->GetGuildId() == e.n2) && p->GetGUID() != e.b; });
            if (!sp)
                return;
            Ctx c;
            c.killer = e.s2;
            c.boss = e.s3.starts_with("|c") ? "" : e.s3;
            c.item = e.s3.starts_with("|c") ? e.s3 : "";
            c.target = e.b.IsEmpty() ? nullptr : ObjectAccessor::FindPlayer(e.b);
            Speak(sp, uint8(e.n), e.s1, c);
            return;
        }
        if (!cfg.react)
            return;
        switch (e.kind)
        {
            case EV_BOSS:
            {
                Ctx c; c.killer = e.s1; c.boss = e.s2;
                if (e.n)   // a bot team's kill: now and then one gz, the killer sometimes brags
                {
                    if (urand(0, 99) < 25) Later("kill_gz_bot", CH_OFFICER, urand(2, 10), TEAM_NEUTRAL, c);
                    if (urand(0, 99) < 15) Later("kill_self", CH_OFFICER, urand(1, 6), TEAM_NEUTRAL, c, e.a);
                    return;
                }
                if (urand(0, 99) >= 80)
                    return;
                for (uint32 i = 0, n = urand(1, 3); i < n; ++i)
                    Later("kill_gz_player", CH_OFFICER, urand(1, 12), TEAM_NEUTRAL, c);
                return;
            }
            case EV_LOOT:
            {
                Player* pl = ObjectAccessor::FindPlayer(e.a);
                if (!pl || urand(0, 99) >= 35)
                    return;
                Ctx c; c.target = pl; c.item = e.s1;
                if (uint32 gid = pl->GetGuildId())
                    if (std::any_of(bots.begin(), bots.end(), [&](Player* p) { return p->GetGuildId() == gid && ChatWeight(p); }))
                    {
                        Later("loot_gz", CH_GUILD, 0, TEAM_NEUTRAL, c, ObjectGuid::Empty, gid);
                        return;
                    }
                Player* sp = PickSpeaker(bots, [&](Player* p) { return p->GetTeamId() == pl->GetTeamId() && p->IsInMap(pl) && p->GetDistance(pl) <= 30.f; });
                if (sp)
                    Speak(sp, CH_SAY, "loot_gz", c);
                return;
            }
            case EV_CB:
            {
                Ctx c;
                TeamId t = e.team, o = t == TEAM_ALLIANCE ? TEAM_HORDE : TEAM_ALLIANCE;
                switch (e.n)
                {
                    case CB_SOON:
                        Later("cb_soon", CH_OFFICER, urand(0, 20), TEAM_ALLIANCE, c);
                        Later("cb_soon", CH_OFFICER, urand(5, 40), TEAM_HORDE, c);
                        break;
                    case CB_START:
                        Later("cb_start", CH_OFFICER, urand(0, 10), TEAM_NEUTRAL, c);
                        if (urand(0, 1)) Later("cb_start", CH_OFFICER, urand(5, 25), TEAM_NEUTRAL, c);
                        break;
                    case CB_CLAIM:
                        if (t == TEAM_NEUTRAL) break;
                        if (urand(0, 99) < 60) Later("cb_claim_own", CH_OFFICER, urand(1, 6), t, c);
                        if (urand(0, 99) < 70) Later("cb_claim_enemy", CH_OFFICER, urand(2, 10), o, c);
                        break;
                    case CB_TAKEN:
                        if (t == TEAM_NEUTRAL) break;
                        Later("cb_taken_own", CH_OFFICER, urand(1, 6), t, c);
                        if (urand(0, 99) < 70) Later("cb_taken_enemy", CH_OFFICER, urand(3, 12), o, c);
                        break;
                    case CB_END:
                        if (t == TEAM_NEUTRAL) { Later("cb_draw", CH_OFFICER, urand(2, 8), TEAM_NEUTRAL, c); break; }
                        Later("cb_win", CH_OFFICER, urand(1, 6), t, c);
                        if (urand(0, 1)) Later("cb_win", CH_OFFICER, urand(6, 15), t, c);
                        Later("cb_lose", CH_OFFICER, urand(3, 12), o, c);
                        break;
                }
                return;
            }
            case EV_WHISPER:
            {
                if (!cfg.whisper)
                    return;
                Player* from = ObjectAccessor::FindPlayer(e.a);
                Player* bot = ObjectAccessor::FindPlayer(e.b);
                if (!from || !bot || !IsRandomBot(bot))
                    return;
                PlayerbotAI* ai = GET_PLAYERBOT_AI(bot);
                if (!ai || ai->GetMaster() == from || (bot->GetGroup() && bot->GetGroup() == from->GetGroup()))
                    return;   // the bot's own party/master: whispers are playerbots commands there
                std::string key = Topic(e.s1);
                if (!OwnedTopic(key))
                    return;
                if (key == "whisper_ginvite")
                {
                    GuildAsk(bot, from);
                    return;
                }
                {   // Without this one bot answers every "hi" of a row. After an answer the bot lets that player's chatter go for 20-45 s.
                    uint64 k = (uint64(bot->GetGUID().GetCounter()) << 32) | from->GetGUID().GetCounter();
                    uint32 now = Now();
                    auto it = whisperQuiet.find(k);
                    if (it != whisperQuiet.end() && now < it->second)
                    {
                        ++whisperQuietSkips;
                        return;
                    }
                    if (whisperQuiet.size() > 5000)
                        whisperQuiet.clear();
                }
                uint8 pers = PersonalityOf(bot);
                uint32 ignore = pers == PERS_SILENT ? 70 : pers == PERS_HELPER ? 0 : 15;
                if (key == "whisper_other")
                    ignore = pers == PERS_SILENT ? 85 : pers == PERS_CHATTY ? 20 : 40;
                if (urand(0, 99) < ignore)
                    return;
                Ctx c; c.bot = bot; c.target = from;
                std::string line = Pick(key, c);
                if (line.empty())
                    return;
                Awake(bot);
                bot->Whisper(line, LANG_UNIVERSAL, from);
                Remember(bot, "/w", key, line, from);
                ++said[key];
                whisperQuiet[(uint64(bot->GetGUID().GetCounter()) << 32) | from->GetGUID().GetCounter()] = Now() + urand(20, 45);
                return;
            }
            case EV_SAY:
            {
                Player* from = ObjectAccessor::FindPlayer(e.a);
                if (!from || !from->IsInWorld())
                    return;
                ++sayHeard;
                std::string low = Lower(Plain(e.s1));
                std::vector<Player*> nearOne;
                Player* named = nullptr;
                // CanSeeOrDetect also fails on a GM-flagged speaker, so the speaker is only
                // skipped when really hidden (stealth, invisibility, GM-invisible); each skip reason is counted for .botlife.
                if ((from->IsGameMaster() && !from->isGMVisible()) || from->HasStealthAura() || from->HasInvisibilityAura())
                {
                    ++sayHidden;
                    return;
                }
                for (Player* p : bots)
                {
                    if (!p->IsInMap(from) || p->GetDistance(from) > 20.f)
                        continue;
                    ++sayInRange;
                    if (!p->IsAlive() || p->IsInCombat() || p->isAFK()) { ++saySkipBusy; continue; }
                    if (PersonalityOf(p) == PERS_SILENT) { ++saySkipSilent; continue; }
                    {
                        nearOne.push_back(p);
                        std::string n = Lower(p->GetName());
                        if (n.size() >= 3 && low.find(n) != std::string::npos)
                            named = p;
                    }
                }
                if (nearOne.empty())
                {
                    ++sayNobody;
                    return;
                }
                std::string key = Topic(e.s1);
                uint32 chance = named ? 80 : key == "whisper_hi" ? 40 : key == "whisper_other" ? 12 : 30;
                if (urand(0, 99) >= chance)
                {
                    ++sayRolledOut;
                    return;
                }
                Player* bot = named ? named : nearOne[urand(0, nearOne.size() - 1)];
                if (key == "whisper_hi") key = "say_hi";
                else if (key == "whisper_other" || key == "whisper_ginvite" || key == "whisper_inv") key = "say_other";
                Ctx c; c.target = from;
                bot->SetFacingToObject(from);
                if (Speak(bot, CH_SAY, key, c))
                    ++sayAnswered;
                return;
            }
            default:
                return;
        }
    }

    void ProcessEvents(std::vector<Player*> const& bots)
    {
        {
            std::lock_guard g(evLock);
            for (Ev& e : incoming)
                pending.push_back(std::move(e));
            incoming.clear();
        }
        if (pending.empty())
            return;
        uint32 now = Now();
        std::vector<Ev> due;
        for (auto it = pending.begin(); it != pending.end();)
        {
            if (it->due <= now) { due.push_back(std::move(*it)); it = pending.erase(it); }
            else ++it;
        }
        for (Ev const& e : due)
            Handle(e, bots);   // may queue more lines into `pending`
        if (pending.size() > 300)
            pending.erase(pending.begin(), pending.begin() + (pending.size() - 300));
    }
}

// ---------------------------------------------------------------------- public
namespace Amdwow::BotLife
{
    uint8 PersonalityOf(Player const* bot)
    {
        return bot ? PersonalityOfGuid(bot->GetGUID().GetCounter()) : uint8(PERS_SILENT);
    }

    uint8 PersonalityOfGuid(uint32 g)
    {
        {
            std::shared_lock lock(persLock);
            auto it = persOverride.find(g);
            if (it != persOverride.end())
                return it->second;
        }
        uint32 sum = 0;
        for (auto const& w : persWeight) sum += w.load();
        if (!sum)
            return PERS_SILENT;
        uint32 roll = Hash(g, 1) % sum;
        for (uint8 i = 0; i < PERS_COUNT; ++i)
        {
            uint32 w = persWeight[i].load();
            if (roll < w) return i;
            roll -= w;
        }
        return PERS_SILENT;
    }

    char const* PersonalityName(uint8 p) { return p < PERS_COUNT ? PERS_NAMES[p] : "?"; }

    void OnBossKill(Player* killer, std::string const& bossName)
    {
        if (!killer)
            return;
        {
            std::lock_guard g(recentLock);
            recentBosses.push_back({ Now(), bossName });
            if (recentBosses.size() > 20)
                recentBosses.pop_front();
        }
        bool botTeam = Amdwow::Bots::IsBot(killer);
        if (botTeam)
            if (Group* grp = killer->GetGroup())
                for (GroupReference* ref = grp->GetFirstMember(); ref; ref = ref->next())
                    if (Player* m = ref->GetSource())
                        if (!Amdwow::Bots::IsBot(m)) { botTeam = false; break; }
        Ev e;
        e.kind = EV_BOSS;
        e.due = Now() + urand(2, 6);
        e.a = killer->GetGUID();
        e.s1 = killer->GetName();
        e.s2 = bossName;
        e.n = botTeam ? 1 : 0;
        Queue(std::move(e));
    }

    void OnCityBattle(CbEvent ev, TeamId team)
    {
        Ev e;
        e.kind = EV_CB;
        e.due = Now();
        e.n = ev;
        e.team = team;
        Queue(std::move(e));
    }

    bool SayKey(Player* bot, uint8 chan, std::string const& key, Player* target, std::string const& boss,
                std::string const& item, std::string const& price, std::string const& killer)
    {
        if (!bot || !cfg.on || !cfg.chat || PersonalityOf(bot) == PERS_SILENT)
            return false;
        Ctx c; c.bot = bot; c.target = target; c.boss = boss; c.item = item; c.price = price; c.killer = killer;
        if (chan == SAY_OFFICER || chan == SAY_GUILD || chan == SAY_NEAR)
            return Speak(bot, chan == SAY_OFFICER ? CH_OFFICER : chan == SAY_GUILD ? CH_GUILD : CH_SAY, key, c);
        std::string line = Pick(key, c);
        if (line.empty())
            return false;
        bool ok = false;
        if (chan == SAY_GENERAL)
            ok = SayGeneral(bot, bot->GetZoneId(), line);
        else if (Group* g = bot->GetGroup())   // SAY_PARTY: /p or /raid, seen by the real players in the group
        {
            Awake(bot);
            ChatMsg type = g->isRaidGroup() ? CHAT_MSG_RAID : CHAT_MSG_PARTY;
            Amdwow::ColourBotChat(bot, type, line);
            WorldPacket data;
            ChatHandler::BuildChatPacket(data, type, LANG_UNIVERSAL, bot, nullptr, line);
            g->BroadcastPacket(&data, false);
            ok = true;
        }
        if (ok)
        {
            ++said[key];
            Remember(bot, chan == SAY_GENERAL ? "/1" : "/p", key, line);
        }
        return ok;
    }

    bool WhisperKey(Player* bot, Player* to, std::string const& key, std::string const& boss, std::string const& item, std::string const& price)
    {
        if (!bot || !to || !cfg.on)
            return false;
        Ctx c; c.bot = bot; c.target = to; c.boss = boss; c.item = item; c.price = price;
        std::string line = Pick(key, c);
        if (line.empty())
            return false;
        Awake(bot);
        bot->Whisper(line, LANG_UNIVERSAL, to);
        ++said[key];
        Remember(bot, "/w", key, line, to);
        return true;
    }
}

// ---------------------------------------------------------------------- scripts
class amdwow_botlife_player : public PlayerScript
{
public:
    amdwow_botlife_player() : PlayerScript("amdwow_botlife_player", { PLAYERHOOK_ON_LOOT_ITEM, PLAYERHOOK_CAN_PLAYER_USE_PRIVATE_CHAT, PLAYERHOOK_CAN_PLAYER_USE_CHAT }) { }

    bool OnPlayerCanUseChat(Player* player, uint32 type, uint32 lang, std::string& msg) override
    {
        // Bots call Player::Say directly, past the core's rule that the dead don't speak (ChatHandler.cpp); this holds for playerbots' own lines too
        if (player && !player->IsAlive() && (type == CHAT_MSG_SAY || type == CHAT_MSG_YELL || type == CHAT_MSG_EMOTE) && Amdwow::Bots::IsBot(player))
            return false;
        if ((type != CHAT_MSG_SAY && type != CHAT_MSG_YELL) || lang == LANG_ADDON || !player || msg.empty() || msg[0] == '.'
            || Amdwow::Bots::IsBot(player) || !cfg.on || !cfg.react)
            return true;
        uint32 now = Now(), g = player->GetGUID().GetCounter();
        {
            std::lock_guard lock(evLock);
            uint32& last = sayCooldown[g];
            if (now - last < 15)
                return true;
            last = now;
        }
        Ev e;
        e.kind = EV_SAY;
        e.due = now + urand(2, 5);
        e.a = player->GetGUID();
        e.s1 = msg;
        Queue(std::move(e));
        return true;
    }

    // map threads: only queue
    void OnPlayerLootItem(Player* player, Item* item, uint32 /*count*/, ObjectGuid /*lootguid*/) override
    {
        if (!player || !item || Amdwow::Bots::IsBot(player))
            return;
        ItemTemplate const* t = item->GetTemplate();
        if (!t || !((t->ItemId >= 900000 && t->Quality >= ITEM_QUALITY_RARE) || t->ItemId == 920002))   // custom rare+ items, Dragon Ball
            return;
        uint32 now = Now(), g = player->GetGUID().GetCounter();
        {
            std::lock_guard lock(evLock);
            uint32& last = lootCooldown[g];
            if (now - last < MINUTE)
                return;
            last = now;
        }
        Ev e;
        e.kind = EV_LOOT;
        e.due = now + urand(2, 8);
        e.a = player->GetGUID();
        e.s1 = ItemLink(t);
        Queue(std::move(e));
    }

    bool OnPlayerCanUseChat(Player* player, uint32 type, uint32 lang, std::string& msg, Player* receiver) override
    {
        if (type != CHAT_MSG_WHISPER || lang == LANG_ADDON || !player || !receiver || msg.empty()
            || Amdwow::Bots::IsBot(player) || !Amdwow::Bots::IsBot(receiver))
            return true;
        if (!cfg.on || !cfg.whisper || (receiver->GetGroup() && receiver->GetGroup() == player->GetGroup()))
            return true;   // the player's own party bots: whispers are playerbots commands
        if (PlayerbotAI* ai = GET_PLAYERBOT_AI(receiver))
            if (Player* m = ai->GetMaster(); m && m != receiver && !Amdwow::Bots::IsBot(m))
                return true;   // a bot some player commands
        std::string plain = Plain(msg);   // a VIP's "buy" arrives as |cff..buy|r
        if (Amdwow::BotPlay::OfferJoin(receiver, player, plain)   // "inv" to a bot raid leader that asked for players
            || Amdwow::BotSocial::OnTradeWhisper(receiver, player, plain))   // "how much" / "buy" to a bot with a WTS offer
        {
            WorldPacket data;
            ChatHandler::BuildChatPacket(data, CHAT_MSG_WHISPER_INFORM, LANG_UNIVERSAL, receiver, receiver, msg);
            player->SendDirectMessage(&data);
            return false;
        }
        if (!OwnedTopic(Topic(msg)))
            return true;   // let mod-playerbots handle it ("inv", commands, anything else)
        Ev e;
        e.kind = EV_WHISPER;
        e.due = Now() + urand(2, 6);
        e.a = player->GetGUID();
        e.b = receiver->GetGUID();
        e.s1 = msg;
        Queue(std::move(e));
        // Not delivered to the bot (so playerbots stays quiet); the sender still sees his own "To [bot]:" line.
        WorldPacket data;
        ChatHandler::BuildChatPacket(data, CHAT_MSG_WHISPER_INFORM, LANG_UNIVERSAL, receiver, receiver, msg);
        player->SendDirectMessage(&data);
        return false;
    }
};

class amdwow_botlife_world : public WorldScript
{
public:
    amdwow_botlife_world() : WorldScript("amdwow_botlife_world", { WORLDHOOK_ON_STARTUP, WORLDHOOK_ON_UPDATE }) { }

    void OnStartup() override
    {
        LoadAll();
        LoadTitles();
    }

    void OnUpdate(uint32 diff) override
    {
        eventTimer += diff; chatTimer += diff; showTimer += diff; slowTimer += diff; guildTimer += diff;
        if (eventTimer < IN_MILLISECONDS)
            return;
        eventTimer = 0;
        if (!cfg.on)
        {
            std::lock_guard g(evLock);
            incoming.clear();
            pending.clear();
            return;
        }
        if (guildTimer >= 10 * MINUTE * IN_MILLISECONDS)   // first run 60 s after startup (bot accounts are known by then)
        {
            guildTimer = 0;
            GuildPass();
        }
        std::vector<Player*> real = RealPlayers();
        if (real.empty())   // nobody to see or hear anything: drop queued reactions, keep the cheap bookkeeping below
        {
            std::lock_guard g(evLock);
            incoming.clear();
            pending.clear();
        }
        bool chatDue = chatTimer >= 5 * IN_MILLISECONDS, showDue = showTimer >= 15 * IN_MILLISECONDS, slowDue = slowTimer >= 30 * IN_MILLISECONDS;
        std::vector<Player*> bots;
        if (!real.empty() || slowDue)
            bots = OnlineBots();
        if (!real.empty())
        {
            ProcessEvents(bots);
            if (chatDue && cfg.chat)
                ChatPass(real, bots);
            if (showDue && cfg.showoff)
                ShowPass(real, bots);
            if (slowDue && cfg.guildInvite)
                InvitePass(real);
        }
        if (chatDue && cakeOn)
        {
            if (bots.empty())
                bots = OnlineBots();
            FruitcakePass(bots);
        }
        if (chatDue) chatTimer = 0;
        if (showDue) showTimer = 0;
        if (slowDue)
        {
            slowTimer = 0;
            if (cfg.showoff)
                GlowPass(bots);
            if (cfg.titles)
                TitlePass(bots);
        }
    }

private:
    uint32 eventTimer = 0, chatTimer = 0, showTimer = 0, slowTimer = 0;
    uint32 guildTimer = 10 * MINUTE * IN_MILLISECONDS - 60 * IN_MILLISECONDS;
};

class amdwow_botlife_commandscript : public CommandScript
{
public:
    amdwow_botlife_commandscript() : CommandScript("amdwow_botlife_commandscript") { }

    ChatCommandTable GetCommands() const override
    {
        static ChatCommandTable sub = {
            { "reload",      HandleReload,      SEC_GAMEMASTER, Console::Yes },
            { "personality", HandlePersonality, SEC_GAMEMASTER, Console::No },
            { "say",         HandleSay,         SEC_GAMEMASTER, Console::No },
            { "event",       HandleEvent,       SEC_GAMEMASTER, Console::Yes },
            { "lines",       HandleLines,       SEC_GAMEMASTER, Console::Yes },
            { "",            HandleStats,       SEC_GAMEMASTER, Console::Yes },
        };
        static ChatCommandTable root = { { "botlife", sub } };
        return root;
    }

    static bool HandleStats(ChatHandler* handler)
    {
        std::vector<Player*> bots = OnlineBots();
        uint32 per[PERS_COUNT] = {};
        for (Player* p : bots)
            ++per[PersonalityOf(p)];
        handler->PSendSysMessage("Bot life {}. Online bots by personality: pvp {}, collector {}, helper {}, chatty {}, silent {}.",
                                 cfg.on ? "on" : "off", per[0], per[1], per[2], per[3], per[4]);
        std::string s;
        for (auto const& [k, n] : said)
            s += Acore::StringFormat("{}{} {}", s.empty() ? "" : ", ", k, n);
        handler->PSendSysMessage("Lines since start: {}", s.empty() ? "none" : s);
        handler->PSendSysMessage("/say heard {}: speaker hidden {}, bots in 20 yd {} (busy {}, silent {}), nobody to answer {}, rolled no {}, answered {}."
            " Whisper chatter let go (same player within 20-45 s) {}.", sayHeard, sayHidden, sayInRange, saySkipBusy, saySkipSilent, sayNobody,
            sayRolledOut, sayAnswered, whisperQuietSkips);
        handler->PSendSysMessage("Titles given {}, glows {}, guilds renamed {}, guild ranks set {}, guild invites {}. Next City Battle in {} min.",
                                 titlesGiven, glowsGiven, guildsRenamed, rankChanges, invitesSent, CbMinutes());
        if (Player* sel = handler->getSelectedPlayer())
            if (Amdwow::Bots::IsBot(sel))
                handler->PSendSysMessage("Selected {}: {}.", sel->GetName(), PersonalityName(PersonalityOf(sel)));
        return true;
    }

    static bool HandleLines(ChatHandler* handler, Optional<uint32> n)   // the last lines bots said (tests)
    {
        std::lock_guard l(linesLock);
        size_t k = std::min<size_t>(n.value_or(20), lastLines.size());
        for (size_t i = lastLines.size() - k; i < lastLines.size(); ++i)
            handler->SendSysMessage(lastLines[i]);
        handler->PSendSysMessage("({} of {} lines)", k, lastLines.size());
        return true;
    }

    static bool HandleReload(ChatHandler* handler)
    {
        LoadAll();
        handler->PSendSysMessage("Bot life reloaded: {} chat keys, {} guild names.", texts.size(), guildNames.size());
        return true;
    }

    static bool HandlePersonality(ChatHandler* handler, std::string name)
    {
        Player* p = handler->getSelectedPlayer();
        if (!p || !Amdwow::Bots::IsBot(p))
        {
            handler->SendSysMessage("Select a bot.");
            return true;
        }
        name = Lower(name);
        for (uint8 i = 0; i < PERS_COUNT; ++i)
            if (name == PERS_NAMES[i])
            {
                {
                    std::unique_lock lock(persLock);
                    persOverride[p->GetGUID().GetCounter()] = i;
                }
                CharacterDatabase.Execute("REPLACE INTO amdwow_bot_profile (guid, personality) VALUES ({}, {})", p->GetGUID().GetCounter(), i);
                handler->PSendSysMessage("{} is now {}.", p->GetName(), PERS_NAMES[i]);
                return true;
            }
        handler->SendSysMessage("Personalities: pvp, collector, helper, chatty, silent.");
        return true;
    }

    static bool HandleSay(ChatHandler* handler, std::string key)
    {
        Player* p = handler->getSelectedPlayer();
        if (!p || !Amdwow::Bots::IsBot(p))
        {
            handler->SendSysMessage("Select a bot.");
            return true;
        }
        Ctx c; c.target = handler->GetSession() ? handler->GetSession()->GetPlayer() : nullptr;
        if (!Speak(p, CH_OFFICER, key, c))
            handler->PSendSysMessage("No line for key '{}' fits this bot (or a placeholder had no value).", key);
        return true;
    }

    static bool HandleEvent(ChatHandler* handler, std::string ev)
    {
        Player* me = handler->GetSession() ? handler->GetSession()->GetPlayer() : nullptr;
        TeamId t = me ? me->GetTeamId() : TEAM_HORDE;
        if (ev == "cb_soon") OnCityBattle(CB_SOON, TEAM_NEUTRAL);
        else if (ev == "cb_start") OnCityBattle(CB_START, TEAM_NEUTRAL);
        else if (ev == "cb_claim") OnCityBattle(CB_CLAIM, t);
        else if (ev == "cb_taken") OnCityBattle(CB_TAKEN, t);
        else if (ev == "cb_end") OnCityBattle(CB_END, t);
        else if (ev == "boss" && me) OnBossKill(me, "NO.1 BOSS");
        else
        {
            handler->SendSysMessage("Events: cb_soon cb_start cb_claim cb_taken cb_end boss");
            return true;
        }
        handler->PSendSysMessage("Event {} queued.", ev);
        return true;
    }
};

uint32 AmdwowBotGuildSize(uint32 guildId, uint32 cap)
{
    uint32 h = Hash(guildId, 9) % 100, v = Hash(guildId, 10);
    uint32 size = h < 12 ? 40 + v % 21 : h < 40 ? 15 + v % 16 : 4 + v % 9;
    return std::max<uint32>(2, std::min(size, cap));
}

void AddAmdwowBotLifeScripts()
{
    new amdwow_botlife_player();
    new amdwow_botlife_world();
    new amdwow_botlife_commandscript();
}
