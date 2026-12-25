#pragma once
#include "Define.h"

namespace Amdwow::Hub
{
    // true when this creature spawn was spawned or moved by hand with .hub (the generated-hub ground snap leaves it alone)
    bool IsHandPlaced(uint32 spawnId);
    bool IsStaged(uint32 spawnId);
}

void AddAmdwowHubScripts();
