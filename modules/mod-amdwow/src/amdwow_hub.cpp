#include "amdwow_hub.h"
#include "Chat.h"
#include "ChatCommand.h"
#include "CommandScript.h"
#include "Containers.h"
#include "Creature.h"
#include "DatabaseEnv.h"
#include "DBCStores.h"
#include "GameObject.h"
#include "Map.h"
#include "MotionMaster.h"
#include "ObjectMgr.h"
#include "Player.h"
#include "Random.h"
#include "ScriptMgr.h"
#include "StringFormat.h"
#include "Transport.h"
#include "WaypointMgr.h"
#include "WorldSession.h"
#include <cmath>
#include <functional>
#include <mutex>
#include <shared_mutex>
#include <unordered_map>
#include <vector>

using namespace Acore::ChatCommands;

namespace Amdwow::Hub
{
    enum Kind : uint8 { KIND_NPC = 0, KIND_OBJ = 1, KIND_MARK = 2 };
    constexpr uint32 PATH_BASE = 1000000000u;   // own waypoint_data id range: stock paths are never touched
    constexpr uint32 CLEAR_MAX = 300;
    constexpr float CLEAR_RADIUS_MAX = 200.0f;
    constexpr uint32 BRUSH_MAX = 100;            // objects per .hub obj brush stroke
    constexpr float BRUSH_RADIUS_MAX = 50.0f;

    struct Look { uint32 display = 0; float scale = 0.0f; uint32 path = 0; bool placed = false; uint8 pose = 0; bool staged = false; };

    std::shared_mutex cacheLock;
    std::unordered_map<uint32, Look> npcLook, objLook;   // spawn id -> wanted look, for spawns .hub touched and did not remove
    std::mutex stateLock;
    std::unordered_map<uint32, std::string> tags;        // account -> note prefix (.hub tag)
    std::unordered_map<uint32, uint32> objPick;          // account -> picked gameobject spawn id
    std::unordered_map<std::string, std::string> colCache;
    uint32 lastBatch = 0, lastPath = 0;

    void LoadCache()
    {
        std::unordered_map<uint32, Look> n, o;
        if (QueryResult r = WorldDatabase.Query("SELECT kind, guid, display, scale, path_id, moved, pose, (is_new AND NOT moved) FROM amdwow_hub_spawn WHERE removed = 0"))
            do
            {
                Field* f = r->Fetch();
                Look l{ f[2].Get<uint32>(), f[3].Get<float>(), f[4].Get<uint32>(), f[5].Get<int64>() != 0, f[6].Get<uint8>(), f[7].Get<int64>() != 0 };
                (f[0].Get<uint8>() == KIND_NPC ? n : o)[f[1].Get<uint32>()] = l;
            } while (r->NextRow());
        std::unique_lock g(cacheLock);
        npcLook.swap(n);
        objLook.swap(o);
    }

    bool IsHandPlaced(uint32 spawnId)
    {
        std::shared_lock g(cacheLock);
        auto it = npcLook.find(spawnId);
        return it != npcLook.end() && it->second.placed;
    }

    bool IsStaged(uint32 spawnId)
    {
        std::shared_lock g(cacheLock);
        auto it = npcLook.find(spawnId);
        return it != npcLook.end() && it->second.staged;
    }

    bool FindLook(bool npc, uint32 spawnId, Look& out)
    {
        std::shared_lock g(cacheLock);
        auto& m = npc ? npcLook : objLook;
        auto it = m.find(spawnId);
        if (it == m.end())
            return false;
        out = it->second;
        return true;
    }

    void ApplyNpcLook(Creature* c, Look const& l)
    {
        if (l.display || l.scale > 0.0f)
        {
            uint32 d = l.display ? l.display : c->GetNativeDisplayId();
            if (l.display)
                c->SetNativeDisplayId(d);
            c->SetDisplayId(d, l.scale > 0.0f ? l.scale : c->GetObjectScale());
        }
        if (l.pose)
            c->SetStandState(l.pose);
        if (l.path)
        {
            c->LoadPath(l.path);
            c->SetDefaultMovementType(WAYPOINT_MOTION_TYPE);
            c->GetMotionMaster()->Initialize();
        }
    }

    void ApplyObjLook(GameObject* go, Look const& l)
    {
        if (l.display)
            go->SetDisplayId(l.display);
        if (l.scale > 0.0f)
            go->SetObjectScale(l.scale);
    }

    // `a`,`b`,... of a table, for copying rows back from the snap tables
    std::string Cols(std::string const& table)
    {
        std::lock_guard g(stateLock);
        auto it = colCache.find(table);
        if (it != colCache.end())
            return it->second;
        std::string s;
        if (QueryResult r = WorldDatabase.Query("SHOW COLUMNS FROM `{}`", table))
            do
            {
                if (!s.empty()) s += ',';
                s += '`' + r->Fetch()[0].Get<std::string>() + '`';
            } while (r->NextRow());
        colCache[table] = s;
        return s;
    }

    uint32 NewBatch()
    {
        std::lock_guard g(stateLock);
        if (QueryResult r = WorldDatabase.Query("SELECT COALESCE(MAX(batch), 0) FROM amdwow_hub_log"))
            lastBatch = std::max<uint32>(lastBatch, r->Fetch()[0].Get<uint32>());
        return ++lastBatch;
    }

    // never reuse a waypoint id this process may still have cached (a walking creature holds a pointer to its path)
    uint32 NewPathId()
    {
        std::lock_guard g(stateLock);
        if (QueryResult r = WorldDatabase.Query("SELECT COALESCE(MAX(id), 0) FROM waypoint_data WHERE id >= {}", PATH_BASE))
            lastPath = std::max<uint32>(lastPath, r->Fetch()[0].Get<uint32>());
        lastPath = std::max<uint32>(lastPath, PATH_BASE);
        return ++lastPath;
    }

    std::string Esc(std::string s)
    {
        if (s.size() > 250) s.resize(250);
        WorldDatabase.EscapeString(s);
        return s;
    }

    // first touch of (kind, guid) in this batch: keep the rows as they are now
    void Snap(uint32 b, uint8 kind, uint32 guid)
    {
        if (WorldDatabase.Query("SELECT 1 FROM amdwow_hub_snap_key WHERE hub_batch = {} AND kind = {} AND guid = {}", b, kind, guid))
            return;
        WorldDatabase.DirectExecute("INSERT INTO amdwow_hub_snap_key (hub_batch, kind, guid) VALUES ({}, {}, {})", b, kind, guid);
        if (kind == KIND_NPC)
        {
            WorldDatabase.DirectExecute("INSERT INTO amdwow_hub_snap_creature SELECT {}, c.* FROM creature c WHERE c.guid = {}", b, guid);
            WorldDatabase.DirectExecute("INSERT INTO amdwow_hub_snap_creature_addon SELECT {}, a.* FROM creature_addon a WHERE a.guid = {}", b, guid);
            WorldDatabase.DirectExecute("INSERT INTO amdwow_hub_snap_path SELECT {}, p.* FROM amdwow_hub_path p WHERE p.guid = {}", b, guid);
        }
        else
            WorldDatabase.DirectExecute("INSERT INTO amdwow_hub_snap_gameobject SELECT {}, g.* FROM gameobject g WHERE g.guid = {}", b, guid);
        WorldDatabase.DirectExecute("INSERT INTO amdwow_hub_snap_state SELECT {}, s.* FROM amdwow_hub_spawn s WHERE s.kind = {} AND s.guid = {}", b, kind, guid);
    }

    // make sure amdwow_hub_spawn has a row for this spawn, taken from its current DB row
    void EnsureState(uint8 kind, uint32 guid)
    {
        if (kind == KIND_NPC)
            WorldDatabase.DirectExecute("INSERT IGNORE INTO amdwow_hub_spawn (kind, guid, entry, map, x, y, z, o) "
                "SELECT 0, guid, id, map, position_x, position_y, position_z, orientation FROM creature WHERE guid = {}", guid);
        else
            WorldDatabase.DirectExecute("INSERT IGNORE INTO amdwow_hub_spawn (kind, guid, entry, map, x, y, z, o) "
                "SELECT 1, guid, id, map, position_x, position_y, position_z, orientation FROM gameobject WHERE guid = {}", guid);
    }

    void SetNote(uint8 kind, uint32 guid, std::string const& note)
    {
        if (!note.empty())
            WorldDatabase.DirectExecute("UPDATE amdwow_hub_spawn SET note = '{}' WHERE kind = {} AND guid = {}", Esc(note), kind, guid);
    }

    // walking path: copy amdwow_hub_path into a fresh waypoint_data id (active) or switch it off
    void SyncPath(uint32 guid, bool active)
    {
        uint32 old = 0;
        if (QueryResult r = WorldDatabase.Query("SELECT path_id FROM amdwow_hub_spawn WHERE kind = 0 AND guid = {}", guid))
            old = r->Fetch()[0].Get<uint32>();
        if (old >= PATH_BASE)
            WorldDatabase.DirectExecute("DELETE FROM waypoint_data WHERE id = {}", old);   // DB only; the cached copy stays valid for the old creature
        if (!active)
        {
            WorldDatabase.DirectExecute("UPDATE amdwow_hub_spawn SET path_id = 0 WHERE kind = 0 AND guid = {}", guid);
            WorldDatabase.DirectExecute("UPDATE creature_addon SET path_id = 0 WHERE guid = {} AND path_id >= {}", guid, PATH_BASE);
            WorldDatabase.DirectExecute("UPDATE creature SET MovementType = 0 WHERE guid = {} AND MovementType = 2", guid);
            return;
        }
        uint32 id = NewPathId();
        WorldDatabase.DirectExecute("INSERT INTO waypoint_data (id, point, position_x, position_y, position_z) "
            "SELECT {}, point, x, y, z FROM amdwow_hub_path WHERE guid = {}", id, guid);
        sWaypointMgr->ReloadPath(id);
        WorldDatabase.DirectExecute("UPDATE amdwow_hub_spawn SET path_id = {}, wander = 0 WHERE kind = 0 AND guid = {}", id, guid);
        WorldDatabase.DirectExecute("INSERT INTO creature_addon (guid, path_id) VALUES ({}, {}) ON DUPLICATE KEY UPDATE path_id = VALUES(path_id)", guid, id);
        WorldDatabase.DirectExecute("UPDATE creature SET MovementType = 2, wander_distance = 0 WHERE guid = {}", guid);
    }

