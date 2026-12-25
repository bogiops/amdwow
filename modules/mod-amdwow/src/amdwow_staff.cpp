// AMDWoW staff tools.
// Evidence (archive videos): mixed-case character names were only seen on staff
// (BlackZee, ReaperzZ, OoRedBulloO, MegaAmdWoW); players could not create them. HGM/Admin were part of
// names (HGMBoogieMan, AdminKirora), not tags. Staff talked to everyone through "[Staff][Name]:" lines.
//
// .amdname <character> <NewName>  GM: give an OFFLINE character a mixed-case name. No player can create the same name in
//                                 another case (Blackzee vs BlackZee): lookups are case-insensitive, so it counts as taken.
// .announce <text>                GM: the ArcEmu announce (hook on the core command), "[Staff][Name]: text" in chat.
// .wannounce <text>               GM: the ArcEmu widescreen announce, same line in the middle of the screen.
// .gmannounce <text>              GM: the ArcEmu GM-only announce "[Team] [Name]: text" (hook on the core command).
// .kick [name] [reason]           GM: the ArcEmu kick, red "GM: X was kicked from the server by Y. Reason: Z" to everyone,
// .kickplayer <name> [reason]         kicked 6 s later (hook on the core command; .kickplayer = the ArcEmu name).
//
// Needs the core edits in CharacterCache.cpp / ObjectAccessor.cpp (names keyed case-insensitively),
// otherwise /w and .commands cannot find a mixed-case name.

#include "Chat.h"
#include "ChatCommand.h"
#include "CommandScript.h"
#include "CharacterCache.h"
#include "DatabaseEnv.h"
#include "ObjectAccessor.h"
#include "ObjectMgr.h"
#include "Player.h"
#include "ScriptMgr.h"
#include "WorldSession.h"
#include "amdwow_worldtext.h"
#include "AccountMgr.h"
#include "AllCommandScript.h"
#include "DBCStores.h"
#include "Log.h"
#include "Map.h"
#include "World.h"
#include "BanMgr.h"
#include "Language.h"
#include "StringFormat.h"
#include "Util.h"
#include "RBAC.h"
#include "WorldSessionMgr.h"
#include <cctype>
#include <cstdlib>
#include <vector>

using namespace Acore::ChatCommands;

namespace Amdwow::Staff
{
    inline std::string GmName(ChatHandler* handler)
    {
        if (WorldSession* s = handler->GetSession())
            if (Player* p = s->GetPlayer())
                return p->GetName();
        return "Console";
    }

    inline void WorldTextLogged(std::string const& msg)
    {
        Amdwow::WorldText(msg);
        LOG_INFO("module", "> {}", msg);                            // ArcEmu SendWorldText: sLog.outString("> %s", text)
    }

    inline std::string AnnounceLine(std::string const& name, std::string_view text)
    {
        return "|cff00ccff[Staff]|cffff6060|r|cff00ff00|Hplayer:" + name + "|h[" + name + "]|h:|r |cffffff00" + std::string(text);
    }

    inline void Announce(ChatHandler* handler, std::string_view text)
    {
        WorldTextLogged(AnnounceLine(GmName(handler), text));
    }

    inline void WAnnounce(ChatHandler* handler, std::string_view text)
    {
        std::string msg = "|cff00ccff[Staff]|cffff6060|r|cff00ff00[" + GmName(handler) + "]:|r |cffffff00" + std::string(text);
        if (msg.size() > 255)                                       // ArcEmu WorldPacket data(256)
            msg.resize(255);
        WorldPacket data(SMSG_AREA_TRIGGER_MESSAGE, 4 + msg.size() + 1);
        data << uint32(msg.size() + 1);
        data << msg;
        sWorldSessionMgr->SendGlobalMessage(&data);
        LOG_INFO("module", "> [wannounce] {}", msg);
    }

    inline void GMAnnounce(ChatHandler* handler, std::string_view text)
    {
        std::string name = GmName(handler);
        std::string msg = "|cffff0000[Team]|cff00ff00 |Hplayer:" + name + "|h[" + name + "]|h:|cffffff00 " + std::string(text);
        if (msg.size() > 1023)
            msg.resize(1023);
        WorldPacket data;
        ChatHandler::BuildChatPacket(data, CHAT_MSG_SYSTEM, LANG_UNIVERSAL, nullptr, nullptr, msg);
        sWorldSessionMgr->SendGlobalGMMessage(&data);
        LOG_INFO("module", "> [gmannounce] {}", msg);
    }

