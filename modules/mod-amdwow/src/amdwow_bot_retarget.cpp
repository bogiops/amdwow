#include "amdwow_bots.h"
#include "amdwow_citybattle.h"
#include "Player.h"
#include "Playerbots.h"
#include "PlayerbotAI.h"
#include "Random.h"
#include "ScriptMgr.h"
#include "Timer.h"
#include <mutex>
#include <unordered_map>

namespace
{
    constexpr uint32 SWITCH_COOLDOWN_MS = 6000;
    std::mutex gMutex;
    std::unordered_map<ObjectGuid::LowType, uint32> gLastSwitch;   // bot guid -> getMSTime() of its last switch
}

class amdwow_bot_retarget : public UnitScript
{
public:
    amdwow_bot_retarget() : UnitScript("amdwow_bot_retarget", true, { UNITHOOK_ON_DAMAGE }) { }

    void OnDamage(Unit* attacker, Unit* victim, uint32& damage) override
    {
        if (!damage || !attacker || !victim || attacker == victim)
            return;
        Player* bot = victim->ToPlayer();
        Player* hitter = attacker->GetCharmerOrOwnerPlayerOrPlayerItself();
        if (!bot || !hitter || hitter == bot || !bot->IsAlive() || Amdwow::Bots::IsBot(hitter) || !Amdwow::Bots::IsBot(bot))
            return;
        if (Amdwow::CityBattle::IsClaimer(bot))   // the City Battle flag claimer is not pulled off the flag
            return;
        PlayerbotAI* ai = GET_PLAYERBOT_AI(bot);
        if (!ai || ai->GetMaster() || (bot->GetGroup() && !bot->InBattleground()))   // led bots follow their leader's target; a battleground raid is not a leader
            return;
        Unit* current = bot->GetVictim();
        if (current == hitter || (current && current->GetCharmerOrOwnerPlayerOrPlayerItself() == hitter))
            return;
        bool currentIsRealPlayer = current && current->GetCharmerOrOwnerPlayerOrPlayerItself()
            && !Amdwow::Bots::IsBot(current->GetCharmerOrOwnerPlayerOrPlayerItself());
        if (!roll_chance_i(currentIsRealPlayer ? 25 : 60))
            return;
        uint32 now = getMSTime();
        {
            std::lock_guard<std::mutex> lock(gMutex);
            uint32& last = gLastSwitch[bot->GetGUID().GetCounter()];
            if (last && getMSTimeDiff(last, now) < SWITCH_COOLDOWN_MS)
                return;
            last = now;
        }
        if (!bot->IsValidAttackTarget(hitter))
            return;
        ai->GetAiObjectContext()->GetValue<Unit*>("current target")->Set(hitter);
        bot->SetSelection(hitter->GetGUID());
        bot->Attack(hitter, !PlayerbotAI::IsRanged(bot));
    }
};

void AddAmdwowBotRetargetScripts()
{
    new amdwow_bot_retarget();
}