    // throw away the in-world copy and the cached spawn data, then load the spawn again from the DB (nothing loads if the row is gone)
    void RespawnNpc(Map* map, uint32 guid)
    {
        std::vector<Creature*> old;
        auto range = map->GetCreatureBySpawnIdStore().equal_range(guid);
        for (auto it = range.first; it != range.second; ++it)
            old.push_back(it->second);
        for (Creature* c : old)
        {
            c->CombatStop();
            c->GetMotionMaster()->MoveIdle();
            c->AddObjectToRemoveList();
        }
        map->RemoveCreatureRespawnTime(guid);
        sObjectMgr->DeleteCreatureData(guid);
        CreatureData const* d = sObjectMgr->LoadCreatureDataFromDB(guid);
        if (!d)
            return;
        if (d->mapid == map->GetId())
        {
            Creature* c = new Creature();
            if (!c->LoadCreatureFromDB(guid, map, true, true))
                delete c;
        }
        sObjectMgr->AddCreatureToGrid(guid, d);
    }

    void RespawnObj(Map* map, uint32 guid)
    {
        std::vector<GameObject*> old;
        auto range = map->GetGameObjectBySpawnIdStore().equal_range(guid);
        for (auto it = range.first; it != range.second; ++it)
            old.push_back(it->second);
        for (GameObject* go : old)
        {
            go->SetRespawnTime(0);
            go->Delete();
        }
        map->RemoveGORespawnTime(guid);
        sObjectMgr->DeleteGOData(guid);
        GameObjectData const* d = sObjectMgr->LoadGameObjectDataFromDB(guid);
        if (!d)
            return;
        if (d->mapid == map->GetId())
        {
            GameObject* go = sObjectMgr->IsGameObjectStaticTransport(d->id) ? new StaticTransport() : new GameObject();
            if (!go->LoadGameObjectFromDB(guid, map, true))
                delete go;
        }
        sObjectMgr->AddGameobjectToGrid(guid, d);
    }

    // one chat command
    struct Cmd
    {
        ChatHandler* h; Player* p; std::string gm; std::string note; uint32 batch;
        Cmd(ChatHandler* handler, std::string_view text) : h(handler), p(handler->GetPlayer()), gm(p ? p->GetName() : "console"), batch(NewBatch())
        {
            std::string tag;
            {
                std::lock_guard g(stateLock);
                if (p) { auto it = tags.find(p->GetSession()->GetAccountId()); if (it != tags.end()) tag = it->second; }
            }
            std::string t(text);
            while (!t.empty() && t.front() == ' ') t.erase(0, 1);
            note = tag.empty() ? t : (t.empty() ? tag : tag + " " + t);
        }
        void Log(char const* action, uint8 kind, uint32 guid, uint32 entry, std::string const& name, uint16 map, Position const& pos, std::string const& detail) const
        {
            WorldDatabase.DirectExecute("INSERT INTO amdwow_hub_log (batch, gm, action, kind, guid, entry, name, map, x, y, z, o, detail, note) "
                "VALUES ({}, '{}', '{}', {}, {}, {}, '{}', {}, {}, {}, {}, {}, '{}', '{}')", batch, Esc(gm), action, kind, guid, entry, Esc(name), map,
                pos.GetPositionX(), pos.GetPositionY(), pos.GetPositionZ(), pos.GetOrientation(), Esc(detail), Esc(note));
        }
        std::string NoteSuffix() const { return note.empty() ? "" : " |cff9d9d9d[" + note + "]|r"; }
    };

    std::string NpcName(uint32 entry)
    {
        CreatureTemplate const* t = sObjectMgr->GetCreatureTemplate(entry);
        return t ? t->Name : "?";
    }
    std::string ObjName(uint32 entry)
    {
        GameObjectTemplate const* t = sObjectMgr->GetGameObjectTemplate(entry);
        return t ? t->name : "?";
    }

    Creature* SelNpc(ChatHandler* h)
    {
        Creature* c = h->getSelectedCreature();
        if (!c || !c->GetSpawnId() || c->IsPet() || c->IsTotem() || !sObjectMgr->GetCreatureData(c->GetSpawnId()))
        {
            h->SendSysMessage("|cffff6060.hub: click (select) a saved NPC first.|r");
            return nullptr;
        }
        return c;
    }

    GameObject* PickedObj(ChatHandler* h)
    {
        Player* p = h->GetPlayer();
        uint32 guid = 0;
        {
            std::lock_guard g(stateLock);
            auto it = objPick.find(p->GetSession()->GetAccountId());
            if (it != objPick.end()) guid = it->second;
        }
        if (guid)
        {
            auto range = p->GetMap()->GetGameObjectBySpawnIdStore().equal_range(guid);
            if (range.first != range.second)
                return range.first->second;
        }
        h->SendSysMessage("|cffff6060.hub: no object picked here. Use .hub obj near (picks the closest) or .hub obj pick <guid>.|r");
        return nullptr;
    }

    void Pick(Player* p, uint32 guid)
    {
        std::lock_guard g(stateLock);
        objPick[p->GetSession()->GetAccountId()] = guid;
    }

    // ---------------- creatures ----------------
    bool NpcSpawnAt(Cmd& x, uint32 entry, Look const* copyLook, char const* action)
    {
        Player* p = x.p;
        if (!sObjectMgr->GetCreatureTemplate(entry))
        {
            x.h->PSendSysMessage("|cffff6060.hub: no creature template {}.|r", entry);
            return true;
        }
        if (p->GetTransport())
        {
            x.h->SendSysMessage("|cffff6060.hub: get off the boat/zeppelin first.|r");
            return true;
        }
        Map* map = p->GetMap();
        Creature* c = new Creature();
        if (!c->Create(map->GenerateLowGuid<HighGuid::Unit>(), map, p->GetPhaseMaskForSpawn(), entry, 0, p->GetPositionX(), p->GetPositionY(), p->GetPositionZ(), p->GetOrientation()))
        {
            delete c;
            return true;
        }
        c->SaveToDB(map->GetId(), (1 << map->GetSpawnMode()), p->GetPhaseMaskForSpawn());
        uint32 guid = c->GetSpawnId();
        c->CleanupsBeforeDelete();
        delete c;

        WorldDatabase.DirectExecute("INSERT INTO amdwow_hub_snap_key (hub_batch, kind, guid) VALUES ({}, 0, {})", x.batch, guid);   // nothing before: undo deletes it
        WorldDatabase.DirectExecute("REPLACE INTO amdwow_hub_spawn (kind, guid, entry, map, x, y, z, o, is_new, moved, display, scale, note) "
            "VALUES (0, {}, {}, {}, {}, {}, {}, {}, 1, 1, {}, {}, '{}')", guid, entry, map->GetId(), p->GetPositionX(), p->GetPositionY(), p->GetPositionZ(),
            p->GetOrientation(), copyLook ? copyLook->display : 0, copyLook ? copyLook->scale : 0.0f, Esc(x.note));
        x.Log(action, KIND_NPC, guid, entry, NpcName(entry), map->GetId(), p->GetPosition(), copyLook ? Acore::StringFormat("display {} scale {}", copyLook->display, copyLook->scale) : "");
        LoadCache();

        c = new Creature();
        if (!c->LoadCreatureFromDB(guid, map, true, true))
        {
            delete c;
            return true;
        }
        sObjectMgr->AddCreatureToGrid(guid, sObjectMgr->GetCreatureData(guid));
        p->SetSelection(c->GetGUID());
        x.h->PSendSysMessage("|cff00ff00Spawned|r {} ({}), guid {}.{}", NpcName(entry), entry, guid, x.NoteSuffix());
        return true;
    }

    // change position/facing of the selected creature; f gets the stored position and edits it
    bool NpcPlace(ChatHandler* h, std::string_view text, char const* action, std::function<void(Creature*, Player*, Position&)> const& f)
    {
        Creature* c = SelNpc(h);
        if (!c) return true;
        uint32 guid = c->GetSpawnId(), entry = c->GetEntry();
        CreatureData const* d = sObjectMgr->GetCreatureData(guid);
        Position pos(d->posX, d->posY, d->posZ, d->orientation);
        f(c, h->GetPlayer(), pos);
        pos.SetOrientation(Position::NormalizeOrientation(pos.GetOrientation()));
        Cmd x(h, text);
        Snap(x.batch, KIND_NPC, guid);
        WorldDatabase.DirectExecute("UPDATE creature SET position_x = {}, position_y = {}, position_z = {}, orientation = {} WHERE guid = {}",
            pos.GetPositionX(), pos.GetPositionY(), pos.GetPositionZ(), pos.GetOrientation(), guid);
        EnsureState(KIND_NPC, guid);
        WorldDatabase.DirectExecute("UPDATE amdwow_hub_spawn SET x = {}, y = {}, z = {}, o = {}, moved = 1 WHERE kind = 0 AND guid = {}",
            pos.GetPositionX(), pos.GetPositionY(), pos.GetPositionZ(), pos.GetOrientation(), guid);
        SetNote(KIND_NPC, guid, x.note);
        x.Log(action, KIND_NPC, guid, entry, NpcName(entry), c->GetMapId(), pos, "");
        LoadCache();
        RespawnNpc(c->GetMap(), guid);
        h->PSendSysMessage("|cff00ff00{}|r {} (guid {}) at {:.2f} {:.2f} {:.2f} facing {:.3f}.{}", action, NpcName(entry), guid,
            pos.GetPositionX(), pos.GetPositionY(), pos.GetPositionZ(), pos.GetOrientation(), x.NoteSuffix());
        return true;
    }