    // args = "<name> [reason]" (or empty with a selected player). Returns false when the command failed (error already sent).
    inline bool Kick(ChatHandler* handler, std::string_view args, bool nameRequired)
    {
        while (!args.empty() && args.front() == ' ') args.remove_prefix(1);
        size_t sp = args.find(' ');
        std::string name(args.substr(0, sp));
        std::string_view reasonView = sp == std::string_view::npos ? std::string_view() : args.substr(sp + 1);
        while (!reasonView.empty() && reasonView.front() == ' ') reasonView.remove_prefix(1);

        Player* target = nullptr;
        if (name.empty())
        {
            if (nameRequired || !(target = handler->getSelectedPlayer()))
            {
                handler->SendErrorMessage("|cffff6060No name specified.|r");
                return false;
            }
        }
        else
        {
            std::string key = name;
            if (normalizePlayerName(key))
                target = ObjectAccessor::FindPlayerByName(key, false);
            if (!target || !target->GetSession())
            {
                handler->SendErrorMessage("|cffff6060Player is not online at the moment.|r");
                return false;
            }
        }
        if (handler->GetSession() && target == handler->GetSession()->GetPlayer())
        {
            handler->SendErrorMessage(LANG_COMMAND_KICKSELF);
            return false;
        }
        if (handler->HasLowerSecurity(target))
            return false;                                           // core sends its own error

        std::string reason = reasonView.empty() ? "No reason" : std::string(reasonView);
        std::string gm = GmName(handler);
        handler->PSendSysMessage("|cff00ccffAttempting to kick {} from the server for '{}'.|r", target->GetName(), reason);
        std::string msg = "|cffff0000GM: " + target->GetName() + " was kicked from the server by " + gm + ". Reason: " + reason;
        if (msg.size() > 199)                                       // ArcEmu's char msg[200]
            msg.resize(199);
        WorldTextLogged(msg);
        ChatHandler(target->GetSession()).SendSysMessage("You are being kicked from the server by " + gm + ". Reason: " + reason);

        ObjectGuid guid = target->GetGUID();
        target->m_Events.AddEventAtOffset([target, guid, gm, reason]()
        {
            if (target->GetGUID() != guid || !target->GetSession())
                return;
            LOG_INFO("module", "amdwow kick: {} kicked by {} ({})", target->GetName(), gm, reason);
            target->GetSession()->KickPlayer("amdwow .kick by " + gm);
        }, 6s);                                                     // ArcEmu chr->Kick(6000)
        return true;
    }
}

class amdwow_staff_commandscript : public CommandScript
{
public:
    amdwow_staff_commandscript() : CommandScript("amdwow_staff_commandscript") { }

    ChatCommandTable GetCommands() const override
    {
        static ChatCommandTable root = {
            { "amdname", HandleAmdName, SEC_GAMEMASTER, Console::Yes },
            { "wannounce",  HandleWAnnounce,  SEC_GAMEMASTER, Console::Yes },
            { "kickplayer", HandleKickPlayer, SEC_GAMEMASTER, Console::Yes },
        };
        return root;
    }

    static bool HandleAmdName(ChatHandler* handler, std::string target, std::string newName)
    {
        // Letters only, 2-12, at least one upper/lower mix is the point but not required.
        if (newName.size() < 2 || newName.size() > 12)
        {
            handler->SendErrorMessage("Name must be 2-12 letters.");
            return false;
        }
        for (char c : newName)
            if (!std::isalpha(static_cast<unsigned char>(c)))
            {
                handler->SendErrorMessage("Name must contain letters only (A-Z, a-z).");
                return false;
            }

        std::string key = target;
        if (!normalizePlayerName(key))
        {
            handler->SendErrorMessage("Unknown character {}.", target);
            return false;
        }
        CharacterCacheEntry const* entry = sCharacterCache->GetCharacterCacheByName(key);
        if (!entry)
        {
            handler->SendErrorMessage("Unknown character {}.", target);
            return false;
        }
        ObjectGuid guid = entry->Guid;
        if (ObjectAccessor::FindConnectedPlayer(guid))
        {
            handler->SendErrorMessage("{} is online. Log the character out first.", entry->Name);
            return false;
        }

        // Case-insensitive uniqueness (characters.name is utf8mb4_bin, so compare LOWER()).
        CharacterDatabase.EscapeString(newName);
        if (QueryResult r = CharacterDatabase.Query("SELECT guid FROM characters WHERE LOWER(name) = LOWER('{}') AND guid <> {}",
                newName, guid.GetCounter()))
        {
            handler->SendErrorMessage("Another character already uses {} (any case).", newName);
            return false;
        }

        std::string oldName = entry->Name;
        CharacterDatabase.DirectExecute("UPDATE characters SET name = '{}' WHERE guid = {}", newName, guid.GetCounter());
        sCharacterCache->UpdateCharacterData(guid, newName);
        // No reserved_name row: the core sets AT_LOGIN_RENAME on loading a character whose own name is reserved
        // unless its account has the GM reserved-name permission, so a reserved staff name on a player account could never log in.
        // Another player still cannot take the name in another case: name lookups are case-insensitive (core edit, CharacterCache),
        // so create / rename to "Blackzee" finds BlackZee and is refused as taken.
        handler->PSendSysMessage("Renamed {} to {}.", oldName, newName);
        return true;
    }

