// Server-wide system message. ChatHandler(nullptr).SendWorldText() is NOT a broadcast in this core: it sends to its own (null) session
// and crashes on the OnPacketSent assert. Use this instead.
#pragma once
#include "Chat.h"
#include "Tokenize.h"
#include "WorldPacket.h"
#include "WorldSessionMgr.h"
#include <string_view>

namespace Amdwow
{
    inline void WorldText(std::string_view str)
    {
        for (std::string_view line : Acore::Tokenize(str, '\n', true))
        {
            WorldPacket data;
            ChatHandler::BuildChatPacket(data, CHAT_MSG_SYSTEM, LANG_UNIVERSAL, nullptr, nullptr, line);
            sWorldSessionMgr->SendGlobalMessage(&data);
        }
    }
}