    // look / scale / wander on the selected creature
    bool NpcSet(ChatHandler* h, std::string_view text, char const* action, std::string const& set, std::string const& detail, bool respawn)
    {
        Creature* c = SelNpc(h);
        if (!c) return true;
        uint32 guid = c->GetSpawnId(), entry = c->GetEntry();
        Cmd x(h, text);
        Snap(x.batch, KIND_NPC, guid);
        EnsureState(KIND_NPC, guid);
        WorldDatabase.DirectExecute("UPDATE amdwow_hub_spawn SET " + set + " WHERE kind = 0 AND guid = " + std::to_string(guid));
        SetNote(KIND_NPC, guid, x.note);
        x.Log(action, KIND_NPC, guid, entry, NpcName(entry), c->GetMapId(), c->GetPosition(), detail);
        LoadCache();
        if (respawn)
            RespawnNpc(c->GetMap(), guid);
        else
        {
            Look l;
            if (FindLook(true, guid, l))
                ApplyNpcLook(c, l);
        }
        h->PSendSysMessage("|cff00ff00{}|r {} (guid {}): {}.{}", action, NpcName(entry), guid, detail, x.NoteSuffix());
        return true;
    }

    // remove one creature spawn (row backed up in this batch)
    void NpcRemove(Cmd& x, Map* map, uint32 guid)
    {
        uint32 entry = 0; Position pos; uint16 mapId = map->GetId();
        if (QueryResult r = WorldDatabase.Query("SELECT id, map, position_x, position_y, position_z, orientation FROM creature WHERE guid = {}", guid))
        {
            Field* f = r->Fetch();
            entry = f[0].Get<uint32>(); mapId = f[1].Get<uint16>();
            pos.Relocate(f[2].Get<float>(), f[3].Get<float>(), f[4].Get<float>(), f[5].Get<float>());
        }
        else
            return;
        Snap(x.batch, KIND_NPC, guid);
        EnsureState(KIND_NPC, guid);
        WorldDatabase.DirectExecute("UPDATE amdwow_hub_spawn SET removed = 1 WHERE kind = 0 AND guid = {}", guid);
        SetNote(KIND_NPC, guid, x.note);
        WorldDatabase.DirectExecute("DELETE FROM creature WHERE guid = {}", guid);
        WorldDatabase.DirectExecute("DELETE FROM creature_addon WHERE guid = {}", guid);
        x.Log("remove", KIND_NPC, guid, entry, NpcName(entry), mapId, pos, "");
    }

    bool NpcClear(ChatHandler* h, std::string_view text, std::string const& where, float radius, std::string const& what)
    {
        Player* p = h->GetPlayer();
        if (radius <= 0.0f || radius > CLEAR_RADIUS_MAX)
        {
            h->PSendSysMessage("|cffff6060.hub: radius must be 1-{:.0f} yards.|r", CLEAR_RADIUS_MAX);
            return true;
        }
        std::vector<uint32> guids;
        if (QueryResult r = WorldDatabase.Query("SELECT c.guid FROM creature c JOIN creature_template t ON t.entry = c.id WHERE c.map = {} AND "
            "POW(c.position_x - ({}), 2) + POW(c.position_y - ({}), 2) <= {} AND ({}) ORDER BY c.guid LIMIT {}",
            p->GetMapId(), p->GetPositionX(), p->GetPositionY(), radius * radius, where, CLEAR_MAX))
            do guids.push_back(r->Fetch()[0].Get<uint32>()); while (r->NextRow());
        if (guids.empty())
        {
            h->PSendSysMessage(".hub: no {} within {:.0f} yd.", what, radius);
            return true;
        }
        Cmd x(h, text);
        for (uint32 g : guids)
            NpcRemove(x, p->GetMap(), g);
        LoadCache();
        for (uint32 g : guids)
            RespawnNpc(p->GetMap(), g);
        h->PSendSysMessage("|cff00ff00Removed|r {} {} within {:.0f} yd (one step: .hub undo brings them all back).{}", guids.size(), what, radius, x.NoteSuffix());
        return true;
    }

    // ---------------- gameobjects ----------------
    bool ObjPlace(ChatHandler* h, std::string_view text, char const* action, std::function<void(GameObject*, Player*, Position&)> const& f)
    {
        GameObject* go = PickedObj(h);
        if (!go) return true;
        uint32 guid = go->GetSpawnId(), entry = go->GetEntry();
        GameObjectData const* d = sObjectMgr->GetGameObjectData(guid);
        if (!d) return true;
        Position pos(d->posX, d->posY, d->posZ, d->orientation);
        f(go, h->GetPlayer(), pos);
        float o = Position::NormalizeOrientation(pos.GetOrientation());
        pos.SetOrientation(o);
        Cmd x(h, text);
        Snap(x.batch, KIND_OBJ, guid);
        WorldDatabase.DirectExecute("UPDATE gameobject SET position_x = {}, position_y = {}, position_z = {}, orientation = {}, rotation0 = 0, rotation1 = 0, "
            "rotation2 = {}, rotation3 = {} WHERE guid = {}", pos.GetPositionX(), pos.GetPositionY(), pos.GetPositionZ(), o, std::sin(o / 2), std::cos(o / 2), guid);
        EnsureState(KIND_OBJ, guid);
        WorldDatabase.DirectExecute("UPDATE amdwow_hub_spawn SET x = {}, y = {}, z = {}, o = {}, moved = 1 WHERE kind = 1 AND guid = {}",
            pos.GetPositionX(), pos.GetPositionY(), pos.GetPositionZ(), o, guid);
        SetNote(KIND_OBJ, guid, x.note);
        x.Log(action, KIND_OBJ, guid, entry, ObjName(entry), go->GetMapId(), pos, "");
        LoadCache();
        RespawnObj(go->GetMap(), guid);
        h->PSendSysMessage("|cff00ff00{}|r {} (guid {}) at {:.2f} {:.2f} {:.2f} facing {:.3f}.{}", action, ObjName(entry), guid,
            pos.GetPositionX(), pos.GetPositionY(), pos.GetPositionZ(), o, x.NoteSuffix());
        return true;
    }

    void ObjRemove(Cmd& x, Map* map, uint32 guid)
    {
        uint32 entry = 0; Position pos; uint16 mapId = map->GetId();
        if (QueryResult r = WorldDatabase.Query("SELECT id, map, position_x, position_y, position_z, orientation FROM gameobject WHERE guid = {}", guid))
        {
            Field* f = r->Fetch();
            entry = f[0].Get<uint32>(); mapId = f[1].Get<uint16>();
            pos.Relocate(f[2].Get<float>(), f[3].Get<float>(), f[4].Get<float>(), f[5].Get<float>());
        }
        else
            return;
        Snap(x.batch, KIND_OBJ, guid);
        EnsureState(KIND_OBJ, guid);
        WorldDatabase.DirectExecute("UPDATE amdwow_hub_spawn SET removed = 1 WHERE kind = 1 AND guid = {}", guid);
        SetNote(KIND_OBJ, guid, x.note);
        WorldDatabase.DirectExecute("DELETE FROM gameobject WHERE guid = {}", guid);
        x.Log("remove", KIND_OBJ, guid, entry, ObjName(entry), mapId, pos, "");
    }

    // new saved object at a spot: DB rows only (gameobject + wanted state + undo key); ObjSpawnLoad puts it into the world after LoadCache()
    uint32 ObjSpawnDb(Cmd& x, uint32 entry, float px, float py, float pz, float o, float scale, char const* action)
    {
        Player* p = x.p;
        Map* map = p->GetMap();
        GameObjectTemplate const* info = sObjectMgr->GetGameObjectTemplate(entry);
        GameObject* go = sObjectMgr->IsGameObjectStaticTransport(entry) ? new StaticTransport() : new GameObject();
        G3D::Quat rot = G3D::Quat::fromAxisAngleRotation(G3D::Vector3::unitZ(), o);
        if (!go->Create(map->GenerateLowGuid<HighGuid::GameObject>(), entry, map, p->GetPhaseMaskForSpawn(), px, py, pz, o, rot, 0, GO_STATE_READY))
        {
            delete go;
            return 0;
        }
        go->SaveToDB(map->GetId(), (1 << map->GetSpawnMode()), p->GetPhaseMaskForSpawn());
        uint32 guid = go->GetSpawnId();
        delete go;
        WorldDatabase.DirectExecute("INSERT INTO amdwow_hub_snap_key (hub_batch, kind, guid) VALUES ({}, 1, {})", x.batch, guid);
        WorldDatabase.DirectExecute("REPLACE INTO amdwow_hub_spawn (kind, guid, entry, map, x, y, z, o, is_new, moved, scale, note) VALUES (1, {}, {}, {}, {}, {}, {}, {}, 1, 1, {}, '{}')",
            guid, entry, map->GetId(), px, py, pz, o, scale, Esc(x.note));
        x.Log(action, KIND_OBJ, guid, entry, info->name, map->GetId(), Position(px, py, pz, o), scale > 0.0f ? Acore::StringFormat("scale {:.2f}", scale) : "");
        return guid;
    }

    bool ObjSpawnLoad(Map* map, uint32 guid, uint32 entry)
    {
        GameObject* go = sObjectMgr->IsGameObjectStaticTransport(entry) ? new StaticTransport() : new GameObject();
        if (!go->LoadGameObjectFromDB(guid, map, true))
        {
            delete go;
            return false;
        }
        sObjectMgr->AddGameobjectToGrid(guid, sObjectMgr->GetGameObjectData(guid));
        return true;
    }

    // objects .hub itself spawned (never stock ones) around the player, optionally of one entry
    std::vector<uint32> HandPlacedObjsNear(Player* p, float radius, uint32 entry)
    {
        std::vector<uint32> guids;
        if (QueryResult r = WorldDatabase.Query("SELECT g.guid FROM gameobject g JOIN amdwow_hub_spawn s ON s.kind = 1 AND s.guid = g.guid AND s.is_new = 1 AND s.removed = 0 "
            "WHERE g.map = {} AND ({} = 0 OR g.id = {}) AND POW(g.position_x - ({}), 2) + POW(g.position_y - ({}), 2) <= {}",
            p->GetMapId(), entry, entry, p->GetPositionX(), p->GetPositionY(), radius * radius))
            do guids.push_back(r->Fetch()[0].Get<uint32>()); while (r->NextRow());
        return guids;
    }


