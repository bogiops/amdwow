#ifndef AMDWOW_KILLRANK_H
#define AMDWOW_KILLRANK_H
#include "Define.h"
class Player;
namespace KillRank { void Show(Player* player); void Broadcast(Player* player); uint32 Place(uint32 guid, uint32& need); }
#endif
