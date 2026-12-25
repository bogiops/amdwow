
#include "ConditionMgr.h"
#include "Creature.h"
#include "GossipDef.h"
#include "ObjectMgr.h"
#include "Player.h"
#include "QuestDef.h"
#include "ScriptMgr.h"
#include "WorldPacket.h"
#include "WorldSession.h"
#include <algorithm>

namespace
{
    bool ShowsMark(Player* player, Quest const* quest)
    {
        ConditionList conditions = sConditionMgr->GetConditionsForNotGroupedEntry(CONDITION_SOURCE_TYPE_QUEST_AVAILABLE, quest->GetQuestId());
        return sConditionMgr->IsObjectMeetToConditions(player, conditions);
    }

    // PlayerMenu::SendGossipMenu with the per-quest "repeatable" byte always 0 (stock: IsRepeatable() && !IsDailyOrWeekly() && !IsMonthly()).
    void SendGossipWithGoldMarks(Player* player, Creature* creature)
    {
        PlayerMenu* menu = player->PlayerTalkClass;
        GossipMenu& gossip = menu->GetGossipMenu();
        QuestMenu& quests = menu->GetQuestMenu();
        WorldSession* session = player->GetSession();

        uint32 textId = player->GetGossipTextId(creature);
        if (uint32 menuId = gossip.GetMenuId())
            textId = player->GetGossipTextId(menuId, creature);

        gossip.SetSenderGUID(creature->GetGUID());

        WorldPacket data(SMSG_GOSSIP_MESSAGE, 24 + gossip.GetMenuItemCount() * 100 + quests.GetMenuItemCount() * 75);
        data << creature->GetGUID();
        data << uint32(gossip.GetMenuId());
        data << uint32(textId);
        data << uint32(gossip.GetMenuItemCount());
        for (auto const& [index, item] : gossip.GetMenuItems())
        {
            data << uint32(index);
            data << uint8(item.MenuItemIcon);
            data << uint8(item.IsCoded);
            data << uint32(item.BoxMoney);
            data << item.Message;
            data << item.BoxMessage;
        }

        // count the rows actually written: a quest missing from the templates is skipped, like stock, but stock still counted it
        size_t countPos = data.wpos();
        data << uint32(0);
        uint32 written = 0;
        int32 locale = session->GetSessionDbLocaleIndex();
        for (uint32 i = 0; i < quests.GetMenuItemCount(); ++i)
        {
            QuestMenuItem const& item = quests.GetItem(i);
            Quest const* quest = sObjectMgr->GetQuestTemplate(item.QuestId);
            if (!quest)
                continue;
            std::string title = quest->GetTitle();
            if (QuestLocale const* localeData = sObjectMgr->GetQuestLocale(item.QuestId))
                ObjectMgr::GetLocaleString(localeData->Title, locale, title);
            data << uint32(item.QuestId);
            data << uint32(item.QuestIcon);
            data << int32(quest->GetQuestLevel());
            data << uint32(quest->GetFlags());
            data << uint8(0);   // gold "!" like the 2011 server, not the blue repeatable icon
            data << title;
            ++written;
        }
        data.put<uint32>(countPos, written);
        session->SendPacket(&data);
    }
}

class npc_amdwow_task_center : public CreatureScript
{
public:
    npc_amdwow_task_center() : CreatureScript("npc_amdwow_task_center") { }

    bool OnGossipHello(Player* player, Creature* creature) override
    {
        player->PrepareGossipMenu(creature, creature->GetGossipMenuId(), true);
        SendGossipWithGoldMarks(player, creature);
        return true;
    }

    // Player::GetQuestDialogStatus without the low-level hiding and without the blue marks of repeatable quests:
    // a quest the player can take shows a gold "!" at any level; hand-ins stay stock (gold "?" / grey "?").
    uint32 GetDialogStatus(Player* player, Creature* creature) override
    {
        uint32 result = DIALOG_STATUS_NONE;

        auto enders = sObjectMgr->GetCreatureQuestInvolvedRelationBounds(creature->GetEntry());
        for (auto i = enders.first; i != enders.second; ++i)
        {
            Quest const* quest = sObjectMgr->GetQuestTemplate(i->second);
            if (!quest || !ShowsMark(player, quest))
                continue;
            QuestStatus status = player->GetQuestStatus(quest->GetQuestId());
            if (status == QUEST_STATUS_COMPLETE && !player->GetQuestRewardStatus(quest->GetQuestId()))
                result = std::max<uint32>(result, DIALOG_STATUS_REWARD);
            else if (status == QUEST_STATUS_INCOMPLETE)
                result = std::max<uint32>(result, DIALOG_STATUS_INCOMPLETE);
        }

        auto starters = sObjectMgr->GetCreatureQuestRelationBounds(creature->GetEntry());
        for (auto i = starters.first; i != starters.second; ++i)
        {
            Quest const* quest = sObjectMgr->GetQuestTemplate(i->second);
            if (!quest || !ShowsMark(player, quest))
                continue;
            if (player->GetQuestStatus(quest->GetQuestId()) != QUEST_STATUS_NONE || !player->CanSeeStartQuest(quest))
                continue;
            result = std::max<uint32>(result, player->SatisfyQuestLevel(quest, false) ? DIALOG_STATUS_AVAILABLE : DIALOG_STATUS_UNAVAILABLE);
        }

        return result;
    }
};

void AddAmdwowQuestMarkScripts()
{
    new npc_amdwow_task_center();
}