    // put back the rows of one (kind, guid) as they were before batch b
    void RestoreKey(uint32 b, uint8 kind, uint32 guid)
    {
        if (kind == KIND_NPC)
        {
            WorldDatabase.DirectExecute("DELETE FROM creature WHERE guid = {}", guid);
            WorldDatabase.DirectExecute("DELETE FROM creature_addon WHERE guid = {}", guid);
            WorldDatabase.DirectExecute("DELETE FROM amdwow_hub_path WHERE guid = {}", guid);
            std::string c = Cols("creature"), a = Cols("creature_addon"), p = Cols("amdwow_hub_path");
            WorldDatabase.DirectExecute("INSERT INTO creature (" + c + ") SELECT " + c + " FROM amdwow_hub_snap_creature WHERE hub_batch = " + std::to_string(b) + " AND guid = " + std::to_string(guid));
            WorldDatabase.DirectExecute("INSERT INTO creature_addon (" + a + ") SELECT " + a + " FROM amdwow_hub_snap_creature_addon WHERE hub_batch = " + std::to_string(b) + " AND guid = " + std::to_string(guid));
            WorldDatabase.DirectExecute("INSERT INTO amdwow_hub_path (" + p + ") SELECT " + p + " FROM amdwow_hub_snap_path WHERE hub_batch = " + std::to_string(b) + " AND guid = " + std::to_string(guid));
        }
        else
        {
            WorldDatabase.DirectExecute("DELETE FROM gameobject WHERE guid = {}", guid);
            std::string g = Cols("gameobject");
            WorldDatabase.DirectExecute("INSERT INTO gameobject (" + g + ") SELECT " + g + " FROM amdwow_hub_snap_gameobject WHERE hub_batch = " + std::to_string(b) + " AND guid = " + std::to_string(guid));
        }
        // keep the path id that is live now; SyncPath below gives the restored points a fresh id
        uint32 livePath = 0;
        if (QueryResult r = WorldDatabase.Query("SELECT path_id FROM amdwow_hub_spawn WHERE kind = {} AND guid = {}", kind, guid))
            livePath = r->Fetch()[0].Get<uint32>();
        WorldDatabase.DirectExecute("DELETE FROM amdwow_hub_spawn WHERE kind = {} AND guid = {}", kind, guid);
        std::string s = Cols("amdwow_hub_spawn");
        WorldDatabase.DirectExecute("INSERT INTO amdwow_hub_spawn (" + s + ") SELECT " + s + " FROM amdwow_hub_snap_state WHERE hub_batch = " + std::to_string(b) +
            " AND kind = " + std::to_string(kind) + " AND guid = " + std::to_string(guid));
        if (kind == KIND_NPC)
        {
            bool wantPath = false;
            if (QueryResult r = WorldDatabase.Query("SELECT path_id FROM amdwow_hub_spawn WHERE kind = 0 AND guid = {} AND removed = 0", guid))
                wantPath = r->Fetch()[0].Get<uint32>() > 0;
            if (wantPath)
            {
                WorldDatabase.DirectExecute("UPDATE amdwow_hub_spawn SET path_id = {} WHERE kind = 0 AND guid = {}", livePath, guid);
                SyncPath(guid, true);
            }
            else if (livePath >= PATH_BASE)
                WorldDatabase.DirectExecute("DELETE FROM waypoint_data WHERE id = {}", livePath);
        }
    }
}

using namespace Amdwow::Hub;

class amdwow_hub_commandscript : public CommandScript
{
public:
    amdwow_hub_commandscript() : CommandScript("amdwow_hub_commandscript") { }

    ChatCommandTable GetCommands() const override
    {
        static ChatCommandTable npcPath = {
            { "add",   HandleNpcPathAdd,   SEC_GAMEMASTER, Console::No },
            { "go",    HandleNpcPathGo,    SEC_GAMEMASTER, Console::No },
            { "clear", HandleNpcPathClear, SEC_GAMEMASTER, Console::No },
        };
        static ChatCommandTable npc = {
            { "spawn",       HandleNpcSpawn,       SEC_GAMEMASTER, Console::No },
            { "copy",        HandleNpcCopy,        SEC_GAMEMASTER, Console::No },
            { "here",        HandleNpcHere,        SEC_GAMEMASTER, Console::No },
            { "group",       HandleNpcGroup,       SEC_GAMEMASTER, Console::No },
            { "face",        HandleNpcFace,        SEC_GAMEMASTER, Console::No },
            { "faceme",      HandleNpcFaceMe,      SEC_GAMEMASTER, Console::No },
            { "turn",        HandleNpcTurn,        SEC_GAMEMASTER, Console::No },
            { "look",        HandleNpcLook,        SEC_GAMEMASTER, Console::No },
            { "scale",       HandleNpcScale,       SEC_GAMEMASTER, Console::No },
            { "wander",      HandleNpcWander,      SEC_GAMEMASTER, Console::No },
            { "pose",        HandleNpcPose,        SEC_GAMEMASTER, Console::No },
            { "path",        npcPath },
            { "remove",      HandleNpcRemove,      SEC_GAMEMASTER, Console::No },
            { "restore",     HandleNpcRestore,     SEC_GAMEMASTER, Console::No },
            { "clear",       HandleNpcClear,       SEC_GAMEMASTER, Console::No },
            { "clearguards", HandleNpcClearGuards, SEC_GAMEMASTER, Console::No },
            { "clearstock",  HandleNpcClearStock,  SEC_GAMEMASTER, Console::No },
            { "info",        HandleNpcInfo,        SEC_GAMEMASTER, Console::No },
        };
        static ChatCommandTable obj = {
            { "spawn",   HandleObjSpawn,   SEC_GAMEMASTER, Console::No },
            { "brush",   HandleObjBrush,   SEC_GAMEMASTER, Console::No },
            { "nudge",   HandleObjNudge,   SEC_GAMEMASTER, Console::No },
            { "erase",   HandleObjErase,   SEC_GAMEMASTER, Console::No },
            { "thin",    HandleObjThin,    SEC_GAMEMASTER, Console::No },
            { "count",   HandleObjCount,   SEC_GAMEMASTER, Console::No },
            { "near",    HandleObjNear,    SEC_GAMEMASTER, Console::No },
            { "pick",    HandleObjPick,    SEC_GAMEMASTER, Console::No },
            { "here",    HandleObjHere,    SEC_GAMEMASTER, Console::No },
            { "face",    HandleObjFace,    SEC_GAMEMASTER, Console::No },
            { "turn",    HandleObjTurn,    SEC_GAMEMASTER, Console::No },
            { "look",    HandleObjLook,    SEC_GAMEMASTER, Console::No },
            { "scale",   HandleObjScale,   SEC_GAMEMASTER, Console::No },
            { "remove",  HandleObjRemove,  SEC_GAMEMASTER, Console::No },
            { "restore", HandleObjRestore, SEC_GAMEMASTER, Console::No },
            { "clear",   HandleObjClear,   SEC_GAMEMASTER, Console::No },
        };
        static ChatCommandTable hub = {
            { "npc",  npc },
            { "obj",  obj },
            { "mark", HandleMark, SEC_GAMEMASTER, Console::No },
            { "tag",  HandleTag,  SEC_GAMEMASTER, Console::No },
            { "undo", HandleUndo, SEC_GAMEMASTER, Console::No },
            { "log",  HandleLog,  SEC_GAMEMASTER, Console::No },
            { "help", HandleHelp, SEC_GAMEMASTER, Console::No },
            { "",     HandleHelp, SEC_GAMEMASTER, Console::No },
        };
        static ChatCommandTable root = { { "hub", hub } };
        return root;
    }

    static bool HandleHelp(ChatHandler* h)
    {
        for (char const* line : {
            "|cffffd100.hub|r  (anything after the numbers is your note, e.g. \"mount vendor, filmed at 3:41\")",
            "|cffffd100NPC|r (click it first): .hub npc spawn <entry> | copy | here | face | faceme | turn <deg> | look <displayId> | scale <x> | pose <stand|sit|sleep|kneel|dead>",
            "   group <radius> (moves it and everything around it to you) | wander <yards> (0 = stand) | path add / path go / path clear | remove | restore <guid> | info",
            "   clear <entry> <radius> | clearguards <radius> | clearstock <radius> (all non-AMDWoW NPCs)",
            "|cffffd100Objects|r: .hub obj near [radius] (picks the closest) | pick <guid> | spawn <entry> | here | face | turn <deg> | look <id> | scale <x> | remove | restore <guid> | clear <entry> <radius>",
            "   brush <entry> <count> <radius> [size] [biggest size] (scatters them on the ground) | nudge <forward> [left] [up] | erase <radius> [entry] | thin <percent> <radius> [entry] | count [radius]  (erase/thin/count: only what .hub placed)",
            "|cffffd100Notes|r: .hub mark <text> (log a spot) | .hub tag <text> (prefix for every note, .hub tag alone clears) | .hub log [n] | .hub undo",
            "Mailbox: .hub obj spawn 142075. Find ids: .lookup creature <name>, .lookup object <name>." })
            h->SendSysMessage(line);
        return true;
    }

    // ---- creatures ----
    static bool HandleNpcSpawn(ChatHandler* h, uint32 entry, Tail note)
    {
        Cmd x(h, note);
        return NpcSpawnAt(x, entry, nullptr, "spawn");
    }

    static bool HandleNpcCopy(ChatHandler* h, Tail note)
    {
        Creature* c = SelNpc(h);
        if (!c) return true;
        Look l; bool has = FindLook(true, c->GetSpawnId(), l);
        l.path = 0; l.placed = true;
        if (!has) { l.display = 0; l.scale = 0.0f; }
        Cmd x(h, note);
        return NpcSpawnAt(x, c->GetEntry(), &l, "copy");
    }

    static bool HandleNpcHere(ChatHandler* h, Tail note)
    {
        return NpcPlace(h, note, "here", [](Creature*, Player* p, Position& pos) { pos.Relocate(p->GetPositionX(), p->GetPositionY(), p->GetPositionZ(), p->GetOrientation()); });
    }