    static bool HandleWAnnounce(ChatHandler* handler, Tail text)
    {
        if (text.empty())
            return false;                                          // ArcEmu: "if(!*args) return false" (usage)
        Amdwow::Staff::WAnnounce(handler, text);
        return true;
    }

    static bool HandleKickPlayer(ChatHandler* handler, Tail args)
    {
        if (args.empty())
            return false;                                          // ArcEmu: "if(!*args) return false" (usage)
        return Amdwow::Staff::Kick(handler, args, true);
    }
};


namespace
{
    // ArcEmu Util::ConvertTimeStampToString, byte for byte (keeps its "1 days, " plurals and a trailing ", " when seconds are 0).
    std::string ArcemuTimeString(uint32 timestamp)
    {
        int seconds = int(timestamp), mins = 0, hours = 0, days = 0, months = 0, years = 0;
        if (seconds >= 60) { mins = seconds / 60; seconds -= mins * 60; }
        if (mins >= 60)    { hours = mins / 60;   mins -= hours * 60; }
        if (hours >= 24)   { days = hours / 24;   hours -= days * 24; }
        if (days >= 30)    { months = days / 30;  days -= months * 30; }
        if (months >= 12)  { years = months / 12; months -= years * 12; }
        std::string r;
        if (years)   r += std::to_string(years) + " years, ";
        if (months)  r += std::to_string(months) + " months, ";
        if (days)    r += std::to_string(days) + " days, ";
        if (hours)   r += std::to_string(hours) + " hours, ";
        if (mins)    r += std::to_string(mins) + " minutes, ";
        if (seconds) r += std::to_string(seconds) + " seconds";
        return r;
    }

    // Copy of the core's static LogCommandUsage (ChatCommand.cpp): the core logs a command only when it runs it, and this hook
    // runs the ban instead, so the GM log line is written here in the same format.
    void LogGmCommand(WorldSession const& session, std::string_view cmdStr)
    {
        if (AccountMgr::IsPlayerAccount(session.GetSecurity()))
            return;
        Player* player = session.GetPlayer();
        if (!player)
            return;
        ObjectGuid targetGuid = player->GetTarget();
        uint32 areaId = player->GetAreaId();
        uint32 zoneId = player->GetZoneId();
        std::string areaName = "Unknown";
        std::string zoneName = "Unknown";
        LocaleConstant locale = sWorld->GetDefaultDbcLocale();
        if (AreaTableEntry const* area = sAreaTableStore.LookupEntry(areaId))
            areaName = area->area_name[locale];
        if (AreaTableEntry const* zone = sAreaTableStore.LookupEntry(zoneId))
            zoneName = zone->area_name[locale];
        std::string logMessage = Acore::StringFormat("Command: {} [Player: {} ({}) (Account: {}) X: {} Y: {} Z: {} Map: {} ({}) Area: {} ({}) Zone: {} ({}) Selected: {} ({})]",
            cmdStr, player->GetName(), player->GetGUID().ToString(),
            session.GetAccountId(),
            player->GetPositionX(), player->GetPositionY(), player->GetPositionZ(), player->GetMapId(),
            player->FindMap() ? player->FindMap()->GetMapName() : "Unknown",
            areaId, areaName, zoneId, zoneName,
            (player->GetSelectedUnit()) ? player->GetSelectedUnit()->GetName() : "",
            targetGuid.ToString());
        LOG_GM(session.GetAccountId(), logMessage);
    }

    bool PrefixOfI(std::string_view word, std::string_view full)
    {
        if (word.empty() || word.size() > full.size())
            return false;
        for (size_t i = 0; i < word.size(); ++i)
            if (std::tolower(static_cast<unsigned char>(word[i])) != full[i])
                return false;
        return true;
    }
}

class amdwow_ban_announce_script : public AllCommandScript
{
public:
    amdwow_ban_announce_script() : AllCommandScript("amdwow_ban_announce_script", { ALLCOMMANDHOOK_ON_TRY_EXECUTE_COMMAND }) { }

