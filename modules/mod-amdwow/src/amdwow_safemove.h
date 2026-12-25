#pragma once

#include "Map.h"
#include "MotionMaster.h"
#include "PathGenerator.h"
#include "Player.h"
#include <cmath>

namespace AmdwowMove
{
    // (x, y, z) clipped to the first collision on the way there and put on the ground; false when < 1 yd of room is left
    inline bool Clip(Unit* u, float& x, float& y, float& z)
    {
        if (!u->GetMap()->CheckCollisionAndGetValidCoords(u, u->GetPositionX(), u->GetPositionY(), u->GetPositionZ(), x, y, z, false))
            return false;
        return u->GetExactDist2d(x, y) >= 1.0f;
    }

    inline bool MovePoint(Unit* u, float x, float y, float z, WorldObject const* face = nullptr)
    {
        if (!Clip(u, x, y, z))
            return false;
        float o = 0.f;
        if (face)
        {
            o = Position::NormalizeOrientation(std::atan2(face->GetPositionY() - y, face->GetPositionX() - x));
            if (o == 0.f)
                o = 0.001f;
        }
        u->GetMotionMaster()->MovePoint(0, x, y, z, FORCED_MOVEMENT_NONE, 0.f, o, true, false);
        return true;
    }

    // Yards to the nearest walkable point when a unit standing at (x, y, z) would be inside geometry (wall between it and that
    // point), else 0. `to` gets that point. 0 too when it cannot be known here (no mesh tile, far off any mesh).
    inline float InsideGeometryAt(Unit* u, float x, float y, float z, G3D::Vector3& to)
    {
        PathGenerator path(u);
        float a = u->GetOrientation();
        if (!path.CalculatePath(x, y, z, x + 0.5f * std::cos(a), y + 0.5f * std::sin(a), z, false))
            return 0.f;
        if (path.GetPathType() & (PATHFIND_NOT_USING_PATH | PATHFIND_NOPATH))
            return 0.f;
        Movement::PointsArray const& pts = path.GetPath();
        if (pts.empty())
            return 0.f;
        G3D::Vector3 const& m = pts[0];   // the start, clamped onto the walkable mesh
        float off = std::sqrt((m.x - x) * (m.x - x) + (m.y - y) * (m.y - y));
        if (off < 1.0f || std::fabs(m.z - z) > 6.f)
            return 0.f;
        // open air between the two: standing on a rock, a crate or a mesh gap, not inside anything
        if (u->GetMap()->isInLineOfSight(m.x, m.y, m.z + 1.5f, x, y, z + 1.5f, u->GetPhaseMask(), LINEOFSIGHT_ALL_CHECKS, VMAP::ModelIgnoreFlags::Nothing))
            return 0.f;
        to = m;
        return off;
    }
    inline float InsideGeometry(Unit* u, G3D::Vector3& to) { return InsideGeometryAt(u, u->GetPositionX(), u->GetPositionY(), u->GetPositionZ(), to); }

    // puts a bot standing inside geometry onto the nearest walkable point; returns the yards moved (0 = nothing done)
    inline float Unstick(Player* p)
    {
        if (!p->IsInWorld() || p->IsBeingTeleported() || p->isMoving() || p->IsFlying() || p->IsInWater() || p->IsFalling()
            || p->GetTransport() || p->GetVehicle() || p->IsInFlight() || p->HasUnitState(UNIT_STATE_IGNORE_PATHFINDING))
            return 0.f;
        G3D::Vector3 to;
        float off = InsideGeometry(p, to);
        if (off <= 0.f)
            return 0.f;
        p->NearTeleportTo(to.x, to.y, to.z + 0.1f, p->GetOrientation());
        return off;
    }
}