    // .hub npc group <radius> [note]: moves the selected NPC to where you stand (taking your facing) and every saved NPC within
    // <radius> yd of it along with it, keeping their spots around it (turned with it), e.g. a boss and its small adds
    static bool HandleNpcGroup(ChatHandler* h, float radius, Tail note)
    {
        Creature* c = SelNpc(h);
        if (!c) return true;
        if (radius <= 0.0f || radius > 60.0f)
        {
            h->SendSysMessage("|cffff6060.hub: group radius 1-60 yards.|r");
            return true;
        }
        Player* p = h->GetPlayer();
        Map* map = c->GetMap();
        uint32 anchor = c->GetSpawnId();
        std::string anchorName = NpcName(c->GetEntry());
        CreatureData const* ad = sObjectMgr->GetCreatureData(anchor);
        float ax = ad->posX, ay = ad->posY, az = ad->posZ, ao = ad->orientation;
        float dO = p->GetOrientation() - ao, cs = std::cos(dO), sn = std::sin(dO);
        struct Mv { uint32 guid, entry; Position pos; };
        std::vector<Mv> moves;
        if (QueryResult r = WorldDatabase.Query("SELECT guid, id, position_x, position_y, position_z, orientation FROM creature WHERE map = {} AND "
            "POW(position_x - ({}), 2) + POW(position_y - ({}), 2) <= {} ORDER BY guid LIMIT 60", ad->mapid, ax, ay, radius * radius))
            do
            {
                Field* f = r->Fetch();
                uint32 g = f[0].Get<uint32>();
                float rx = f[2].Get<float>() - ax, ry = f[3].Get<float>() - ay, rz = f[4].Get<float>() - az;
                float nx = p->GetPositionX() + rx * cs - ry * sn, ny = p->GetPositionY() + rx * sn + ry * cs, nz = p->GetPositionZ() + rz;
                if (g != anchor)
                {
                    float gz = map->GetHeight(p->GetPhaseMask(), nx, ny, nz + 5.0f, true, 50.0f);
                    if (gz > INVALID_HEIGHT && std::fabs(gz - nz) < 15.0f)
                        nz = gz;
                }
                moves.push_back({ g, f[1].Get<uint32>(), Position(nx, ny, nz, Position::NormalizeOrientation(f[5].Get<float>() + dO)) });
            } while (r->NextRow());
        Cmd x(h, note);
        for (Mv const& m : moves)
        {
            Snap(x.batch, KIND_NPC, m.guid);
            WorldDatabase.DirectExecute("UPDATE creature SET position_x = {}, position_y = {}, position_z = {}, orientation = {} WHERE guid = {}",
                m.pos.GetPositionX(), m.pos.GetPositionY(), m.pos.GetPositionZ(), m.pos.GetOrientation(), m.guid);
            EnsureState(KIND_NPC, m.guid);
            WorldDatabase.DirectExecute("UPDATE amdwow_hub_spawn SET x = {}, y = {}, z = {}, o = {}, moved = 1 WHERE kind = 0 AND guid = {}",
                m.pos.GetPositionX(), m.pos.GetPositionY(), m.pos.GetPositionZ(), m.pos.GetOrientation(), m.guid);
            SetNote(KIND_NPC, m.guid, x.note);
            x.Log("group", KIND_NPC, m.guid, m.entry, NpcName(m.entry), ad->mapid, m.pos, m.guid == anchor ? "anchor" : Acore::StringFormat("with {}", anchor));
        }
        LoadCache();
        for (Mv const& m : moves)
            RespawnNpc(map, m.guid);
        h->PSendSysMessage("|cff00ff00group|r moved {} NPCs ({} and everything within {:.0f} yd) to you. .hub undo moves them all back.{}", moves.size(),
            anchorName, radius, x.NoteSuffix());
        return true;
    }

    static bool HandleNpcFace(ChatHandler* h, Tail note)
    {
        return NpcPlace(h, note, "face", [](Creature*, Player* p, Position& pos) { pos.SetOrientation(p->GetOrientation()); });
    }

    static bool HandleNpcFaceMe(ChatHandler* h, Tail note)
    {
        return NpcPlace(h, note, "faceme", [](Creature*, Player* p, Position& pos) { pos.SetOrientation(pos.GetAngle(p->GetPositionX(), p->GetPositionY())); });
    }

    static bool HandleNpcTurn(ChatHandler* h, float degrees, Tail note)
    {
        return NpcPlace(h, note, "turn", [degrees](Creature*, Player*, Position& pos) { pos.SetOrientation(pos.GetOrientation() + degrees * float(M_PI) / 180.0f); });
    }

    static bool HandleNpcLook(ChatHandler* h, uint32 display, Tail note)
    {
        if (display && !sCreatureDisplayInfoStore.LookupEntry(display))
        {
            h->PSendSysMessage("|cffff6060.hub: display {} does not exist.|r", display);
            return true;
        }
        return NpcSet(h, note, "look", "display = " + std::to_string(display), display ? "display " + std::to_string(display) : "template look", display == 0);
    }

    static bool HandleNpcScale(ChatHandler* h, float scale, Tail note)
    {
        if (scale < 0.0f || scale > 30.0f)
        {
            h->SendSysMessage("|cffff6060.hub: scale 0.05-30 (0 = template scale).|r");
            return true;
        }
        return NpcSet(h, note, "scale", Acore::StringFormat("scale = {}", scale), scale > 0 ? Acore::StringFormat("scale {}", scale) : "template scale", scale == 0.0f);
    }

    // .hub npc pose <stand|sit|sleep|kneel|dead|0-9>: stand state of just this NPC (dead = lying on its side, e.g. a crashed machine)
    static bool HandleNpcPose(ChatHandler* h, std::string pose, Tail note)
    {
        static std::pair<char const*, uint8> const names[] = { { "stand", 0 }, { "sit", 1 }, { "chair", 2 }, { "sleep", 3 }, { "dead", 7 }, { "kneel", 8 } };
        int32 v = -1;
        for (auto const& [n, s] : names)
            if (pose == n) v = s;
        if (v < 0 && pose.size() == 1 && pose[0] >= '0' && pose[0] <= '9')
            v = pose[0] - '0';
        if (v < 0)
        {
            h->SendSysMessage("|cffff6060Usage: .hub npc pose <stand|sit|chair|sleep|kneel|dead|0-9> [note]|r");
            return true;
        }
        return NpcSet(h, note, "pose", "pose = " + std::to_string(v), "pose " + pose, v == 0);
    }

    static bool HandleNpcWander(ChatHandler* h, float yards, Tail note)
    {
        Creature* c = SelNpc(h);
        if (!c) return true;
        if (yards < 0.0f || yards > 100.0f)
        {
            h->SendSysMessage("|cffff6060.hub: wander 0-100 yards.|r");
            return true;
        }
        uint32 guid = c->GetSpawnId(), entry = c->GetEntry();
        Map* map = c->GetMap();
        Cmd x(h, note);
        Snap(x.batch, KIND_NPC, guid);
        EnsureState(KIND_NPC, guid);
        SyncPath(guid, false);   // random walk replaces a path
        WorldDatabase.DirectExecute("UPDATE creature SET wander_distance = {}, MovementType = {} WHERE guid = {}", yards, yards > 0 ? 1 : 0, guid);
        WorldDatabase.DirectExecute("UPDATE amdwow_hub_spawn SET wander = {} WHERE kind = 0 AND guid = {}", yards, guid);
        SetNote(KIND_NPC, guid, x.note);
        x.Log("wander", KIND_NPC, guid, entry, NpcName(entry), map->GetId(), c->GetPosition(), Acore::StringFormat("{} yd", yards));
        LoadCache();
        RespawnNpc(map, guid);
        h->PSendSysMessage("|cff00ff00wander|r {} (guid {}): {}.{}", NpcName(entry), guid, yards > 0 ? Acore::StringFormat("walks around within {} yd", yards) : "stands still", x.NoteSuffix());
        return true;
    }

    static bool HandleNpcPathAdd(ChatHandler* h, Tail note)
    {
        Creature* c = SelNpc(h);
        if (!c) return true;
        Player* p = h->GetPlayer();
        uint32 guid = c->GetSpawnId(), entry = c->GetEntry();
        Cmd x(h, note);
        Snap(x.batch, KIND_NPC, guid);
        EnsureState(KIND_NPC, guid);
        uint32 point = 1;
        if (QueryResult r = WorldDatabase.Query("SELECT COALESCE(MAX(point), 0) + 1 FROM amdwow_hub_path WHERE guid = {}", guid))
            point = r->Fetch()[0].Get<uint32>();
        WorldDatabase.DirectExecute("INSERT INTO amdwow_hub_path (guid, point, x, y, z) VALUES ({}, {}, {}, {}, {})", guid, point, p->GetPositionX(), p->GetPositionY(), p->GetPositionZ());
        SetNote(KIND_NPC, guid, x.note);
        x.Log("path", KIND_NPC, guid, entry, NpcName(entry), p->GetMapId(), p->GetPosition(), Acore::StringFormat("point {}", point));
        bool active = false;
        if (QueryResult r = WorldDatabase.Query("SELECT path_id FROM amdwow_hub_spawn WHERE kind = 0 AND guid = {}", guid))
            active = r->Fetch()[0].Get<uint32>() > 0;
        if (active)   // already walking: take the new point at once
        {
            SyncPath(guid, true);
            LoadCache();
            RespawnNpc(c->GetMap(), guid);
        }
        h->PSendSysMessage("|cff00ff00path|r point {} for {} (guid {}) recorded.{}{}", point, NpcName(entry), guid,
            active ? "" : " Walk to the next spot and .hub npc path add again; .hub npc path go starts the walk (it loops).", x.NoteSuffix());
        return true;
    }

