#include "DatabaseEnv.h"
#include "Log.h"
#include "ScriptMgr.h"

namespace
{
    // every table here has a `guid` column holding the character's low guid
    constexpr char const* PER_CHARACTER_TABLES[] = {
        "amdwow_vip_package_char",   // VIP packages this character has claimed
        "amdwow_vip_char",           // per-character VIP level
        "amdwow_wp_point",           // WP.point balance
        "amdwow_wp_pk",              // WP PK switch of the Gem
        "amdwow_gps",                // the Gem's saved location
        "amdwow_look",               // saved scale / display
        "amdwow_kill_rank",          // kill ranking tally
        "amdwow_bot_profile",        // bot personality
        "amdwow_bot_progress",       // bot gear progress
        "amdwow_botlife_invited",    // bot guild invite memory
    };
}

class amdwow_chardelete_player : public PlayerScript
{
public:
    amdwow_chardelete_player() : PlayerScript("amdwow_chardelete_player", { PLAYERHOOK_ON_DELETE_FROM_DB }) { }

    void OnPlayerDeleteFromDB(CharacterDatabaseTransaction trans, uint32 guid) override
    {
        for (char const* table : PER_CHARACTER_TABLES)
            trans->Append("DELETE FROM {} WHERE guid = {}", table, guid);
    }
};

class amdwow_chardelete_world : public WorldScript
{
public:
    amdwow_chardelete_world() : WorldScript("amdwow_chardelete_world", { WORLDHOOK_ON_STARTUP }) { }

    void OnStartup() override
    {
        for (char const* table : PER_CHARACTER_TABLES)
        {
            // counted first so the log says what the sweep removed; DirectExecute: finished before the world opens
            QueryResult r = CharacterDatabase.Query("SELECT COUNT(*) FROM {} t LEFT JOIN characters c ON c.guid = t.guid WHERE c.guid IS NULL", table);
            uint64 orphans = r ? r->Fetch()[0].Get<uint64>() : 0;
            if (!orphans)
                continue;
            CharacterDatabase.DirectExecute("DELETE t FROM {} t LEFT JOIN characters c ON c.guid = t.guid WHERE c.guid IS NULL", table);
            LOG_INFO("server.loading", "AMDWoW: removed {} row(s) of deleted characters from {}", orphans, table);
        }
    }
};

void AddAmdwowCharDeleteScripts()
{
    new amdwow_chardelete_player();
    new amdwow_chardelete_world();
}