    bool OnTryExecuteCommand(ChatHandler& handler, std::string_view cmdStr) override
    {
        // "ban" must be typed in full (the core calls "ba" ambiguous); the subcommand may be shortened ("ban c" = character).
        std::string_view rest = cmdStr;
        auto next = [&rest]() -> std::string_view
        {
            while (!rest.empty() && rest.front() == ' ') rest.remove_prefix(1);
            size_t end = rest.find(' ');
            std::string_view tok = rest.substr(0, end);
            rest.remove_prefix(end == std::string_view::npos ? rest.size() : end);
            return tok;
        };
        std::string_view t1 = next();

        // ArcEmu .announce / .gmannounce / .kick (typed in full; see Amdwow::Staff above). Same RBAC permission as the core command,
        // otherwise the core refuses as usual.
        auto IsWord = [](std::string_view w, std::string_view full) { return w.size() == full.size() && PrefixOfI(w, full); };
        bool isAnn = IsWord(t1, "announce"), isGmAnn = IsWord(t1, "gmannounce"), isKick = IsWord(t1, "kick");
        if (isAnn || isGmAnn || isKick)
        {
            uint32 perm = isAnn ? rbac::RBAC_PERM_COMMAND_ANNOUNCE : isGmAnn ? rbac::RBAC_PERM_COMMAND_GMANNOUNCE : rbac::RBAC_PERM_COMMAND_KICK;
            if (!handler.IsConsole() && !handler.HasPermission(perm))
                return true;
            while (!rest.empty() && rest.front() == ' ') rest.remove_prefix(1);
            if (isKick)
            {
                if (Amdwow::Staff::Kick(&handler, rest, false))
                    if (WorldSession* session = handler.GetSession())
                        LogGmCommand(*session, cmdStr);
                return false;
            }
            if (rest.empty())
                return true;                                       // core prints its usage text
            if (isAnn && (rest.size() < 4 || rest.find('%') != std::string_view::npos))
            {
                handler.SendSysMessage("Announces cannot contain the % character and must be at least 4 characters.");
                return false;
            }
            if (isAnn)
                Amdwow::Staff::Announce(&handler, rest);
            else
                Amdwow::Staff::GMAnnounce(&handler, rest);
            if (WorldSession* session = handler.GetSession())
                LogGmCommand(*session, cmdStr);
            return false;                                          // handled: the core line must not be sent as well
        }

        if (t1.size() != 3 || !PrefixOfI(t1, "ban"))
            return true;
        std::string_view t2 = next();
        if (!PrefixOfI(t2, "character"))
            return true;
        // Same rights as the core command (command table: ban character = security 2); otherwise let the core refuse it.
        if (!handler.IsConsole() && !handler.IsAvailable(SEC_GAMEMASTER))
            return true;

        std::string name(next());
        std::string duration(next());
        while (!rest.empty() && rest.front() == ' ') rest.remove_prefix(1);
        std::string reason(rest);
        if (name.empty() || duration.empty() || reason.empty() || !atoi(duration.c_str()))
            return true;                                           // core prints its usage text

        std::string typedName = name;                              // ArcEmu printed the name as the GM typed it
        if (!normalizePlayerName(name))
            return true;                                           // core reports "player not found"

        bool digitsOnly = true;
        for (char c : duration)
            if (!std::isdigit(static_cast<unsigned char>(c)))
                digitsOnly = false;
        std::string coreDuration = digitsOnly ? duration + "s" : duration;   // bare number = seconds (filmed 9999999)
        uint32 secs = TimeStringToSecs(coreDuration);                         // 0 (-1 or bad format) = permanent, as in BanMgr

        std::string author = handler.GetSession() ? handler.GetSession()->GetPlayerName() : "";
        if (sBan->BanCharacter(name, coreDuration, reason, author) != BAN_SUCCESS)
        {
            handler.SendErrorMessage(LANG_BAN_NOTFOUND, "character", name);
            return false;
        }

        if (WorldSession* session = handler.GetSession())
            LogGmCommand(*session, cmdStr);                        // the core skips its log when a hook handles the command
        // No higher-security check here: the stock ".ban character" has none either (cs_ban.cpp, BanMgr::BanCharacter), nor had ArcEmu.

        if (secs)
            handler.PSendSysMessage(LANG_BAN_YOUBANNED, name, secsToTimeString(secs, true), reason);
        else
            handler.PSendSysMessage(LANG_BAN_YOUPERMBANNED, name, reason);

        std::string msg = Acore::StringFormat("|cffff0000GM: {} has been banned by {} for {}. Reason: {}", typedName,
            author.empty() ? "Console" : author, secs ? ArcemuTimeString(secs) : "ever", reason);
        if (msg.size() > 199)                                      // ArcEmu's char msg[200]
            msg.resize(199);
        Amdwow::WorldText(msg);
        return false;                                              // handled: the core command must not ban a second time
    }
};

void AddAmdwowStaffScripts()
{
    new amdwow_staff_commandscript();
    new amdwow_ban_announce_script();
}