    static bool HandleNpcPathGo(ChatHandler* h, Tail note)
    {
        Creature* c = SelNpc(h);
        if (!c) return true;
        uint32 guid = c->GetSpawnId(), entry = c->GetEntry();
        uint32 points = 0;
        if (QueryResult r = WorldDatabase.Query("SELECT COUNT(*) FROM amdwow_hub_path WHERE guid = {}", guid))
            points = r->Fetch()[0].Get<uint32>();
        if (points < 2)
        {
            h->SendSysMessage("|cffff6060.hub: record at least 2 points with .hub npc path add first.|r");
            return true;
        }
        Cmd x(h, note);
        Snap(x.batch, KIND_NPC, guid);
        EnsureState(KIND_NPC, guid);
        SyncPath(guid, true);
        SetNote(KIND_NPC, guid, x.note);
        x.Log("path", KIND_NPC, guid, entry, NpcName(entry), c->GetMapId(), c->GetPosition(), Acore::StringFormat("walk {} points", points));
        LoadCache();
        RespawnNpc(c->GetMap(), guid);
        h->PSendSysMessage("|cff00ff00path|r {} (guid {}) now walks {} points.{}", NpcName(entry), guid, points, x.NoteSuffix());
        return true;
    }

    static bool HandleNpcPathClear(ChatHandler* h, Tail note)
    {
        Creature* c = SelNpc(h);
        if (!c) return true;
        uint32 guid = c->GetSpawnId(), entry = c->GetEntry();
        Cmd x(h, note);
        Snap(x.batch, KIND_NPC, guid);
        EnsureState(KIND_NPC, guid);
        SyncPath(guid, false);
        WorldDatabase.DirectExecute("DELETE FROM amdwow_hub_path WHERE guid = {}", guid);
        SetNote(KIND_NPC, guid, x.note);
        x.Log("path", KIND_NPC, guid, entry, NpcName(entry), c->GetMapId(), c->GetPosition(), "cleared");
        LoadCache();
        RespawnNpc(c->GetMap(), guid);
        h->PSendSysMessage("|cff00ff00path|r cleared for {} (guid {}); it stands at its spawn point.{}", NpcName(entry), guid, x.NoteSuffix());
        return true;
    }

    static bool HandleNpcRemove(ChatHandler* h, Tail note)
    {
        Creature* c = SelNpc(h);
        if (!c) return true;
        uint32 guid = c->GetSpawnId();
        std::string name = NpcName(c->GetEntry());
        Map* map = c->GetMap();
        Cmd x(h, note);
        NpcRemove(x, map, guid);
        LoadCache();
        RespawnNpc(map, guid);
        h->PSendSysMessage("|cff00ff00Removed|r {} (guid {}). Bring it back: .hub undo or .hub npc restore {}.{}", name, guid, guid, x.NoteSuffix());
        return true;
    }

    static bool HandleNpcRestore(ChatHandler* h, uint32 guid, Tail note)
    {
        if (WorldDatabase.Query("SELECT 1 FROM creature WHERE guid = {}", guid))
        {
            h->PSendSysMessage(".hub: creature {} is already there.", guid);
            return true;
        }
        uint32 from = 0;
        if (QueryResult r = WorldDatabase.Query("SELECT MAX(hub_batch) FROM amdwow_hub_snap_creature WHERE guid = {}", guid))
            from = r->Fetch()[0].Get<uint32>();
        if (!from)
        {
            h->PSendSysMessage("|cffff6060.hub: no backup of creature {}.|r", guid);
            return true;
        }
        Cmd x(h, note);
        Snap(x.batch, KIND_NPC, guid);
        std::string c = Cols("creature"), a = Cols("creature_addon");
        WorldDatabase.DirectExecute("INSERT INTO creature (" + c + ") SELECT " + c + " FROM amdwow_hub_snap_creature WHERE hub_batch = " + std::to_string(from) + " AND guid = " + std::to_string(guid));
        WorldDatabase.DirectExecute("INSERT IGNORE INTO creature_addon (" + a + ") SELECT " + a + " FROM amdwow_hub_snap_creature_addon WHERE hub_batch = " + std::to_string(from) + " AND guid = " + std::to_string(guid));
        WorldDatabase.DirectExecute("UPDATE amdwow_hub_spawn SET removed = 0 WHERE kind = 0 AND guid = {}", guid);
        SetNote(KIND_NPC, guid, x.note);
        uint32 entry = 0; Position pos; uint16 map = 0;
        if (QueryResult r = WorldDatabase.Query("SELECT id, map, position_x, position_y, position_z, orientation FROM creature WHERE guid = {}", guid))
        {
            Field* f = r->Fetch();
            entry = f[0].Get<uint32>(); map = f[1].Get<uint16>();
            pos.Relocate(f[2].Get<float>(), f[3].Get<float>(), f[4].Get<float>(), f[5].Get<float>());
        }
        bool path = false;
        if (QueryResult r = WorldDatabase.Query("SELECT path_id FROM amdwow_hub_spawn WHERE kind = 0 AND guid = {}", guid))
            path = r->Fetch()[0].Get<uint32>() > 0;
        if (path)
            SyncPath(guid, true);
        x.Log("restore", KIND_NPC, guid, entry, NpcName(entry), map, pos, "");
        LoadCache();
        RespawnNpc(h->GetPlayer()->GetMap(), guid);
        h->PSendSysMessage("|cff00ff00Restored|r {} (guid {}).{}", NpcName(entry), guid, x.NoteSuffix());
        return true;
    }

    static bool HandleNpcClear(ChatHandler* h, uint32 entry, float radius, Tail note)
    {
        return NpcClear(h, note, "c.id = " + std::to_string(entry), radius, NpcName(entry) + " (" + std::to_string(entry) + ")");
    }

    static bool HandleNpcClearGuards(ChatHandler* h, float radius, Tail note)
    {
        return NpcClear(h, note, "t.flags_extra & 32768", radius, "default guards");
    }

    static bool HandleNpcClearStock(ChatHandler* h, float radius, Tail note)
    {
        return NpcClear(h, note, "c.id < 900000 AND c.guid NOT IN (SELECT guid FROM amdwow_hub_spawn WHERE kind = 0 AND is_new = 1)", radius, "default (non-AMDWoW) NPCs");
    }

    static bool HandleNpcInfo(ChatHandler* h)
    {
        Creature* c = SelNpc(h);
        if (!c) return true;
        uint32 guid = c->GetSpawnId();
        CreatureData const* d = sObjectMgr->GetCreatureData(guid);
        h->PSendSysMessage("{} entry {} guid {} | display {} scale {:.2f} | map {} {:.2f} {:.2f} {:.2f} facing {:.3f} | wander {} movement {}",
            NpcName(c->GetEntry()), c->GetEntry(), guid, c->GetDisplayId(), c->GetObjectScale(), d->mapid, d->posX, d->posY, d->posZ, d->orientation,
            d->wander_distance, uint32(d->movementType));
        if (QueryResult r = WorldDatabase.Query("SELECT is_new, moved, display, scale, path_id, note FROM amdwow_hub_spawn WHERE kind = 0 AND guid = {}", guid))
        {
            Field* f = r->Fetch();
            h->PSendSysMessage(".hub: {}{} look {} scale {} path {} note \"{}\"", f[0].Get<uint8>() ? "spawned by hand" : "default spawn",
                f[1].Get<uint8>() ? ", moved" : "", f[2].Get<uint32>(), f[3].Get<float>(), f[4].Get<uint32>(), f[5].Get<std::string>());
        }
        else
            h->SendSysMessage(".hub: not touched yet.");
        return true;
    }

    // ---- gameobjects ----
    static bool HandleObjSpawn(ChatHandler* h, uint32 entry, Tail note)
    {
        Player* p = h->GetPlayer();
        GameObjectTemplate const* info = sObjectMgr->GetGameObjectTemplate(entry);
        if (!info || (info->displayId && !sGameObjectDisplayInfoStore.LookupEntry(info->displayId)))
        {
            h->PSendSysMessage("|cffff6060.hub: no usable object template {}.|r", entry);
            return true;
        }
        if (p->GetTransport())
        {
            h->SendSysMessage("|cffff6060.hub: get off the boat/zeppelin first.|r");
            return true;
        }
        Cmd x(h, note);
        uint32 guid = ObjSpawnDb(x, entry, p->GetPositionX(), p->GetPositionY(), p->GetPositionZ(), p->GetOrientation(), 0.0f, "spawn");
        if (!guid)
            return true;
        LoadCache();
        if (!ObjSpawnLoad(p->GetMap(), guid, entry))
            return true;
        Pick(p, guid);
        h->PSendSysMessage("|cff00ff00Spawned|r {} ({}), guid {} (picked).{}", info->name, entry, guid, x.NoteSuffix());
        return true;
    }

    static bool HandleObjNear(ChatHandler* h, Optional<float> radius)
    {
        Player* p = h->GetPlayer();
        float r = std::clamp(radius.value_or(15.0f), 1.0f, 100.0f);
        QueryResult res = WorldDatabase.Query("SELECT guid, id, SQRT(POW(position_x - ({}), 2) + POW(position_y - ({}), 2) + POW(position_z - ({}), 2)) d FROM gameobject "
            "WHERE map = {} HAVING d <= {} ORDER BY d LIMIT 10", p->GetPositionX(), p->GetPositionY(), p->GetPositionZ(), p->GetMapId(), r);
        if (!res)
        {
            h->PSendSysMessage(".hub: no objects within {:.0f} yd.", r);
            return true;
        }
        bool first = true;
        do
        {
            Field* f = res->Fetch();
            uint32 guid = f[0].Get<uint32>(), entry = f[1].Get<uint32>();
            if (first)
                Pick(p, guid);
            h->PSendSysMessage("{}guid {}  {} ({})  {:.1f} yd", first ? "|cff00ff00> picked|r " : "   ", guid, ObjName(entry), entry, f[2].Get<double>());
            first = false;
        } while (res->NextRow());
        return true;
    }

    static bool HandleObjPick(ChatHandler* h, uint32 guid)
    {
        Player* p = h->GetPlayer();
        auto range = p->GetMap()->GetGameObjectBySpawnIdStore().equal_range(guid);
        if (range.first == range.second)
        {
            h->PSendSysMessage("|cffff6060.hub: object guid {} is not loaded near you.|r", guid);
            return true;
        }
        Pick(p, guid);
        h->PSendSysMessage("Picked {} (guid {}).", range.first->second->GetName(), guid);
        return true;
    }

    static bool HandleObjHere(ChatHandler* h, Tail note)
    {
        return ObjPlace(h, note, "here", [](GameObject*, Player* p, Position& pos) { pos.Relocate(p->GetPositionX(), p->GetPositionY(), p->GetPositionZ(), p->GetOrientation()); });
    }

    static bool HandleObjFace(ChatHandler* h, Tail note)
    {
        return ObjPlace(h, note, "face", [](GameObject*, Player* p, Position& pos) { pos.SetOrientation(p->GetOrientation()); });
    }

    static bool HandleObjTurn(ChatHandler* h, float degrees, Tail note)
    {
        return ObjPlace(h, note, "turn", [degrees](GameObject*, Player*, Position& pos) { pos.SetOrientation(pos.GetOrientation() + degrees * float(M_PI) / 180.0f); });
    }

    static bool ObjSet(ChatHandler* h, std::string_view text, char const* action, std::string const& set, std::string const& detail)
    {
        GameObject* go = PickedObj(h);
        if (!go) return true;
        uint32 guid = go->GetSpawnId(), entry = go->GetEntry();
        Map* map = go->GetMap();
        Cmd x(h, text);
        Snap(x.batch, KIND_OBJ, guid);
        EnsureState(KIND_OBJ, guid);
        WorldDatabase.DirectExecute("UPDATE amdwow_hub_spawn SET " + set + " WHERE kind = 1 AND guid = " + std::to_string(guid));
        SetNote(KIND_OBJ, guid, x.note);
        x.Log(action, KIND_OBJ, guid, entry, ObjName(entry), map->GetId(), go->GetPosition(), detail);
        LoadCache();
        RespawnObj(map, guid);
        h->PSendSysMessage("|cff00ff00{}|r {} (guid {}): {}.{}", action, ObjName(entry), guid, detail, x.NoteSuffix());
        return true;
    }

    static bool HandleObjLook(ChatHandler* h, uint32 display, Tail note)
    {
        if (display && !sGameObjectDisplayInfoStore.LookupEntry(display))
        {
            h->PSendSysMessage("|cffff6060.hub: object display {} does not exist.|r", display);
            return true;
        }
        return ObjSet(h, note, "look", "display = " + std::to_string(display), display ? "display " + std::to_string(display) : "template look");
    }

    static bool HandleObjScale(ChatHandler* h, float scale, Tail note)
    {
        if (scale < 0.0f || scale > 30.0f)
        {
            h->SendSysMessage("|cffff6060.hub: scale 0.05-30 (0 = template scale).|r");
            return true;
        }
        return ObjSet(h, note, "scale", Acore::StringFormat("scale = {}", scale), scale > 0 ? Acore::StringFormat("scale {}", scale) : "template scale");
    }

    // several at once, scattered around the GM: grass, flowers, sparkles. One step, so one .hub undo takes the whole stroke back.
    static bool HandleObjBrush(ChatHandler* h, uint32 entry, uint32 count, float radius, Optional<float> minScale, Optional<float> maxScale, Tail note)
    {
        Player* p = h->GetPlayer();
        GameObjectTemplate const* info = sObjectMgr->GetGameObjectTemplate(entry);
        if (!info || (info->displayId && !sGameObjectDisplayInfoStore.LookupEntry(info->displayId)))
        {
            h->PSendSysMessage("|cffff6060.hub: no usable object template {}.|r", entry);
            return true;
        }
        if (p->GetTransport())
        {
            h->SendSysMessage("|cffff6060.hub: get off the boat/zeppelin first.|r");
            return true;
        }
        float lo = minScale.value_or(0.0f), hi = maxScale.value_or(lo);
        if (count < 1 || count > BRUSH_MAX || radius < 0.0f || radius > BRUSH_RADIUS_MAX || lo < 0.0f || hi < lo || hi > 30.0f)
        {
            h->PSendSysMessage("|cffff6060Usage: .hub obj brush <entry> <count 1-{}> <radius 0-{:.0f}> [size] [biggest size] [note]|r", BRUSH_MAX, BRUSH_RADIUS_MAX);
            return true;
        }
        Map* map = p->GetMap();
        Cmd x(h, note);
        std::vector<uint32> guids;
        for (uint32 i = 0; i < count; ++i)
        {
            // even spread over the disc; each one sits on the ground under it and faces a random way
            float d = radius * std::sqrt(frand(0.0f, 1.0f)), a = frand(0.0f, 2.0f * float(M_PI));
            float px = p->GetPositionX() + d * std::cos(a), py = p->GetPositionY() + d * std::sin(a);
            float pz = map->GetHeight(px, py, p->GetPositionZ() + 5.0f, true, 100.0f);
            if (pz <= INVALID_HEIGHT)
                pz = p->GetPositionZ();
            if (uint32 guid = ObjSpawnDb(x, entry, px, py, pz, frand(0.0f, 2.0f * float(M_PI)), hi > 0.0f ? frand(lo, hi) : 0.0f, "brush"))
                guids.push_back(guid);
        }
        LoadCache();
        for (uint32 g : guids)
            ObjSpawnLoad(map, g, entry);
        if (!guids.empty())
            Pick(p, guids.back());
        h->PSendSysMessage("|cff00ff00Brushed|r {} x {} ({}) within {:.1f} yd (.hub undo takes the stroke back).{}", guids.size(), info->name, entry, radius, x.NoteSuffix());
        return true;
    }

    // small moves of the picked object, measured from the way the GM faces: forward, left, up (yards, negative = the other way)
    static bool HandleObjNudge(ChatHandler* h, float forward, Optional<float> left, Optional<float> up, Tail note)
    {
        float l = left.value_or(0.0f), u = up.value_or(0.0f);
        if (std::fabs(forward) > 50.0f || std::fabs(l) > 50.0f || std::fabs(u) > 50.0f)
        {
            h->SendSysMessage("|cffff6060.hub: nudge at most 50 yards a step.|r");
            return true;
        }
        return ObjPlace(h, note, "nudge", [forward, l, u](GameObject*, Player* p, Position& pos)
        {
            float o = p->GetOrientation();
            pos.Relocate(pos.GetPositionX() + forward * std::cos(o) - l * std::sin(o), pos.GetPositionY() + forward * std::sin(o) + l * std::cos(o), pos.GetPositionZ() + u);
        });
    }

    static bool ObjRemoveMany(ChatHandler* h, std::vector<uint32> const& guids, std::string_view note, std::string const& what)
    {
        Player* p = h->GetPlayer();
        Cmd x(h, note);
        for (uint32 g : guids)
            ObjRemove(x, p->GetMap(), g);
        LoadCache();
        for (uint32 g : guids)
            RespawnObj(p->GetMap(), g);
        h->PSendSysMessage("|cff00ff00Removed|r {} {} (.hub undo brings them back).{}", guids.size(), what, x.NoteSuffix());
        return true;
    }

    // rubber: every object .hub placed around the GM (stock objects are never touched), optionally only one entry
    static bool HandleObjErase(ChatHandler* h, float radius, Optional<uint32> entry, Tail note)
    {
        if (radius <= 0.0f || radius > CLEAR_RADIUS_MAX)
        {
            h->PSendSysMessage("|cffff6060Usage: .hub obj erase <radius 1-{:.0f}> [entry] [note]|r", CLEAR_RADIUS_MAX);
            return true;
        }
        std::vector<uint32> guids = HandPlacedObjsNear(h->GetPlayer(), radius, entry.value_or(0));
        if (guids.empty())
        {
            h->PSendSysMessage(".hub: no hand-placed objects within {:.0f} yd.", radius);
            return true;
        }
        if (guids.size() > CLEAR_MAX)
            guids.resize(CLEAR_MAX);
        return ObjRemoveMany(h, guids, note, Acore::StringFormat("hand-placed objects within {:.0f} yd", radius));
    }

    // less of it: takes a random share of the hand-placed objects around the GM away
    static bool HandleObjThin(ChatHandler* h, float percent, float radius, Optional<uint32> entry, Tail note)
    {
        if (percent <= 0.0f || percent > 100.0f || radius <= 0.0f || radius > CLEAR_RADIUS_MAX)
        {
            h->PSendSysMessage("|cffff6060Usage: .hub obj thin <percent 1-100> <radius 1-{:.0f}> [entry] [note]|r", CLEAR_RADIUS_MAX);
            return true;
        }
        std::vector<uint32> guids = HandPlacedObjsNear(h->GetPlayer(), radius, entry.value_or(0));
        Acore::Containers::RandomShuffle(guids);
        size_t all = guids.size();
        guids.resize(std::min<size_t>(CLEAR_MAX, size_t(std::lround(all * percent / 100.0f))));
        if (guids.empty())
        {
            h->PSendSysMessage(".hub: nothing to thin within {:.0f} yd ({} hand-placed objects there).", radius, all);
            return true;
        }
        return ObjRemoveMany(h, guids, note, Acore::StringFormat("of {} hand-placed objects within {:.0f} yd", all, radius));
    }

    static bool HandleObjCount(ChatHandler* h, Optional<float> radius)
    {
        Player* p = h->GetPlayer();
        float r = std::clamp(radius.value_or(30.0f), 1.0f, CLEAR_RADIUS_MAX);
        QueryResult res = WorldDatabase.Query("SELECT g.id, COUNT(*) FROM gameobject g JOIN amdwow_hub_spawn s ON s.kind = 1 AND s.guid = g.guid AND s.is_new = 1 AND s.removed = 0 "
            "WHERE g.map = {} AND POW(g.position_x - ({}), 2) + POW(g.position_y - ({}), 2) <= {} GROUP BY g.id", p->GetMapId(), p->GetPositionX(), p->GetPositionY(), r * r);
        if (!res)
        {
            h->PSendSysMessage(".hub: no hand-placed objects within {:.0f} yd.", r);
            return true;
        }
        do
            h->PSendSysMessage("{} x {} ({}) within {:.0f} yd", res->Fetch()[1].Get<uint64>(), ObjName(res->Fetch()[0].Get<uint32>()), res->Fetch()[0].Get<uint32>(), r);
        while (res->NextRow());
        return true;
    }

    static bool HandleObjRemove(ChatHandler* h, Tail note)
    {
        GameObject* go = PickedObj(h);
        if (!go) return true;
        uint32 guid = go->GetSpawnId();
        std::string name = ObjName(go->GetEntry());
        Map* map = go->GetMap();
        Cmd x(h, note);
        ObjRemove(x, map, guid);
        LoadCache();
        RespawnObj(map, guid);
        h->PSendSysMessage("|cff00ff00Removed|r {} (guid {}). Bring it back: .hub undo or .hub obj restore {}.{}", name, guid, guid, x.NoteSuffix());
        return true;
    }

    static bool HandleObjRestore(ChatHandler* h, uint32 guid, Tail note)
    {
        if (WorldDatabase.Query("SELECT 1 FROM gameobject WHERE guid = {}", guid))
        {
            h->PSendSysMessage(".hub: object {} is already there.", guid);
            return true;
        }
        uint32 from = 0;
        if (QueryResult r = WorldDatabase.Query("SELECT MAX(hub_batch) FROM amdwow_hub_snap_gameobject WHERE guid = {}", guid))
            from = r->Fetch()[0].Get<uint32>();
        if (!from)
        {
            h->PSendSysMessage("|cffff6060.hub: no backup of object {}.|r", guid);
            return true;
        }
        Cmd x(h, note);
        Snap(x.batch, KIND_OBJ, guid);
        std::string g = Cols("gameobject");
        WorldDatabase.DirectExecute("INSERT INTO gameobject (" + g + ") SELECT " + g + " FROM amdwow_hub_snap_gameobject WHERE hub_batch = " + std::to_string(from) + " AND guid = " + std::to_string(guid));
        WorldDatabase.DirectExecute("UPDATE amdwow_hub_spawn SET removed = 0 WHERE kind = 1 AND guid = {}", guid);
        SetNote(KIND_OBJ, guid, x.note);
        uint32 entry = 0; Position pos; uint16 map = 0;
        if (QueryResult r = WorldDatabase.Query("SELECT id, map, position_x, position_y, position_z, orientation FROM gameobject WHERE guid = {}", guid))
        {
            Field* f = r->Fetch();
            entry = f[0].Get<uint32>(); map = f[1].Get<uint16>();
            pos.Relocate(f[2].Get<float>(), f[3].Get<float>(), f[4].Get<float>(), f[5].Get<float>());
        }
        x.Log("restore", KIND_OBJ, guid, entry, ObjName(entry), map, pos, "");
        LoadCache();
        RespawnObj(h->GetPlayer()->GetMap(), guid);
        Pick(h->GetPlayer(), guid);
        h->PSendSysMessage("|cff00ff00Restored|r {} (guid {}).{}", ObjName(entry), guid, x.NoteSuffix());
        return true;
    }

    static bool HandleObjClear(ChatHandler* h, uint32 entry, float radius, Tail note)
    {
        Player* p = h->GetPlayer();
        if (radius <= 0.0f || radius > CLEAR_RADIUS_MAX)
        {
            h->PSendSysMessage("|cffff6060.hub: radius must be 1-{:.0f} yards.|r", CLEAR_RADIUS_MAX);
            return true;
        }
        std::vector<uint32> guids;
        if (QueryResult r = WorldDatabase.Query("SELECT guid FROM gameobject WHERE map = {} AND id = {} AND POW(position_x - ({}), 2) + POW(position_y - ({}), 2) <= {} LIMIT {}",
            p->GetMapId(), entry, p->GetPositionX(), p->GetPositionY(), radius * radius, CLEAR_MAX))
            do guids.push_back(r->Fetch()[0].Get<uint32>()); while (r->NextRow());
        if (guids.empty())
        {
            h->PSendSysMessage(".hub: no {} ({}) within {:.0f} yd.", ObjName(entry), entry, radius);
            return true;
        }
        Cmd x(h, note);
        for (uint32 g : guids)
            ObjRemove(x, p->GetMap(), g);
        LoadCache();
        for (uint32 g : guids)
            RespawnObj(p->GetMap(), g);
        h->PSendSysMessage("|cff00ff00Removed|r {} x {} within {:.0f} yd (.hub undo brings them back).{}", guids.size(), ObjName(entry), radius, x.NoteSuffix());
        return true;
    }

    // ---- notes, undo, log ----
    static bool HandleMark(ChatHandler* h, Tail text)
    {
        Cmd x(h, text);
        if (x.note.empty())
        {
            h->SendSysMessage("Usage: .hub mark <what belongs here, e.g. mailbox, filmed at 3:41>");
            return true;
        }
        Player* p = h->GetPlayer();
        x.Log("mark", KIND_MARK, 0, 0, "", p->GetMapId(), p->GetPosition(), "");
        h->PSendSysMessage("|cff00ff00Marked|r {:.2f} {:.2f} {:.2f} facing {:.3f} (map {}).{}", p->GetPositionX(), p->GetPositionY(), p->GetPositionZ(), p->GetOrientation(), p->GetMapId(), x.NoteSuffix());
        return true;
    }

    static bool HandleTag(ChatHandler* h, Tail text)
    {
        std::string t(text);
        while (!t.empty() && t.front() == ' ') t.erase(0, 1);
        {
            std::lock_guard g(stateLock);
            uint32 acc = h->GetSession()->GetAccountId();
            if (t.empty()) tags.erase(acc); else tags[acc] = t;
        }
        h->PSendSysMessage(t.empty() ? ".hub: tag cleared." : ".hub: every note now starts with \"{}\" (.hub tag alone clears it).", t);
        return true;
    }

    static bool HandleUndo(ChatHandler* h)
    {
        Player* p = h->GetPlayer();
        std::string gm = Esc(p->GetName());
        QueryResult r = WorldDatabase.Query("SELECT batch, action, name FROM amdwow_hub_log WHERE gm = '{}' AND undone = 0 AND action <> 'undo' ORDER BY id DESC LIMIT 1", gm);
        if (!r)
        {
            h->SendSysMessage(".hub: nothing to undo.");
            return true;
        }
        uint32 b = r->Fetch()[0].Get<uint32>();
        std::string action = r->Fetch()[1].Get<std::string>(), name = r->Fetch()[2].Get<std::string>();
        std::vector<std::pair<uint8, uint32>> keys;
        if (QueryResult k = WorldDatabase.Query("SELECT kind, guid FROM amdwow_hub_snap_key WHERE hub_batch = {}", b))
            do keys.emplace_back(k->Fetch()[0].Get<uint8>(), k->Fetch()[1].Get<uint32>()); while (k->NextRow());
        for (auto const& [kind, guid] : keys)
            RestoreKey(b, kind, guid);
        WorldDatabase.DirectExecute("UPDATE amdwow_hub_log SET undone = 1 WHERE batch = {}", b);
        Cmd x(h, "");
        x.Log("undo", KIND_MARK, 0, 0, name, p->GetMapId(), p->GetPosition(), Acore::StringFormat("undid step {} ({}, {} spawns)", b, action, keys.size()));
        LoadCache();
        for (auto const& [kind, guid] : keys)
        {
            if (kind == KIND_NPC) RespawnNpc(p->GetMap(), guid);
            else RespawnObj(p->GetMap(), guid);
        }
        h->PSendSysMessage("|cff00ff00Undone|r: {} {} ({} spawns).", action, name, keys.size());
        return true;
    }

    static bool HandleLog(ChatHandler* h, Optional<uint32> count)
    {
        uint32 n = std::clamp<uint32>(count.value_or(10), 1, 50);
        QueryResult r = WorldDatabase.Query("SELECT batch, DATE_FORMAT(at, '%H:%i'), action, kind, guid, name, detail, note, undone FROM amdwow_hub_log ORDER BY id DESC LIMIT {}", n);
        if (!r)
        {
            h->SendSysMessage(".hub: log is empty.");
            return true;
        }
        std::vector<std::string> lines;
        do
        {
            Field* f = r->Fetch();
            char const* kind = f[3].Get<uint8>() == KIND_NPC ? "npc" : f[3].Get<uint8>() == KIND_OBJ ? "obj" : "";
            std::string detail = f[6].Get<std::string>(), note = f[7].Get<std::string>();
            lines.push_back(Acore::StringFormat("{}#{} {} {} {} {} {}{}{}{}", f[8].Get<uint8>() ? "|cff808080(undone) " : "", f[0].Get<uint32>(), f[1].Get<std::string>(),
                f[2].Get<std::string>(), kind, f[5].Get<std::string>(), f[4].Get<uint32>() ? "guid " + std::to_string(f[4].Get<uint32>()) : "",
                detail.empty() ? "" : " " + detail, note.empty() ? "" : " [" + note + "]", f[8].Get<uint8>() ? "|r" : ""));
        } while (r->NextRow());
        for (auto it = lines.rbegin(); it != lines.rend(); ++it)
            h->SendSysMessage(*it);
        return true;
    }
};

// per-spawn look and walking path for spawns .hub touched
class amdwow_hub_creature_look : public AllCreatureScript
{
public:
    amdwow_hub_creature_look() : AllCreatureScript("amdwow_hub_creature_look") { }

    void OnCreatureAddWorld(Creature* creature) override
    {
        uint32 guid = creature->GetSpawnId();
        Look l;
        if (guid && FindLook(true, guid, l))
            ApplyNpcLook(creature, l);
    }
};

class amdwow_hub_object_look : public AllGameObjectScript
{
public:
    amdwow_hub_object_look() : AllGameObjectScript("amdwow_hub_object_look") { }

    void OnGameObjectAddWorld(GameObject* go) override
    {
        uint32 guid = go->GetSpawnId();
        Look l;
        if (guid && FindLook(false, guid, l))
            ApplyObjLook(go, l);
    }
};

class amdwow_hub_world : public WorldScript
{
public:
    amdwow_hub_world() : WorldScript("amdwow_hub_world") { }
    void OnBeforeWorldInitialized() override { LoadCache(); }
};

void AddAmdwowHubScripts()
{
    new amdwow_hub_commandscript();
    new amdwow_hub_creature_look();
    new amdwow_hub_object_look();
    new amdwow_hub_world();
}
