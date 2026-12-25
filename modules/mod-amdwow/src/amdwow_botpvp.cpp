#include <atomic>
#include "MoveSpline.h"
#include "TemporarySummon.h"
#include "AllSpellScript.h"
#include "AmdwowCoreHooks.h"
#include "amdwow_botlife.h"
#include "amdwow_bots.h"
#include "amdwow_citybattle.h"
#include "Chat.h"
#include "ChatCommand.h"
#include "CommandScript.h"
#include "CombatManager.h"
#include "DatabaseEnv.h"
#include "GameObject.h"
#include "GameTime.h"
#include "MoveSplineInit.h"
#include "CellImpl.h"
#include "GridNotifiers.h"
#include "GridNotifiersImpl.h"
#include "Item.h"
#include "Log.h"
#include "MotionMaster.h"
#include "ObjectAccessor.h"
#include "Opcodes.h"
#include "Pet.h"
#include "Player.h"
#include "Random.h"
#include "ScriptMgr.h"
#include "Spell.h"
#include "SpellAuraEffects.h"
#include "SpellAuras.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "StringFormat.h"
#include "WorldPacket.h"
#include "WorldSession.h"
#include "Playerbots.h"
#include "PlayerbotAI.h"
#include "Engine.h"
#include "RandomPlayerbotMgr.h"
#include "AiFactory.h"
#include "Group.h"
#include "GroupMgr.h"
#include "PlayerbotAIConfig.h"
#include "PlayerbotFactory.h"
#include "DBCStores.h"
#include <cctype>
#include <deque>
#include <map>
#include <sstream>
#include <array>
#include <mutex>
#include "amdwow_safemove.h"
#include "amdwow_talentvariants.h"
#include "amdwow_spellkind.h"
#include "BattlegroundMgr.h"
#include <cstring>
#include <shared_mutex>
#include <unordered_map>
#include <unordered_set>
#include <set>
#include <span>
#include <vector>

using namespace Acore::ChatCommands;
// Guide marks in the comments: WT = Warcraft Tavern, IV = Icy Veins, WH = Wowhead (suffixes name the class guide).
uint32 AmdwowDuelLabPresence(Player* p);
bool AmdwowDuelLabBusy(Player* p);
void AmdwowDropForeignDemonSpells(Pet* pet);
bool AmdwowTooCrowded(Player* bot, Unit* target);    // amdwow_worldfight.cpp: enough others are on that enemy already
bool AmdwowFriendNeedsHelp(Player* bot, Unit* enemy);   // the same: it fights one of ours who has several on him
bool AmdwowInCityBattle(Player const* player);       // amdwow_citybattle.cpp: at the Raceway while the battle runs
bool AmdwowInLabCrowd(Player const* p);
bool AmdwowDuelLabNeutral(Player* p);
bool AmdwowDuelLabBuffsKit(Player* p);
void AmdwowDuelLabBuffHeld(Player* p, uint32 refused);
void AmdwowDuelLabPresenceHeld(Player* p, uint32 refused);
bool AmdwowDuelLabForcedSpells(Player* p);
void AmdwowBotVerifyDmgSrc(Unit* attacker, Unit* victim, char const* src); // hook of the developer logger (stubbed in amdwow_devtools_stub.cpp): hit source behind a damage line
bool AmdwowBotVerifyActive();   // developer logger hook (stubbed)
bool AmdwowBossShielded(Player const* p);   // amdwow_bossshield.cpp
float AmdwowExpertisePct(Player const* attacker, Unit const* victim, WeaponAttackType attType, bool strike);   // amdwow_damage.cpp
uint32 AmdwowSpellTickPct(Player* p, SpellInfo const* si);   // amdwow_damage.cpp
uint32 AmdwowSpellHitPct(Player* p, SpellInfo const* si);    // amdwow_damage.cpp
bool AmdwowPetTanks(Player* bot);   // below, for mod-playerbots too
bool AmdwowPetAutocast(Pet* pet, SpellInfo const* si, bool tanks);
// a pet's taunts: they do nothing to a player
static bool AmdwowPetThreat(std::string_view n) { return n == "Growl" || n == "Taunt" || n == "Torment" || n == "Suffering" || n == "Anguish"; }
void AmdwowBotVerifyMark(std::string const& text);   // developer logger hook (stubbed)

static bool ChimeraDue(Player* bot, Unit* t);   // hunter buttons, defined below
static bool SteadyOpen(Player* bot, Unit* t);
namespace DuelLab { bool Used(uint64 g); }
static thread_local bool gAmdwowOwnKitCheck = false;
void AmdwowDuelLogNote(Player* p, std::string const& text);   // amdwow_duellog.cpp: decision notes into the duel's log file
// True when a bot in a duel would hit a hostile player that is not its opponent with this area spell (defined below; also
// called from mod-playerbots PlayerbotAI::CanCastSpell, so the rotation's own AoE is held too). The bot's map thread or the world
// thread; it reads only the bot's own map.
bool AmdwowDuelAreaSpellUnsafe(Player* bot, SpellInfo const* si, Unit* target);
bool AmdwowStopToCast(Player* bot, SpellInfo const* si);   // defined below, global: PlayerbotAI::CanCastSpell calls it too
bool IsBloodDpsSpec(Player* bot);   // mod-playerbots patch (BloodDKStrategy.cpp): the stored build is a Blood damage build
std::string AmdwowDuelLabBuild(Player* p);

namespace
{
    // the duel cast check for one of this module's own casts (the stock rotation's escape veto does not apply to them)
    bool OwnKitUnsafe(Player* bot, SpellInfo const* si, Unit* target)
    {
        bool const was = gAmdwowOwnKitCheck;   // asked from inside such a check too (WarExecuteHeld)
        gAmdwowOwnKitCheck = true;
        bool r = AmdwowDuelAreaSpellUnsafe(bot, si, target);
        gAmdwowOwnKitCheck = was;
        return r;
    }

    struct Cfg
    {
        uint32 elemHealthPct = 0;
        bool on = true, hunt = true, breakCc = true, stealth = true, engage = true, duelPrep = true, kit = true, sap = true, tactics = true, focus = true,
             dispel = true, duelGuard = true, hunterKite = true;
        uint32 clipLockMs = 8000, freezeHoldMs = 8000, freezeOpenYd = 25, concMinYd = 10, concMaxYd = 30;
        uint32 dotHoldMs = 12000;
        uint32 rangeStopYd = 10, escapeGapMs = 3000, arriveYd = 6;
        uint32 earlyStopYd = 7;
        uint32 ccBreakPct = 0;
        uint32 ownCcHold = 2;
        uint32 ownCcPetPassive = 1;
        uint32 hunterPetFamily = 1;
        bool paladinPlay = true;     // Holy close-in to Hammer of Justice a ranged target, Judgement of Justice vs a kiter (setting botpvp_paladin_play)
        bool hunterOpeners = true;   // class openers vs warlock / shadow priest / warrior (setting botpvp_hunter_openers)
        uint32 gcdPacing = 0;
        // botpvp_duel_exact_countdown (default 1, 0 = stock core): a duel counts down 3000 ms as the client is told, not 2-3 s
        uint32 duelExactCountdown = 1;
        uint32 kitYieldGcd = 0;
        uint32 healStartPct = 0;
        uint32 stopToCast = 1;
        uint32 runThrough = 1;
        uint32 intSaveStock = 1;
        uint32 gargoyleSave = 1;
        uint32 flank = 1;
        uint32 bloodBoil = 1;
        uint32 bloodBoilOpener = 0;
        uint32 flankGapMs = 2500;
        uint32 hunterDisSlowed = 1;
        uint32 hunterTrapFirst = 1;
        uint32 unholyPresence = 1;
        uint32 enhPurgeDelay = 1;
        uint32 newOrder = 7;      // botpvp_new_order - three priority rules that can be switched off alone: 1 Survival, 2 Shadow, 4 Subtlety
        uint32 eleHexOpen = 0;    // botpvp_ele_hex_open - an Elemental shaman opens on a hunter with Hex (test, off)
        uint32 openFirst = 1;   // botpvp_open_first: outside duels the kit counts from the bot's own attack on, 0 = only from the first hit
        uint32 scope = 1;
        uint32 engageMs = 1500, huntSec = 10, huntTries = 3;
    } cfg;

    void LoadAll()
    {
        cfg = Cfg();
        if (QueryResult r = WorldDatabase.Query("SELECT name, value FROM amdwow_setting WHERE name LIKE 'botpvp%'"))
            do
            {
                std::string n = r->Fetch()[0].Get<std::string>();
                uint32 v = uint32(std::max<int32>(0, r->Fetch()[1].Get<int32>()));
                if (n == "botpvp") cfg.on = v;
                else if (n == "botpvp_water_elemental_health_pct") cfg.elemHealthPct = std::min<uint32>(v, 200);
                else if (n == "botpvp_hunt") cfg.hunt = v;
                else if (n == "botpvp_break") cfg.breakCc = v;
                else if (n == "botpvp_stealth") cfg.stealth = v;
                else if (n == "botpvp_engage") cfg.engage = v;
                else if (n == "botpvp_duel_prep") cfg.duelPrep = v;
                else if (n == "botpvp_kit") cfg.kit = v;
                else if (n == "botpvp_sap") cfg.sap = v;
                else if (n == "botpvp_tactics") cfg.tactics = v;
                else if (n == "botpvp_focus") cfg.focus = v;
                else if (n == "botpvp_dispel") cfg.dispel = v;
                else if (n == "botpvp_duel_guard") cfg.duelGuard = v;
                else if (n == "botpvp_hunter_kite") cfg.hunterKite = v;
                else if (n == "botpvp_hunter_clip_lock_ms") cfg.clipLockMs = v;
                else if (n == "botpvp_hunter_dot_hold_ms") cfg.dotHoldMs = std::min<uint32>(v, 30000);
                else if (n == "botpvp_hunter_range_stop_yd") cfg.rangeStopYd = std::clamp<uint32>(v, 6, 35);
                else if (n == "botpvp_hunter_early_stop_yd") cfg.earlyStopYd = std::clamp<uint32>(v, 5, 35);
                else if (n == "botpvp_hunter_escape_gap_ms") cfg.escapeGapMs = std::min<uint32>(v, 15000);
                else if (n == "botpvp_hunter_arrive_yd") cfg.arriveYd = std::clamp<uint32>(v, 3, 10);
                else if (n == "botpvp_scope") cfg.scope = v ? 1 : 0;
                else if (n == "botpvp_open_first") cfg.openFirst = v ? 1 : 0;
                else if (n == "botpvp_gcd_pacing") cfg.gcdPacing = std::min<uint32>(v, 3);
                else if (n == "botpvp_duel_exact_countdown") cfg.duelExactCountdown = v ? 1 : 0;
                else if (n == "botpvp_kit_yield_gcd") cfg.kitYieldGcd = std::min<uint32>(v, 1);
                else if (n == "botpvp_healer_heal_start_pct") cfg.healStartPct = std::min<uint32>(v, 95);
                else if (n == "botpvp_stop_to_cast") cfg.stopToCast = v ? 1 : 0;
                else if (n == "botpvp_run_through") cfg.runThrough = v ? 1 : 0;
                else if (n == "botpvp_int_save_stock") cfg.intSaveStock = v ? 1 : 0;
                else if (n == "botpvp_unholy_gargoyle_save") cfg.gargoyleSave = v ? 1 : 0;
                else if (n == "botpvp_flank") cfg.flank = v ? 1 : 0;
                else if (n == "botpvp_blood_boil") cfg.bloodBoil = v ? 1 : 0;
                else if (n == "botpvp_blood_boil_opener") cfg.bloodBoilOpener = v ? 1 : 0;
                else if (n == "botpvp_flank_gap_ms") cfg.flankGapMs = std::clamp<uint32>(v, 500, 30000);
                else if (n == "botpvp_hunter_dis_slowed") cfg.hunterDisSlowed = v ? 1 : 0;
                else if (n == "botpvp_hunter_trap_first") cfg.hunterTrapFirst = v ? 1 : 0;
                else if (n == "botpvp_unholy_presence_pvp") cfg.unholyPresence = v ? 1 : 0;
                else if (n == "botpvp_enh_purge_delay") cfg.enhPurgeDelay = v ? 1 : 0;
                else if (n == "botpvp_new_order") cfg.newOrder = std::min<uint32>(v, 7);
                else if (n == "botpvp_ele_hex_open") cfg.eleHexOpen = v ? 1 : 0;
                else if (n == "botpvp_cc_break_health_pct") cfg.ccBreakPct = std::min<uint32>(v, 100);
                else if (n == "botpvp_own_cc_hold") cfg.ownCcHold = std::min<uint32>(v, 2);
                else if (n == "botpvp_own_cc_pet_passive") cfg.ownCcPetPassive = v ? 1 : 0;
                else if (n == "botpvp_hunter_pet_family") cfg.hunterPetFamily = v ? 1 : 0;
                else if (n == "botpvp_hunter_openers") cfg.hunterOpeners = v != 0;
                else if (n == "botpvp_paladin_play") cfg.paladinPlay = v != 0;
                else if (n == "botpvp_hunter_freeze_hold_ms") cfg.freezeHoldMs = std::clamp<uint32>(v, 1000, 20000);
                else if (n == "botpvp_hunter_freeze_open_yd") cfg.freezeOpenYd = std::clamp<uint32>(v, 8, 35);
                else if (n == "botpvp_hunter_conc_min_yd") cfg.concMinYd = std::clamp<uint32>(v, 5, 35);
                else if (n == "botpvp_hunter_conc_max_yd") cfg.concMaxYd = std::clamp<uint32>(v, 5, 35);
                else if (n == "botpvp_engage_ms") cfg.engageMs = std::max<uint32>(v, 300);
                else if (n == "botpvp_hunt_sec") cfg.huntSec = std::clamp<uint32>(v, 3, 30);
                else if (n == "botpvp_hunt_tries") cfg.huntTries = std::clamp<uint32>(v, 1, 6);
            } while (r->NextRow());
        LOG_INFO("module", "AMDWoW bot PvP: {} (hunt {}, cc break {}, stealth openers {}, engage {} ms, duel prep {})",
                 cfg.on ? "on" : "off", cfg.hunt ? "on" : "off", cfg.breakCc ? "on" : "off", cfg.stealth ? "on" : "off",
                 cfg.engage ? cfg.engageMs : 0, cfg.duelPrep ? "on" : "off");
    }

    uint64 NowMs() { return uint64(GameTime::GetGameTimeMS().count()); }

    // mark that the engine has a rotation spell waiting only for the global cooldown (set by AmdwowEngineGcdWanted, below).
    constexpr uint64 KIT_YIELD_MS = 600;
    std::mutex gcdWantLock;
    std::unordered_map<uint64, uint64> gcdWantAt;

    // Arms Recklessness comes late or never if the burst step runs at go + 0.8 s unaided: Recklessness 1719 has a 1.5 s
    // global cooldown, Spell.dbc StartRecoveryTime): the stock rotation refills every global cooldown, so Ready() is false on the kit's ticks
    // and the burst button starves. While the kit wants Recklessness, warrior rotation strikes wait (SpellUnsafeInner) for one global cooldown.
    constexpr uint64 RECK_RESERVE_MS = 1800;
    constexpr uint64 RECK_RETRY_MS = 6000;
    std::unordered_map<uint64, uint64> reckWantAt;   // guarded by gcdWantLock
    bool ReckWasted(Player* bot, Unit const* foe)
    {
        return foe && foe->IsPlayer() && AiFactory::GetPlayerSpecTab(bot) != WARRIOR_TAB_PROTECTION;
    }
    void ReserveForReck(Player* bot)
    {
        // one window per RECK_RETRY_MS: a Recklessness refused for another reason (stance cooldown, Enraged Regeneration immunity) must not
        // starve the rotation
        std::lock_guard l(gcdWantLock);
        uint64& at = reckWantAt[bot->GetGUID().GetCounter()];
        if (!at || NowMs() - at >= RECK_RETRY_MS)
            at = NowMs();
    }
    bool ReckReserved(Player* bot)
    {
        std::lock_guard l(gcdWantLock);
        auto it = reckWantAt.find(bot->GetGUID().GetCounter());
        return it != reckWantAt.end() && NowMs() - it->second < RECK_RESERVE_MS;
    }

    bool EngineWantsGcd(Player* bot)
    {
        std::lock_guard l(gcdWantLock);
        auto it = gcdWantAt.find(bot->GetGUID().GetCounter());
        return it != gcdWantAt.end() && NowMs() - it->second < KIT_YIELD_MS;
    }

    constexpr uint32 SPELL_EMFH = 59752, SPELL_WOTF = 7744, SPELL_PVP_TRINKET = 42292;
    thread_local bool moduleBreakCast = false;
    // a Prot / Ret bot whose target is running from it (guid -> NowMs until which Judgement of Justice takes the judgement slot)
    std::mutex palKiteLock;
    std::unordered_map<uint64, std::pair<uint64, uint64>> palKiteUntil;   // bot -> (target, until)
    bool PalKiting(Player* bot, Unit* t)
    {
        std::lock_guard l(palKiteLock);
        auto it = palKiteUntil.find(bot->GetGUID().GetCounter());
        return it != palKiteUntil.end() && it->second.first == t->GetGUID().GetRawValue() && NowMs() < it->second.second;
    }

    constexpr uint32 SPELL_FORBEARANCE = 25771;   // Divine Shield / Divine Protection / Hand of Protection / Lay on Hands lockout
    constexpr uint32 SPELL_GOUGE = 1776, SPELL_BLIND = 2094;
    constexpr uint32 SPELL_DISMANTLE = 51722, SPELL_CLOAK = 31224, SPELL_DISARM = 676;   // Cloak of Shadows
    // self-heals that a form blocked, Demonic Circle placement, warlock pet resummon (WotLK duel habits)
    constexpr uint32 SPELL_SHADOWFORM = 15473, SPELL_DISPERSION = 47585, SPELL_WEAKENED_SOUL = 6788;
    constexpr uint32 SPELL_DEMONIC_CIRCLE = 48018;               // Demonic Circle: Summon (aura on the warlock + its game object)
    constexpr float  SELFHEAL_HEALER_YD = 40.f;                  // a friendly healer this close: leave the healing to it
    constexpr float  SP_SELFHEAL_HP = 30.f;
    constexpr float  SP_SELFHEAL_DONE_HP = 50.f;
    constexpr uint8  SP_SELFHEAL_MAX = 2;
    constexpr float  TREE_HEALED_HP = 80.f;
    constexpr uint32 SP_SELFHEAL_MS = 8000;
    constexpr float  NS_FERAL_HEAL_HP = 35.f;
    constexpr float  MK_SELFHEAL_HP = 35.f;
    constexpr float  MK_SELFHEAL_DONE_HP = 55.f;
    constexpr uint32 MK_SELFHEAL_MS = 10000;
    constexpr uint32 SELFHEAL_AGAIN_MS = 15000;
    constexpr float  CIRCLE_MAX_YD = 40.f;                       // Demonic Circle: Teleport range (spell 48020)
    constexpr uint32 CIRCLE_RETRY_MS = 5000;                     // at most one circle try per 5 s
    constexpr uint32 PET_RESUMMON_RETRY_MS = 8000;
    // per-spell skip list
    constexpr uint32 SPELL_AW_MARKER = 61987;                    // Avenging Wrath marker: no Divine Shield/Protection/HoP for 30 s
    constexpr uint32 SPELL_IMMUNE_SHIELD_MARKER = 61988;         // Divine Shield/Protection/HoP marker: no Avenging Wrath
    constexpr uint32 SPELL_BERSERK_CAT = 50334;                  // Berserk: Tiger's Fury can't be used while it is on
    constexpr float  AW_MIN_HP_WITH_BUBBLE = 70.f;
    constexpr uint32 TIGERS_FURY_MAX_ENERGY = 40;

    uint32 SpellId(PlayerbotAI* ai, std::string const& name)
    {
        return ai->GetAiObjectContext()->GetValue<uint32>("spell id", name)->Get();
    }

    bool OffCd(Player* bot, uint32 id) { return id && bot->HasSpell(id) && !bot->GetSpellHistory()->HasCooldown(id); }
    uint32 KnownRank(Player* bot, uint32 firstRank)
    {
        uint32 best = 0;
        for (uint32 id = firstRank; id; id = sSpellMgr->GetNextSpellInChain(id))
            if (bot->HasSpell(id))
                best = id;
        return best;
    }
    // Lay on Hands still to be had. Never in an arena: Spell::CheckCast refuses every cooldown of 10 minutes or more there, so it is off cooldown for good
    // and a rule that waits for it would hold Divine Protection, Hand of Protection and Avenging Wrath the whole match.
    bool LayOnHandsReady(Player* bot) { return !bot->InArena() && OffCd(bot, KnownRank(bot, 633)); }

    // Spell::CheckCasterAuras' immunity exception: an ATTR1_IMMUNITY_PURGES_EFFECT
    // spell is cast through a silence / pacify when its school, mechanic or dispel immunity covers each aura that causes it.
    bool ImmunityLiftsSilence(Player* bot, SpellInfo const* si)
    {
        if (!si->HasAttribute(SPELL_ATTR1_IMMUNITY_PURGES_EFFECT))
            return false;
        uint32 school = 0, dispel = 0;
        uint64 mech = 0;
        for (uint8 i = 0; i < MAX_SPELL_EFFECTS; ++i)
        {
            if (si->Effects[i].ApplyAuraName == SPELL_AURA_SCHOOL_IMMUNITY)
                school |= uint32(si->Effects[i].MiscValue);
            else if (si->Effects[i].ApplyAuraName == SPELL_AURA_MECHANIC_IMMUNITY)
                mech |= 1ULL << uint32(si->Effects[i].MiscValue);
            else if (si->Effects[i].ApplyAuraName == SPELL_AURA_DISPEL_IMMUNITY)
                dispel |= SpellInfo::GetDispelMask(DispelType(si->Effects[i].MiscValue));
        }
        if (si->Id == 42292 || si->Id == 59752 || si->Id == 65547 || si->Id == 53490 || si->Id == 19574 || si->Id == 34471 || si->Id == 46227)
            mech = IMMUNE_TO_MOVEMENT_IMPAIRMENT_AND_LOSS_CONTROL_MASK;
        if (!school && !mech && !dispel)
            return false;
        for (AuraType type : { SPELL_AURA_MOD_SILENCE, SPELL_AURA_MOD_PACIFY, SPELL_AURA_MOD_PACIFY_SILENCE })
            for (AuraEffect const* eff : bot->GetAuraEffectsByType(type))
            {
                SpellInfo const* ai = eff->GetSpellInfo();
                if ((ai->GetAllEffectsMechanicMask() & mech)
                    || ((ai->GetSchoolMask() & school) && !ai->HasAttribute(SPELL_ATTR1_IMMUNITY_TO_HOSTILE_AND_FRIENDLY_EFFECTS))
                    || (ai->GetDispelMask() & dispel))
                    continue;
                return false;
            }
        return true;
    }

    bool Ready(Player* bot, uint32 id)
    {
        if (!id || !bot->HasSpell(id) || bot->GetSpellHistory()->HasCooldown(id))
            return false;
        SpellInfo const* si = sSpellMgr->GetSpellInfo(id);
        if (si && bot->GetSpellHistory()->HasGlobalCooldown(si))
            return false;
        if (si && !si->HasAttribute(SPELL_ATTR6_NOT_AN_ATTACK)
            && ((bot->HasUnitFlag(UNIT_FLAG_SILENCED) && si->PreventionType == SPELL_PREVENTION_TYPE_SILENCE)
                || (bot->HasUnitFlag(UNIT_FLAG_PACIFIED) && si->PreventionType == SPELL_PREVENTION_TYPE_PACIFY))
            && !ImmunityLiftsSilence(bot, si))
            return false;
        if (bot->HasPlayerFlag(PLAYER_ALLOW_ONLY_ABILITY))
            return false;
        return !bot->IsNonMeleeSpellCast(false, true, true);
    }

    bool Stealthed(Player* bot) { return bot->HasStealthAura(); }

    // ------------------------------------------------------------------ watch (one bot's decision timeline)
    std::mutex watchLock;
    ObjectGuid watchBot;
    uint64 watchUntil = 0, watchStart = 0;
    std::deque<std::string> watchLog;
    std::string lastSnap;

    bool IsRandomBotPlayer(Player* p) { return p && sRandomPlayerbotMgr.IsRandomBot(p); }

    constexpr uint64 MASTER_CMD_YIELD_MS = 6000;
    Player* RealMaster(Player* bot)
    {
        PlayerbotAI* ai = bot ? GET_PLAYERBOT_AI(bot) : nullptr;
        Player* m = ai ? ai->GetMaster() : nullptr;
        if (!m || m == bot || sRandomPlayerbotMgr.IsRandomBot(m))
            return nullptr;   // no master, or a bot leading bots (random bot groups in battlegrounds): no person to obey
        return m;
    }
    bool TacticBot(Player* p) { return p && (sRandomPlayerbotMgr.IsRandomBot(p) || RealMaster(p)); }

    std::mutex cmdLock;
    std::unordered_map<uint32, std::pair<uint64, std::string>> masterCmd;   // bot guid low -> (time, text) of its master's last order
    uint32 yields = 0, partyHolds = 0;
    void RecordCommand(Player* from, Player* bot, std::string const& text)
    {
        if (!from || !bot || bot == from || RealMaster(bot) != from)
            return;
        std::lock_guard l(cmdLock);
        masterCmd[bot->GetGUID().GetCounter()] = { NowMs(), text };
    }
    bool RecentMasterOrder(Player* bot)
    {
        if (!RealMaster(bot))
            return false;
        std::lock_guard l(cmdLock);
        auto it = masterCmd.find(bot->GetGUID().GetCounter());
        return it != masterCmd.end() && NowMs() - it->second.first < MASTER_CMD_YIELD_MS;
    }
    // why the bot is left to its master right now, or nullptr
    char const* YieldReason(Player* bot, PlayerbotAI* ai)
    {
        {
            std::lock_guard l(cmdLock);
            auto it = masterCmd.find(bot->GetGUID().GetCounter());
            if (it != masterCmd.end() && NowMs() - it->second.first < MASTER_CMD_YIELD_MS)
                return "master command";
        }
        for (char const* st : { "stay", "passive", "runaway", "move from group" })
            if (ai->HasStrategy(st, BOT_STATE_COMBAT))
                return st;
        return nullptr;
    }
    // the master (or his pet) holds this target in a CC that damage breaks (Polymorph, Sap, Blind, Gouge, traps, Repentance...)
    bool MasterCc(Unit* t, Player* m)
    {
        ObjectGuid pet = m->GetPetGUID();
        for (auto const& [id, app] : t->GetAppliedAuras())
        {
            Aura const* a = app->GetBase();
            if (a->GetCasterGUID() != m->GetGUID() && (!pet || a->GetCasterGUID() != pet))
                continue;
            SpellInfo const* si = a->GetSpellInfo();
            if (!si->IsPositive() && (si->AuraInterruptFlags & AURA_INTERRUPT_FLAG_TAKE_DAMAGE))
                return true;
        }
        return false;
    }
    // the master or a group member is already fighting this unit (a party bot never opens a new fight on its own)
    bool GroupEngaged(Player* bot, Player* m, Unit* t)
    {
        if (m->GetVictim() == t || m->IsInCombatWith(t))
            return true;
        Unit* v = t->GetVictim();
        Player* vp = v ? v->GetCharmerOrOwnerPlayerOrPlayerItself() : nullptr;
        return vp && (vp == bot || vp == m || (bot->GetGroup() && vp->GetGroup() == bot->GetGroup()));
    }
    std::mutex covLock;
    std::map<std::string, uint32> cov;
    char const* const CLASS_NAMES[] = { "", "Warrior", "Paladin", "Hunter", "Rogue", "Priest", "DeathKnight", "Shaman", "Mage", "Warlock", "", "Druid" };

    std::string SpecKey(Player* bot)
    {
        uint8 c = bot->getClass();
        return Acore::StringFormat("{}/{}", c < 12 ? CLASS_NAMES[c] : "?", uint32(AiFactory::GetPlayerSpecTab(bot)));
    }

    char const* Context(Player* bot)
    {
        if (bot->duel)
            return "duel";
        Map* m = bot->FindMap();
        if (m && m->IsBattleArena())
            return "arena";
        if (m && m->IsBattleground())
            return "bg";
        return bot->GetCombatManager().HasPvPCombat() ? "world-pvp" : "world";
    }
    std::map<std::string, uint32> ctxCov;   // "<context>\t<kind>\t<label>" -> count (no spec: one line per tactic and context)

    void Cov(Player* bot, std::string const& kind, std::string const& label)
    {
        std::string k = SpecKey(bot) + "\t" + kind + "\t" + label;
        std::string ck = std::string(Context(bot)) + "\t" + kind + "\t" + label;
        std::lock_guard l(covLock);
        if (cov.size() <= 20000 || cov.count(k))
            ++cov[k];
        if (ctxCov.size() <= 5000 || ctxCov.count(ck))
            ++ctxCov[ck];
    }

    // a note without the names, numbers and details: "INTERRUPT Kick (interrupt; hp 50%...)" -> "INTERRUPT Kick"
    std::string NoteLabel(std::string s)
    {
        static char const* const named[] = { "FOCUS", "SAP", "HUNT", "stalking", "HEALER CC", "MOVE walk off", "duel leash", "target visible", "opener given up", "idle" };
        for (char const* n : named)
            if (s.rfind(n, 0) == 0)
                return n;
        for (char const* cut : { " (", ":", " from ", " on ", " to ", " near ", " while ", " away ", " at " })
            if (size_t p = s.find(cut); p != std::string::npos && p > 0)
                s.resize(p);
        std::string out, w;
        std::istringstream in(s);
        while (in >> w)
            if (!std::isdigit(static_cast<unsigned char>(w[0])))
                out += (out.empty() ? "" : " ") + w;
        return out;
    }

    bool LabDuellist(Player* bot) { return AmdwowDuelLabBusy(bot) && !AmdwowInLabCrowd(bot); }

    void Note(Player* bot, std::string const& s)
    {
        if (TacticBot(bot))
            Cov(bot, "note", NoteLabel(s));
        AmdwowDuelLogNote(bot, s);
        std::lock_guard l(watchLock);
        if (!watchBot || bot->GetGUID() != watchBot || NowMs() > watchUntil)
            return;
        watchLog.push_back(Acore::StringFormat("{:6.2f}s {}", double(NowMs() - watchStart) / 1000.0, s));
        if (watchLog.size() > 400)
            watchLog.pop_front();
    }

    void DropForm(Player* bot, int line)
    {
        ShapeshiftForm f = bot->GetShapeshiftForm();
        if (f != FORM_NONE)
            Note(bot, Acore::StringFormat("FORMSTRIP form {} removed by botpvp.cpp:{}", uint32(f), line));
        bot->RemoveAurasByType(SPELL_AURA_MOD_SHAPESHIFT);
    }

    bool AiFeralGraspHeld(Player* bot)
    {
        ShapeshiftForm f = bot->GetShapeshiftForm();
        return AiFactory::GetPlayerSpecTab(bot) == DRUID_TAB_FERAL && bot->IsInCombat()
               && (f == FORM_CAT || f == FORM_BEAR || f == FORM_DIREBEAR);
    }

    bool DruidGraspUseless(Player* bot, Unit* foe)
    {
        if (!foe || !foe->IsPlayer())
            return false;
        uint8 c = foe->getClass();
        // a Balance or Restoration druid casts as well, and its form shows it
        bool const casterDruid = c == CLASS_DRUID && foe->ToPlayer()->GetMostPointsTalentTree() != 1;
        if (c != CLASS_PRIEST && c != CLASS_MAGE && c != CLASS_WARLOCK && !casterDruid)
            return false;
        for (Unit* a : bot->getAttackers())
            // Mirror Images within 8 yd must not lift the
            // veto: they cast and never swing. Only a minion that is meleeing the druid can trigger Grasp.
            if (a && a->IsAlive() && !a->IsPlayer() && a->HasUnitState(UNIT_STATE_MELEE_ATTACKING) && a->IsWithinMeleeRange(bot))
                return false;   // a pet or minion in melee: the root works on it
        return true;
    }

    // ------------------------------------------------------------------ per-bot state
    struct St
    {
        ObjectGuid lastTarget;            // the player it last fought and could see
        float lx = 0, ly = 0, lz = 0;     // where it last saw him
        uint64 lastSeen = 0;
        ObjectGuid walkFromHeld;          // warlock: the controlled target it is walking off (stop when it breaks free)
        uint64 walkFromHeldUntil = 0;
        uint64 nextWarlockWhy = 0;        // warlock: why a spell did not go out (trace)
        uint64 huntUntil = 0, nextHunt = 0;
        uint8 huntTries = 0;
        uint64 nextDuelHunt = 0;
        bool holdReady = false;    // wait for the opener near the start spot instead of searching
        float rx = 0, ry = 0, rz = 0;   // hold-ready spot
        bool trapsSet = false;      // a hunter's traps put down once per hold
        ObjectGuid hunted;
        float hx = 0, hy = 0, hz = 0;     // hunt aim point
        uint32 ccSpell = 0;               // loss-of-control aura already decided on
        uint64 ccApplied = 0, nextLock = 0, nextDecoy = 0, nextStandNote = 0, nextCurse = 0, nextMeta = 0, nextBanish = 0;
        uint32 lockReact = 400;
        uint32 ccReact = 0;
        int32 ccLean = 0;                 // GetOutLean as last noted
        uint64 ccNextOut = 0;
        uint64 burstActAt = 0;            // BurstControl: seen, pressed from here on
        float ccStartHp = 100.f;
        ObjectGuid opening;               // stealth opener target
        float ax = 0, ay = 0;             // last approach point
        bool sapped = false;
        uint8 plan = 0;                   // PlanOpener
        uint64 behindUntil = 0, sapWaitUntil = 0;
        uint64 nextBalDot = 0;            // druid Balance: next DoT press
        bool behindWait = false;
        uint64 nextTree = 0;
        bool wasTree = false;
        uint64 openUntil = 0;
        float invisHp = 0.f;         // health % when the Invisibility fade began (0 = no fade)
        bool invisReleased = false;  // that fade's hold was released by damage taken
        float polyHp = 0.f;          // health % when the wait on its own Polymorph began (0 = none)
        bool polyReleased = false;   // that wait was released by damage taken or a second attacker
        ObjectGuid engageTarget;
        uint64 engageSince = 0, engageBlock = 0;
        uint32 duelPhase = 0;             // 0 none, 1 countdown handled, 2 engaged
        std::optional<Position> duelBackSpot;   // where that step back goes, until it is reached
        bool duelBackoff = false;
        // class kit
        uint64 invisWalkAt = 0;   // mage: end of the current walk step in Invisibility
        uint64 nextLast = 0;      // last-resort buttons: their own timer, a trinket or small defensive does not lock them
        uint64 baitSince = 0, nextInt = 0, nextDef = 0, nextHeal = 0, nextCtrl = 0, nextBurst = 0, nextSnare = 0, nextPeel = 0, fightStart = 0, intAt = 0, nextPressure = 0, nextMove = 0, kiteUntil = 0, nextFree = 0, nextCleanse = 0, nextAntiFear = 0, nextPurge = 0, nextBreaker = 0, nextReopenOpen = 0, eleFsHold = 0, eleFsTry = 0, nextRestoShield = 0, nextRendDance = 0;
    bool baitLogged = false;                // developer log: one hold / one release line per bait episode
        uint32 intSpell = 0;
        Spell const* intSeen = nullptr;
        uint64 intCommitAt = 0;
        bool intCommitted = false;       // committed to a kick on a cast that was still running with time left
        ObjectGuid holdTarget;
        uint64 holdUntil = 0;
        uint64 leashUntil = 0;
        uint64 escapeUntil = 0, lastDistAt = 0;
        uint64 scatterGap = 0;            // the escapeUntil a peel Scatter Shot set (released when the Scatter is broken early)
        float lastDist = 0.f;
        uint64 palChaseUntil = 0, palChaseNext = 0, palDistAt = 0, palJojNext = 0, palEvilNext = 0, palRepNext = 0, palShieldNext = 0;   // Holy close-in to stun, JoJ vs a kiter
        float palDist = 0.f;
        bool palGrow = false;
        uint64 nextLeash = 0, nextFlagLeash = 0;
        uint64 touched = 0;
        uint64 born = 0;         // when this memory began: with the bot's first fight, or anew with every fight after it (ForgetFight)
        ObjectGuid duelFlag;     // the duel this memory belongs to
        // class tactics: health samples (burst detection), druid form dance
        float hpS[4] = {};
        uint8 hpI = 0;
        uint64 lastDefAt = 0;    // when the kit last cast a K_DEF row (one defensive timer for every pass)
        uint32 antiCcMech = 0;   // mechanic mask of the CC cast the "CC cast at it" pass answers (0 = none / Cyclone)
        uint64 hpAt = 0, nextAntiCc = 0, nextForm = 0, formUntil = 0;
        uint64 ghostUntil = 0, nextGhost = 0;   // shaman Ghost Wolf kite: end of the run, next try
        uint64 nextCleansingTotem = 0;          // Restoration: not again right after the enemy killed it
        bool ghostWalked = false;
        uint64 ghostPrevAt = 0;   // Ghost Wolf chase: time of the last distance sample
        float ghostPrevDist = 0.f;
        uint64 nextFlare = 0;   // the next Flare try (20 s cooldown) against a rogue / druid
        uint64 openerAt = 0, openerSeen = 0, impUntil = 0;   // first sight of this target in this fight; the imp-first pin ends then
        ObjectGuid openerFor, impFrom, impAdd;   // the target the opener window belongs to; the warlock left for its imp and the imp
        bool openerWyvern = false, openerSilence = false, openerTrap = false, openerImp = false;
        uint64 nextFocus = 0, nextWalkOff = 0, nextAllySave = 0, nextCircle = 0, nextSoulLink = 0, nextDE = 0, nextSeduce = 0;
        uint64 nextDzWalk = 0;
        uint64 nextWingClip = 0;   // Wing Clip once per dead-zone visit
        ObjectGuid immuneAdd;
        uint32 pinned = 0;
        uint64 nextImmuneCast = 0;
        ObjectGuid immuneFrom;
        uint64 nextImmune = 0;
        uint64 deterAt = 0;
        uint64 nextViper = 0; uint64 nextWhy = 0; uint64 mageBusyAt = 0; uint64 nextIdleNote = 0; uint64 nextTrapAhead = 0;
        uint64 nextForeign = 0;    // the demon is looked over for another demon's spells
        ObjectGuid petChecked;    // the pet whose talents and saved Passive are seen to
        ObjectGuid petBleedPet; std::vector<uint32> petBleedOff;   // the pet abilities taken off autocast for the freeze chain
        bool fightMet = false;     // the fight has really begun, fightStart stands
        uint64 bloodBoilFight = 0;
        uint64 nextFlank = 0;
        uint64 nextRunThrough = 0;
        uint64 nextCatMove = 0;    // cat steps behind its target
        uint64 nextTrace = 0, traceFrom = 0, traceSeen = 0;
        uint64 maelFrom = 0, nextMael = 0;
        uint8 formMode = 0;               // 0 none, 1 holding bear, 2 travel/cat kite, 3 caster heal on a Predatory Swiftness proc, 4 retry main form, 5 Moonkin-drop self-heal, 6 bear to stop a heal
        int64 rogueCcAt = -1;              // apply time of the Gouge/Blind window being handled
        uint8 rogueMode = 0;              // 1 vanish, 3 pool (no bandaging on AMDWoW)
        uint64 nextPet = 0;               // PetAssist
        char const* yielded = nullptr;    // party bot left to its master (reason), for one note per change
        uint64 reflectSeenAt = 0;         // when the bot has seen the Spell Reflection its running cast would hit
        uint8 selfHeal = 0;               // 1 = Shadow priest out of Shadowform healing (the druid uses formMode 5)
        uint8 selfHeals = 0;              // heals cast in this form-drop
        uint64 selfHealUntil = 0, nextSelfHeal = 0, nextPetSummon = 0;
        uint64 goInSince = 0, goInAgain = 0;   // the mage's walk up to a hunter: since when, and when it may be tried again
    };
    std::unordered_map<uint32, St> states;
    void ForgetFight(Player* bot, St& s, uint64 now);   // a new fight begins: nothing of the last one is remembered (defined after the last of the memories)
    constexpr uint64 NEW_FIGHT_MS = 15000;
    constexpr uint64 NEW_ENEMY_MS = 5000;   // the core's PvP combat time
    // the bot sees the player it fights or is about to fight. Outside a duel this is a new fight after NEW_FIGHT_MS without one, or after
    // NEW_ENEMY_MS when the bot has left combat and meets somebody else.
    void SeesEnemy(Player* bot, St& s, Unit* enemy, uint64 now)
    {
        bool const other = s.lastTarget != enemy->GetGUID() && !bot->IsInCombat();
        if (!bot->duel && !s.huntUntil && !s.opening && s.lastSeen && now - s.lastSeen > (other ? NEW_ENEMY_MS : NEW_FIGHT_MS))
            ForgetFight(bot, s, now);
        s.lastTarget = enemy->GetGUID();
        s.lx = enemy->GetPositionX(); s.ly = enemy->GetPositionY(); s.lz = enemy->GetPositionZ();
        s.lastSeen = now;
    }
    uint32 duelGoHunts = 0, duelHuntsRenewed = 0, searchHunts = 0, holdReadies = 0, holdShields = 0;
    std::atomic<uint32> unseenCastsBlocked{0};   // from the spell check hook (map threads)
    std::atomic<uint32> labMountsBlocked{0};
    uint32 hunts = 0, huntCasts = 0, huntReveals = 0, breaks = 0, ccSeen = 0, leashes = 0, blinks = 0, kites = 0, gapClosers = 0, stealths = 0, openers = 0,
           openerGiveUps = 0, engages = 0, duelStarts = 0;
    uint32 shadowHeals = 0, moonkinHeals = 0, circlesPlaced = 0, petResummons = 0, duelLocks = 0, duelAoeHeld = 0;
    uint32 bearShifts = 0, formKites = 0, swiftHeals = 0, antiCc = 0, bubbleHeals = 0, lichHeals = 0, meleeEscapes = 0, burstDefs = 0;
    uint32 coreCasts = 0, allySaves = 0, focusSwitches = 0, focusHealer = 0, focusPeel = 0, healerCcs = 0;
    std::unordered_map<uint64, uint64> healerCcUntil;   // enemy healer guid -> a teammate already went for its CC until
    uint32 giveUpWhy[3] = {};   // stealth broken, timeout, target lost

    // ------------------------------------------------------------------ helpers
    void Pause(PlayerbotAI* ai, uint32 ms) { ai->SetNextCheckDelay(ms); }
    std::mutex leashLock;
    std::unordered_map<uint32, uint64> leashUntilBy;
    void PublishLeash(Player* bot, uint64 until)
    {
        std::lock_guard l(leashLock);
        if (leashUntilBy.size() > 4096)
            leashUntilBy.clear();
        leashUntilBy[bot->GetGUID().GetCounter()] = until;
    }
    bool OnLeashWalk(Player* bot, uint64 now)
    {
        std::lock_guard l(leashLock);
        auto it = leashUntilBy.find(bot->GetGUID().GetCounter());
        return it != leashUntilBy.end() && now < it->second;
    }

    // St.fightStart for the cast check, which runs on map threads (the pass owns St; this copy has its own lock)
    std::mutex fightBeganLock;
    std::unordered_map<uint32, uint64> fightBeganBy;
    void PublishFightStart(Player* bot, uint64 at)
    {
        std::lock_guard l(fightBeganLock);
        if (fightBeganBy.size() > 4096)
            fightBeganBy.clear();
        fightBeganBy[bot->GetGUID().GetCounter()] = at;
    }
    uint64 FightBegan(Player* bot)   // 0 = not known
    {
        std::lock_guard l(fightBeganLock);
        auto it = fightBeganBy.find(bot->GetGUID().GetCounter());
        return it != fightBeganBy.end() ? it->second : 0;
    }

    uint32 HealWaitMs(Player* bot)
    {
        if (!cfg.gcdPacing)
            return 1500;
        return std::clamp<uint32>(uint32(1500.f * bot->GetFloatValue(UNIT_MOD_CAST_SPEED)), 1000, 1500);
    }
    std::mutex countdownLock;
    std::unordered_map<uint64, uint64> countdownGoAt;   // lower player guid of the pair -> NowMs() of go
    uint64 CountdownKey(Player* a, Player* b) { return std::min(a->GetGUID().GetRawValue(), b->GetGUID().GetRawValue()); }

    // ms until go of the countdown this player is in (the held 3000 ms; stock core: from StartTime)
    int64 DuelMsLeft(Player* p)
    {
        if (!p->duel || !p->duel->Opponent)
            return 0;
        {
            std::lock_guard l(countdownLock);
            auto it = countdownGoAt.find(CountdownKey(p, p->duel->Opponent));
            if (it != countdownGoAt.end())
                return std::max<int64>(0, int64(it->second) - int64(NowMs()));
        }
        return int64(p->duel->StartTime) * 1000 - std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::system_clock::now().time_since_epoch()).count();
    }

    bool FastFight(Player* bot)
    {
        // In the world from the attack on, as in a duel from go: PvP combat begins only with the first hit. Cheap tests only, the caller holds the player lock.
        return cfg.gcdPacing && ((bot->duel && bot->duel->State == DUEL_STATE_IN_PROGRESS) || bot->GetCombatManager().HasPvPCombat()
            || (cfg.scope && bot->GetVictim() && bot->GetVictim()->IsPlayer()));
    }

    constexpr uint32 REACT_MIN_MS = 250, REACT_MAX_MS = 700;
    uint32 ReactMs() { return urand(REACT_MIN_MS, REACT_MAX_MS); }
    std::mutex reactLock;
    // How a bot sees a player who was hidden. `lost`: it knows of the player and can't see it; `seenAt`: it came into sight, the reaction runs;
    // `knownAt`: the last moment the bot saw it and had already reacted; losing sight of it clears that, so it surprises again even a moment later.
    struct Sight { bool lost = false; uint64 seenAt = 0, knownAt = 0; uint32 wait = 0; };
    std::map<std::pair<uint64, uint64>, Sight> sights;      // bot, player
    std::unordered_map<uint64, uint64> unhiddenAt;          // player -> when its stealth or invisibility ended
    constexpr uint64 SIGHT_KNOWN_MS = 3000;                 // a player who stealths before the bot's eyes and still is in sight is no surprise (our choice)
    bool Cloaked(Unit const* t) { return t->HasStealthAura() || t->HasInvisibilityAura(); }
    void LostSight(Player* bot, Unit* t)
    {
        if (!t->IsPlayer() || !Cloaked(t))
            return;
        std::lock_guard l(reactLock);
        if (sights.size() > 4096)
            sights.clear();
        sights[{ bot->GetGUID().GetRawValue(), t->GetGUID().GetRawValue() }] = { true, 0, 0, 0 };
    }
    void Unhidden(Unit* t)
    {
        std::lock_guard l(reactLock);
        if (unhiddenAt.size() > 4096)
            unhiddenAt.clear();
        unhiddenAt[t->GetGUID().GetRawValue()] = NowMs();
    }
    // true while the bot hasn't reacted yet to a player that was hidden a moment ago. Asked about a player the bot can see now.
    bool Surprised(Player* bot, Unit* t)
    {
        if (!t->IsPlayer())
            return false;
        uint64 const now = NowMs();
        std::lock_guard l(reactLock);
        std::pair<uint64, uint64> const key{ bot->GetGUID().GetRawValue(), t->GetGUID().GetRawValue() };
        auto it = sights.find(key);
        if (it == sights.end() || (!it->second.lost && !it->second.seenAt))
        {
            bool const known = it != sights.end() && now - it->second.knownAt < SIGHT_KNOWN_MS;
            auto const u = unhiddenAt.find(key.second);
            bool const cloaked = Cloaked(t);
            if (!cloaked && (known || u == unhiddenAt.end() || now - u->second >= REACT_MAX_MS))
                return false;
            if (sights.size() > 4096)
                sights.clear();
            Sight& v = sights[key];
            if (known)
            {
                v.knownAt = now;
                return false;
            }
            v = { false, cloaked ? now : u->second, 0, ReactMs() };
            return true;
        }
        Sight& v = it->second;
        if (v.lost)
            v = { false, now, 0, ReactMs() };
        if (now - v.seenAt < v.wait)
            return true;
        v.seenAt = 0;
        v.knownAt = now;
        return false;
    }
    std::unordered_map<uint64, uint64> leaptAt;             // player -> when it last leapt
    bool IsLeap(uint32 firstRank)
    {
        switch (firstRank)
        {
            case 1953: case 100: case 20252: case 781: case 36554: case 16979: case 49376: case 49576: case 48020: case 54785:
                return true;
            default:
                return false;
        }
    }
    void Leapt(Player* player)
    {
        std::lock_guard l(reactLock);
        if (leaptAt.size() > 4096)
            leaptAt.clear();
        leaptAt[player->GetGUID().GetRawValue()] = NowMs();
    }
    bool LeapTooFast(Player* bot, Unit* t)
    {
        if (!t || !t->IsPlayer() || bot->IsFriendlyTo(t))
            return false;
        std::lock_guard l(reactLock);
        auto const it = leaptAt.find(t->GetGUID().GetRawValue());
        return it != leaptAt.end() && NowMs() - it->second < REACT_MIN_MS + (bot->GetGUID().GetCounter() * 31 + it->second) % (REACT_MAX_MS - REACT_MIN_MS);
    }
    // Has the bot had the time to notice this cast of an enemy? Counted from the start of its bar; a channel from the bot's first look at it.
    struct CastLook { Spell const* spell = nullptr; uint32 id = 0; uint64 start = 0, seenAt = 0, asked = 0; uint32 wait = 0; };
    std::map<std::pair<uint64, uint64>, CastLook> castLooks;   // bot, caster
    bool CastNoticed(Player* bot, Unit* t, Spell* c)
    {
        if (!c)
            return false;
        uint64 const now = NowMs();
        bool const bar = c->getState() == SPELL_STATE_PREPARING && c->GetCastTime() > 0;
        uint64 const start = bar ? now - std::clamp<int32>(c->GetCastTime() - c->GetCastTimeRemaining(), 0, c->GetCastTime()) : 0;
        std::lock_guard l(reactLock);
        if (castLooks.size() > 4096)
            castLooks.clear();
        CastLook& v = castLooks[{ bot->GetGUID().GetRawValue(), t->GetGUID().GetRawValue() }];
        // the same spell again: a hit pushes the bar back by 500 ms at a time, more than that is a new cast
        if (v.spell != c || v.id != c->GetSpellInfo()->Id || (bar ? start > v.start + 550 : now - v.asked > 5000))
            v = { c, c->GetSpellInfo()->Id, start, bar ? start : now, now, ReactMs() };
        v.start = start;
        v.asked = now;
        return now - v.seenAt >= v.wait;
    }
    // First ranks of what the stock rotation presses at an enemy's cast: the pure interrupts, the silences and the stuns used like one
    bool IsCastAnswer(uint32 firstRank)
    {
        switch (firstRank)
        {
            case 47528: case 1766: case 6552: case 72: case 57994: case 2139:
            case 15487: case 34490: case 47476: case 853: case 20066: case 5211:
                return true;
            default:
                return false;
        }
    }
    // An answer to something that happened (an emergency button, a dispel): the bot has wanted it for a reaction time. The wish begins with the first
    // ask and is forgotten after ANSWER_FORGET_MS without one.
    enum Answer : uint8 { ANSWER_DEFENSE, ANSWER_DISPEL };
    struct Wish { uint64 since = 0, asked = 0; uint32 wait = 0; };
    std::map<std::pair<uint64, uint8>, Wish> wishes;
    constexpr uint64 ANSWER_FORGET_MS = 2000;               // longer than a global cooldown, so that Death Pact after Raise Dead is one answer (our choice)
    bool AnswerTooFast(Player* bot, Answer kind)
    {
        uint64 const now = NowMs();
        std::lock_guard l(reactLock);
        if (wishes.size() > 4096)
            wishes.clear();
        Wish& v = wishes[{ bot->GetGUID().GetRawValue(), uint8(kind) }];
        if (now - v.asked > ANSWER_FORGET_MS)
            v = { now, now, ReactMs() };
        v.asked = now;
        return now - v.since < v.wait;
    }
    // set while a rule that has its own reaction time (CastNoticed) casts, so that nothing waits twice
    thread_local bool alreadyReacted = false;
    struct ReactedScope { ReactedScope() { alreadyReacted = true; } ~ReactedScope() { alreadyReacted = false; } };
    bool AnswersPlayers(Player* bot)   // the reaction times count in a running duel and in a fight with players
    {
        return bot->duel ? bot->duel->State == DUEL_STATE_IN_PROGRESS : cfg.scope && bot->GetCombatManager().HasPvPCombat();
    }
    // For a rule that does more than cast (leaves a form, gives up its own cast, goes on to the next button, sets a wait): asked before the first step.
    bool DefenseWaits(Player* bot) { return !alreadyReacted && AnswersPlayers(bot) && !RecentMasterOrder(bot) && AnswerTooFast(bot, ANSWER_DEFENSE); }
    bool BreakTooFast(Player* bot, bool loc);   // below: the same for a snare, root or fear, from the age of the effect

    void HandOver(Player* bot, PlayerbotAI* ai, Unit* target)
    {
        ai->GetAiObjectContext()->GetValue<Unit*>("current target")->Set(target);
        bot->SetSelection(target->GetGUID());
        ai->ChangeEngine(BOT_STATE_COMBAT);
        if (!Stealthed(bot))
            bot->Attack(target, PlayerbotAI::IsMelee(bot) || bot->IsWithinMeleeRange(target));
        Pause(ai, 0);
    }

    bool StealthClass(Player* bot, PlayerbotAI* ai, uint32& stealthId, uint32& formId)
    {
        stealthId = formId = 0;
        if (bot->getClass() == CLASS_ROGUE)
            stealthId = SpellId(ai, "stealth");
        else if (bot->getClass() == CLASS_DRUID && (bot->GetShapeshiftForm() == FORM_CAT || AiFactory::GetPlayerSpecTab(bot) == DRUID_TAB_FERAL))
        {
            stealthId = SpellId(ai, "prowl");
            if (bot->GetShapeshiftForm() != FORM_CAT)
                formId = SpellId(ai, "cat form");
        }
        return stealthId != 0;
    }

    // A rogue or cat that opens from stealth
    bool OpensStealthed(Player* p)
    {
        return p->getClass() == CLASS_ROGUE || (p->getClass() == CLASS_DRUID && AiFactory::GetPlayerSpecTab(p) == DRUID_TAB_FERAL);
    }

    // stealth now (returns true when stealthed or the cast went out)
    bool GoStealth(Player* bot, PlayerbotAI* ai)
    {
        uint32 sid, fid;
        if (!StealthClass(bot, ai, sid, fid))
            return false;
        if (Stealthed(bot))
            return true;
        if (bot->IsInCombat() || bot->GetSpellHistory()->HasCooldown(sid))
            return false;
        if (bot->getClass() == CLASS_DRUID && AiFactory::GetPlayerSpecTab(bot) == DRUID_TAB_FERAL && bot->duel
            && bot->duel->State == DUEL_STATE_COUNTDOWN && !bot->HasAura(53312)
            && !DruidGraspUseless(bot, bot->duel->Opponent)
            && DuelMsLeft(bot) >= 1700)
            if (uint32 g = SpellId(ai, "nature's grasp"); g && bot->HasSpell(g) && Ready(bot, g) && bot->CastSpell(bot, g, false) == SPELL_CAST_OK)
            {
                Note(bot, "PREP Nature's Grasp before Cat Form and Prowl in the duel countdown");
                return false;
            }
        if (fid)
        {
            if (bot->CastSpell(bot, fid, false) != SPELL_CAST_OK)
                return false;
            Note(bot, "cat form");
        }
        bot->AttackStop();
        if (bot->CastSpell(bot, sid, false) != SPELL_CAST_OK)
            return false;
        ++stealths;
        Note(bot, bot->getClass() == CLASS_ROGUE ? "STEALTH" : "PROWL");
        return true;
    }

    uint32 Hash(uint32 a, uint32 salt)
    {
        uint32 h = a * 2654435761u ^ (salt * 0x9E3779B9u + 0x5bd1e995u);
        h ^= h >> 15; h *= 0x85EBCA6Bu; h ^= h >> 13; h *= 0xC2B2AE35u; h ^= h >> 16;
        return h;
    }

    struct Style
    {
        uint8 opener;      // rogue/druid habit: 0 stun (Cheap Shot/Pounce), 1 sneaky (Garrote/Ravage from behind), 2 burst (Ambush), 3 patient (Sap, then open)
        float defHp;       // uses defensives below this health %
        float healHp;      // hybrids heal below this
        float killHp;      // locks the target down below this
        bool burstEarly;   // pops burst cooldowns at the start (else saves them for the kill)
        uint32 seed;
    };

    Style StyleOf(Player* bot)
    {
        uint32 g = bot->GetGUID().GetCounter();
        bool pvp = Amdwow::BotLife::PersonalityOf(bot) == Amdwow::BotLife::PERS_PVP;
        Style st;
        if (AmdwowDuelLabNeutral(bot))
        {
            uint32 fight = bot->duel ? uint32(bot->duel->StartTime) : 0u;
            st.seed = 10;          // middle of "seed % 7" (3) and "seed % 3" (1)
            st.opener = 4;         // none, see PlanOpener
            st.defHp = 38.f;
            st.healHp = PlayerbotAI::IsHeal(bot, true) ? 65.f : 50.f;
            st.killHp = 47.f;
            st.burstEarly = Hash(g ^ fight, 5) % 2 == 0;
            return st;
        }
        st.seed = g;
        st.opener = uint8(Hash(g, 1) % 4);
        st.defHp = 28.f + float(Hash(g, 2) % 20) + (pvp ? 5.f : 0.f);   // 28-52 %
        st.healHp = 40.f + float(Hash(g, 3) % 22);                         // 40-61 %
        if (PlayerbotAI::IsHeal(bot, true))                                // healer specs heal earlier (55-76 %), it is their job
            st.healHp += 15.f;
        st.killHp = 35.f + float(Hash(g, 4) % 25);                         // 35-59 %
        st.burstEarly = Hash(g, 5) % 100 < (pvp ? 60u : 40u);
        return st;
    }

    enum ChoiceSalt : uint32 { CH_GET_OUT = 20, CH_BURST_CONTROL, CH_KICK_WAIT, CH_WRATH, CH_KIDNEY_POINTS, CH_KICK, CH_BURST_NOW, CH_LEAVE_BLOCK, CH_BLADESTORM, CH_DISARM, CH_OVERPOWER, CH_ICE_LANCE,
        CH_TYPHOON, CH_STUN_STRIKE, CH_WYVERN, CH_CLEANSE_DOT, CH_EARLY_STUN, CH_SHOUT, CH_REGENERATION, CH_STARFIRE, CH_RUSH, CH_HAMSTRING, CH_DANCE, CH_STING, CH_ELE_SETUP, CH_RIP, CH_STEADY, CH_MIND_BLAST, CH_SHIELD_FIRST = 60 };
    bool Judges(Player* bot, ChoiceSalt salt, int32 lean)
    {
        constexpr uint64 DRAW_MS = 12000;
        constexpr uint32 HABIT = 15, LUCK = 10;
        uint32 const g = bot->GetGUID().GetCounter();
        if (!AmdwowDuelLabNeutral(bot))
            lean += int32(Hash(g, salt) % (2 * HABIT + 1)) - int32(HABIT);
        uint32 const when = uint32(NowMs() / DRAW_MS) + (bot->duel ? uint32(bot->duel->StartTime) : 0u);
        lean += int32(Hash(g ^ Hash(when, salt), salt + 1000u) % (2 * LUCK + 1)) - int32(LUCK);
        return lean > 0;
    }

    char const* OPENER_NAMES[2][4] = { { "cheap shot", "garrote", "ambush", "cheap shot" }, { "pounce", "ravage", "ravage", "pounce" } };

    bool CasterClass(Unit* t)
    {
        Player* p = t->ToPlayer();
        if (!p) return false;
        switch (p->getClass())
        {
            case CLASS_MAGE: case CLASS_PRIEST: case CLASS_WARLOCK: return true;
            case CLASS_SHAMAN: case CLASS_DRUID: return p->GetShapeshiftForm() == FORM_NONE || p->GetShapeshiftForm() == FORM_MOONKIN || p->GetShapeshiftForm() == FORM_TREE;
            default: return false;
        }
    }

    bool HasDagger(Player* bot)
    {
        Item* mh = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, EQUIPMENT_SLOT_MAINHAND);
        return mh && mh->GetTemplate()->SubClass == ITEM_SUBCLASS_WEAPON_DAGGER;
    }

    // Deadly Throw needs a thrown weapon (DBC subclass mask 0x10000). A player's client refuses it with a bow or gun; this core lets it
    // through for a spell with an aura effect (Player::HasItemFitToSpellRequirements' disarm exception), so the module must check.
    bool HasThrown(Player* bot)
    {
        Item* r = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, EQUIPMENT_SLOT_RANGED);
        return r && r->GetTemplate()->SubClass == ITEM_SUBCLASS_WEAPON_THROWN;
    }

    // picks this fight's opener: the bot's habit, bent by the situation, with a roll on top
    uint8 PlanOpener(Player* bot, Unit* t)
    {
        Style st = StyleOf(bot);
        uint32 w[4] = { 30, 20, 15, 10 };          // stun, sneaky, burst, patient
        if (st.opener < 4) w[st.opener] += 40;      // the habit
        if (CasterClass(t)) w[1] += 25;             // silence a caster (Garrote) / pounce it
        else w[0] += 20;                            // stun a melee
        if (t->GetHealthPct() < 60.f) w[2] += 35;   // big hit on a hurt target
        if (bot->getClass() == CLASS_ROGUE && !HasDagger(bot)) w[2] = 0;   // Ambush needs a dagger
        if (bot->getClass() != CLASS_ROGUE || t->IsInCombat()) w[3] = 0;   // Sap only an unaware target
        uint32 sum = w[0] + w[1] + w[2] + w[3], r = urand(0, sum - 1);
        for (uint8 i = 0; i < 4; ++i)
        {
            if (r < w[i]) return i;
            r -= w[i];
        }
        return 0;
    }

    uint32 OpenerId(Player* bot, PlayerbotAI* ai, Unit* t, uint8 plan)
    {
        bool behind = !t->HasInArc(float(M_PI), bot);
        bool rogue = bot->getClass() == CLASS_ROGUE;
        char const* want = OPENER_NAMES[rogue ? 0 : 1][plan];
        bool needBehind = plan == 1 || plan == 2;
        auto stunProof = [&](uint32 id)
        {
            SpellInfo const* osi = id ? sSpellMgr->GetSpellInfo(id) : nullptr;
            return osi && !t->IsImmunedToSpell(osi);
        };
        if (!needBehind || behind)
            if (uint32 id = SpellId(ai, want); Ready(bot, id) && stunProof(id))
                return id;
        // fallbacks in a sensible order
        static char const* const rogueFb[] = { "cheap shot", "garrote", "ambush", "sinister strike" };
        static char const* const druidFb[] = { "pounce", "ravage", "shred", "claw" };
        char const* const* list = rogue ? rogueFb : druidFb;
        for (int i = 0; i < 4; ++i)
        {
            if ((i == 1 || i == 2) && !behind)
                continue;
            uint32 id = SpellId(ai, list[i]);
            if (Ready(bot, id) && stunProof(id))
                return id;
        }
        return 0;
    }

    bool IsRandomBot(Player* p) { return p && sRandomPlayerbotMgr.IsRandomBot(p); }

    // outside duels: never where playerbots may not fight players (its PvP-prohibited zones), like its own attack code
    bool PvpAllowed(Player* bot, Unit* t)
    {
        return !sPlayerbotAIConfig.IsPvpProhibited(bot->GetZoneId(), bot->GetAreaId())
            && !sPlayerbotAIConfig.IsPvpProhibited(t->GetZoneId(), t->GetAreaId());
    }

    // Outside a duel: the bot attacks a player, but nothing has landed yet, so there is no PvP combat (the core starts it with the first hit, a caster's
    // whole first cast is before it). The kit and the holds on the stock presses count from here on, as in a duel from go. 30 yd, as the rule "no
    // dawdling outside duels". Not for a rogue or cat that can still open from stealth: that has its own way in. Setting botpvp_open_first, 0 = off.
    bool OpensOnPlayer(Player* bot)
    {
        constexpr float OPEN_YD = 30.f;
        if (!cfg.scope || !cfg.openFirst || bot->duel || bot->IsMounted() || Stealthed(bot) || bot->GetCombatManager().HasPvPCombat())
            return false;
        Unit* v = bot->GetVictim();
        if (!v || !v->IsPlayer() || !v->IsAlive() || !v->IsInMap(bot) || bot->GetDistance(v) > OPEN_YD || !bot->IsValidAttackTarget(v)
            || !bot->CanSeeOrDetect(v) || !PvpAllowed(bot, v))
            return false;
        if (OpensStealthed(bot) && !bot->IsInCombat())
            return false;
        Player* m = RealMaster(bot);
        return !m || GroupEngaged(bot, m, v);
    }

    enum KitRole : uint8 { K_INT, K_STUN, K_INCAP, K_FEAR, K_ROOT, K_SNARE, K_DEF, K_BURST, K_HEAL, K_IHEAL, K_PURGE, K_CLEANSE, K_FREE, K_COUNT };
    enum KitFlag : uint32
    {
        KF_SELF = 1,        // cast on itself
        KF_MELEE = 2,       // target in melee range
        KF_BREAKS = 4,      // breaks on damage: only to make a window (heal/reset) or on a second attacker
        KF_CP = 8,          // needs 3+ combo points
        KF_PB = 16,         // point blank (target within 8 yd), cast on itself
        KF_GROUND = 32,     // ground-targeted at the target
        KF_ANTIMELEE = 64,  // defensive against melee
        KF_ANTICAST = 128,  // defensive against casters
        KF_LAST = 256,      // last resort (health < 20 %; 35 % for Divine Shield, Lay on Hands, Desperate Prayer)
        KF_CAT = 512, KF_BEAR = 1024, KF_NOFORM = 2048,   // druid forms
        KF_FROZEN = 4096,   // target frozen (Deep Freeze)
        KF_RANGE = 8192,    // target 8-30 yd away (Death Grip)
        KF_IMMUNE = 16384,  // only on a target in Ice Block / Divine Shield / Hand of Protection (Mass Dispel, Shattering Throw)
        KF_ANTIFEAR = 32768, // fear protection, cast before the fear against fear classes (Fear Ward, Tremor Totem)
        KF_MAGICDMG = 65536, // only in a pass that asks for it (magic damage on the bot): no use against CC casts or melee (Anti-Magic Zone)
        KF_MELEEONLY = 131072, // works only against melee swings (Retaliation, Evasion): never cast with no melee attacker on the bot
        KF_CRITICAL = 262144, // emergency button: only below KIT_CRITICAL_HP % health (Last Stand)
    };
    constexpr float KIT_CRITICAL_HP = 35.f;
    struct KitSpell { uint8 cls; char const* name; uint8 role; uint32 flags; };
    KitSpell const KIT[] = {
        // warrior
        { CLASS_WARRIOR, "pummel", K_INT, KF_MELEE }, { CLASS_WARRIOR, "shield bash", K_INT, KF_MELEE },
        { CLASS_WARRIOR, "heroic throw", K_INT, 0 },   // only with Gag Order (TryKit)
        { CLASS_WARRIOR, "concussion blow", K_STUN, KF_MELEE }, { CLASS_WARRIOR, "shockwave", K_STUN, KF_PB },
        { CLASS_WARRIOR, "intimidating shout", K_FEAR, KF_BREAKS }, { CLASS_WARRIOR, "hamstring", K_SNARE, KF_MELEE },
        { CLASS_WARRIOR, "piercing howl", K_SNARE, KF_PB }, { CLASS_WARRIOR, "disarm", K_STUN, KF_MELEE },
        { CLASS_WARRIOR, "shield wall", K_DEF, KF_SELF }, { CLASS_WARRIOR, "last stand", K_DEF, KF_SELF | KF_CRITICAL },
        { CLASS_WARRIOR, "enraged regeneration", K_DEF, KF_SELF }, { CLASS_WARRIOR, "spell reflection", K_DEF, KF_SELF | KF_ANTICAST },
        { CLASS_WARRIOR, "recklessness", K_BURST, KF_SELF }, { CLASS_WARRIOR, "death wish", K_BURST, KF_SELF },
        { CLASS_WARRIOR, "bladestorm", K_BURST, KF_SELF | KF_PB },
        // paladin
        { CLASS_PALADIN, "hammer of justice", K_STUN, 0 }, { CLASS_PALADIN, "repentance", K_INCAP, KF_BREAKS },
        { CLASS_PALADIN, "divine shield", K_DEF, KF_SELF | KF_LAST }, { CLASS_PALADIN, "divine protection", K_DEF, KF_SELF },
        { CLASS_PALADIN, "hand of protection", K_DEF, KF_SELF | KF_ANTIMELEE | KF_LAST }, { CLASS_PALADIN, "avenging wrath", K_BURST, KF_SELF },
        { CLASS_PALADIN, "lay on hands", K_IHEAL, KF_SELF | KF_LAST }, { CLASS_PALADIN, "holy shock", K_IHEAL, KF_SELF },
        { CLASS_PALADIN, "flash of light", K_HEAL, KF_SELF }, { CLASS_PALADIN, "holy light", K_HEAL, KF_SELF },
        // hunter
        { CLASS_HUNTER, "silencing shot", K_INT, 0 }, { CLASS_HUNTER, "scatter shot", K_INCAP, KF_BREAKS },
        { CLASS_HUNTER, "wyvern sting", K_INCAP, KF_BREAKS }, { CLASS_HUNTER, "intimidation", K_STUN, 0 },
        { CLASS_HUNTER, "concussive shot", K_SNARE, 0 }, { CLASS_HUNTER, "wing clip", K_SNARE, KF_MELEE },
        { CLASS_HUNTER, "deterrence", K_DEF, KF_SELF | KF_ANTIMELEE }, { CLASS_HUNTER, "bestial wrath", K_BURST, KF_SELF },
        { CLASS_HUNTER, "rapid fire", K_BURST, KF_SELF },
        // rogue (Cheap Shot / Garrote / Sap come from the stealth opener)
        { CLASS_ROGUE, "kick", K_INT, KF_MELEE }, { CLASS_ROGUE, "kidney shot", K_STUN, KF_MELEE | KF_CP },
        { CLASS_ROGUE, "gouge", K_INCAP, KF_MELEE | KF_BREAKS }, { CLASS_ROGUE, "blind", K_INCAP, KF_BREAKS },
        { CLASS_ROGUE, "dismantle", K_STUN, KF_MELEE },
        { CLASS_ROGUE, "vanish", K_DEF, KF_SELF | KF_LAST }, { CLASS_ROGUE, "cloak of shadows", K_DEF, KF_SELF | KF_ANTICAST },
        { CLASS_ROGUE, "evasion", K_DEF, KF_SELF | KF_ANTIMELEE | KF_MELEEONLY },
        { CLASS_ROGUE, "adrenaline rush", K_BURST, KF_SELF }, { CLASS_ROGUE, "killing spree", K_BURST, KF_SELF },
        { CLASS_ROGUE, "cold blood", K_BURST, KF_SELF }, { CLASS_ROGUE, "shadow dance", K_BURST, KF_SELF },
        // priest
        { CLASS_PRIEST, "silence", K_INT, 0 }, { CLASS_PRIEST, "psychic scream", K_FEAR, KF_PB | KF_BREAKS },
        { CLASS_PRIEST, "psychic horror", K_STUN, 0 },
        { CLASS_PRIEST, "pain suppression", K_DEF, KF_SELF }, { CLASS_PRIEST, "dispersion", K_DEF, KF_SELF },
        { CLASS_PRIEST, "shadowfiend", K_BURST, 0 }, { CLASS_PRIEST, "power infusion", K_BURST, KF_SELF },
        { CLASS_PRIEST, "power word: shield", K_IHEAL, KF_SELF }, { CLASS_PRIEST, "penance", K_IHEAL, KF_SELF },
        { CLASS_PRIEST, "desperate prayer", K_IHEAL, KF_SELF | KF_LAST },
        { CLASS_PRIEST, "flash heal", K_HEAL, KF_SELF }, { CLASS_PRIEST, "greater heal", K_HEAL, KF_SELF },
        // shaman
        { CLASS_SHAMAN, "wind shear", K_INT, 0 }, { CLASS_SHAMAN, "hex", K_INCAP, KF_BREAKS },
        { CLASS_SHAMAN, "frost shock", K_SNARE, 0 }, { CLASS_SHAMAN, "earthbind totem", K_SNARE, KF_SELF | KF_PB },
        { CLASS_SHAMAN, "thunderstorm", K_ROOT, KF_PB },
        { CLASS_SHAMAN, "shamanistic rage", K_DEF, KF_SELF },
        { CLASS_SHAMAN, "elemental mastery", K_BURST, KF_SELF }, { CLASS_SHAMAN, "feral spirit", K_BURST, KF_SELF },
        { CLASS_SHAMAN, "riptide", K_IHEAL, KF_SELF }, { CLASS_SHAMAN, "lesser healing wave", K_HEAL, KF_SELF },
        { CLASS_SHAMAN, "healing wave", K_HEAL, KF_SELF },
        // mage
        { CLASS_MAGE, "counterspell", K_INT, 0 }, { CLASS_MAGE, "polymorph", K_INCAP, KF_BREAKS },
        { CLASS_MAGE, "dragon's breath", K_INCAP, KF_PB | KF_BREAKS }, { CLASS_MAGE, "deep freeze", K_STUN, KF_FROZEN },
        { CLASS_MAGE, "frost nova", K_ROOT, KF_PB }, { CLASS_MAGE, "cone of cold", K_SNARE, KF_PB }, { CLASS_MAGE, "slow", K_SNARE, 0 },
        { CLASS_MAGE, "ice block", K_DEF, KF_SELF | KF_LAST }, { CLASS_MAGE, "ice barrier", K_DEF, KF_SELF },
        { CLASS_MAGE, "mana shield", K_DEF, KF_SELF },
        { CLASS_MAGE, "icy veins", K_BURST, KF_SELF }, { CLASS_MAGE, "arcane power", K_BURST, KF_SELF },
        { CLASS_MAGE, "combustion", K_BURST, KF_SELF }, { CLASS_MAGE, "presence of mind", K_BURST, KF_SELF },
        { CLASS_MAGE, "mirror image", K_BURST, KF_SELF }, { CLASS_MAGE, "summon water elemental", K_BURST, KF_SELF },
        // warlock
        { CLASS_WARLOCK, "death coil", K_FEAR, 0 }, { CLASS_WARLOCK, "fear", K_FEAR, KF_BREAKS },
        { CLASS_WARLOCK, "howl of terror", K_FEAR, KF_PB | KF_BREAKS }, { CLASS_WARLOCK, "shadowfury", K_STUN, KF_GROUND },
        { CLASS_WARLOCK, "shadowflame", K_SNARE, KF_PB },   // the guides' slow/peel on a melee in front (WT-A, WT-D, IV-A, IV-D); stock casts it only in the 3+ enemies strategy
        { CLASS_WARLOCK, "curse of exhaustion", K_SNARE, 0 },
        { CLASS_WARLOCK, "shadow ward", K_DEF, KF_SELF },
        { CLASS_WARLOCK, "metamorphosis", K_BURST, KF_SELF }, { CLASS_WARLOCK, "demonic empowerment", K_BURST, KF_SELF },
        { CLASS_WARLOCK, "drain life", K_HEAL, 0 },
        // druid
        { CLASS_DRUID, "bash", K_STUN, KF_MELEE | KF_BEAR }, { CLASS_DRUID, "maim", K_STUN, KF_MELEE | KF_CAT | KF_CP },
        { CLASS_DRUID, "cyclone", K_INCAP, KF_NOFORM }, { CLASS_DRUID, "entangling roots", K_ROOT, KF_NOFORM },
        { CLASS_DRUID, "typhoon", K_SNARE, KF_PB | KF_NOFORM },
        { CLASS_DRUID, "barkskin", K_DEF, KF_SELF }, { CLASS_DRUID, "survival instincts", K_DEF, KF_SELF },
        { CLASS_DRUID, "frenzied regeneration", K_DEF, KF_SELF | KF_BEAR },
        { CLASS_DRUID, "berserk", K_BURST, KF_SELF }, { CLASS_DRUID, "tiger's fury", K_BURST, KF_SELF | KF_CAT },
        { CLASS_DRUID, "starfall", K_BURST, KF_SELF | KF_NOFORM }, { CLASS_DRUID, "force of nature", K_BURST, KF_GROUND | KF_NOFORM },
        { CLASS_DRUID, "swiftmend", K_IHEAL, KF_SELF | KF_NOFORM }, { CLASS_DRUID, "rejuvenation", K_IHEAL, KF_SELF | KF_NOFORM },
        { CLASS_DRUID, "regrowth", K_HEAL, KF_SELF | KF_NOFORM }, { CLASS_DRUID, "nourish", K_HEAL, KF_SELF | KF_NOFORM },
        { CLASS_DRUID, "healing touch", K_HEAL, KF_SELF | KF_NOFORM },
        { 0, "arcane torrent", K_INT, KF_PB }, { 0, "war stomp", K_STUN, KF_PB }, { 0, "berserking", K_BURST, KF_SELF },
        { 0, "blood fury", K_BURST, KF_SELF }, { 0, "stoneform", K_CLEANSE, KF_SELF }, { 0, "escape artist", K_FREE, KF_SELF },
        { 0, "gift of the naaru", K_IHEAL, KF_SELF }, { 0, "shadowmeld", K_DEF, KF_SELF | KF_LAST },
        // death knight
        { CLASS_DEATH_KNIGHT, "mind freeze", K_INT, KF_MELEE }, { CLASS_DEATH_KNIGHT, "strangulate", K_INT, 0 },
        { CLASS_DEATH_KNIGHT, "hungering cold", K_INCAP, KF_PB | KF_BREAKS }, { CLASS_DEATH_KNIGHT, "chains of ice", K_SNARE, 0 },
        { CLASS_DEATH_KNIGHT, "death grip", K_SNARE, KF_RANGE }, 
        { CLASS_DEATH_KNIGHT, "icebound fortitude", K_DEF, KF_SELF }, { CLASS_DEATH_KNIGHT, "anti-magic shell", K_DEF, KF_SELF | KF_ANTICAST },
        { CLASS_DEATH_KNIGHT, "anti-magic zone", K_DEF, KF_SELF | KF_MAGICDMG | KF_LAST },
        { CLASS_DEATH_KNIGHT, "lichborne", K_DEF, KF_SELF | KF_ANTICAST }, { CLASS_DEATH_KNIGHT, "vampiric blood", K_DEF, KF_SELF },
        { CLASS_DEATH_KNIGHT, "rune tap", K_IHEAL, KF_SELF }, { CLASS_DEATH_KNIGHT, "death pact", K_IHEAL, KF_SELF | KF_LAST },
        { CLASS_DEATH_KNIGHT, "summon gargoyle", K_BURST, 0 }, { CLASS_DEATH_KNIGHT, "unbreakable armor", K_BURST, KF_SELF },
        { CLASS_DEATH_KNIGHT, "dancing rune weapon", K_BURST, 0 }, { CLASS_DEATH_KNIGHT, "empower rune weapon", K_BURST, KF_SELF },
        { CLASS_WARRIOR, "shattering throw", K_PURGE, KF_IMMUNE }, { CLASS_WARRIOR, "retaliation", K_DEF, KF_SELF | KF_ANTIMELEE | KF_MELEEONLY },
        { CLASS_WARRIOR, "sweeping strikes", K_BURST, KF_SELF },
        { CLASS_PALADIN, "hand of freedom", K_FREE, KF_SELF }, { CLASS_PALADIN, "cleanse", K_CLEANSE, KF_SELF },
        { CLASS_PALADIN, "avenger's shield", K_INT, 0 }, { CLASS_PALADIN, "aura mastery", K_DEF, KF_SELF },
        // Divine Favor as a K_BURST row went out at the start of a fight at full
        // health, wasting its 2 min cooldown. IV-H: "best used in a situation where you need a lot of
        // healing quickly", with Holy Shock when an ally is about to die. K_DEF fires when health is falling (the bot's defHp), the
        // next heal then crits.
        { CLASS_PALADIN, "sacred shield", K_IHEAL, KF_SELF }, { CLASS_PALADIN, "divine favor", K_DEF, KF_SELF },
        { CLASS_HUNTER, "freezing trap", K_INCAP, KF_PB | KF_BREAKS }, { CLASS_HUNTER, "frost trap", K_SNARE, KF_PB },
        { CLASS_HUNTER, "master's call", K_FREE, KF_SELF }, { CLASS_HUNTER, "tranquilizing shot", K_PURGE, 0 },
        { CLASS_HUNTER, "readiness", K_BURST, KF_SELF }, { CLASS_HUNTER, "kill command", K_BURST, KF_SELF },
        { CLASS_ROGUE, "preparation", K_DEF, KF_SELF | KF_LAST }, { CLASS_ROGUE, "shiv", K_SNARE, KF_MELEE },
        { CLASS_PRIEST, "dispel magic", K_PURGE, 0 }, { CLASS_PRIEST, "dispel magic", K_CLEANSE, KF_SELF },
        { CLASS_PRIEST, "mass dispel", K_PURGE, KF_IMMUNE | KF_GROUND }, { CLASS_PRIEST, "fear ward", K_DEF, KF_SELF | KF_ANTIFEAR },
        { CLASS_PRIEST, "guardian spirit", K_DEF, KF_SELF | KF_LAST }, { CLASS_PRIEST, "inner focus", K_BURST, KF_SELF },
        { CLASS_PRIEST, "abolish disease", K_CLEANSE, KF_SELF },
        { CLASS_SHAMAN, "purge", K_PURGE, 0 }, { CLASS_SHAMAN, "cleanse spirit", K_CLEANSE, KF_SELF }, { CLASS_SHAMAN, "cure toxins", K_CLEANSE, KF_SELF },
        { CLASS_SHAMAN, "grounding totem", K_DEF, KF_SELF | KF_ANTICAST }, { CLASS_SHAMAN, "tremor totem", K_DEF, KF_SELF | KF_ANTIFEAR },
        { CLASS_SHAMAN, "bloodlust", K_BURST, KF_SELF }, { CLASS_SHAMAN, "heroism", K_BURST, KF_SELF },
        { CLASS_SHAMAN, "nature's swiftness", K_IHEAL, KF_SELF }, { CLASS_SHAMAN, "earth shield", K_IHEAL, KF_SELF },
        { CLASS_SHAMAN, "tidal force", K_IHEAL, KF_SELF },   // Restoration talent 55198, off the global cooldown: the panic macro Tidal Force + Nature's Swiftness + Healing Wave (WT-RESTO)
        { CLASS_MAGE, "spellsteal", K_PURGE, 0 }, { CLASS_MAGE, "remove curse", K_CLEANSE, KF_SELF },
        { CLASS_MAGE, "invisibility", K_DEF, KF_SELF | KF_LAST }, { CLASS_MAGE, "cold snap", K_DEF, KF_SELF | KF_LAST },
        { CLASS_MAGE, "blast wave", K_SNARE, KF_PB },
        { CLASS_WARLOCK, "demonic circle: teleport", K_DEF, KF_SELF | KF_ANTIMELEE },
        { CLASS_DRUID, "nature's grasp", K_DEF, KF_SELF | KF_ANTIMELEE }, { CLASS_DRUID, "remove curse", K_CLEANSE, KF_SELF | KF_NOFORM },
        { CLASS_DRUID, "abolish poison", K_CLEANSE, KF_SELF | KF_NOFORM }, { CLASS_DRUID, "nature's swiftness", K_IHEAL, KF_SELF | KF_NOFORM },
        { CLASS_DRUID, "lifebloom", K_IHEAL, KF_SELF | KF_NOFORM }, { CLASS_DRUID, "wild growth", K_IHEAL, KF_SELF | KF_NOFORM },
        { CLASS_DEATH_KNIGHT, "bone shield", K_DEF, KF_SELF }, { CLASS_DEATH_KNIGHT, "hysteria", K_BURST, KF_SELF },
        { CLASS_DEATH_KNIGHT, "mark of blood", K_DEF, 0 },
        // Scare Beast (the stock "cc" strategy wants a second enemy). Warcraft Tavern
        // PvP Marksmanship: "Useful against other hunters' pets, druids, and shamans. Use it on a druid in bear or cat form, or on a shaman
        // in ghost wolf form". The core's own check refuses it on a target that is no beast at that moment. Last row: the rows before it
        // keep their per-bot order.
        { CLASS_HUNTER, "scare beast", K_FEAR, KF_BREAKS },
    };
    char const* const ROLE_NAMES[] = { "INTERRUPT", "STUN", "INCAP", "FEAR", "ROOT", "SNARE", "DEFENSIVE", "BURST", "HEAL", "HEAL",
                                       "PURGE", "CLEANSE", "FREEDOM" };
    uint32 kitCasts[K_COUNT] = {};
    std::map<uint32, uint32> kitDryRejects;   // SpellCastResult -> skipped kit casts
    uint32 kitBadTarget = 0;   // offensive kit spells skipped, target not attackable
    std::map<std::string, uint32> kitPre;   // kit spells passed over by a cheap pre-check (reason -> count), see KitPreSkip
    std::mutex kitPreMx;
    void KitPreBump(char const* why) { std::lock_guard l(kitPreMx); ++kitPre[why]; }
    uint32 kitDismounts = 0;                // bots taken off a ground mount to use their kit in a fight
    constexpr uint32 SPELL_SATED = 57724, SPELL_EXHAUSTION_HERO = 57723;   // Bloodlust / Heroism lockouts

    bool HasShield(Player* bot)
    {
        Item* oh = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, EQUIPMENT_SLOT_OFFHAND);
        return oh && oh->GetTemplate()->Class == ITEM_CLASS_ARMOR && oh->GetTemplate()->SubClass == ITEM_SUBCLASS_ARMOR_SHIELD;
    }

    bool SpellNeedsShield(SpellInfo const* si)
    {
        return si->EquippedItemClass == ITEM_CLASS_ARMOR && (si->EquippedItemSubClassMask & (1u << ITEM_SUBCLASS_ARMOR_SHIELD)) != 0;
    }

    constexpr uint32 SPELL_DEMONIC_CIRCLE_TELEPORT = 48020;
    bool CircleTeleportGains(Player* bot, Unit* t)
    {
        GameObject* circle = bot->GetGameObject(48018);
        if (!circle || !t)
            return true;   // no circle / no enemy known: the normal checks refuse the cast
        if (!t->IsWithinLOSInMap(circle))
            return true;
        if (circle->GetDistance(t) - bot->GetDistance(t) >= 12.f)
            return true;
        return (bot->HasAuraType(SPELL_AURA_MOD_ROOT) || bot->HasAuraType(SPELL_AURA_MOD_DECREASE_SPEED)) && bot->GetDistance(circle) >= 15.f;
    }

    bool NoSpellsFoe(Unit* t)
    {
        Player* p = t ? t->ToPlayer() : nullptr;
        return p && (p->getClass() == CLASS_WARRIOR || p->getClass() == CLASS_ROGUE);
    }
    // a harmful periodic damage effect of a school Cloak of Shadows removes (not physical) is on the bot
    bool HasMagicDotOn(Player* bot)
    {
        for (auto const& [id, app] : bot->GetAppliedAuras())
        {
            Aura const* a = app->GetBase();
            SpellInfo const* si = a->GetSpellInfo();
            if (app->IsPositive() || a->GetCasterGUID() == bot->GetGUID() || !(si->GetSchoolMask() & SPELL_SCHOOL_MASK_MAGIC))
                continue;
            if (si->HasAura(SPELL_AURA_PERIODIC_DAMAGE) || si->HasAura(SPELL_AURA_PERIODIC_LEECH) || si->HasAura(SPELL_AURA_PERIODIC_DAMAGE_PERCENT))
                return true;
        }
        return false;
    }
    // a bleed on the bot: its next tick ends Stealth again, and Cloak of Shadows does not take it off
    bool HasBleedOn(Player* bot)
    {
        for (auto const& [id, app] : bot->GetAppliedAuras())
        {
            SpellInfo const* si = app->GetBase()->GetSpellInfo();
            if (!app->IsPositive() && !(si->GetSchoolMask() & SPELL_SCHOOL_MASK_MAGIC) && si->HasAura(SPELL_AURA_PERIODIC_DAMAGE))
                return true;
        }
        return false;
    }
    bool MeleeHittingBot(Player* bot, Unit* t, bool playersOnly = false)
    {
        auto melee = [bot, playersOnly](Unit* u)
        {
            if (!u || !u->IsAlive() || !u->IsWithinMeleeRange(bot))
                return false;
            Player* p = u->ToPlayer();
            // Retaliation against a warlock whose ranged demon stands next to the bot is wasted: a creature must be swinging at the bot
            return p ? PlayerbotAI::IsMelee(p) : !playersOnly && u->HasUnitState(UNIT_STATE_MELEE_ATTACKING) && u->GetVictim() == bot;
        };
        if (t && t->GetVictim() == bot && melee(t))
            return true;
        for (Unit* a : bot->getAttackers())
            if (melee(a))
                return true;
        return false;
    }

    char const* KitPreSkip(Player* bot, SpellInfo const* si, Unit* castT)
    {
        // Shadowflame slows only with Glyph of Shadowflame (aura 63310 -> 63311); the PvP warlock builds carry it
        if ((si->Id == 47897 || si->Id == 61290) && !bot->HasAura(63310))
            return "no Glyph of Shadowflame";
        if (si->Id == SPELL_DEMONIC_CIRCLE_TELEPORT && !CircleTeleportGains(bot, castT))
            return "circle no gain";
        if (si->GetFirstRankSpell()->Id == 16188 && bot->getClass() == CLASS_SHAMAN && bot->GetHealthPct() >= 35.f)
            return "Nature's Swiftness kept for an emergency";
        if (si->GetFirstRankSpell()->Id == 55198 && bot->getClass() == CLASS_SHAMAN && bot->GetHealthPct() >= 35.f)
            return "Tidal Force kept for an emergency";
        if ((si->PreventionType & SPELL_PREVENTION_TYPE_SILENCE) && (bot->HasUnitFlag(UNIT_FLAG_SILENCED) || bot->HasAuraType(SPELL_AURA_MOD_SILENCE)))
            return "silenced";
        if (!si->IsPassive() && bot->IsNonMeleeSpellCast(false, true, true))
            return "casting";   // Recklessness 105: something else is being cast
        if (si->CheckShapeshift(bot->GetShapeshiftForm()) == SPELL_FAILED_NOT_SHAPESHIFT)
            return "form";      // Renew / Lifebloom in Shadowform or a feral form (the self-heal modes leave the form first), Shadowmeld
        if (si->ExcludeCasterAuraSpell && bot->HasAura(si->ExcludeCasterAuraSpell))
            return "caster aura";   // Presence of Mind under Arcane Power
        if (castT && si->ExcludeTargetAuraSpell && castT->HasAura(si->ExcludeTargetAuraSpell))
            return "target aura";   // Power Word: Shield under Weakened Soul
        if (!bot->HasItemFitToSpellRequirements(si) || (SpellNeedsShield(si) && !HasShield(bot)))
            return "equipment";   // shield/weapon the spell needs (Shield Bash, Spell Reflection, Shield Wall on a 2H warrior): a real shield, also while disarmed
        // Recklessness within 10 s of Enraged Regeneration fails although the
        // CanCastSpell test exists: the dry cast answers ONLY_SHAPESHIFT first for a warrior in the wrong stance, the dance is cast, and the real
        // cast then meets Spell::CheckCast's own-mechanic immunity (Spell.cpp:6275-6283, same test as the CanCastSpell hunk). Asked here, before the dance.
        if (si->IsSelfCast() && si->Mechanic && !si->HasAttribute(SPELL_ATTR0_CU_BYPASS_MECHANIC_IMMUNITY) &&
            bot->m_spellImmune[IMMUNITY_MECHANIC].count(si->Mechanic) > 0)
            return "own mechanic immune";
        if ((si->Id == 32182 || si->Id == 2825) && (bot->HasAura(SPELL_SATED) || bot->HasAura(SPELL_EXHAUSTION_HERO)))
            return "sated";     // Heroism / Bloodlust while Sated or Exhausted
        if (si->PowerType == POWER_RUNIC_POWER && si->ManaCost && bot->GetPower(POWER_RUNIC_POWER) < uint32(si->ManaCost))
            return "runic power";   // Anti-Magic Shell 20 RP
        if (si->PowerType == POWER_RUNE && si->RuneCostID)
            if (SpellRuneCostEntry const* rc = sSpellRuneCostStore.LookupEntry(si->RuneCostID))
            {
                // same indexing as Spell::CheckRuneCost: RuneCost[i] per RuneType i, death runes fill any gap
                int32 need[RUNE_DEATH] = { int32(rc->RuneCost[0]), int32(rc->RuneCost[1]), int32(rc->RuneCost[2]) };
                int32 death = 0;
                for (uint8 i = 0; i < MAX_RUNES; ++i)
                    if (bot->GetRuneCooldown(i) == 0)
                    {
                        RuneType r = bot->GetCurrentRune(i);
                        if (r == RUNE_DEATH) ++death;
                        else if (r < RUNE_DEATH && need[r] > 0) --need[r];
                    }
                if (std::max(0, need[0]) + std::max(0, need[1]) + std::max(0, need[2]) > death)
                    return "runes";   // Vampiric Blood: no blood rune up
            }
        return nullptr;
    }
    // the test Spell::prepare makes before it lets a cast start: a cast time or a channel that the movement
    // interrupts, while the bot moves; a channel that allows actions while channelling (and has no cast time) is let through
    bool KitNeedsStand(Player* bot, SpellInfo const* si)
    {
        if (!bot->isMoving() || !(si->InterruptFlags & SPELL_INTERRUPT_FLAG_MOVEMENT))
            return false;
        bool timed = si->CalcCastTime(bot) > 0;
        return timed || (si->IsChanneled() && !si->IsActionAllowedChannel());
    }
    std::mutex kitBadTargetWhyLock;
    std::map<std::string, uint32> kitBadTargetWhy;   // BAD_TARGETS of a kit dry cast -> which CheckCast stage refused (world thread only)
    std::map<std::pair<uint32, uint32>, uint32> kitDrySpells;   // (spell id, SpellCastResult) -> skipped kit casts (world thread only)

    uint32 WarriorDanceStance(Player* bot, SpellInfo const* si)
    {
        if (bot->getClass() != CLASS_WARRIOR || bot->GetPower(POWER_RAGE) < 100 || !si->Stances)
            return 0;
        bool shield = HasShield(bot);
        if (!bot->HasItemFitToSpellRequirements(si) || (SpellNeedsShield(si) && !shield))   // see SpellNeedsShield
            return 0;
        auto allowed = [si](ShapeshiftForm f) { return (si->Stances & (1u << (f - 1))) != 0; };
        uint32 stance = 0;
        if (shield && allowed(FORM_DEFENSIVESTANCE))
            stance = 71;
        else if (allowed(FORM_BATTLESTANCE))
            stance = 2457;
        else if (allowed(FORM_BERSERKERSTANCE))
            stance = 2458;
        else if (allowed(FORM_DEFENSIVESTANCE))
            stance = 71;
        if (stance == 2458 && shield && si->HasEffect(SPELL_EFFECT_INTERRUPT_CAST))
            return 0;
        return stance && Ready(bot, stance) ? stance : 0;
    }

    bool HasPowerFor(Player* bot, SpellInfo const* si)
    {
        if (!PlayerbotAI::BotHasDkPowerFor(bot, si))
            return false;
        if ((si->PowerType == POWER_RAGE || si->PowerType == POWER_ENERGY || si->PowerType == POWER_MANA) && !bot->GetCommandStatus(CHEAT_POWER))
        {
            int32 cost = si->CalcPowerCost(bot, si->GetSchoolMask());
            if (cost > 0 && int32(bot->GetPower(Powers(si->PowerType))) < cost)
                return false;
        }
        return true;
    }

    bool MagicWastedOn(Player const* bot, Unit* target, SpellInfo const* si);   // defined below

    bool IntoDefense(Player* bot, SpellInfo const* si, Unit* target);
    bool ImmuneToAll(Player* bot, SpellInfo const* si, Unit* target);
    bool AreaControlWasted(Player* bot, SpellInfo const* si);
    bool DisarmTakesWeapon(Player* tp, SpellInfo const* si);   // both below
    bool ShieldDoubled(Player* bot, Unit* foe, uint32 id);
    bool EvasionIdle(Player* bot, Unit* foe);
    bool BaitHeld(Player* bot, SpellInfo const* si, Unit* target);   // Spell Reflection, Grounding Totem; below
    bool ShieldStopsMagic(Player const* bot, SpellInfo const* si, Unit* t, uint32 id);   // Cloak of Shadows, Anti-Magic Shell
    bool LandsAfterImmunity(Player const* bot, SpellInfo const* si, Unit* t);   // the cast ends after the target's immunity, defined with ImmuneLeftMs
    bool CannotBeAvoided(SpellInfo const* si)   // see Unavoidable below
    {
        return si->DmgClass != SPELL_DAMAGE_CLASS_MELEE || si->HasAttribute(SPELL_ATTR0_NO_ACTIVE_DEFENSE)
            || (si->HasAttribute(SPELL_ATTR7_NO_ATTACK_DODGE) && si->HasAttribute(SPELL_ATTR7_NO_ATTACK_PARRY));
    }
    // How many of 100 main-hand hits get past this player's dodge and parry: a plain swing, or an ability that can be avoided. The core's own
    // rule (Unit::RollMeleeOutcomeAgainst, Unit::MeleeSpellHitResult): nothing is dodged or parried from behind, by a controlled target
    // or by one that casts. The expertise setting decides how far the two differ (amdwow_damage.cpp, dmg_pvp_expertise_*; at the stock
    // values they are equal). Misses are left out. faced = as if the target stood free and facing the bot, wherever it is now.
    float MeleeLands(Player const* bot, Unit* t, bool ability, bool faced = false)
    {
        if (!faced && (!t->HasInArc(float(M_PI), bot) || t->HasUnitState(UNIT_STATE_CONTROLLED) || t->IsNonMeleeSpellCast(false, false, true)))
            return 100.f;
        float expertise = AmdwowExpertisePct(bot, t, BASE_ATTACK, ability);
        return std::max(0.f, 100.f - std::max(0.f, t->GetUnitDodgeChance() - expertise) - std::max(0.f, t->GetUnitParryChance() - expertise));
    }
    constexpr float STRIKE_POOR = 50.f;
    float StrikeLine(Player const* bot)
    {
        return bot->getClass() == CLASS_ROGUE ? 20.f : 90.f;
    }
    bool SwingBetter(Player const* bot, Unit* t, SpellInfo const* si)
    {
        constexpr float NEXT_SWING_GAIN = 1.3f;
        return t && t->IsPlayer() && si->HasAttribute(SPELL_ATTR0_ON_NEXT_SWING_NO_DAMAGE) && !CannotBeAvoided(si)
            && MeleeLands(bot, t, true) * NEXT_SWING_GAIN < MeleeLands(bot, t, false);
    }
    bool SureButtonReady(Player* bot, Unit* t);   // defined after JukeHeld
    constexpr float FB_KILL_HP = 40.f;
    constexpr float INSTANT_KILL_HP = 6.f;
    constexpr float DEATH_STRIKE_HP = 55.f;
    bool RuneKeptForDeathStrike(Player* bot, Unit* t, SpellInfo const* si)
    {
        constexpr uint32 ICY_TOUCH = 45477, PLAGUE_STRIKE = 45462, DEATH_STRIKE = 49924, FROST_FEVER = 55095, BLOOD_PLAGUE = 55078, DEATH_STRIKE_WAIT_MS = 3000;
        uint32 first = si->GetFirstRankSpell()->Id;
        if (bot->getClass() != CLASS_DEATH_KNIGHT || (first != ICY_TOUCH && first != PLAGUE_STRIKE) || !bot->HasSpell(DEATH_STRIKE)
            || AiFactory::GetPlayerSpecTab(bot) == 1 || bot->GetHealthPct() >= DEATH_STRIKE_HP || !bot->IsWithinMeleeRange(t)
            || !bot->GetWeaponForAttack(BASE_ATTACK, true) || MeleeLands(bot, t, true) < STRIKE_POOR
            || !t->HasAura(first == ICY_TOUCH ? FROST_FEVER : BLOOD_PLAGUE, bot->GetGUID()))
            return false;
        int32 frost = 0, unholy = 0, death = 0;
        for (uint8 i = 0; i < MAX_RUNES; ++i)
            if (bot->GetRuneCooldown(i) <= DEATH_STRIKE_WAIT_MS)
            {
                RuneType rune = bot->GetCurrentRune(i);
                frost += rune == RUNE_FROST;
                unholy += rune == RUNE_UNHOLY;
                death += rune == RUNE_DEATH;
            }
        auto pays = [&] { return (frost < 1) + (unholy < 1) <= death; };
        if (!pays())
            return false;
        int32& own = first == ICY_TOUCH ? frost : unholy;
        --(own ? own : death);
        return !pays();
    }
    SpellInfo const* SureButton(Player* bot, PlayerbotAI* ai, Unit* t, char const* name);   // defined after SureButtons
    // The Blood rune of a Frost death knight goes to Blood Boil once one of its diseases is on the player, also while strikes land: armor takes 75 % off
    // Blood Strike and nothing off Blood Boil. Measured in duels, damage a press in reach: 550,000 against 188,000. The Death rune that Blood
    // Strike leaves behind (Blood of the North) doesn't make up for it: an Icy Touch from it does about as much as the second Blood Boil. Not into
    // Anti-Magic Shell or Cloak of Shadows: Blood Boil is cast on the bot itself, so its own cast check doesn't see them. Unholy and Blood aren't
    // changed: there the difference is within the luck of these duels, and the guides have Blood Strike and Heart Strike.
    bool BloodBoilFirst(Player* bot, Unit* t)
    {
        constexpr uint32 FROST_FEVER = 55095, BLOOD_PLAGUE = 55078;
        if (bot->getClass() != CLASS_DEATH_KNIGHT || AiFactory::GetPlayerSpecTab(bot) != 1 || !t->IsPlayer() || bot->HasUnitFlag(UNIT_FLAG_SILENCED)
            || (!t->HasAura(FROST_FEVER, bot->GetGUID()) && !t->HasAura(BLOOD_PLAGUE, bot->GetGUID())))
            return false;
        return SureButton(bot, GET_PLAYERBOT_AI(bot), t, "blood boil") != nullptr;
    }
    // A strike that is mostly dodged or parried waits for the class's buttons that can't be (SureButtons). Asked by every cast: stock rotation, kit and
    // the module's own rules, so no earlier rule can take the global cooldown from the sure button. The line and the sizes: StrikeLine.
    //   Death knight  the sure buttons cost the same runes and power, so the strikes wait even while no rune is ready. Plague Strike stays: nothing
    //                 else uses an Unholy rune alone. Not while magic can't be used or can't get through.
    //   Rogue         Shiv has no cooldown, so the strikes wait for its energy too.
    // Left as they are: Hammer of the Righteous (386,000 a press although 77 % is avoided, measured in duels) and the cat, which has no
    // sure damage button.
    bool StrikeDodged(Player* bot, Unit* t, SpellInfo const* si)
    {
        constexpr uint32 ICY_TOUCH = 45477, SHIV = 5938;
        if (!t || !t->IsPlayer() || !si)
            return false;
        if (RuneKeptForDeathStrike(bot, t, si))
            return true;
        bool strike = false;
        switch (si->GetFirstRankSpell()->Id)
        {
            case 45902: case 55050: case 49998: case 49020: case 55090: case 49143:   // Blood, Heart, Death, Obliterate, Scourge, Frost Strike
                strike = bot->getClass() == CLASS_DEATH_KNIGHT;
                break;
            case 12294: case 23881: case 1680: case 20243: case 6572:                 // Mortal Strike, Bloodthirst, Whirlwind, Devastate, Revenge
            case 5308: case 772: case 1715: case 12809:                               // Execute, Rend, Hamstring, Concussion Blow
                strike = bot->getClass() == CLASS_WARRIOR;
                break;
            case 1329: case 16511: case 1752: case 14278:                             // Mutilate, Hemorrhage, Sinister Strike, Ghostly Strike
                strike = bot->getClass() == CLASS_ROGUE;
                break;
            case 35395: case 53385:                                                   // Crusader Strike, Divine Storm
                strike = bot->getClass() == CLASS_PALADIN;
                break;
            case 17364: case 60103:                                                   // Stormstrike, Lava Lash
                strike = bot->getClass() == CLASS_SHAMAN;
                break;
            default:
                break;
        }
        uint32 first = si->GetFirstRankSpell()->Id;
        bool other = (first == 49998 && AiFactory::GetPlayerSpecTab(bot) != 1) || first == 1715 || first == 772 || first == 12809;
        if (!strike || (MeleeLands(bot, t, true) >= (other ? STRIKE_POOR : StrikeLine(bot)) && !(first == 45902 && BloodBoilFirst(bot, t))))
            return false;
        if (bot->getClass() == CLASS_DEATH_KNIGHT)
        {
            SpellInfo const* icy = sSpellMgr->GetSpellInfo(ICY_TOUCH);
            return !bot->HasUnitFlag(UNIT_FLAG_SILENCED) && !IntoDefense(bot, icy, t) && !MagicWastedOn(bot, t, icy);   // the tests DryCast refuses Icy Touch by
        }
        if (bot->getClass() == CLASS_ROGUE)
            return bot->HasSpell(SHIV) && bot->haveOffhandWeapon();
        return SureButtonReady(bot, t);
    }

    constexpr int32 IMMUNE_END_MARGIN_MS = 100;   // see LandsAfterImmunity

    // Same lifetime as PlayerbotAI::CanCastSpell: a heap Spell, target set before CheckCast, deleted right after; nothing of it is kept.
    bool DanceHolds(Player* bot, Unit* t, SpellInfo const* si);   // Shadow Dance: the smaller buttons wait (below DancePools)
    SpellCastResult DryCast(Player* bot, SpellInfo const* si, Unit* t, bool ground, bool ignoreGcd = false)
    {
        if (!t)   // spell_dk_death_grip dereferences GetExplTargetUnit() without a null check
            return SPELL_FAILED_BAD_TARGETS;
        if (!ground && t != bot && MagicWastedOn(bot, t, si))
        {
            KitPreBump("magic wasted (DryCast)");
            return SPELL_FAILED_BAD_TARGETS;
        }
        if (!ground && (t == bot ? AreaControlWasted(bot, si) : IntoDefense(bot, si, t)))
        {
            KitPreBump("into a defence (DryCast)");
            return SPELL_FAILED_BAD_TARGETS;
        }
        if (!ground && StrikeDodged(bot, t, si))
        {
            KitPreBump("strike mostly dodged (DryCast)");
            return SPELL_FAILED_BAD_TARGETS;
        }
        if (!ground && BaitHeld(bot, si, t))
        {
            KitPreBump("into a Spell Reflection or Grounding Totem (DryCast)");
            return SPELL_FAILED_BAD_TARGETS;
        }
        if (DanceHolds(bot, t, si))
        {
            KitPreBump("waits for Shadow Dance's strikes (DryCast)");
            return SPELL_FAILED_BAD_TARGETS;
        }
        // TRIGGERED_IGNORE_POWER_AND_REAGENT_COST as in PlayerbotAI::CanCastSpell: CheckPower would apply spell mods and use up
        // charges (e.g. a DK's Freezing Fog); the real cast checks power anyway
        // ignoreGcd: asks "castable apart from the global cooldown" (CheckCast skips its GCD test with TRIGGERED_IGNORE_GCD)
        Spell* spell = new Spell(bot, si, ignoreGcd ? TriggerCastFlags(TRIGGERED_IGNORE_POWER_AND_REAGENT_COST | TRIGGERED_IGNORE_GCD) : TRIGGERED_IGNORE_POWER_AND_REAGENT_COST);
        if (ground)
            spell->m_targets.SetDst(t->GetPositionX(), t->GetPositionY(), t->GetPositionZ(), t->GetOrientation());
        else
            spell->m_targets.SetUnitTarget(t);
        // The spell SCRIPTS' CheckCast
        // handlers are loaded only in Spell::prepare (LoadScripts(); Spell::CheckCast reaches CallScriptCheckCastHandlers
        // with an empty list otherwise), so without this the dry check never runs them - spell_hun_masters_call::DoCheckCast (pet stunned / feared)
        // would be invisible to it. Load them here exactly as prepare does.
        spell->LoadScripts();
        SpellCastResult r = spell->CheckCast(true);
        delete spell;
        if (r == SPELL_CAST_OK && !HasPowerFor(bot, si))
            r = SPELL_FAILED_NO_POWER;
        return r;
    }

    bool IntoDefense(Player* bot, SpellInfo const* si, Unit* target)
    {
        if (!target || target == bot || !si || si->IsPositive() || si->IsPassive() || !target->GetCharmerOrOwnerPlayerOrPlayerItself() || !bot->IsHostileTo(target)
            || si->Id == 64382 || si->HasAttribute(SPELL_ATTR0_NO_IMMUNITIES))
            return false;
        for (SpellEffectInfo const& e : si->Effects)
            if (e.Effect == SPELL_EFFECT_DISPEL)
                return false;
        uint32 sm = si->GetSchoolMask();
        bool attack = si->DmgClass == SPELL_DAMAGE_CLASS_MELEE || si->DmgClass == SPELL_DAMAGE_CLASS_RANGED;
        return (attack && target->HasAura(19263)) || ((sm & SPELL_SCHOOL_MASK_MAGIC) && ShieldStopsMagic(bot, si, target, SPELL_CLOAK)) || (target->IsImmunedToDamage(SpellSchoolMask(sm)) && !LandsAfterImmunity(bot, si, target))
            || ImmuneToAll(bot, si, target);
    }

    bool ImmuneToAll(Player* bot, SpellInfo const* si, Unit* target)
    {
        if (!target->IsImmunedToSpell(si, bot))
            return false;
        int32 const cast = int32(si->CalcCastTime(bot));
        int32 left = 0;
        for (AuraType type : { SPELL_AURA_SCHOOL_IMMUNITY, SPELL_AURA_DAMAGE_IMMUNITY, SPELL_AURA_MECHANIC_IMMUNITY, SPELL_AURA_MECHANIC_IMMUNITY_MASK,
            SPELL_AURA_EFFECT_IMMUNITY, SPELL_AURA_STATE_IMMUNITY, SPELL_AURA_DISPEL_IMMUNITY })
            for (AuraEffect const* e : target->GetAuraEffectsByType(type))
                left = std::max(left, e->GetBase()->GetDuration() < 0 ? 60000 : e->GetBase()->GetDuration());
        return !left || cast < left + IMMUNE_END_MARGIN_MS;
    }

    // The same for a control cast around the bot itself (Frost Nova, Howl of Terror, Psychic Scream): the opponent takes nothing, and no other enemy is on it
    bool AreaControlWasted(Player* bot, SpellInfo const* si)
    {
        constexpr uint32 HARD = (1u << MECHANIC_FEAR) | (1u << MECHANIC_ROOT) | (1u << MECHANIC_STUN) | (1u << MECHANIC_HORROR) | (1u << MECHANIC_DISORIENTED);
        Unit* foe = bot->duel ? bot->duel->Opponent : bot->GetVictim();
        if (!foe || !foe->IsPlayer() || si->IsPositive() || !si->IsAffectingArea() || !(si->GetAllEffectsMechanicMask() & HARD)
            || !(MagicWastedOn(bot, foe, si) || ImmuneToAll(bot, si, foe)))
            return false;
        for (Unit* a : bot->getAttackers())
            if (a != foe && bot->IsWithinDistInMap(a, 10.f))
                return false;
        return true;
    }

    // DryCast followed by the cast, for the module's casts that were gated by Ready() alone (Ready() knows known / cooldown / GCD / silence only:
    // no power, no range, no equipment, no stance). True = the cast went out.
    bool CastDry(Player* bot, Unit* at, uint32 id)
    {
        SpellInfo const* si = id ? sSpellMgr->GetSpellInfo(id) : nullptr;
        return si && at && !KitNeedsStand(bot, si) && Ready(bot, id) && DryCast(bot, si, at, false) == SPELL_CAST_OK && bot->CastSpell(at, id, false) == SPELL_CAST_OK;
    }

    bool JukeHeld(Player* bot, SpellInfo const* si, Unit* target);   // counterplay to enemy interrupts (below Controlled)
    bool CastLikelyCut(Player* bot, Unit* t, SpellInfo const* si = nullptr);
    bool WrathBeatsTicks(Player* bot, Unit* target);
    bool MindBlastFirst(Player* bot, Unit* t, uint32 first);
    bool ManaBurnDue(Player* bot, Unit* t);
    bool PowerUp(Player* p);
    bool InterruptWaiting(Player* bot);   // true while JukeHeld is holding cast-time spells back (below JukeHeld)
    void JukeFakeTick(Player* bot);
    void JukeDodgeTick(Player* bot);
    uint32 OwnInterruptReady(Player* bot, Unit* t);

    // A target under Aura Mastery's Concentration Aura (64364: mechanic immunity 26 interrupt + 9 silence, 6 s) shrugs off every kick; the
    // cooldown is still spent. Asked per effect: Wind Shear has a second (threat) effect, so IsImmunedToSpell alone answers false for it.
    bool InterruptImmune(Unit* t, SpellInfo const* si)
    {
        if (!si)
            return false;
        if (t->IsImmunedToSpell(si))
            return true;
        for (uint8 i = 0; i < MAX_SPELL_EFFECTS; ++i)
            if (si->Effects[i].Effect == SPELL_EFFECT_INTERRUPT_CAST && t->IsImmunedToSpellEffect(si, i))
                return true;
        return false;
    }

    bool MagicWastedOn(Player const* bot, Unit* target, SpellInfo const* si)
    {
        if (!target || !si || !target->IsPlayer() || si->IsPositive() || (si->GetSchoolMask() & SPELL_SCHOOL_MASK_NORMAL) || si->HasEffect(SPELL_EFFECT_DISPEL))
            return false;
        // deflect works only from the victim's front arc and not while the victim is stunned (AC Object.cpp:3676-3683, Unit.cpp:3460-3467)
        bool deflect = target->HasAuraType(SPELL_AURA_DEFLECT_SPELLS) && !target->HasUnitState(UNIT_STATE_STUNNED)
            && (target->HasInArc(M_PI, bot) || target->HasIgnoreHitDirectionAura());
        return ShieldStopsMagic(bot, si, target, SPELL_CLOAK) || ShieldStopsMagic(bot, si, target, 48707) || deflect || (target->IsImmunedToSchool(si->GetSchoolMask()) && !LandsAfterImmunity(bot, si, target));
    }

    bool ShatterWasted(Player* bot, Unit* t, uint32 id)
    {
        SpellInfo const* si = id ? sSpellMgr->GetSpellInfo(id) : nullptr;
        return !si || MagicWastedOn(bot, t, si) || t->IsImmunedToSpell(si);
    }

    bool SeducedByOwnPet(Player* bot, Unit* t, SpellInfo const* si);   // defined with the warlock demon rules below
    bool BreaksOnHit(Unit* u);
    bool ImmuneTarget(Player const* bot, Unit* t);
    bool MagePolyOpenerDue(Player* bot, Unit* t);

    bool ArcanePowerEarly(Player* bot, Unit* foe)
    {
        if (!foe || !foe->IsAlive())
            return false;
        if (bot->HasUnitFlag(UNIT_FLAG_SILENCED) || MagePolyOpenerDue(bot, foe) || BreaksOnHit(foe) || ImmuneTarget(bot, foe)
            || foe->HasAura(31224) || foe->HasAura(48707) || !bot->IsWithinLOSInMap(foe))
            return true;
        return bot->HasSpell(31589) && foe->IsPlayer() && !PlayerbotAI::IsMelee(foe->ToPlayer()) && !foe->HasAura(31589)
            && bot->GetDistance(foe) < 30.f;
    }

    constexpr uint32 UA_TICKS_PCT = 750, VT_TICKS_PCT = 200;   // rough measurements; Vampiric Touch see WeakButtonHeld
    bool TicksUnder(Player* bot, uint32 first, uint32 pct)
    {
        SpellInfo const* si = sSpellMgr->GetSpellInfo(KnownRank(bot, first));
        return si && AmdwowSpellTickPct(bot, si) < pct;
    }

    bool WarlockWeakCast(Player* bot, uint32 first, Unit* t)
    {
        if (bot->getClass() != CLASS_WARLOCK || !t || !PlayerbotAI::IsPlayerSide(t))
            return false;
        if (first == 689 || first == 1120)   // Drain Life, Drain Soul
            return true;
        Player const* foe = t->ToPlayer();
        bool const dispels = foe && (foe->getClass() == CLASS_PRIEST || foe->getClass() == CLASS_PALADIN || foe->getClass() == CLASS_WARLOCK);
        if (first == 30108 && foe && !dispels && TicksUnder(bot, first, UA_TICKS_PCT))
            return true;
        // on the move it stays: an instant that costs no cast, and with Corruption held Destruction has only its curse to press
        return first == 172 && !dispels && !bot->isMoving() && AiFactory::GetPlayerSpecTab(bot) == 2;   // Corruption, Destruction
    }

    bool CastWhy(Player* bot, Unit* tgt, uint32 id, char const* what, St& s)
    {
        auto why = [&](std::string const& r)
        {
            uint64 now = NowMs();
            if (now < s.nextWhy)
                return;
            s.nextWhy = now + 2000;
            Note(bot, Acore::StringFormat("WHY NOT {}: {}", what, r));
        };
        SpellInfo const* si = id ? sSpellMgr->GetSpellInfo(id) : nullptr;
        if (!si)
            return why(Acore::StringFormat("no spell for id {}", id)), false;
        if (!bot->HasSpell(id))
            return why(Acore::StringFormat("spell {} not known", id)), false;
        if (tgt && !si->IsPositive() && SeducedByOwnPet(bot, tgt, si))
            return why("target is in our Seduction"), false;
        if (WarlockWeakCast(bot, sSpellMgr->GetFirstSpellInChain(id), tgt) || StrikeDodged(bot, tgt, si))
            return false;   // silent: the lists below name them as later choices
        if (bot->GetSpellHistory()->HasCooldown(id) || bot->GetSpellHistory()->HasGlobalCooldown(si) || bot->IsNonMeleeSpellCast(false, true, true))
            return false;
        if (bot->HasPlayerFlag(PLAYER_ALLOW_ONLY_ABILITY))
            return why("only abilities allowed (Bladestorm-like state)"), false;
        if (JukeHeld(bot, si, tgt))
            return why("enemy interrupt ready and in reach: waiting (juke)"), false;
        if (id == 12042 && ArcanePowerEarly(bot, bot->duel ? bot->duel->Opponent : bot->GetVictim()))
            return why("Arcane Power: no damage can follow yet"), false;
        if (tgt != bot && MagicWastedOn(bot, tgt, si))
            return why("target under Anti-Magic Shell / deflect / Cloak / school immunity: waiting"), false;
        // CheckCast does not test movement (only Spell::prepare does), so a cast time spell of a walking bot passes the dry check and fails as
        // "moving". Refused here, the caller goes on to an instant.
        if (KitNeedsStand(bot, si))
            return why("cast time while moving"), false;
        if (SpellCastResult r = DryCast(bot, si, tgt, false); r != SPELL_CAST_OK)
            return why(Acore::StringFormat("CheckCast result {}", uint32(r))), false;
        if (SpellCastResult r = bot->CastSpell(tgt, id, false); r != SPELL_CAST_OK)
            return why(Acore::StringFormat("CastSpell result {}", uint32(r))), false;
        return true;
    }

    void TurnNow(Player* bot, float angle)
    {
        bot->SetOrientation(Position::NormalizeOrientation(angle));
        if (!bot->IsRooted() && bot->movespline->Finalized())
            bot->SendMovementFlagUpdate(true);
    }

    void FaceNow(Player* bot, WorldObject* t)
    {
        if (!t || t == bot || bot->HasInArc(float(M_PI), t))
            return;
        TurnNow(bot, bot->GetAngle(t));
    }

    // damage ends this control. Hex has no "taken damage" interrupt flag, it ends on a proc of the damage instead (Spell.dbc 51514: interrupt flags
    // 0x80000, Polymorph 0x80002), so the core's test does not see it and the shaman broke most of its own Hexes.
    bool HexSpell(SpellInfo const* si) { return si->Mechanic == MECHANIC_POLYMORPH && !(si->AuraInterruptFlags & AURA_INTERRUPT_FLAG_TAKE_DAMAGE) && si->ProcFlags; }
    // Hungering Cold (Spell.dbc 51209: stun, interrupt flags 0, one charge that any damage taken uses up; the core script spares only disease ticks) has the
    // same gap: the death knight's own white swing would end it. Read from the data, so any stun built this way counts.
    bool StunEndsOnDamage(SpellInfo const* si)
    {
        return si->HasAura(SPELL_AURA_MOD_STUN) && !(si->AuraInterruptFlags & AURA_INTERRUPT_FLAG_TAKE_DAMAGE) && (si->ProcFlags & PROC_FLAG_TAKEN_DAMAGE) && si->ProcCharges == 1;
    }
    bool EndsOnHit(SpellInfo const* si)
    {
        return si->Mechanic != MECHANIC_FEAR && ((si->AuraInterruptFlags & AURA_INTERRUPT_FLAG_TAKE_DAMAGE) || HexSpell(si) || StunEndsOnDamage(si));
    }
    bool BreaksOnHit(Unit* u)
    {
        for (AuraType type : { SPELL_AURA_MOD_STUN, SPELL_AURA_MOD_CONFUSE, SPELL_AURA_MOD_FEAR, SPELL_AURA_MOD_ROOT, SPELL_AURA_TRANSFORM })
            for (AuraEffect const* e : u->GetAuraEffectsByType(type))
                if (EndsOnHit(e->GetSpellInfo()))
                    return true;
        return false;
    }
    // ---- area damage beside an enemy in a control that damage breaks
    // A player doesn't break a friend's sheep. One check for every class: amdwow_botpvp_spell refuses the cast of a bot or of its pet, whoever asked for it
    // (stock rotation, kit, a rule of this module or the pet itself), so CanCastSpell and DryCast say no as well and the bot takes another button.
    // Stock playerbots has nothing like it: it only leaves a polymorphed unit alone as a target.

    // How long the longest control on u that damage ends still lasts, in ms; 0 = none. Roots don't count, players hit a rooted enemy.
    int32 BreakableControlLeft(Unit* u)
    {
        int32 left = 0;
        for (AuraType type : { SPELL_AURA_MOD_STUN, SPELL_AURA_MOD_CONFUSE, SPELL_AURA_TRANSFORM })
            for (AuraEffect const* e : u->GetAuraEffectsByType(type))
                if (EndsOnHit(e->GetSpellInfo()))
                    left = std::max(left, e->GetBase()->GetDuration() < 0 ? std::numeric_limits<int32>::max() : e->GetBase()->GetDuration());
        return left;
    }

    // Where a spell deals area damage: around which spot, how far, and only in front of the caster or all around.
    struct DamageArea { Position at; float yd; bool front; };
    // Read from the spell's own effects and from what it triggers (Whirlwind's off hand, a channel's ticks, a trap's explosion, a totem's pulse). Only the
    // damage that a script of the core deals has to be named here.
    void DamageAreas(Unit* caster, SpellInfo const* si, Unit* target, Position const* dst, std::vector<DamageArea>& out, uint8 depth = 0)
    {
        constexpr uint8 MAX_DEPTH = 3;
        if (!si || depth > MAX_DEPTH)
            return;
        Position const onTarget = target ? target->GetPosition() : caster->GetPosition();
        Position const onSpot = dst ? *dst : onTarget;
        switch (sSpellMgr->GetFirstSpellInChain(si->Id))
        {
            case 27243:   // Seed of Corruption (27285)
                out.push_back({ onTarget, 15.f, false });
                return;
            case 43265:   // Death and Decay (52212)
                out.push_back({ onSpot, 10.f, false });
                return;
            case 48505:   // Starfall (50286)
                out.push_back({ caster->GetPosition(), 30.f, false });
                return;
            case 50842:   // Pestilence: the diseases it spreads tick
            case 49158:   // Corpse Explosion (50444)
                out.push_back({ onTarget, 10.f, false });
                return;
            case 1535:    // Fire Nova: around the fire totem (8349)
                if (Creature* totem = caster->m_SummonSlot[SUMMON_SLOT_TOTEM_FIRE] ? caster->GetMap()->GetCreature(caster->m_SummonSlot[SUMMON_SLOT_TOTEM_FIRE]) : nullptr)
                    out.push_back({ totem->GetPosition(), 10.f, false });
                return;
            case 51690:   // Killing Spree
                out.push_back({ caster->GetPosition(), 10.f, false });
                return;
            case 12328:   // Sweeping Strikes, Blade Flurry: the extra hit of every swing
            case 13877:
                out.push_back({ caster->GetPosition(), 8.f, false });
                return;
            default:
                break;
        }
        for (SpellEffectInfo const& e : si->GetEffects())
        {
            if (!e.IsEffect())
                continue;
            bool damage = false;
            switch (e.Effect)
            {
                case SPELL_EFFECT_SCHOOL_DAMAGE: case SPELL_EFFECT_HEALTH_LEECH: case SPELL_EFFECT_WEAPON_DAMAGE: case SPELL_EFFECT_WEAPON_DAMAGE_NOSCHOOL:
                case SPELL_EFFECT_WEAPON_PERCENT_DAMAGE: case SPELL_EFFECT_NORMALIZED_WEAPON_DMG:
                    damage = true;
                    break;
                case SPELL_EFFECT_APPLY_AURA: case SPELL_EFFECT_PERSISTENT_AREA_AURA: case SPELL_EFFECT_APPLY_AREA_AURA_ENEMY:
                    damage = e.ApplyAuraName == SPELL_AURA_PERIODIC_DAMAGE || e.ApplyAuraName == SPELL_AURA_PERIODIC_LEECH
                        || e.ApplyAuraName == SPELL_AURA_PERIODIC_DAMAGE_PERCENT;
                    if (e.ApplyAuraName == SPELL_AURA_PERIODIC_TRIGGER_SPELL || e.ApplyAuraName == SPELL_AURA_PERIODIC_TRIGGER_SPELL_WITH_VALUE)
                        DamageAreas(caster, sSpellMgr->GetSpellInfo(e.TriggerSpell), target, dst, out, depth + 1);
                    break;
                case SPELL_EFFECT_TRIGGER_SPELL: case SPELL_EFFECT_TRIGGER_MISSILE: case SPELL_EFFECT_TRIGGER_SPELL_WITH_VALUE:
                case SPELL_EFFECT_TRIGGER_MISSILE_SPELL_WITH_VALUE:
                    DamageAreas(caster, sSpellMgr->GetSpellInfo(e.TriggerSpell), target, dst, out, depth + 1);
                    break;
                case SPELL_EFFECT_SUMMON_OBJECT_SLOT1: case SPELL_EFFECT_SUMMON_OBJECT_SLOT2: case SPELL_EFFECT_SUMMON_OBJECT_SLOT3:
                case SPELL_EFFECT_SUMMON_OBJECT_SLOT4:   // a hunter's trap lies at the hunter's feet
                    if (GameObjectTemplate const* go = sObjectMgr->GetGameObjectTemplate(e.MiscValue); go && go->type == GAMEOBJECT_TYPE_TRAP)
                        DamageAreas(caster, sSpellMgr->GetSpellInfo(go->trap.spellId), nullptr, nullptr, out, depth + 1);
                    break;
                case SPELL_EFFECT_SUMMON:
                    if (CreatureTemplate const* c = sObjectMgr->GetCreatureTemplate(e.MiscValue); c && c->type == CREATURE_TYPE_TOTEM)
                        for (uint32 id : c->spells)
                            if (id)
                                DamageAreas(caster, sSpellMgr->GetSpellInfo(id), nullptr, nullptr, out, depth + 1);
                    break;
                default:
                    break;
            }
            if (!damage)
                continue;
            if (e.IsTargetingArea() || e.Effect == SPELL_EFFECT_PERSISTENT_AREA_AURA || e.Effect == SPELL_EFFECT_APPLY_AREA_AURA_ENEMY)
            {
                SpellTargetReferenceTypes const ref = e.TargetA.GetReferenceType();
                bool const channel = e.TargetA.GetSelectionCategory() == TARGET_SELECT_CATEGORY_CHANNEL;   // the spot or unit the channel is on
                Position const at = ref == TARGET_REFERENCE_TYPE_CASTER && !channel ? caster->GetPosition() : ref == TARGET_REFERENCE_TYPE_TARGET ? onTarget : onSpot;
                out.push_back({ at, e.CalcRadius(caster), e.TargetA.GetSelectionCategory() == TARGET_SELECT_CATEGORY_CONE });
            }
            else if (e.ChainTarget > 1)
            {
                bool const weapon = si->DmgClass == SPELL_DAMAGE_CLASS_MELEE || si->DmgClass == SPELL_DAMAGE_CLASS_RANGED;
                float const jump = si->JumpDistance > 0.f ? si->JumpDistance : si->DmgClass == SPELL_DAMAGE_CLASS_RANGED ? 7.5f : 10.f;
                out.push_back({ onTarget, jump, weapon });
            }
        }
    }

    // Would this spell's area damage reach an enemy whose control it ends? `castMs` later: a control that is over by then isn't broken.
    bool AreaBreaksControl(Unit* caster, SpellInfo const* si, Unit* target, Position const* dst, int32 castMs = 0)
    {
        constexpr float MARGIN_YD = 2.f;
        std::vector<DamageArea> areas;
        DamageAreas(caster, si, target, dst, areas);
        for (DamageArea const& a : areas)
        {
            float const yd = a.yd + MARGIN_YD, look = caster->GetDistance(a.at) + caster->GetCombatReach() + yd;
            std::list<Unit*> nearOne;
            Acore::AnyUnfriendlyUnitInObjectRangeCheck check(caster, caster, look);
            Acore::UnitListSearcher<Acore::AnyUnfriendlyUnitInObjectRangeCheck> searcher(caster, nearOne, check);
            Cell::VisitObjects(caster, searcher, look);
            float const facing = target && target != caster ? caster->GetAngle(target) : caster->GetOrientation();
            for (Unit* u : nearOne)
            {
                if (u->GetDistance(a.at) > yd || (a.front && std::cos(caster->GetAngle(u) - facing) < 0.f))
                    continue;
                if (BreakableControlLeft(u) > castMs && caster->IsValidAttackTarget(u))
                    return true;
            }
        }
        return false;
    }

    // Calls `f` for the bot and every member of its group near it, until `f` says true.
    template <typename F>
    bool AnyOfUs(Player* bot, F const& f)
    {
        if (f(bot))
            return true;
        if (Group* g = bot->GetGroup())
            for (GroupReference* r = g->GetFirstMember(); r; r = r->next())
                if (Player* m = r->GetSource(); m && m != bot && m->IsAlive() && m->IsInMap(bot) && bot->IsWithinDist(m, sPlayerbotAIConfig.SightDistance) && f(m))
                    return true;
        return false;
    }

    // Is this enemy player in the fight with the bot or its group: the bot's own target, or in PvP combat with one of them and aiming at him, or at a friend
    // who does so himself (a healer, he takes over the combat of the one he heals)? Combat alone isn't enough, a splash puts everybody in combat for 5 s; the
    // victim alone isn't either, only a swing or shot sets it, a caster has a selected target.
    bool FightsUs(Player* bot, Player* x)
    {
        auto aims = [bot](Player* p)
        {
            return AnyOfUs(bot, [p](Player* m)
                { return m->GetCombatManager().GetPvPCombatRefs().count(p->GetGUID()) && (p->GetVictim() == m || p->GetTarget() == m->GetGUID()); });
        };
        if (x == bot->GetVictim() || aims(x))
            return true;
        Player* helped = ObjectAccessor::GetPlayer(*x, x->GetTarget());
        return helped && helped != x && bot->IsValidAttackTarget(helped) && aims(helped)
            && AnyOfUs(bot, [x](Player* m) { return m->GetCombatManager().GetPvPCombatRefs().count(x->GetGUID()) != 0; });
    }

    // How long an enemy's Spell Reflection still lasts, 0 = none. With Improved Spell Reflection (every Protection warrior of ours) the warrior's own aura
    // 23920 is replaced at once by the group's 59725, so a rule that asked for 23920 alone never saw one.
    uint32 ReflectionLeftMs(Unit const* u)
    {
        int32 left = 0;
        for (uint32 id : { 23920u, 59725u })
            if (Aura const* a = u->GetAura(id))
                left = std::max(left, a->GetDuration());
        return uint32(left);
    }

    // What the core lets a reflection send back (Spell::Spell, m_canReflect). Penance, for one, never comes back.
    bool Reflectable(SpellInfo const* si)
    {
        return si->DmgClass == SPELL_DAMAGE_CLASS_MAGIC && !si->HasAttribute(SPELL_ATTR0_IS_ABILITY) && !si->HasAttribute(SPELL_ATTR1_NO_REFLECTION)
            && !si->HasAttribute(SPELL_ATTR0_NO_IMMUNITIES) && !si->IsPassive() && (!si->IsPositive() || si->HasEffect(SPELL_EFFECT_DISPEL));
    }

    std::mutex baitLock;
    std::unordered_map<uint32, uint64> baitSince;   // bot guid low -> first try into a Grounding Totem, ms

    bool BaitHeld(Player* bot, SpellInfo const* si, Unit* target)
    {
        if (!target || target == bot || si->IsPositive() || si->IsPassive() || !target->IsPlayer() || !bot->IsHostileTo(target)
            || (si->DmgClass != SPELL_DAMAGE_CLASS_MAGIC && si->DmgClass != SPELL_DAMAGE_CLASS_NONE && !si->CanBeRedirectedBySpellMagnet()))
            return false;
        uint32 const ccm = (1u << MECHANIC_STUN) | (1u << MECHANIC_FEAR) | (1u << MECHANIC_POLYMORPH) | (1u << MECHANIC_SILENCE)
            | (1u << MECHANIC_INTERRUPT) | (1u << MECHANIC_ROOT) | (1u << MECHANIC_DISORIENTED) | (1u << MECHANIC_HORROR)
            | (1u << MECHANIC_CHARM) | (1u << MECHANIC_SLEEP) | (1u << MECHANIC_BANISH) | (1u << MECHANIC_FREEZE);
        bool const bait = si->CalcCastTime() == 0 && std::max(si->RecoveryTime, si->CategoryRecoveryTime) <= 10000
            && !(si->GetAllEffectsMechanicMask() & ccm);
        // a reflection ends by itself (5 s at most): the spell goes as soon as its cast ends after it. With the 2.5 s a Wrath came back at 4 s.
        if (uint32 const reflectMs = Reflectable(si) ? ReflectionLeftMs(target) : 0)
        {
            // damage over time is no bait here: the totem dies with it, a reflected Devouring Plague ticks on the priest for its whole time
            bool const lasting = std::any_of(si->Effects.begin(), si->Effects.end(), [](SpellEffectInfo const& e)
                { return e.ApplyAuraName == SPELL_AURA_PERIODIC_DAMAGE || e.ApplyAuraName == SPELL_AURA_PERIODIC_LEECH; });
            return (!bait || lasting) && reflectMs > si->CalcCastTime(bot);
        }
        constexpr uint64 BAIT_MAX_MS = 2500;
        uint32 const key = bot->GetGUID().GetCounter();
        uint64 const now = NowMs();
        ObjectGuid const air = target->m_SummonSlot[SUMMON_SLOT_TOTEM_AIR];
        Creature* totem = air ? target->GetMap()->GetCreature(air) : nullptr;
        std::lock_guard l(baitLock);
        if (!totem || totem->GetEntry() != 5925 || !totem->IsAlive() || !totem->IsWithinDist(target, 30.f))
        {
            baitSince.erase(key);
            return false;
        }
        return si->CanBeRedirectedBySpellMagnet() && !bait && now < baitSince.try_emplace(key, now).first->second + BAIT_MAX_MS;
    }

    bool Controlled(Unit* u)
    {
        return u->HasUnitState(UNIT_STATE_STUNNED | UNIT_STATE_CONFUSED | UNIT_STATE_FLEEING) || u->HasAuraType(SPELL_AURA_MOD_STUN)
            || u->HasAuraType(SPELL_AURA_MOD_FEAR) || u->HasAuraType(SPELL_AURA_MOD_CONFUSE) || u->HasAuraWithMechanic(1 << MECHANIC_SLEEP);
    }

    // A Kidney Shot is off cooldown and would hold this player, so the combo points are not for a damage finisher.
    // Warcraft Tavern, WotLK Subtlety PvP: Kidney Shot "as early as possible"; no guide gives an order for Combat or Assassination (our choice).
    // Here a finisher grows with attack power only, not with the raised weapon damage (measured, % of the enemy's health a
    // press: Eviscerate 0.7, Envenom 2.3, Sinister Strike 3.0), so holding it costs next to nothing, and a player stuns. Cheap Shot has
    // its own diminishing returns group. Not under 25 % health, unless there is a cast to stop: there a last finisher can kill.
    uint32 KidneyShotDue(Player* bot, Unit* t)
    {
        if (bot->getClass() != CLASS_ROGUE || !t || !t->IsPlayer() || (t->GetHealthPct() < 25.f && !t->IsNonMeleeSpellCast(false)))
            return 0;
        uint32 id = KnownRank(bot, 408);
        SpellInfo const* si = id ? sSpellMgr->GetSpellInfo(id) : nullptr;
        if (!si || bot->GetSpellHistory()->HasCooldown(id) || t->IsImmunedToSpell(si)
            || t->GetDiminishing(GetDiminishingReturnsGroupForSpell(si, false)) >= DIMINISHING_LEVEL_3)
            return 0;
        // A full stun is worth more than any finisher (see above). Damage comes into question when the stun is only half as long and the enemy is low.
        if (!t->IsNonMeleeSpellCast(false))
        {
            int32 lean = 40;
            if (t->GetDiminishing(GetDiminishingReturnsGroupForSpell(si, false)) == DIMINISHING_LEVEL_2)
                lean -= 25;
            if (t->GetHealthPct() < 40.f)
                lean -= 20;
            if (bot->GetHealthPct() < 50.f)   // the stun also saves the rogue
                lean += 20;
            if (!Judges(bot, CH_KIDNEY_POINTS, lean))
                return 0;
        }
        return id;
    }

    // Rooted or slowed by somebody else: Stealth slows too
    bool HeldByEnemy(Unit* u)
    {
        for (AuraType type : { SPELL_AURA_MOD_ROOT, SPELL_AURA_MOD_DECREASE_SPEED })
            for (AuraEffect const* e : u->GetAuraEffectsByType(type))
                if (e->GetCasterGUID() != u->GetGUID())
                    return true;
        return false;
    }
    bool Snared(Unit* u) { return u->HasAuraType(SPELL_AURA_MOD_DECREASE_SPEED) || u->HasAuraType(SPELL_AURA_MOD_ROOT); }
    // Rooted, or really slower than a run: a rogue dazed by Typhoon with Sprint on keeps up with a Travel Form
    bool CanBeOutrun(Unit* u) { return u->HasAuraType(SPELL_AURA_MOD_ROOT) || (Snared(u) && u->GetSpeed(MOVE_RUN) < (u->IsPlayer() ? playerBaseMoveSpeed : baseMoveSpeed)[MOVE_RUN]); }
    // Can this player press one of these within `ms`?
    bool ReadyWithin(Player* p, std::initializer_list<uint32> ids, uint32 ms = 0)
    {
        return std::any_of(ids.begin(), ids.end(), [&](uint32 id) { return p->HasSpell(id) && p->GetSpellHistory()->GetRemainingCooldown(id) <= ms; });
    }
    // The leaps that need 8 yd: Intercept, Feral Charge (bear, cat); Charge out of combat, or in combat with Juggernaut or Warbringer.
    // Thunderstorm hands them that distance. Measured: most Thunderstorms on warriors and Feral druids were answered by the leap
    // within 1 s, and those cost the shaman far more health than the rest.
    bool FarLeapWithin(Unit* t, uint32 ms = 0)
    {
        Player* p = t->ToPlayer();
        return p && (ReadyWithin(p, { 20252, 16979, 49376 }, ms)
            || ((!p->IsInCombat() || p->HasAura(64976) || p->HasAura(57499)) && ReadyWithin(p, { 11578 }, ms)));
    }
    // ... and Shadowstep, which works from 0 yd as well
    bool LeapWithin(Unit* t, uint32 ms = 0)
    {
        return FarLeapWithin(t, ms) || (t->IsPlayer() && ReadyWithin(t->ToPlayer(), { 36554 }, ms));
    }


    bool IsDecoy(Unit const* u) { return u && u->IsCreature() && u->GetEntry() == 31216; }
    bool ImmuneTarget(Player const* bot, Unit* t);
    bool RetAwWaits(Player* bot, Unit* t);
    bool HolyAwWaits(Player* bot, Unit* t);
    bool BladestormWaits(Player* bot, Unit* t);
    bool DisarmPays(Player* bot, Player* foe);
    bool OverpowerFirst(Player* bot, Unit* t);
    bool RegenerationPays(Player* bot, St const& s, Unit* t);
    uint32 StunStrike(Player* bot, Unit* t, bool withinStun = false);
    Player* DecoyOwner(Player* bot, Unit* decoy)
    {
        Unit* o = decoy->GetOwner();
        Player* p = o ? o->ToPlayer() : nullptr;
        return p && p->IsAlive() && !ImmuneTarget(bot, p) && p->IsInMap(bot) && bot->IsValidAttackTarget(p) && bot->CanSeeOrDetect(p) && bot->GetDistance(p) < 40.f
            && bot->IsWithinLOSInMap(p) ? p : nullptr;
    }

    constexpr float INT_SAVE_HP = 80.f;
    bool GargoyleWantsPower(Player* bot)
    {
        if (!cfg.gargoyleSave || bot->getClass() != CLASS_DEATH_KNIGHT || !bot->HasSpell(49206) || bot->GetSpellHistory()->HasCooldown(49206)
            || bot->GetPower(POWER_RUNIC_POWER) >= 600)
            return false;
        if (bot->duel)
            return GameTime::GetGameTime().count() <= bot->duel->StartTime + 20;
        if (!cfg.scope || !bot->GetCombatManager().HasPvPCombat() || RealMaster(bot))
            return false;
        uint64 const began = FightBegan(bot);
        return began && NowMs() <= began + 20000;
    }
    bool HealingClass(Unit const* u)
    {
        return u->getClass() == CLASS_PALADIN || u->getClass() == CLASS_PRIEST || u->getClass() == CLASS_DRUID || u->getClass() == CLASS_SHAMAN;
    }
    bool HealSpell(SpellInfo const* si)
    {
        return si && si->IsPositive() && (si->HasEffect(SPELL_EFFECT_HEAL) || si->HasEffect(SPELL_EFFECT_HEAL_PCT)
            || si->HasEffect(SPELL_EFFECT_HEAL_MAX_HEALTH) || si->HasAura(SPELL_AURA_PERIODIC_HEAL));
    }
    Spell* CurrentCast(Unit* u)
    {
        Spell* c = u->GetCurrentSpell(CURRENT_GENERIC_SPELL);
        return c ? c : u->GetCurrentSpell(CURRENT_CHANNELED_SPELL);
    }
    // true: an interrupt on u's current cast would be wasted on a non-heal that a later heal needs it for
    bool InterruptSavedForHeal(Unit* u)
    {
        if (!u->IsPlayer() || !HealingClass(u) || u->GetHealthPct() >= INT_SAVE_HP)
            return false;
        Spell* c = CurrentCast(u);
        return !c || !HealSpell(c->GetSpellInfo());
    }

    constexpr uint32 SPELL_WING_CLIP = 2974;
    thread_local uint8 clipPath = 2;   // 0 our dead zone, 1 kit (TryKit), 2 anything else (stock playerbots action, strategies)
    std::atomic<uint32> clipCast[3]{}, clipOnSlowed{ 0 }, clipLanded{ 0 }, clipExpired{ 0 }, clipEarly[8]{}, clipLogged{ 0 };
    std::mutex clipLockMx;
    std::unordered_map<uint64, uint64> clipLockUntil;   // hunter guid -> NowMs until which no Wing Clip
    std::atomic<uint32> clipLockSkips{ 0 }, kiteMastersCall{ 0 }, kiteFreezes{ 0 }, kiteFreezeHolds{ 0 }, kiteFreezeOpens{ 0 },
                        kiteConcussive{ 0 }, kiteNoWalkUnslowed{ 0 }, kiteFreezeDot{ 0 }, kiteTrapSaved{ 0 }, kiteScatterFirst{ 0 },
                        kiteFreezeWait{ 0 }, kiteDotHeld{ 0 }, kiteCastHeld{ 0 },
                        kiteStopAtRange{ 0 }, kiteStutter{ 0 }, kiteStandFight{ 0 }, kiteEscapeHeld{ 0 }, kiteFleeHeld{ 0 }, kiteStockEscapeHeld{ 0 },
                        kiteNoOutrun{ 0 }, kiteAutoShot{ 0 }, kiteWalkNearFlag{ 0 }, kiteDisengageTurned{ 0 }, polyHealthHeld{ 0 }, ccImmuneHeld{ 0 },
                        mageMissiles{ 0 }, mageBarrage{ 0 }, mageSlow{ 0 },
                        kiteDisengageArea{ 0 }, poisonsApplied{ 0 }, poisonsHeld{ 0 }, ccOwnDotHeld{ 0 }, mageHotStreak{ 0 }, mageFireBlast{ 0 }, mageShatterMoving{ 0 }, ccAllowanceSet{ 0 }, demonsSummoned{ 0 };

    enum Ctx : uint8 { CX_DUEL, CX_ARENA, CX_BG, CX_WORLD, CX_N };
    enum Rule : uint16 { R_STOP_SHOOT, R_STAND, R_ESCAPE_ONE, R_CAST_SHOT, R_DOT_HOLD, R_STOCK_ESCAPE, R_STOCK_FLEE, R_DIS_TURN, R_DIS_HELD,
                        R_POISON_ON, R_POISON_HELD, R_CC_OWN_DOT, R_POLY_HEALTH, R_CC_IMMUNE_SPELL, R_CC_IMMUNE_DR, R_HOT_STREAK, R_FIRE_BLAST, R_MISSILES,
                        R_BARRAGE, R_DEMON, R_CC_ALLOWANCE, R_INT_SAVED, R_INT_HEAL, R_SPELL_LOCK, R_WL_NO_WALK, R_ELEMENTAL_HELD,
                        R_COLD_SNAP_HELD, R_NO_EATING, R_DECOY_CAST, R_DECOY_TARGET, R_SEED_HELD, R_LUST_HELD,
                        R_HEALER_DMG_HELD, R_ARENA_ACCEPT, R_SELF_BUFF, R_ASSA_BLEED, R_LICHBORNE, R_MELEE_SNARE, R_MAGE_WINDOW, R_MAGE_SHEEP_OPEN, R_SHEEP_HELD_FULL, R_TRAP_AHEAD, R_FREEZE_HELD_DOT,
                        R_STOCK_EMFH, R_RUNE_STRIKE, R_BLAST_WAVE, R_DRAGON_PEEL, R_CONC_HELD_CASTER, R_VIPER_STING, R_SERPENT_HELD_VIPER, R_DEATH_STRIKE, R_HEROIC_THROW, R_ARCANE_SLOW, R_MAGE_LOCKED, R_MAGE_IDLE_CAST, R_HEART_STRIKE, R_RUNE_WEAPON, R_INT_SHOUT_DEF, R_TALENT_HOLD, R_SHADOWFORM_KEPT, R_FEROCIOUS_BITE, R_LOCK_MELEE_HOLD, R_ARCANE_BARRAGE, R_WAR_INTERCEPT, R_RIME_BLAST, R_HYSTERIA_DROP, R_HYSTERIA_HELD,
                        R_READINESS_HELD, R_HUNT_TRANQ_HELD, R_HUNT_MEND_HELD, R_HUNT_MARK_HELD,
                        R_KILL_SHOT, R_SCATTER_INT, R_DETERRENCE, R_DETERRENCE_HELD,
                        R_IMMUNE_HEAL, R_IMMUNE_SWITCH, R_IMMUNE_TRAP, R_IMMUNE_BACK,
                        R_SWEEPING_HELD, R_PIERCING_HELD, R_RECK_HELD, R_HAMSTRING_HELD, R_PRESENCE_SET, R_WAR_PREP,
                        R_BERSERKER_BREAK, R_BLOODRAGE, R_JUDGEMENT, R_DK_BLOOD_RUNE, R_ENH_CORE, R_ENH_IMBUE, R_HOLY_AURA_KEPT, R_DP_HELD,
                        R_POLY_OPEN, R_POLY_RECOVER, R_POLY_EVOC, R_POLY_OPEN_HELD, R_BARRAGE_STAND,
                        R_RET_AW_HELD, R_RET_ATTACK_FIRST, R_AVOID_BEHIND, R_AVOID_CAST,
                        R_IMMUNE_PIN, R_IMMUNE_ADD_CAST, R_IMMUNE_PRECAST, R_IMMUNE_REVIVE, R_BLADESTORM_HELD, R_ARMS_CORE,
                        R_COMBAT_CORE, R_SHIV_HELD, R_KIDNEY_FIRST, R_MOONKIN_PREP, R_META_COIL,
                        R_COMBAT_GOUGE_INT, R_DEADLY_THROW_INT, R_DEADLY_THROW_SNARE,
                        R_IMMUNE_MELEE_ADD, R_IMMUNE_KITE, R_MK_REDROP, R_HEX_WINDOW, R_HEX_DMG_HELD, R_NS_KEPT, R_SWIFT_CYCLONE, R_RET_AW_SHIELD,
                        R_COMBAT_BLIND_INT, R_COMBAT_VANISH,
                        R_FEAR_RELEASE, R_WATER_SHIELD_HELD, R_SHAMAN_HEAL_PRESSED, R_SWIFT_WAIT, R_SWIFT_FAIL,
                        R_DISMANTLE_NO_INT, R_SHOCK_KEPT, R_NS_HEAL_FIRST, R_RIP_FIRST, R_BITE_KEPT, R_PESTILENCE_HELD, R_SILENCE_PRESSURE, R_HOLY_AW_HELD, R_OPEN_BEHIND, R_HEAL_EARLY, R_STOP_TO_CAST, R_LOH_FORBEARANCE, R_TREE_SPELL_HELD, R_TREE_CYCLONE, R_RUN_THROUGH, R_TREE_KEPT, R_CAT_STAYS, R_TREE_BACK, R_INT_NO_CAST, R_GNAW_INT, R_INT_STOCK_SAVED, R_ARMY_HELD, R_ERW_HELD, R_MOUNT_HELD, R_GARG_RP, R_HUNT_MELEE_FILLER, R_FLANK, R_BLOOD_BOIL, R_STOCK_LOCK_HELD, R_OWN_CC_STOP, R_OWN_CC_HOLD, R_OWN_CC_AUTO, R_PET_FREEZE, R_PET_FREEZE_FAIL, R_OWN_CC_PET, R_OWN_CC_PASSIVE, R_OWN_CC_PET_BACK, R_CURSE_PICK, R_CURSE_HELD, R_META_AURA, R_META_CLEAVE, R_CIRCLE_ESCAPE, R_HUNTER_FEIGN, R_HUNTER_FLARE, R_HUNTER_PET_FAMILY, R_ARMOR_FIT, R_CLEAVE_HELD, R_JUKE_HOLD, R_CC_BAIT_FIRST, R_TSTORM_HELD, R_ELE_FS_FIRST, R_ELE_FS_OPEN, R_ELE_TOTEMS_PRE, R_DUEL_BACKOFF, R_COUNTDOWN_PREP, R_WARLOCK_STONE, R_RESTO_ES_SELF, R_RESTO_ES_ALLY, R_BLOOD_TAP_HELD, R_WE_PREP, R_MAGIC_WASTED, R_JUKE_BAITED, R_INTO_DEFENSE, R_HUNTER_OPENER, R_JUKE_DODGE, R_STOPCAST_INT, R_BAIT_DEFENSE, R_TOTEMS_SPOT, R_RECALL_HELD, R_ENH_FS_FIRST, R_GHOST_WOLF, R_GHOST_CHASE, R_STUN_FEAR, R_DE_ANTICC, R_CLEANSE_HELD, R_SWD_HELD, R_ES_HELD, R_PROC_FIRST, R_ENH_ROOT_SHOCK, R_ENH_SHOCK_HELD, R_EARTHEN_FREE, R_COH_HELD, R_PET_CHOICE, R_SEDUCE, R_SEDUCE_HOLD, R_RECK_RESERVE, R_ENH_OPENER_BOOST, R_ELE_LVB_FIRST, R_FS_DUMP, R_BA_TRAP_HELD, R_TURN_EVIL, R_HOLY_WRATH, R_MANA_BURN,
                        R_MANA_BURN_FIRST, R_STONECLAW_HELD, R_SV_ARCANE_HELD, R_BREAK_REACT, R_INVIS_WALK, R_DK_COIL_RANGE, R_GHOUL_LEAP, R_GHOUL_HUDDLE, R_DK_PACT_GHOUL, R_DK_FROST_PANIC, R_TOTEM_LOWHP_HELD, R_ELE_FINISH, R_HUNT_BURST_KEPT, R_HUNT_PACIFIED_HELD, R_WARLOCK_BANISH, R_HUNT_STING_HELD, R_HUNT_ARCANE_STAND, R_HUNT_CHIM_WAIT, R_FS_WEAK, R_DRUID_WEAK_CAST, R_SWING_BETTER, R_STRIKE_DODGED, R_WEAK_STRIKE, R_AREA_CONTROL, R_AREA_CHANNEL, R_SURPRISED, R_ANSWER_REACT, R_SPRINT_HELD, R_ARMS_RAGE_KEPT, R_STUN_SAVER, R_STUN_IMMUNITY, R_BURST_CONTROL, R_BURST_WAITS, R_BLOCK_LEFT, R_ROOT_OUT, R_DRUID_INSTANT, R_ICE_LANCE_RUN, R_N };
    char const* const RULE_NAMES[] = { "hunter stopped to shoot", "hunter stood its ground", "hunter escape held (one at a time)",
        "hunter cast-time shot held", "hunter DoT held for the freeze", "hunter stock escape held", "hunter stock flee held",
        "Disengage turned to stay inside", "Disengage held (no way inside)", "rogue poison put on", "rogue poison cast held",
        "Polymorph/Fear held (own DoT)", "Polymorph held (target damaged)", "Polymorph/Fear held (target immune to the spell)",
        "Polymorph/Fear held (diminishing returns immune)", "Hot Streak Pyroblast",
        "Fire Blast on the move", "Arcane Missiles on Missile Barrage", "Arcane Barrage on the move", "warlock demon summoned",
        "crowd control allowance raised", "interrupt saved for a heal", "interrupt spent on a heal", "Felhunter Spell Lock on a cast",
        "warlock walk-off skipped (cannot outrun)", "second Water Elemental held", "Cold Snap held (nothing to reset)",
        "stopped eating mid-duel (opponent in sight)", "cast at a Mirror Image held", "target moved from a Mirror Image to its mage",
        "Seed of Corruption held (under 3 players together)", "Bloodlust held (no kill on)", "healer damage spell held (team hurt)",
        "arena invitation accepted again (was refused in combat)",
        "self-buff put up out of combat", "Assassination Rupture / Hunger for Blood", "Lichborne (control break or Death Coil heals)",
        "snare kept on a melee target (Hamstring, Slow)", "mage nuke into a rooted / stunned / slowed melee",
        "mage opens from range on its own Polymorph", "Polymorph held (fresh full-health target, nothing to recover)",
        "Frost Trap laid ahead of a gap closer", "Freezing Trap / Arrow held (target carries a DoT)",
        "stock racial break held (the break rule decides)", "Rune Strike after a dodge or parry",
        "Blast Wave on a melee at the mage", "Dragon's Breath as an emergency peel",
        "Concussive Shot held (standing caster)", "Viper Sting on a mana user", "Serpent Sting held (own Viper Sting on it)",
        "Death Strike when hurt", "Heroic Throw at a target out of reach", "Arcane Slow on a melee player",
        "mage school-locked: Arcane Explosion at a melee player",
        "mage / Shadow priest / warlock idle: instant or nuke cast by the rule",
        "Blood: Heart Strike", "Blood: Dancing Rune Weapon", "warrior Intimidating Shout when hurt",
        "stock cast held for Blast Wave / Slow / Heart Strike",
        "Shadowform kept (stock heal / dispel wanted it off)",
        "cat Ferocious Bite at 5 points", "warlock cast-time spell held with a melee player on it (escape first)",
        "Arcane Barrage while moving or to finish", "warrior stance swap for Intercept at range",
        "Howling Blast on the Rime proc", "own Hysteria dropped at low health", "Hysteria on itself held at low health",
        "Readiness held (nothing to reset / in Deterrence)", "hunter Tranquilizing Shot held (nothing to remove)",
        "hunter Mend Pet held (pet not hurt; vs players: nothing to cleanse)", "hunter's Mark held as an opener",
        "Kill Shot below 20 %", "Scatter Shot as the second interrupt", "Deterrence casts (kit)", "second Deterrence in a fight held",
        "target immune: healed itself", "target immune: onto its pet / guardian / image", "target immune: hunter trap at its feet",
        "immunity over: back on the player",
        "Sweeping Strikes held (no second enemy within 8 yd)", "Piercing Howl held (target in melee, standing or attacking)",
        "Recklessness held (Arms / Fury against a player, or own attacks not landed yet)", "Hamstring held (before Mortal Strike on a target that fights back)",
        "death knight presence set to the build's", "warrior Battle Shout / Bloodrage before the fight",
        "Berserker Rage as the fear / incapacitate break", "Bloodrage in a fight", "paladin Judgement on cooldown",
        "Frost death knight: Blood Boil or Blood Strike on a ready Blood rune", "Enhancement Stormstrike / Lava Lash on cooldown",
        "Enhancement weapon imbue put on", "Holy paladin kept its aura (stock Retribution Aura held)",
        "stock Divine Protection held (Divine Shield / Lay on Hands usable)",
        "Polymorph opener", "Polymorph to recover", "Evocation behind its own Polymorph",
        "stock cast held for the Polymorph opener", "Arcane Barrage standing (stacks / finisher)",
        "Ret Avenging Wrath held (no hit landed yet / not in melee / below 50 %)",
        "Ret Sacred Shield / Cleanse held (attack button ready in melee)",
        "swings avoided: stepped behind the target", "swings avoided: cast what cannot be dodged or parried",
        "target immune: kept on his pet / image (target had snapped back)", "target immune: cast at his pet / image",
        "target immune: cast started to land as it ends", "target immune: hunter revived its pet",
        "Bladestorm held (no Mortal Strike on the target / out of reach)", "Arms Mortal Strike / Rend by the rule",
        "Combat rogue Sinister Strike / Eviscerate / Slice and Dice by the rule", "Shiv held (target stands in melee)", "finisher held for Kidney Shot",
        "Moonkin Form before the fight", "Death Coil in Metamorphosis",
        "Combat rogue Gouge to stop a cast (Kick not ready)", "Combat rogue Deadly Throw to stop a cast at range",
        "Combat rogue Deadly Throw on a target getting away",
        "target immune: melee ability on his pet / image", "target immune: warlock got away from the paladin",
        "Moonkin Form dropped again to heal", "shaman healed behind its own Hex", "shaman damage held on its own Hex",
        "harmful spell held while Nature's Swiftness is up", "Feral Cyclone on Predator's Swiftness (target casting)",
        "Ret Avenging Wrath held (Divine Shield ready)",
        "Combat rogue Blind to stop a cast (Kick and Gouge not ready)",
        "Combat rogue Vanish out of its Blind window",
        "warlock cast onto its own Fear (target low / Fear ending)", "Water Shield held (own Earth Shield up)",
        "shaman healed under pressure (no control ready)", "Feral waited out the global cooldown for Predator's Swiftness",
        "Feral Predator's Swiftness cast failed",
        "rogue Dismantle left out of a spell interrupt", "shaman shock not spent on a slow (target is no melee and stands)",
        "Nature's Swiftness heal ahead of totems and cleanse", "Feral Rip at 5 points (none on the target)",
        "Feral finisher other than Ferocious Bite held (5 points, kill in reach)",
        "Pestilence held (no second enemy, no glyph refresh due)",
        "Silencing Shot without a cast bar (rooted or slowed by the caster, kill or own danger)",
        "Holy Avenging Wrath held (Divine Shield or Lay on Hands ready)",
        "stealth opener waited to get behind (Garrote / Ambush / Ravage plan)",
        "healer healed above its old mark (botpvp_healer_heal_start_pct)", "stopped walking to cast (botpvp_stop_to_cast; never reached)",
        "Lay on Hands not tried under Forbearance",
        "form-dropping spell held in Tree of Life", "left Tree of Life for control (Cyclone, Roots, Moonfire, Faerie Fire, Insect Swarm; Cyclone only)",
        "swings avoided: ran through a free target to its back (botpvp_run_through)",
        "stock \"cancel tree form\" refused in a fight with a player",
        "Feral heal out of Cat Form held against a player",
        "back into Tree of Life after a control window", "stock interrupt held: no cast running (or under 0.4 s left)",
        "ghoul's Gnaw on a cast (Mind Freeze not ready)",
        "stock interrupt saved: a healer class casting neither a heal nor control",
        "Army of the Dead held in a fight with a player", "Empower Rune Weapon held: fewer than 4 runes on cooldown",
        "mount held in a duel", "runic power kept for Summon Gargoyle (Rune Strike / Death Coil held)",
        "hunter: Explosive Trap / Hunter's Mark held, a free melee is on it and Frost Trap is ready",
        "flank: step round to the back arc of a target that avoids the bot's swings",
        "Blood: Blood Boil (opener / two or more enemies in 10 yd / diseased target out of melee)",
        "stock Spell Lock held vs a player (FelhunterLock owns it)",
        "own breakable CC landed: auto-attack / auto-repeat / pet stopped", "own breakable CC from a non-kit path: hold started",
        "Auto Shot / Shoot held on a target in own breakable CC",
        "mage lead 30: Water Elemental Freeze (melee peel / shatter setup)",
        "mage lead 30: Water Elemental Freeze try refused by the core",
        "pet stopped again (every tick) on a target in own breakable CC",
        "pet set Passive for the bot's own breakable CC window", "pet react state restored after the window",
        "warlock curse chosen by target (Tongues / Weakness)", "stock Agony / Elements held for the chosen curse",
        "Metamorphosis: Immolation Aura on a player in reach", "Metamorphosis: Shadow Cleave on a player in reach",
        "Demonic Circle teleport as an escape (cover, melee gap, behind an ally)",
        "hunter Feign Death: a hard CC cast (Polymorph/Fear/Hex...) aimed at it, 0.3 s or more left", "hunter Flare at its feet against a rogue / druid opponent (20 s cooldown)",
        "hunter pet swapped for a PvP-typical family (BM exotic: Chimaera / Core Hound / Worm; other specs: Spider)",
        "mage Ice Armor put on against a melee opponent",
        "cast-time spell held while a Shadow Cleave waits for the swing",
        "cast-time spell held while an enemy interrupt is ready and in reach (instants meanwhile, bait cast after a few seconds)",
        "long-cooldown crowd control (Death Coil, Howl of Terror...) held while the enemy has a ready breaker and a cheap crowd control can bait it",
        "shaman Thunderstorm held (stock cast: nobody within 10 yd to blast)",
        "shaman Elemental Frost Shock slow waited for Flame Shock (target not on top of it or fleeing)",
        "shaman Elemental Flame Shock opener (own Flame Shock not on the target)",
        "shaman Call of the Elements in the duel countdown (no totem up, any spec)",
        "ranged bot stepped back in the duel countdown",
        "pre-fight shield / HoT cast in the duel countdown",
        "warlock weapon stone put on (Spellstone / Firestone)",
        "shaman Restoration Earth Shield renewed on itself in a solo PvP fight (never Water Shield)",
        "shaman Restoration Earth Shield on the teammate under most attack / flag carrier (group PvP)",
        "death knight Blood Tap held: no Blood rune spent and nothing waiting for a rune (or health under 50 %)",
        "Frost mage Water Elemental summoned in the duel countdown",
        "A5: magic spell held, target is under Anti-Magic Shell / Deterrence deflect / Cloak of Shadows / a school immunity",
        "interrupt committed on an enemy cast that was cancelled before it landed (the enemy baited it; cooldown spent)",
        "harmful cast held into a defence it cannot get through (immunity, Deterrence, Cloak of Shadows)",
        "hunter opener by opponent class (Wyvern Sting vs warlock, Silencing Shot vs shadow priest, Freezing Trap vs warrior, imp first)",
        "A2: own cast cancelled, a melee kicker reached the bot with its interrupt ready (dodge)",
        "A4: own cast stopped to interrupt an enemy heal or control cast",
        "harmful key spell held while the target's Spell Reflection / Grounding Totem is up (a cheap instant baits it first)",
        "shaman Call of the Elements on spotting an attackable player (not in a duel)",
        "shaman Totemic Recall held (attackable player within 40 yd)",
        "Enhancement shaman Flame Shock before Lava Lash (target has no Flame Shock of ours)",
        "shaman Ghost Wolf kite away from a slowed or knocked-back melee player (Elemental / Restoration)",
        "Enhancement shaman Ghost Wolf chase of a target that runs or kites away",
        "Destruction warlock Fear on its own Shadowfury stun about to end (stun then fear chain)",
        "Demonology warlock Demonic Empowerment to free a stunned Felguard", "self cleanse held (nothing worth a global cooldown on the bot)", "Shadow Word: Death held (healthy free target, no burst chain, no CC to break)",
        "stock cast held for the Restoration shaman's Earth Shield on itself (it dropped)",
        "mage: stock Arcane Blast/Barrage held while Missile Barrage is up, stock Fireball/Scorch/Frostfire Bolt held while Hot Streak is up (the module's instant goes first, 1 s per proc)",
        "Enhancement shaman Frost Shock to root a player 15+ yd away (Frozen Power)",
        "Enhancement shaman stock Earth Shock held (the shock is kept for the Frozen Power root)",
        "shaman Earthbind Totem to shed a snare (Earthen Power)",
        "Circle of Healing held (solo priest at 90 % health or more)",
        "demon picked for the opponent",
        "Succubus Seduction on a melee",
        "damage held on our Seduction", "warrior strike waits for Recklessness (global cooldown)",
        "Enhancement shaman Bloodlust/Heroism and Feral Spirit at fight start (before the core strikes)",
        "Elemental shaman stock Chain Lightning held (Lava Burst is ready and Flame Shock is on the target)",
        "Frost death knight: Frost Strike within 30 runic power of the cap",
        "Survival hunter stock fire trap held (shares Black Arrow's cooldown)",
        "paladin Turn Evil on a demon or undead enemy", "paladin Holy Wrath on demons or undead", "priest Mana Burn",
        "priest stock filler held for Mana Burn", "shaman Stoneclaw held against players (its shields are worthless at our health)",
        "Survival hunter Arcane Shot held (shares Explosive Shot's cooldown)", "break of a snare, root or fear held (reaction time)",
        "invisible mage walks away",
        "Death Coil out of melee reach",
        "death knight ghoul Leap to a target out of its reach", "death knight ghoul Huddle when hurt",
        "death knight Raise Dead for a Death Pact",
        "death knight Frost Presence when low under physical attack or focus",
        "shaman buff air totem held (own health low)",
        "Elemental shaman Earth Shock to finish a player",
        "hunter Deterrence held (own Bestial Wrath / Rapid Fire is running)", "hunter Rapid Fire / Readiness held (in Deterrence)",
        "warlock Banish on the enemy's demon or elemental",
        "hunter Serpent Sting held (dispelled, or Steady Shot is worth more)", "hunter Arcane Shot held (standing: Steady Shot)",
        "Marksmanship shot held for Chimera Shot",
        "shaman Flame Shock held (a stronger spell is ready)",
        "druid weak cast held", "next-swing attack held or taken back (the plain swing does more)",
        "strike held (mostly dodged or parried; a button that can't be goes first)",
        "weak strike held against a player (Execute while a stronger one is ready, Shield of Righteousness)",
        "area damage held beside an enemy in a control that damage breaks", "area channel stopped: an enemy in it was put into such a control",
        "button held at a player who was hidden a moment ago (reaction time)", "answer to a cast, a hit or an effect held (reaction time)",
        "rogue Sprint held in melee reach",
        "Arms keeps its rage for Mortal Strike",
        "defensive pressed inside a stun (Barkskin, Shamanistic Rage, Dispersion, Pain Suppression, Thunderstorm)", "Ice Block or Divine Shield pressed inside a control", "attacker controlled to end a burst", "Shadow Dance, Hysteria or Unbreakable Armor kept for a better moment",
        "Ice Block left before its end", "way out of a root under fire", "Balance druid's instant (Typhoon, Insect Swarm, Moonfire)", "Ice Lance on the move",
    };
    static_assert(std::size(RULE_NAMES) == R_N, "every Rule needs its RULE_NAMES string (R44C: a missing one is a null in the report)");
    std::atomic<uint32> ruleHits[R_N][CX_N] = {};
    Ctx CtxOf(Player const* p)
    {
        if (p->duel && p->duel->State == DUEL_STATE_IN_PROGRESS) return CX_DUEL;
        if (p->InArena()) return CX_ARENA;
        if (p->InBattleground()) return CX_BG;
        return CX_WORLD;
    }
    constexpr uint64 HOLD_EVENT_MS = 3000;
    std::mutex ruleHitLock;
    std::unordered_map<uint64, uint64> ruleHitAt;
    // the last rule this thread hit, for AmdwowBotPvpWhyNot (diagnostic only, set before the report throttle)
    thread_local uint64 lastHitBot = 0;
    thread_local Rule lastHitRule = R_N;
    thread_local uint32 lastHitAt = 0;

    void Hit(Player const* p, Rule r)
    {
        if (!p)
            return;
        lastHitBot = p->GetGUID().GetCounter();
        lastHitRule = r;
        lastHitAt = getMSTime();
        switch (r)
        {
            case R_BLOOD_TAP_HELD: case R_MAGIC_WASTED: case R_INTO_DEFENSE: case R_BAIT_DEFENSE: case R_CLEANSE_HELD: case R_SWD_HELD: case R_PROC_FIRST: case R_COH_HELD: case R_SEDUCE_HOLD:
            case R_MANA_BURN_FIRST: case R_STONECLAW_HELD: case R_TOTEM_LOWHP_HELD: case R_SV_ARCANE_HELD: case R_BREAK_REACT: case R_HUNT_BURST_KEPT: case R_HUNT_PACIFIED_HELD:
            case R_HUNT_STING_HELD: case R_HUNT_ARCANE_STAND: case R_HUNT_CHIM_WAIT:
            case R_FS_WEAK: case R_SWING_BETTER: case R_STRIKE_DODGED: case R_WEAK_STRIKE: case R_AREA_CONTROL: case R_SURPRISED: case R_ANSWER_REACT: case R_SPRINT_HELD: case R_ARMS_RAGE_KEPT: case R_STUN_SAVER: case R_STUN_IMMUNITY: case R_BURST_WAITS: case R_BLOCK_LEFT: case R_ROOT_OUT: case R_DRUID_INSTANT: case R_ICE_LANCE_RUN: case R_BURST_CONTROL:
            case R_STAND: case R_ESCAPE_ONE: case R_CAST_SHOT: case R_DOT_HOLD: case R_STOCK_ESCAPE: case R_STOCK_FLEE: case R_DIS_HELD:
            case R_SWEEPING_HELD: case R_PIERCING_HELD: case R_RECK_HELD: case R_HAMSTRING_HELD: case R_KIDNEY_FIRST:
            case R_DETERRENCE_HELD: case R_READINESS_HELD: case R_HUNT_TRANQ_HELD: case R_HUNT_MEND_HELD: case R_HUNT_MARK_HELD:
            case R_STOCK_LOCK_HELD: case R_CURSE_HELD: case R_CLEAVE_HELD: case R_JUKE_HOLD: case R_CC_BAIT_FIRST: case R_GHOST_WOLF: case R_GHOST_CHASE: case R_TSTORM_HELD: case R_ELE_FS_FIRST: case R_ENH_FS_FIRST: case R_ENH_OPENER_BOOST: case R_ELE_LVB_FIRST: case R_TOTEMS_SPOT: case R_RECALL_HELD: case R_RESTO_ES_SELF: case R_RESTO_ES_ALLY: case R_ELE_FS_OPEN: case R_ELE_TOTEMS_PRE: case R_HOLY_AURA_KEPT: case R_DP_HELD: case R_POLY_OPEN_HELD: case R_RET_AW_HELD: case R_RET_ATTACK_FIRST: case R_BLADESTORM_HELD: case R_SHIV_HELD: case R_ES_HELD: case R_ENH_ROOT_SHOCK: case R_ENH_SHOCK_HELD: case R_EARTHEN_FREE:
            case R_WATER_SHIELD_HELD: case R_SWIFT_WAIT: case R_HEX_DMG_HELD: case R_NS_KEPT: case R_RET_AW_SHIELD: case R_POISON_HELD: case R_HYSTERIA_HELD: case R_LOCK_MELEE_HOLD: case R_TALENT_HOLD: case R_SHADOWFORM_KEPT: case R_CONC_HELD_CASTER: case R_SHEEP_HELD_FULL: case R_FREEZE_HELD_DOT: case R_STOCK_EMFH: case R_DECOY_CAST: case R_SEED_HELD: case R_LUST_HELD: case R_HEALER_DMG_HELD: case R_INT_SAVED: case R_WL_NO_WALK: case R_ELEMENTAL_HELD: case R_COLD_SNAP_HELD: case R_CC_OWN_DOT: case R_POLY_HEALTH: case R_CC_IMMUNE_SPELL: case R_CC_IMMUNE_DR:
            {
                uint64 now = uint64(GameTime::GetGameTimeMS().count());
                std::lock_guard l(ruleHitLock);
                uint64& at = ruleHitAt[uint64(p->GetGUID().GetCounter()) * R_N + r];
                if (at && now - at < HOLD_EVENT_MS)
                    return;
                at = now;
                break;
            }
            default:
                break;
        }
        ++ruleHits[r][CtxOf(p)];
    }

    struct InterruptSrc { uint32 first; float reach; };
    constexpr InterruptSrc INTERRUPT_SRCS[] = {
        { 1766, 12.f },    // Kick (rogue)
        { 6552, 12.f },    // Pummel (warrior)
        { 72, 12.f },      // Shield Bash (warrior)
        { 47528, 12.f },   // Mind Freeze (death knight)
        { 2139, 30.f },    // Counterspell (mage)
        { 57994, 25.f },   // Wind Shear (shaman)
        { 34490, 30.f },   // Silencing Shot (hunter)
        { 15487, 30.f },   // Silence (shadow priest)
        { 47476, 30.f },   // Strangulate (death knight)
        { 49576, 30.f },   // Death Grip (pulls the caster: interrupts the cast)
        { 28730, 12.f }, { 25046, 12.f }, { 50613, 12.f },   // Arcane Torrent (blood elf, 8 yd + margin)
    };
    constexpr float JUKE_RANGE_YD = 40.f;
    constexpr uint32 JUKE_HOLD_MS = 1500, JUKE_HOLD_LONG_MS = 3000, JUKE_WINDOW_MS = 2500, JUKE_CT_LONG_MS = 2000, JUKE_CT_MIN_MS = 1000, JUKE_GAP_MS = 2000;
    constexpr uint32 JUKE_FAKE_MS = 450, JUKE_FAKE_JITTER_MS = 150, JUKE_FAKE_CT_MIN_MS = 1000;
    constexpr uint8 JUKE_FAKES_MAX = 2;
    constexpr float JUKE_HEAL_EXEMPT_PCT = 90.f;
    constexpr uint32 JUKE_COMMIT_MIN_MS = 150, JUKE_COMMIT_MAX_MS = 300;
    // the human reaction to a cast bar starts when the bot first sees this cast; every way to interrupt waits for s.intAt
    void SeeCast(St& s, Spell* c, uint64 now)
    {
        if (c->GetSpellInfo()->Id == s.intSpell && c == s.intSeen)
            return;
        s.intSeen = c;
        s.intSpell = c->GetSpellInfo()->Id;
        s.intAt = now + ReactMs();
        s.intCommitAt = s.intAt - std::min<uint64>(s.intAt - now, urand(JUKE_COMMIT_MIN_MS, JUKE_COMMIT_MAX_MS));
        s.intCommitted = false;
    }
    bool ControlCast(SpellInfo const* si)
    {
        return !si->IsPositive() && (si->HasAura(SPELL_AURA_MOD_CONFUSE) || si->HasAura(SPELL_AURA_MOD_FEAR)
            || si->HasAura(SPELL_AURA_MOD_STUN) || si->HasAura(SPELL_AURA_MOD_CHARM));
    }
    // true: this cast of a healing spec is neither a heal nor a control, the interrupt waits for one
    // Let this damage cast go and keep the kick? A heal and a control cast are always worth it. A big nuke is, and so is any cast when the bot is dying; a
    // healer's damage isn't while the heal is still to come (Engadget, Blood Sport 21 Dec 2009 names the heals to kick, not what to let go: our choice).
    bool IntSaved(Player* bot, Unit* t, SpellInfo const* si)
    {
        Player* p = t->ToPlayer();
        if (!cfg.intSaveStock || !p || HealSpell(si) || ControlCast(si))
            return false;
        bool const longCast = (si->IsChanneled() ? si->GetDuration() : int32(si->CalcCastTime())) >= 2000;
        int32 lean = longCast ? 25 : 5;
        // in Shadowform and Moonkin Form there is no heal to wait for
        bool const canHeal = HealingClass(t) && p->GetShapeshiftForm() != FORM_SHADOW && p->GetShapeshiftForm() != FORM_MOONKIN;
        if (Amdwow::TalentVariants::IsHealerSpec(p))
            lean -= t->GetHealthPct() >= 90.f ? 25 : 50;   // no heal is due while it is unhurt
        else if (canHeal)
            lean -= 10;
        else if (bot->GetHealthPct() >= 80.f && (p->getClass() == CLASS_MAGE || p->getClass() == CLASS_WARLOCK))   // unhurt, the kick may wait for the Polymorph or Fear
            lean -= longCast ? 15 : 10;
        if (canHeal && t->GetHealthPct() < 35.f)   // its heal comes next
            lean -= 20;
        lean += bot->GetHealthPct() < 35.f ? 50 : bot->GetHealthPct() < 50.f ? 20 : 0;
        return !Judges(bot, CH_KICK, lean);
    }
    struct JukeSt { uint32 patience = 100, fearPatience = 100;   // % of the usual wait
                     uint64 fearSince = 0, since = 0, allowUntil = 0, scanAt = 0, lastThreat = 0, heldMs0 = 0, lastHeld = 0, blockedMs = 0, fakeCancelAt = 0; bool threat = false, logged = false; uint32 holds = 0, fakeSpell = 0; uint8 fakes = 0; std::string who; };
    constexpr uint64 JUKE_BLOCK_GAP_MS = 600;
    std::mutex jukeLock;
    std::unordered_map<ObjectGuid::LowType, JukeSt> jukeStates;

    // A melee or hybrid class's offensive cooldown is running (the id list is mirrored, see the warrior's Disarm)
    bool BurstUp(Player* p)
    {
        for (uint32 id : { 12292, 1719, 31884, 51713, 13750, 51690, 49016, 2825, 32182, 50334, 13877, 5217 })
            if (p->HasAura(id))
                return true;
        return false;
    }

    std::mutex frostboltLock;
    std::unordered_map<uint32, uint64> frostboltAt;   // bot guid low -> its last Frostbolt left
    void NoteFrostbolt(Player* bot)
    {
        std::lock_guard l(frostboltLock);
        frostboltAt[bot->GetGUID().GetCounter()] = NowMs();
    }
    uint64 FrostboltAgo(Player* bot)
    {
        std::lock_guard l(frostboltLock);
        auto const it = frostboltAt.find(bot->GetGUID().GetCounter());
        return it == frostboltAt.end() ? std::numeric_limits<uint64>::max() : NowMs() - it->second;
    }

    // Any class's: what a player sees running on the enemy before deciding to stay in a control or to give up the own way out.
    // Icy Veins, Arcane Power, Combustion, Metamorphosis, Rapid Fire, The Beast Within, Elemental Mastery (next spell, haste), Power Infusion, Bladestorm
    bool PowerUp(Player* p)
    {
        for (uint32 id : { 12472, 12042, 11129, 47241, 3045, 34471, 16166, 64701, 10060, 46924 })
            if (p->HasAura(id))
                return true;
        return BurstUp(p);
    }

    bool PlayerKnowsReady(Player* e, uint32 first)
    {
        for (uint32 r = first; r; r = sSpellMgr->GetNextSpellInChain(r))
            if (e->HasSpell(r) && !e->GetSpellHistory()->HasCooldown(r))
                return true;
        return false;
    }

    bool WarriorKickReady(Player* e, uint32 first)
    {
        constexpr int32 KICK_RAGE = 100;
        constexpr uint32 STANCE_MASTERY = 12678, TACTICAL_MASTERY_2 = 12676, TACTICAL_MASTERY_3 = 12677;
        constexpr uint32 TO_BERSERKER = 2458, TO_DEFENSIVE = 71;
        int32 rage = int32(e->GetPower(POWER_RAGE));
        if (rage < KICK_RAGE || (first == 72 && !e->GetShield(true)))
            return false;
        bool const berserker = e->GetShapeshiftForm() == FORM_BERSERKERSTANCE;
        if (berserker == (first == 6552))
            return true;
        uint32 const stance = first == 6552 ? TO_BERSERKER : TO_DEFENSIVE;
        return e->HasSpell(stance) && !e->GetSpellHistory()->HasCooldown(stance)
            && (e->HasSpell(STANCE_MASTERY) || e->HasAura(TACTICAL_MASTERY_2) || e->HasAura(TACTICAL_MASTERY_3));
    }

    // true when some enemy player of `bot` within JUKE_RANGE_YD has an interrupt that is ready and can reach the bot now
    bool EnemyInterruptReady(Player* bot, std::string& who)
    {
        std::list<Unit*> units;
        Acore::AnyUnfriendlyUnitInObjectRangeCheck chk(bot, bot, JUKE_RANGE_YD);
        Acore::UnitListSearcher<Acore::AnyUnfriendlyUnitInObjectRangeCheck> srch(bot, units, chk);
        Cell::VisitObjects(bot, srch, JUKE_RANGE_YD);
        for (Unit* u : units)
        {
            Player* e = u->ToPlayer();
            if (!e || !e->IsAlive() || Controlled(e) || !bot->IsValidAttackTarget(e) || !bot->CanSeeOrDetect(e))   // no stealth sight
                continue;
            float d = bot->GetDistance(e);
            for (InterruptSrc const& src : INTERRUPT_SRCS)
            {
                SpellInfo const* kick = sSpellMgr->GetSpellInfo(src.first);
                if (d > src.reach || !PlayerKnowsReady(e, src.first) || InterruptImmune(bot, kick))
                    continue;                                   // nothing stops the bot's casts inside its own Divine Shield
                if ((kick->PreventionType == SPELL_PREVENTION_TYPE_SILENCE && e->HasUnitFlag(UNIT_FLAG_SILENCED))
                    || (kick->PreventionType == SPELL_PREVENTION_TYPE_PACIFY && e->HasUnitFlag(UNIT_FLAG_PACIFIED)))
                    continue;
                if (src.first == 47528 && e->GetPower(POWER_RUNIC_POWER) < 200)
                    continue;                                   // Mind Freeze costs 20 runic power
                if (src.first == 1766 && e->GetPower(POWER_ENERGY) < 25)
                    continue;                                   // Kick costs 25 energy
                if ((src.first == 6552 || src.first == 72) && !WarriorKickReady(e, src.first))
                    continue;
                if (src.reach > 15.f && !e->IsWithinLOSInMap(bot))
                    continue;                                   // ranged ones need a line of sight
                who = Acore::StringFormat("{} {}", e->GetName(), src.first);
                return true;
            }
            // a warlock's Felhunter: Spell Lock from its pet
            if (e->getClass() == CLASS_WARLOCK)
                if (Pet* pet = e->GetPet(); pet && pet->IsAlive() && bot->GetDistance(pet) <= 30.f && (pet->HasSpell(19244) || pet->HasSpell(19647))
                    && !pet->GetSpellHistory()->HasCooldown(19244) && !pet->GetSpellHistory()->HasCooldown(19647)
                    && !InterruptImmune(bot, sSpellMgr->GetSpellInfo(19647)))
                {
                    who = Acore::StringFormat("{} Spell Lock", e->GetName());
                    return true;
                }
        }
        return false;
    }

    // spells the rule leaves alone: summons, mounts, resurrection, portals / teleports, item creation (not combat casts)
    bool JukeExemptSpell(SpellInfo const* si)
    {
        for (uint8 i = 0; i < MAX_SPELL_EFFECTS; ++i)
        {
            switch (si->Effects[i].Effect)
            {
                case SPELL_EFFECT_SUMMON: case SPELL_EFFECT_SUMMON_PET: case SPELL_EFFECT_RESURRECT: case SPELL_EFFECT_RESURRECT_NEW:
                case SPELL_EFFECT_TELEPORT_UNITS: case SPELL_EFFECT_TRANS_DOOR: case SPELL_EFFECT_CREATE_ITEM: case SPELL_EFFECT_CREATE_ITEM_2:
                case SPELL_EFFECT_SUMMON_PLAYER: case SPELL_EFFECT_LEARN_SPELL:
                    return true;
                case SPELL_EFFECT_APPLY_AURA:
                    if (si->Effects[i].ApplyAuraName == SPELL_AURA_MOUNTED)
                        return true;
                    break;
                default:
                    break;
            }
        }
        return false;
    }

    uint32 JukeCastTime(Player* bot, SpellInfo const* si)
    {
        int32 ct = int32(si->CalcCastTime());
        if (ct <= 0)
            return 0;
        int32 flat = 0;
        float mul = 1.0f;
        for (AuraEffect const* e : bot->GetAuraEffectsByType(SPELL_AURA_ADD_FLAT_MODIFIER))
            if (e->GetMiscValue() == SPELLMOD_CASTING_TIME && e->IsAffectedOnSpell(si))
                flat += e->GetAmount();
        for (AuraEffect const* e : bot->GetAuraEffectsByType(SPELL_AURA_ADD_PCT_MODIFIER))
            if (e->GetMiscValue() == SPELLMOD_CASTING_TIME && e->IsAffectedOnSpell(si) && !(ct >= 10000 && e->GetAmount() <= -100))
                mul += e->GetAmount() / 100.0f;   // ApplySpellMod adds percent casting-time mods (Player.cpp:10091)
        ct = ct + flat > 0 ? int32(float(ct + flat) * std::max(0.0f, mul)) : 0;
        if (si->DmgClass == SPELL_DAMAGE_CLASS_MAGIC)
            ct = bot->CanInstantCast() ? 0 : int32(float(ct) * bot->GetFloatValue(UNIT_MOD_CAST_SPEED));
        else if (si->DmgClass == SPELL_DAMAGE_CLASS_RANGED)
            ct = int32(float(ct) * bot->m_modAttackSpeedPct[RANGED_ATTACK]);
        else if (si->DmgClass == SPELL_DAMAGE_CLASS_NONE && si->HasAttribute(SPELL_ATTR5_SPELL_HASTE_AFFECTS_PERIODIC))
            ct = int32(float(ct) * bot->GetFloatValue(UNIT_MOD_CAST_SPEED));
        return ct > 0 ? uint32(ct) : 0;
    }

    bool IsWarlockFear(SpellInfo const* si)
    {
        uint32 const first = si->GetFirstRankSpell()->Id;
        return first == 5782 || first == 5484;   // Fear, Howl of Terror
    }
    uint32 JukeMinMs(SpellInfo const* si) { return IsWarlockFear(si) ? 400 : JUKE_CT_MIN_MS; }
    constexpr uint64 JUKE_FEAR_MAX_WAIT_MS = 6000;

    // The three questions below are asked by the hold itself (JukeHeld) and by the probe for it (JukeWouldHold), so the two can't drift apart.
    // 1. Is this a cast the rule holds at all, whoever stands ready to kick?
    bool JukeCares(Player* bot, SpellInfo const* si, Unit* target, uint32 ct)
    {
        if (!bot->IsAlive() || (!bot->duel && (!cfg.scope || !bot->GetCombatManager().HasPvPCombat())))
            return false;
        if (ct < JukeMinMs(si) || JukeExemptSpell(si))
            return false;
        // survival and the kill come first
        if (bot->GetHealthPct() < 25.f)
            return false;
        if (target && target->IsPlayer() && bot->IsValidAttackTarget(target) && target->GetHealthPct() < 20.f)
            return false;
        // Holy Lights are mostly cast against a class with an interrupt
        // or silence, and exempting every heal on anyone below 90 % let them all be kicked. IV-H:
        // Holy Light "in a situation where you are confident you will not be interrupted"; Flash of Light "you can easily weave this
        // in even if your enemy has an interrupt available". A paladin's 2 s+ heal (Holy Light) is therefore held like any cast-time
        // spell (it is still let through as the bait after the hold); Flash of Light and Holy Shock stay exempt.
        bool const paladinLongHeal = bot->getClass() == CLASS_PALADIN && ct > JUKE_CT_LONG_MS;
        if (Unit* ht = target ? target : bot; !paladinLongHeal && !bot->IsValidAttackTarget(ht) && ht->GetHealthPct() < JUKE_HEAL_EXEMPT_PCT)
            for (uint8 i = 0; i < MAX_SPELL_EFFECTS; ++i)
                if (si->Effects[i].Effect == SPELL_EFFECT_HEAL)
                    return false;
        return true;
    }
    // 2. Wait for the kick or risk it? A long cast is easy to kick, one of about a second hardly (the kicker needs 250 to 700 ms, ReactMs). An enemy that is
    // nearly dead, or an own health that can't wait, speaks for casting now.
    bool JukeWaitsForKick(Player* bot, Unit* target, uint32 ct)
    {
        int32 waitLean = ct >= JUKE_CT_LONG_MS ? 45 : ct >= 1400 ? 30 : 10;
        if (target && target->IsPlayer() && bot->IsValidAttackTarget(target) && target->GetHealthPct() < 35.f)
            waitLean -= 30;
        if (bot->GetHealthPct() < 40.f)
            waitLean -= 15;
        return Judges(bot, CH_KICK_WAIT, waitLean);
    }
    // 3. How long does it wait at most?
    uint64 JukeCapMs(JukeSt const& st, uint32 ct) { return uint64(ct > JUKE_CT_LONG_MS ? JUKE_HOLD_LONG_MS : JUKE_HOLD_MS) * st.patience / 100; }

    // Would the interrupt rule keep this cast back right now? A probe for rules that hold an instant "because the cast can go": no side effects
    // (no scan, no timer, no hold counted), it reads the last scan.
    bool JukeWouldHold(Player* bot, SpellInfo const* si, Unit* target)
    {
        uint32 const ct = bot && si ? JukeCastTime(bot, si) : 0;
        if (!ct || !JukeCares(bot, si, target, ct))
            return false;
        uint64 const now = NowMs();
        {
            std::lock_guard l(jukeLock);
            auto it = jukeStates.find(bot->GetGUID().GetCounter());
            if (it == jukeStates.end() || !it->second.threat)
                return false;
            JukeSt const& st = it->second;
            if (IsWarlockFear(si))
                return !st.fearSince || now - st.fearSince < JUKE_FEAR_MAX_WAIT_MS * st.fearPatience / 100;
            if (now < st.allowUntil || (st.since && now - st.since >= JukeCapMs(st, ct)))
                return false;
        }
        return JukeWaitsForKick(bot, target, ct);
    }

    bool JukeHeld(Player* bot, SpellInfo const* si, Unit* target)
    {
        if (!bot || !si)
            return false;
        uint32 ct = JukeCastTime(bot, si);   // an instant now (The Art of War, Maelstrom x5, Presence of Mind ...) is never held
        if (!JukeCares(bot, si, target, ct))
            return false;
        uint64 now = NowMs();
        bool rescan = false;
        {
            std::lock_guard l(jukeLock);
            JukeSt& st0 = jukeStates[bot->GetGUID().GetCounter()];
            if (now >= st0.scanAt)
            {
                st0.scanAt = now + 250;
                rescan = true;
            }
        }
        std::string who;
        bool found = rescan ? EnemyInterruptReady(bot, who) : false;   // the grid visit runs outside the lock
        std::lock_guard l(jukeLock);
        JukeSt& st = jukeStates[bot->GetGUID().GetCounter()];
        if (rescan)
        {
            st.threat = found;
            if (found)
            {
                st.lastThreat = now;
                st.who = who;
            }
        }
        if (!st.threat)
        {
            st.fearSince = 0;
            if (st.since && now - st.lastThreat >= JUKE_GAP_MS)
            {
                if (st.logged && AmdwowBotVerifyActive())
                    AmdwowBotVerifyMark(Acore::StringFormat("JUKE clear {}: no ready interrupt in reach any more, {} holds, episode {} ms, blocked {} ms", bot->GetName(), st.holds, now - st.heldMs0, st.blockedMs));
                st.since = 0;
                st.logged = false;
                st.holds = 0;
                st.lastHeld = 0;
                st.blockedMs = 0;
                st.fakes = 0;
                st.fakeCancelAt = 0;
            }
            return false;
        }
        if (IsWarlockFear(si))
        {
            if (!st.fearSince)
            {
                st.fearSince = now;
                st.fearPatience = urand(60, 140);
            }
            if (now - st.fearSince >= JUKE_FEAR_MAX_WAIT_MS * st.fearPatience / 100)
                return false;
            Hit(bot, R_JUKE_HOLD);
            return true;
        }
        if (now < st.allowUntil)
            return false;                                       // the bait / real cast window
        if (!JukeWaitsForKick(bot, target, ct))
            return false;
        if (st.since == 0)
        {
            st.since = now;
            st.patience = urand(60, 140);                       // an enemy can't count on the same wait every time
        }
        uint64 cap = JukeCapMs(st, ct);
        if (st.lastHeld && now - st.lastHeld <= JUKE_BLOCK_GAP_MS)
            st.blockedMs += now - st.lastHeld;
        // hard cap, measured on the episode's wall time since its first hold (blockedMs is never larger): no spell waits longer than
        // cap (1.5 s, 3 s for a cast over 2 s) from its first held attempt; the next attempt after that goes out
        if (now - st.since >= cap)
        {
            if (AmdwowBotVerifyActive())
                AmdwowBotVerifyMark(Acore::StringFormat("JUKE bait {}: {} ({} ms cast) goes out, episode {} ms, blocked {} ms (threat: {}), {} holds", bot->GetName(), si->SpellName[0], ct,
                    now - st.since, st.blockedMs, st.who, st.holds));
            st.holds = 0;
            st.lastHeld = 0;
            st.blockedMs = 0;
            st.logged = false;
            st.allowUntil = now + std::max<uint64>(JUKE_WINDOW_MS, uint64(ct) + 500);
            st.since = st.allowUntil;                            // the next hold starts when the window is over
            if (ct >= JUKE_FAKE_CT_MIN_MS && st.fakes < JUKE_FAKES_MAX && !st.fakeCancelAt)
            {
                // a fake cast: start it, cancel it after JUKE_FAKE_MS (JukeFakeTick), then hold again
                ++st.fakes;
                st.fakeSpell = si->Id;
                st.fakeCancelAt = now + std::min<uint64>(JUKE_FAKE_MS + urand(0, JUKE_FAKE_JITTER_MS), ct > 350 ? ct - 350 : ct);   // a short cast is still cancelled before it ends
                st.allowUntil = now + JUKE_FAKE_MS + JUKE_FAKE_JITTER_MS + 300;   // the window covers the cast start and the cancel only
                st.since = 0;
            }
            return false;
        }
        Hit(bot, R_JUKE_HOLD);
        if (!st.logged)
        {
            st.logged = true;
            st.heldMs0 = now;
            if (AmdwowBotVerifyActive())
                AmdwowBotVerifyMark(Acore::StringFormat("JUKE hold {}: {} ({} ms cast) held, enemy interrupt ready: {}", bot->GetName(), si->SpellName[0], ct, st.who));
        }
        ++st.holds;
        st.lastHeld = now;
        return true;
    }
    bool InterruptWaiting(Player* bot)
    {
        if (!bot || bot->GetHealthPct() < 25.f)   // below this JukeHeld holds nothing
            return false;
        std::lock_guard l(jukeLock);
        auto it = jukeStates.find(bot->GetGUID().GetCounter());
        return it != jukeStates.end() && it->second.threat && NowMs() >= it->second.allowUntil;
    }
    bool CastLikelyCut(Player* bot, Unit* t, SpellInfo const* si)
    {
        constexpr float ON_IT_YD = 8.f;
        return (si ? JukeWouldHold(bot, si, t) : InterruptWaiting(bot)) || (t && t->IsPlayer() && PlayerbotAI::IsMelee(t->ToPlayer()) && t->GetVictim() == bot && bot->GetDistance(t) <= ON_IT_YD
            && !Controlled(t) && !t->HasAuraType(SPELL_AURA_MOD_ROOT));
    }

    bool WrathBeatsTicks(Player* bot, Unit* target)
    {
        SpellInfo const* wrath = sSpellMgr->GetSpellInfo(KnownRank(bot, 5176));
        return !bot->isMoving() && !bot->GetSpellHistory()->IsSchoolLocked(SPELL_SCHOOL_MASK_NATURE) && target->getClass() != CLASS_ROGUE
            && target->getClass() != CLASS_DRUID && !CastLikelyCut(bot, target, wrath) && !(wrath && BaitHeld(bot, wrath, target))
            && target->GetHealthPct() > INSTANT_KILL_HP;
    }
    bool MindBlastFirst(Player* bot, Unit* t, uint32 first)
    {
        constexpr float MIND_BLAST_YD = 28.f;
        constexpr uint32 PAIN = 589;
        uint32 const blast = KnownRank(bot, 8092);
        if (first != PAIN && !(cfg.newOrder & 2))
            return false;
        if (first == PAIN && (t->getClass() == CLASS_ROGUE || t->getClass() == CLASS_DRUID || CastLikelyCut(bot, t, cfg.newOrder & 2 ? sSpellMgr->GetSpellInfo(blast) : nullptr)))
            return false;
        return blast && AiFactory::GetPlayerSpecTab(bot) == PRIEST_TAB_SHADOW && Ready(bot, blast) && !bot->isMoving()
            && bot->GetDistance(t) <= MIND_BLAST_YD && bot->IsWithinLOSInMap(t) && !bot->IsNonMeleeSpellCast(false, false, true)
            && !ManaBurnDue(bot, t) && !BaitHeld(bot, sSpellMgr->GetSpellInfo(blast), t) && Judges(bot, CH_MIND_BLAST, 20);
    }
    bool TyphoonPays(Player* bot, Unit* t)
    {
        constexpr float TYPHOON_YD = 28.f;
        float const d = bot->GetDistance(t);
        if (!t->IsPlayer() || d > TYPHOON_YD || BreaksOnHit(t) || ImmuneTarget(bot, t) || !bot->IsWithinLOSInMap(t))
            return false;
        bool const melee = PlayerbotAI::IsMelee(t->ToPlayer()), held = Controlled(t) || t->HasAuraType(SPELL_AURA_MOD_ROOT);
        int32 lean = 15;
        lean += melee && !held ? (d <= 8.f ? 20 : 10) : 0;
        lean -= held ? 35 : 0;
        lean -= melee && d <= 8.f && FarLeapWithin(t, 1000) ? 20 : 0;
        lean += bot->GetHealthPct() < 50.f ? 10 : 0;
        lean += t->GetHealthPct() < 35.f ? 30 : 0;
        return Judges(bot, CH_TYPHOON, lean);
    }
    bool StarfirePays(Player* bot, Unit* t)
    {
        SpellInfo const* si = sSpellMgr->GetSpellInfo(KnownRank(bot, 2912));
        if (!si || !t->IsPlayer())
            return true;
        int32 const cast = int32(JukeCastTime(bot, si));
        bool const melee = PlayerbotAI::IsMelee(t->ToPlayer());
        int32 held = 0;
        for (AuraType type : { SPELL_AURA_MOD_STUN, SPELL_AURA_MOD_FEAR, SPELL_AURA_MOD_CONFUSE, SPELL_AURA_MOD_ROOT })
            if (type != SPELL_AURA_MOD_ROOT || melee)   // a rooted caster still kicks and shoots
                for (AuraEffect const* e : t->GetAuraEffectsByType(type))
                    held = std::max(held, e->GetBase()->GetDuration());
        int32 lean = -10;
        lean += held >= cast ? 45 : 0;
        lean -= CastLikelyCut(bot, t, si) && held < cast ? 30 : 0;
        lean -= t->getClass() == CLASS_HUNTER && PlayerKnowsReady(t->ToPlayer(), 5384) ? 20 : 0;   // Feign Death
        lean -= bot->HasAura(48517) ? 30 : bot->HasAura(48518) ? 10 : 0;
        lean += !melee && !PowerUp(t->ToPlayer()) ? 5 : 0;
        lean += t->GetHealthPct() < 45.f && t->GetHealthPct() > 15.f ? 10 : 0;   // one Starfire may end it, one Wrath doesn't
        return Judges(bot, CH_STARFIRE, lean);
    }
    // Fear and Howl of Terror are waiting for a kick right now (JukeHeld), so no other cast may wait for them
    bool FearWaitsForKick(Player* bot)
    {
        std::lock_guard l(jukeLock);
        auto it = jukeStates.find(bot->GetGUID().GetCounter());
        return it != jukeStates.end() && it->second.threat && it->second.fearSince && NowMs() - it->second.fearSince < JUKE_FEAR_MAX_WAIT_MS * it->second.fearPatience / 100;
    }
    // Cancels a fake cast (see JUKE_FAKE_MS) once its time is up, if the bot is still casting that spell: a kick that already landed has
    // ended it. Called once per bot per tick from the kit pass.
    void JukeFakeTick(Player* bot)
    {
        uint64 now = NowMs();
        uint32 spellId = 0;
        uint8 fakes = 0;
        {
            std::lock_guard l(jukeLock);
            auto it = jukeStates.find(bot->GetGUID().GetCounter());
            if (it == jukeStates.end() || !it->second.fakeCancelAt || now < it->second.fakeCancelAt)
                return;
            spellId = it->second.fakeSpell;
            fakes = it->second.fakes;
            it->second.fakeCancelAt = 0;
        }
        Spell* cur = bot->GetCurrentSpell(CURRENT_GENERIC_SPELL);
        if (!cur || cur->GetSpellInfo()->Id != spellId || cur->getState() == SPELL_STATE_FINISHED)
            return;   // a kick (or anything else) already ended the cast
        bot->InterruptNonMeleeSpells(false, spellId);   // outside the lock: it can reach the hold again
        {
            std::lock_guard l(jukeLock);
            JukeSt& st = jukeStates[bot->GetGUID().GetCounter()];
            st.allowUntil = 0;
            st.since = 0;
        }
        if (AmdwowBotVerifyActive())
            AmdwowBotVerifyMark(Acore::StringFormat("JUKE fake {}: spell {} cancelled, fake {} of {}", bot->GetName(), spellId, uint32(fakes), uint32(JUKE_FAKES_MAX)));
    }

    uint32 OwnInterruptReady(Player* bot, Unit* t)
    {
        float d = bot->GetDistance(t);
        for (InterruptSrc const& src : INTERRUPT_SRCS)
        {
            if (src.first == 49576)   // Death Grip is a pull, not a stop-cast answer
                continue;
            uint32 id = 0;
            for (uint32 r = src.first; r; r = sSpellMgr->GetNextSpellInChain(r))
                if (bot->HasSpell(r))
                    id = r;
            if (!id || bot->GetSpellHistory()->HasCooldown(id))
                continue;
            SpellInfo const* si = sSpellMgr->GetSpellInfo(id);
            if (!si || bot->GetSpellHistory()->HasGlobalCooldown(si))
                continue;
            if (InterruptImmune(t, si))
                continue;
            float reach = src.reach > 15.f ? src.reach : 5.f;   // melee ones: melee range now, not the threat margin
            if (d > reach || (reach > 15.f && !bot->IsWithinLOSInMap(t)))
                continue;
            if (src.first == 47528 && bot->GetPower(POWER_RUNIC_POWER) < 200) continue;
            if (src.first == 1766 && bot->GetPower(POWER_ENERGY) < 25) continue;
            if ((src.first == 6552 || src.first == 72) && bot->GetPower(POWER_RAGE) < 100) continue;
            if (int32 cost = si->CalcPowerCost(bot, si->GetSchoolMask()); si->PowerType == POWER_MANA && cost > 0 && int32(bot->GetPower(POWER_MANA)) < cost) continue;
            return id;
        }
        return 0;
    }

    constexpr uint32 JUKE_DODGE_LEFT_MS = 500, JUKE_DODGE_CHANCE = 75, JUKE_DODGE_GAP_MS = 6000;
    constexpr float JUKE_DODGE_YD = 5.5f;
    struct DodgeSt { uint64 scanAt = 0, nextDodgeAt = 0, seenEnd = 0; uint32 seenId = 0; };
    std::mutex dodgeLock;
    std::unordered_map<ObjectGuid::LowType, DodgeSt> dodgeStates;   // guarded by dodgeLock (the kit pass can run on map threads)
    void JukeDodgeTick(Player* bot)
    {
        Spell* cur = bot->GetCurrentSpell(CURRENT_GENERIC_SPELL);
        uint64 now = NowMs();
        if (!cur || cur->getState() != SPELL_STATE_PREPARING || cur->IsTriggered() || cur->GetCastTime() < int32(JUKE_CT_MIN_MS)
            || cur->GetCastTimeRemaining() < int32(JUKE_DODGE_LEFT_MS) || bot->GetHealthPct() < 25.f
            || (!bot->duel && (!cfg.scope || !bot->GetCombatManager().HasPvPCombat())))
        {
            if (!cur)
            {
                std::lock_guard l(dodgeLock);
                if (auto it = dodgeStates.find(bot->GetGUID().GetCounter()); it != dodgeStates.end() && now >= it->second.nextDodgeAt)
                    dodgeStates.erase(it);
            }
            return;
        }
        // Not in the instant the cast begins: the kicker must have had the time to see it. In duels heals were
        // given up 0 to 0.2 s after their start, many of them inside the paladin's own Divine Shield, where no kick lands.
        if (!CastNoticed(bot, bot, cur))
            return;
        uint32 const curId = cur->GetSpellInfo()->Id;
        uint64 const curEnd = now + uint64(cur->GetCastTimeRemaining());
        {
            std::lock_guard l(dodgeLock);
            DodgeSt& ds = dodgeStates[bot->GetGUID().GetCounter()];
            bool const same = ds.seenId == curId && (curEnd > ds.seenEnd ? curEnd - ds.seenEnd : ds.seenEnd - curEnd) <= 150;
            if (same || now < ds.scanAt || now < ds.nextDodgeAt)
                return;
            ds.scanAt = now + 200;
        }
        {
            std::lock_guard l(jukeLock);
            auto it = jukeStates.find(bot->GetGUID().GetCounter());
            if (it != jukeStates.end() && it->second.fakeCancelAt && it->second.fakeSpell == cur->GetSpellInfo()->Id)
                return;   // already a fake: JukeFakeTick ends it
        }
        std::list<Unit*> units;
        Acore::AnyUnfriendlyUnitInObjectRangeCheck chk(bot, bot, JUKE_DODGE_YD);
        Acore::UnitListSearcher<Acore::AnyUnfriendlyUnitInObjectRangeCheck> srch(bot, units, chk);
        Cell::VisitObjects(bot, srch, JUKE_DODGE_YD);
        for (Unit* u : units)
        {
            Player* e = u->ToPlayer();
            if (!e || !e->IsAlive() || Controlled(e) || !bot->IsValidAttackTarget(e) || !bot->CanSeeOrDetect(e) || !e->HasInArc(float(M_PI), bot)
                || !e->IsWithinMeleeRange(bot))
                continue;
            bool ready = false;
            for (uint32 first : { 1766u, 6552u, 72u, 47528u })
                if (PlayerKnowsReady(e, first) && !InterruptImmune(bot, sSpellMgr->GetSpellInfo(first)))
                    ready = (first == 1766 && e->GetPower(POWER_ENERGY) >= 25) || (first == 47528 && e->GetPower(POWER_RUNIC_POWER) >= 200)
                        || ((first == 6552 || first == 72) && WarriorKickReady(e, first)) || ready;
            if (!ready)
                continue;
            bool const dodge = urand(1, 100) <= JUKE_DODGE_CHANCE;
            {
                std::lock_guard l(dodgeLock);
                DodgeSt& ds = dodgeStates[bot->GetGUID().GetCounter()];
                ds.seenId = curId, ds.seenEnd = curEnd;
                if (dodge)
                    ds.nextDodgeAt = now + JUKE_DODGE_GAP_MS;
            }
            if (!dodge)
                return;
            uint32 id = curId;
            int32 left = cur->GetCastTimeRemaining();
            bot->InterruptNonMeleeSpells(false, id);
            Hit(bot, R_JUKE_DODGE);
            if (AmdwowBotVerifyActive())
                AmdwowBotVerifyMark(Acore::StringFormat("JUKE dodge {}: spell {} cancelled with {} ms left, {} in melee with its interrupt ready", bot->GetName(), id, left, e->GetName()));
            return;
        }
    }
    constexpr uint64 FIGHT_GAP_MS = 10000, FIGHT_DEATH_MS = 2000;
    struct FightLen { uint64 first = 0, last = 0; uint32 casts = 0; };
    std::mutex fightLenLock;
    std::unordered_map<uint32, FightLen> fightLen;
    std::atomic<uint32> fightDeaths[CX_N][4] = {};   // total, under 3 s, under 10 s, no cast
    void FightLenHit(Player* victim, Unit* attacker)
    {
        Player* ap = attacker ? attacker->GetCharmerOrOwnerPlayerOrPlayerItself() : nullptr;
        if (!ap || ap == victim)
            return;
        uint64 now = NowMs();
        std::lock_guard l(fightLenLock);
        if (fightLen.size() > 5000)
            fightLen.clear();
        FightLen& f = fightLen[victim->GetGUID().GetCounter()];
        if (!f.first || now - f.last > FIGHT_GAP_MS)
            f.first = now, f.casts = 0;
        f.last = now;
    }
    std::unordered_map<uint32, uint64> lastOwnCast;
    uint64 LastOwnCast(Player* p)
    {
        std::lock_guard l(fightLenLock);
        auto it = lastOwnCast.find(p->GetGUID().GetCounter());
        return it != lastOwnCast.end() ? it->second : 0;
    }
    void FightLenCast(Player* p)
    {
        std::lock_guard l(fightLenLock);
        if (lastOwnCast.size() > 5000)
            lastOwnCast.clear();
        lastOwnCast[p->GetGUID().GetCounter()] = NowMs();
        auto it = fightLen.find(p->GetGUID().GetCounter());
        if (it != fightLen.end() && NowMs() - it->second.last <= FIGHT_GAP_MS)
            ++it->second.casts;
    }
    void FightLenDeath(Player* p)
    {
        FightLen f;
        {
            std::lock_guard l(fightLenLock);
            auto it = fightLen.find(p->GetGUID().GetCounter());
            if (it == fightLen.end())
                return;
            f = it->second;
            fightLen.erase(it);
        }
        uint64 now = NowMs();
        if (now - f.last > FIGHT_DEATH_MS)
            return;
        Ctx c = CtxOf(p);
        uint64 len = now - f.first;
        ++fightDeaths[c][0];
        if (len < 3000) ++fightDeaths[c][1];
        if (len < 10000) ++fightDeaths[c][2];
        if (!f.casts) ++fightDeaths[c][3];
    }
    // The melee player a kiting hunter plays against: the duel opponent, else the nearest hostile melee player fighting the bot
    // within 30 yd. onMe: how many melee players have the bot as their victim within 10 yd.
    Player* HunterMeleeFoe(Player* bot, uint32* onMe = nullptr)
    {
        if (onMe) *onMe = 0;
        if (bot->duel)
        {
            Player* opp = bot->duel->Opponent;
            if (!opp || !opp->IsInWorld() || !opp->IsInMap(bot) || !PlayerbotAI::IsMelee(opp))
                return nullptr;
            if (onMe) *onMe = 1;
            return opp;
        }
        if (!cfg.scope)
            return nullptr;
        Player* best = nullptr;
        float bd = 30.f;
        for (auto const& [guid, ref] : bot->GetCombatManager().GetPvPCombatRefs())
        {
            Unit* u = ref->GetOther(bot);
            Player* x = u ? u->ToPlayer() : nullptr;
            if (!x || !x->IsInWorld() || !x->IsAlive() || !x->IsInMap(bot) || !bot->IsValidAttackTarget(x) || !PlayerbotAI::IsMelee(x))
                continue;
            float d = bot->GetDistance(x);
            constexpr float THREAT_RUN_YD = 15.f;
            bool onBot = x->GetVictim() == bot;
            if (!onBot && !(d < THREAT_RUN_YD && x->isMoving() && x->HasInArc(float(M_PI) / 2.f, bot)))
                continue;
            if (onMe && d < 10.f && onBot)
                ++*onMe;
            if (d < bd) { bd = d; best = x; }
        }
        return best;
    }
    GameObject* DuelFlag(Player* bot)
    {
        return bot->duel ? bot->GetMap()->GetGameObject(bot->GetGuidValue(PLAYER_DUEL_ARBITER)) : nullptr;
    }
    uint64 NowMsK() { return uint64(GameTime::GetGameTimeMS().count()); }
    bool ClipLocked(Player* bot)
    {
        std::lock_guard l(clipLockMx);
        auto it = clipLockUntil.find(bot->GetGUID().GetRawValue());
        bool locked = it != clipLockUntil.end() && NowMsK() < it->second;
        if (locked)
            ++clipLockSkips;
        return locked;
    }

    bool FormOk(Player* bot, uint32 f)
    {
        ShapeshiftForm form = bot->GetShapeshiftForm();
        if ((f & KF_CAT) && form != FORM_CAT) return false;
        if ((f & KF_BEAR) && form != FORM_BEAR && form != FORM_DIREBEAR) return false;
        if ((f & KF_NOFORM) && form != FORM_NONE && form != FORM_TREE && form != FORM_MOONKIN) return false;
        return true;
    }


    // Immunity as THIS bot meets it. A fixed list (Ice Block, Divine Shield, Hand of Protection
    // 1-3) counts Hand of Protection as full immunity, so casters would drop, run from and switch off a target their spells still hit.
    // So the core's own immunity state decides, for the school the bot deals: physical for melee and hunters, every magic school for
    // casters. Ice Block, Divine Shield and Cyclone (school immunity to all) count for everyone; Hand of Protection (physical damage
    // immunity) only for melee and hunters.
    SpellSchoolMask BotDamageSchool(Player const* bot)
    {
        return (PlayerbotAI::IsMelee(const_cast<Player*>(bot)) || bot->getClass() == CLASS_HUNTER) ? SPELL_SCHOOL_MASK_NORMAL : SPELL_SCHOOL_MASK_MAGIC;
    }
    bool ImmuneTarget(Player const* bot, Unit* t) { return t && t->IsImmunedToDamage(BotDamageSchool(bot)); }
    int32 SchoolImmuneLeftMs(Unit* t, uint32 want)
    {
        int32 left = 0;
        for (AuraType type : { SPELL_AURA_SCHOOL_IMMUNITY, SPELL_AURA_DAMAGE_IMMUNITY })
            for (AuraEffect const* e : t->GetAuraEffectsByType(type))
                if ((uint32(e->GetMiscValue()) & want) == want)
                    left = std::max(left, e->GetBase()->GetDuration() < 0 ? 60000 : e->GetBase()->GetDuration());
        return left;
    }
    int32 ImmuneLeftMs(Player const* bot, Unit* t) { return ImmuneTarget(bot, t) ? SchoolImmuneLeftMs(t, BotDamageSchool(bot)) : 0; }
    bool LandsAfterImmunity(Player const* bot, SpellInfo const* si, Unit* t)
    {
        int32 left = SchoolImmuneLeftMs(t, si->GetSchoolMask());
        return left > 0 && int32(si->CalcCastTime(const_cast<Player*>(bot))) >= left + IMMUNE_END_MARGIN_MS;
    }
    // Cloak of Shadows (hit roll) and Anti-Magic Shell (absorb) count when the spell arrives, so a cast that ends after them is started in time
    bool ShieldStopsMagic(Player const* bot, SpellInfo const* si, Unit* t, uint32 id)
    {
        Aura const* a = t->GetAura(id);
        return a && int32(si->CalcCastTime(const_cast<Player*>(bot))) < a->GetDuration() + IMMUNE_END_MARGIN_MS;
    }
    int32 ShieldImmuneLeftMs(Player const* bot, Unit* t)
    {
        if (!ImmuneTarget(bot, t))
            return 0;
        uint32 want = BotDamageSchool(bot);
        int32 left = 0;
        for (AuraType type : { SPELL_AURA_SCHOOL_IMMUNITY, SPELL_AURA_DAMAGE_IMMUNITY })
            for (AuraEffect const* e : t->GetAuraEffectsByType(type))
                if ((uint32(e->GetMiscValue()) & want) == want
                    && (e->GetSpellInfo()->GetEffectMechanicMask(e->GetEffIndex()) & (UI64LIT(1) << MECHANIC_IMMUNE_SHIELD)))
                    left = std::max(left, e->GetBase()->GetDuration() < 0 ? 60000 : e->GetBase()->GetDuration());
        return left;
    }
    bool ShieldImmune(Player const* bot, Unit* t) { return ShieldImmuneLeftMs(bot, t) > 0; }
    constexpr int32 BREAKER_MIN_LEFT_MS = 2500;
    bool BreakerWorth(Player const* bot, Unit* t) { return ShieldImmuneLeftMs(bot, t) > BREAKER_MIN_LEFT_MS; }

    // Hand of Freedom, Bladestorm, and the immunity above (a physical snare does not land through Hand of Protection)
    // With Entrapment (ranks 1 to 3) Frost Trap and Snake Trap root for 2 to 4 s (Survival and Marksmanship
    // use Frost Trap often). A slowed enemy still needs that root; without the talent the trap only slows it again.
    bool TrapHelps(Player const* bot, Unit* t)
    {
        bool const roots = bot->HasAura(19184) || bot->HasAura(19387) || bot->HasAura(19388);
        return roots ? !t->HasAuraType(SPELL_AURA_MOD_ROOT) : !Snared(t);
    }
    bool SnareImmune(Player const* bot, Unit* t) { return t->HasAura(1044) || t->HasAura(46924) || ImmuneTarget(bot, t); }
    // Frozen Power (63373 rank 1: Frost Shock roots 50 % of the time, 63374 rank 2: 100 %) on a target 15 yd or more away (stock Spell.dbc 63373/63685).
    // True when an Enhancement shaman with it should keep the shared shock for that root: a player, not rooted or otherwise controlled, not immune,
    // 15.5-25 yd (the margin over 15 is for the target closing in during the tick), and either it is moving or our Flame Shock is already on it
    // (the opener's Flame Shock still comes first on a standing target).
    bool FrozenRootWanted(Player* bot, Unit* t)
    {
        if (bot->getClass() != CLASS_SHAMAN || !t || !t->IsPlayer() || AiFactory::GetPlayerSpecTab(bot) != 1
            || !(bot->HasTalent(63373, bot->GetActiveSpec()) || bot->HasTalent(63374, bot->GetActiveSpec())))
            return false;
        float d = bot->GetDistance(t);
        if (d < 15.5f || d > 25.f || t->HasAuraType(SPELL_AURA_MOD_ROOT) || SnareImmune(bot, t) || Controlled(t))
            return false;
        if (t->isMoving())
            return true;
        for (uint32 fs : { 8050u, 8052u, 8053u, 10447u, 10448u, 29228u, 25457u, 49232u, 49233u })
            if (t->HasAura(fs, bot->GetGUID()))
                return true;
        return false;
    }

    bool FireCritCapped(Player* bot)
    {
        return bot->GetFloatValue(static_cast<uint16>(PLAYER_SPELL_CRIT_PERCENTAGE1) + SPELL_SCHOOL_FIRE) >= 130.f;
    }

    // An Elemental shaman's shock is the slow while a melee player is on the way to it: 8-25 yd off, not slowed, held or immune. Measured against melee:
    // Thunderstorm always went off, Frost Shock within 8 s seldom; whoever walked was back after 3.2 s, and
    // near the shaman it loses 8.1 % of its health a second against 2.3 %. The slow costs nothing: 6.7 % of the enemy's health a press, Flame Shock 3.5 %
    // with its ticks. SOURCE: IV-ELE "Thunderstorm / Earthbind / Frost Shock / Ghost Wolf to keep melee away". Flame Shock is the next shock (6 s, slow 8 s).
    bool MeleeSlowWanted(Player* bot, Unit* t)
    {
        if (bot->getClass() != CLASS_SHAMAN || !t || !t->IsPlayer() || AiFactory::GetPlayerSpecTab(bot) != 0 || !PlayerbotAI::IsMelee(t->ToPlayer()))
            return false;
        float d = bot->GetDistance(t);
        uint32 fr = KnownRank(bot, 8056);
        // Frozen Power 2/2 (63374, from VIP2 on): from 15 yd on the shock roots for 5 s (63685), so an enemy that is only slowed gets it as well
        bool const held = bot->HasAura(63374) && d >= 15.5f ? t->HasAuraType(SPELL_AURA_MOD_ROOT) : Snared(t);
        return d > 8.f && d <= 25.f && fr && Ready(bot, fr) && !held && !SnareImmune(bot, t) && !Controlled(t) && bot->IsWithinLOSInMap(t);
    }

    // Thunderstorm went off less than 2.5 s ago (the 1 s global cooldown and a try after it)
    bool JustThundered(Player* bot)
    {
        uint32 ts = KnownRank(bot, 51490);
        SpellInfo const* si = sSpellMgr->GetSpellInfo(ts);
        return si && bot->GetSpellHistory()->GetRemainingCooldown(ts) + 2500 > si->CategoryRecoveryTime;
    }

    bool EarthRootDue(Player* bot, Unit* t)
    {
        if (bot->getClass() != CLASS_SHAMAN || !t || !t->IsPlayer() || !(bot->HasAura(51485) || bot->HasAura(51486)) || !PlayerbotAI::IsMelee(t->ToPlayer()) || bot->GetDistance(t) > 8.f)
            return false;
        uint32 eb = KnownRank(bot, 2484);
        // the kit's steps don't run for a rooted shaman, so nothing may wait for the totem then
        return eb && Ready(bot, eb) && !Controlled(bot) && !bot->HasAuraType(SPELL_AURA_MOD_ROOT) && !Controlled(t) && !t->HasAuraType(SPELL_AURA_MOD_ROOT)
            && !SnareImmune(bot, t);
    }

    bool EleSetupWaits(Player* bot, Unit* t, bool purge = false)
    {
        if (bot->getClass() != CLASS_SHAMAN || !t || !t->IsPlayer() || AiFactory::GetPlayerSpecTab(bot) != 0 || !PlayerbotAI::IsMelee(t->ToPlayer())
            || bot->GetDistance(t) > 30.f)
            return false;
        bool const free = bot->GetDistance(t) <= 8.f && !Controlled(t) && !t->HasAuraType(SPELL_AURA_MOD_ROOT);
        if (!free && !purge)
            return false;
        auto ready = [&](uint32 first) { uint32 id = KnownRank(bot, first); return id && Ready(bot, id); };
        bool const better = (free && ready(51490) && !FarLeapWithin(t)) || (!InterruptWaiting(bot) && (ready(51505) || ready(421)));
        // during a global cooldown nothing counts as ready, but the reason stays: the 3 s run on
        if (SpellInfo const* ts = sSpellMgr->GetSpellInfo(KnownRank(bot, 51490)); !better && ts && bot->GetSpellHistory()->HasGlobalCooldown(ts))
            return false;
        static std::mutex lock;   // maps run in parallel
        static std::unordered_map<uint32, uint64> since;
        constexpr uint64 SETUP_MAX_MS = 3000;   // three global cooldowns (our choice)
        uint32 const low = bot->GetGUID().GetCounter();
        uint64 const at = uint64(GameTime::GetGameTimeMS().count());
        std::lock_guard l(lock);
        if (!better)
        {
            since.erase(low);
            return false;
        }
        uint64& first = since.try_emplace(low, at).first->second;
        if (at > first + 15000)   // from an earlier fight
            first = at;
        return at < first + SETUP_MAX_MS;
    }

    bool EleAttacksInstead(Player* bot, Unit* t, uint32 first)
    {
        int32 const worth = first == 2894 ? 125 : first == 370 ? 70 : 110;   // Fire Elemental, Purge, Heroism / Bloodlust
        return bot->getClass() == CLASS_SHAMAN && t && t->IsPlayer() && AiFactory::GetPlayerSpecTab(bot) == 0 && Judges(bot, CH_ELE_SETUP, worth - int32(bot->GetHealthPct())) && !bot->isMoving()
            && bot->GetDistance(t) <= 30.f && bot->IsWithinLOSInMap(t) && !bot->HasUnitFlag(UNIT_FLAG_SILENCED) && !JukeWouldHold(bot, sSpellMgr->GetSpellInfo(KnownRank(bot, 403)), t)
            && !ImmuneTarget(bot, t) && !BreaksOnHit(t) && !bot->GetSpellHistory()->IsSchoolLocked(SPELL_SCHOOL_MASK_NATURE);
    }

    bool FlameShockWeak(Player* bot, Unit* t)
    {
        if (!bot || bot->getClass() != CLASS_SHAMAN || !t || !t->IsPlayer())
            return false;
        if (MeleeSlowWanted(bot, t))
            return true;
        uint8 cls = t->ToPlayer()->getClass();
        if (cls == CLASS_ROGUE || cls == CLASS_DRUID)
            return false;
        uint8 spec = AiFactory::GetPlayerSpecTab(bot);
        if (spec == 1)   // Enhancement: the shared shock cooldown goes to Earth Shock, unless the Frozen Power root wants it
        {
            uint32 es = KnownRank(bot, 8042);
            return es && !bot->GetSpellHistory()->HasCooldown(es) && !FrozenRootWanted(bot, t);
        }
        // Elemental / Restoration: moving or nature-locked, Flame Shock is the instant that is left
        uint32 lb = KnownRank(bot, 403);
        return (spec != 0 || FireCritCapped(bot)) && lb && !JukeWouldHold(bot, sSpellMgr->GetSpellInfo(lb), t) && !bot->isMoving() && !bot->GetSpellHistory()->HasCooldown(lb)
            && bot->GetDistance(t) <= 30.f && bot->IsWithinLOSInMap(t);
    }

    bool FixedItemBuff(SpellInfo const* si)
    {
        if (si->SpellFamilyName != SPELLFAMILY_GENERIC)
            return false;
        bool any = false;
        for (uint8 i = 0; i < MAX_SPELL_EFFECTS; ++i)
            switch (si->Effects[i].ApplyAuraName)
            {
                case SPELL_AURA_NONE:
                    break;
                case SPELL_AURA_MOD_STAT: case SPELL_AURA_MOD_RATING: case SPELL_AURA_MOD_ATTACK_POWER: case SPELL_AURA_MOD_RANGED_ATTACK_POWER:
                case SPELL_AURA_MOD_DAMAGE_DONE: case SPELL_AURA_MOD_HEALING_DONE: case SPELL_AURA_MOD_RESISTANCE:
                    any = true;
                    break;
                default:
                    return false;
            }
        return any;
    }

    bool KitPurgeOk(Player* bot, Aura const* a);   // below (mage named list only, others 12 s for unnamed)

    bool PurgeWorthy(Unit* t, Player* bot = nullptr)
    {
        for (auto const& [id, app] : t->GetAppliedAuras())
        {
            Aura const* a = app->GetBase();
            SpellInfo const* si = a->GetSpellInfo();
            if (!app->IsPositive() || a->IsPassive() || si->Dispel != DISPEL_MAGIC || a->GetMaxDuration() < 1000 || a->GetMaxDuration() > 60000)
                continue;
            if (si->HasAttribute(SPELL_ATTR0_NO_IMMUNITIES) || si->HasAttribute(SPELL_ATTR1_NO_AURA_ICON))
                continue;
            if (FixedItemBuff(si))
                continue;
            if (bot && !KitPurgeOk(bot, a))
                continue;
            return true;
        }
        return false;
    }

    // something an enemy player put on the bot that a cleanse can take off (magic, curse, poison, disease)
    // dispel types (bit mask of 1 << DispelType) on the bot from enemy players
    uint32 HostileDispels(Player* bot, bool dotsToo = false)
    {
        uint32 mask = 0;
        bool const casts = PlayerbotAI::IsHeal(bot, true) || PlayerbotAI::IsCaster(bot, true);
        for (auto const& [id, app] : bot->GetAppliedAuras())
        {
            Aura const* a = app->GetBase();
            if (app->IsPositive() || a->IsPassive() || a->GetSpellInfo()->Dispel == DISPEL_NONE || a->GetDuration() < 2000)
                continue;
            constexpr uint32 CC_MECH = (1u << MECHANIC_CHARM) | (1u << MECHANIC_DISORIENTED) | (1u << MECHANIC_FEAR) | (1u << MECHANIC_ROOT)
                | (1u << MECHANIC_SILENCE) | (1u << MECHANIC_SLEEP) | (1u << MECHANIC_SNARE) | (1u << MECHANIC_STUN) | (1u << MECHANIC_FREEZE)
                | (1u << MECHANIC_HORROR) | (1u << MECHANIC_POLYMORPH) | (1u << MECHANIC_SAPPED) | (1u << MECHANIC_SHACKLE) | (1u << MECHANIC_DAZE);
            bool impairs = (a->GetSpellInfo()->GetAllEffectsMechanicMask() & CC_MECH) != 0;
            for (uint8 i = 0; i < MAX_SPELL_EFFECTS && !impairs; ++i)
                switch (a->GetSpellInfo()->Effects[i].ApplyAuraName)
                {
                    case SPELL_AURA_MOD_HEALING_PCT:
                        impairs = a->GetSpellInfo()->Effects[i].BasePoints < 0;
                        break;
                    case SPELL_AURA_HASTE_SPELLS: case SPELL_AURA_MOD_CASTING_SPEED_NOT_STACK:
                        impairs = casts && a->GetSpellInfo()->Effects[i].BasePoints < 0;
                        break;
                    case SPELL_AURA_MOD_STUN: case SPELL_AURA_MOD_ROOT: case SPELL_AURA_MOD_DECREASE_SPEED: case SPELL_AURA_MOD_SILENCE:
                    case SPELL_AURA_MOD_PACIFY: case SPELL_AURA_MOD_PACIFY_SILENCE: case SPELL_AURA_MOD_FEAR: case SPELL_AURA_MOD_CONFUSE:
                    case SPELL_AURA_MOD_CHARM: case SPELL_AURA_MOD_DISARM:
                        impairs = true;
                        break;
                    default:
                        break;
                }
            if (!impairs)
            {
                SpellInfo const* dsi = a->GetSpellInfo();
                bool periodic = dsi->HasAura(SPELL_AURA_PERIODIC_DAMAGE) || dsi->HasAura(SPELL_AURA_PERIODIC_DAMAGE_PERCENT) || dsi->HasAura(SPELL_AURA_PERIODIC_LEECH);
                if (!dotsToo || !periodic || !std::strcmp(dsi->SpellName[0], "Unstable Affliction") || !std::strcmp(dsi->SpellName[0], "Vampiric Touch"))
                    continue;
            }
            Unit* c = a->GetCaster();
            if (c && c->GetCharmerOrOwnerPlayerOrPlayerItself() && c->GetCharmerOrOwnerPlayerOrPlayerItself() != bot)
                mask |= 1u << a->GetSpellInfo()->Dispel;
        }
        for (auto const& [id, app] : bot->GetAppliedAuras())
            if (!app->IsPositive() && !std::strcmp(app->GetBase()->GetSpellInfo()->SpellName[0], "Unstable Affliction"))
                return mask & ~(1u << DISPEL_MAGIC);
        return mask;
    }

    bool CleanseWorthy(Player* bot) { return HostileDispels(bot) != 0; }

    constexpr float DOT_DISPEL_HP = 70.f;

    // what each self-cleanse removes (else a druid answers a magic root with Abolish Poison)
    uint32 CleanseMask(char const* name)
    {
        uint32 const M = 1u << DISPEL_MAGIC, C = 1u << DISPEL_CURSE, D = 1u << DISPEL_DISEASE, P = 1u << DISPEL_POISON;
        std::string n(name);
        if (n == "cleanse") return M | D | P;
        if (n == "dispel magic") return M;
        if (n == "abolish disease") return D;
        if (n == "cleanse spirit") return C | D | P;
        if (n == "cure toxins" || n == "abolish poison") return P;
        if (n == "remove curse") return C;
        if (n == "stoneform") return D | P;   // and bleeds (no dispel type)
        return 0;
    }

    bool FearClass(Unit* t)
    {
        uint8 c = t->getClass();
        return c == CLASS_WARLOCK || c == CLASS_PRIEST || c == CLASS_WARRIOR;
    }

    // a damage-over-time effect of ours (Rupture, Garrote, Deadly Poison...) on the target: it would break our own Blind/Gouge
    bool OwnDotOn(Player* bot, Unit* t)
    {
        for (AuraType type : { SPELL_AURA_PERIODIC_DAMAGE, SPELL_AURA_PERIODIC_DAMAGE_PERCENT, SPELL_AURA_PERIODIC_LEECH })
            for (AuraEffect const* e : t->GetAuraEffectsByType(type))
                if (e->GetCasterGUID() == bot->GetGUID() || (bot->GetPetGUID() && e->GetCasterGUID() == bot->GetPetGUID()))   // Cat Rake (59886) ticks break our own Scatter Shot
                    return true;
        return false;
    }

    constexpr int32 ELE_HEX_MS = 3500;
    constexpr float ELE_HEX_HEAL_HP = 50.f;
    // alone, a shaman heals into its own Hex up to here and attacks from here on: 75 to 95 %, each bot its own mark (our choice)
    float HexHealedHp(Player* bot) { return AmdwowDuelLabNeutral(bot) ? 85.f : 75.f + float(Hash(bot->GetGUID().GetCounter(), 8) % 21); }
    bool EleHexOpens(Player* bot, Unit* t)
    {
        return cfg.eleHexOpen && bot->getClass() == CLASS_SHAMAN && t && t->IsPlayer() && t->getClass() == CLASS_HUNTER && AiFactory::GetPlayerSpecTab(bot) == 0;
    }

    bool EleHexDue(Player* bot, Unit* t)
    {
        if (!EleHexOpens(bot, t))
            return false;
        uint32 hex = KnownRank(bot, 51514);
        SpellInfo const* si = sSpellMgr->GetSpellInfo(hex);
        return si && Ready(bot, hex) && t->GetHealthPct() >= 90.f && bot->GetHealthPct() >= 70.f && !bot->isMoving() && !Controlled(bot) && !Controlled(t)
            && bot->IsWithinCombatRange(t, si->GetMaxRange(false)) && bot->IsWithinLOSInMap(t) && !OwnDotOn(bot, t) && !ImmuneTarget(bot, t)
            && !t->IsImmunedToSpell(si);
    }

    // tries the class's spells of these roles, in table order; true when one went out
    constexpr float HYSTERIA_MIN_HP = 50.f, HYSTERIA_DROP_HP = 20.f;

    // Execute (5308) can hit this enemy: below 20 % health, or Sudden Death (52437) is up
    bool WarExecuteRange(Player* bot, Unit* t)
    {
        return bot->getClass() == CLASS_WARRIOR && t && (t->HealthBelowPct(20) || bot->HasAura(52437));
    }
    // Execute against a player waits while a stronger strike can go out. Measured on this server, damage of a landed
    // hit / of a press: Execute 112,000 / 51,000; Mortal Strike 286,000 / 109,000, Bloodthirst 236,000 / 68,000, Whirlwind 226,000 / 118,000,
    // Slam on Bloodsurge 210,000 / 207,000, Devastate 334,000 / 87,000. They are dodged alike. The guides put Execute first (Warcraft Tavern, WotLK
    // Arms PvP), but here weapon damage is multiplied (x42) and Execute has no weapon part.
    // Devastate has no cooldown, so Protection never needs Execute against a player.
    bool WarExecuteHeld(Player* bot, Unit* t)
    {
        constexpr uint32 MORTAL_STRIKE = 47486, BLOODTHIRST = 23881, WHIRLWIND = 1680, SLAM = 47475, BLOODSURGE = 46916, DEVASTATE = 47498;
        if (bot->getClass() != CLASS_WARRIOR || !t || !t->IsPlayer())
            return false;
        auto ready = [&](uint32 id)
        {
            SpellInfo const* si = sSpellMgr->GetSpellInfo(id);
            return OffCd(bot, id) && HasPowerFor(bot, si) && si->CheckShapeshift(bot->GetShapeshiftForm()) == SPELL_CAST_OK;
        };
        return ready(DEVASTATE) || ready(MORTAL_STRIKE) || ready(BLOODTHIRST) || (bot->HasAura(BLOODSURGE) && ready(SLAM))
            || (ready(WHIRLWIND) && !OwnKitUnsafe(bot, sSpellMgr->GetSpellInfo(WHIRLWIND), t));
    }

    bool ArmsKeepsRage(Player* bot, uint32 firstRank, Unit* t)
    {
        constexpr uint32 MORTAL_STRIKE = 47486, BLADESTORM = 46924;
        constexpr float KEEP_YD = 8.f;                       // reaches it within a second (our choice)
        uint32 id = 0;
        switch (firstRank)
        {
            case 12328: case 845: case 78: case 772:         // Sweeping Strikes, Cleave, Heroic Strike, Rend
                id = KnownRank(bot, firstRank);
                break;
            default:
                return false;
        }
        if (!id || bot->getClass() != CLASS_WARRIOR || bot->GetMostPointsTalentTree() != 0 || !bot->HasSpell(MORTAL_STRIKE) || !t || !t->IsPlayer() || !t->IsAlive()
            || bot->GetDistance(t) > KEEP_YD || !OffCd(bot, MORTAL_STRIKE) || bot->HasAura(BLADESTORM) || bot->HasUnitFlag(UNIT_FLAG_DISARMED)
            || WarExecuteRange(bot, t) || BreaksOnHit(t) || ImmuneTarget(bot, t))
            return false;
        SpellInfo const* si = sSpellMgr->GetSpellInfo(id);
        SpellInfo const* strike = sSpellMgr->GetSpellInfo(MORTAL_STRIKE);
        int32 const rage = int32(bot->GetPower(POWER_RAGE)), needed = strike->CalcPowerCost(bot, strike->GetSchoolMask());
        return rage - si->CalcPowerCost(bot, si->GetSchoolMask()) < needed || (firstRank == 772 && rage >= needed && bot->IsWithinMeleeRange(t));
    }

    bool WarHamstringHeld(Player* bot, Unit* t)
    {
        if (bot->getClass() == CLASS_WARRIOR && t && t->IsPlayer() && t->HealthBelowPct(20) && bot->GetMostPointsTalentTree() != 2 && bot->IsWithinMeleeRange(t))
            return true;   // the global cooldown and the rage go to Execute
        if (bot->getClass() != CLASS_WARRIOR || !t || !t->IsPlayer())
            return false;
        if (bot->GetMostPointsTalentTree() == 2)
        {
            constexpr uint32 SHIELD_SLAM = 23922, REVENGE = 6572, DEVASTATE = 20243;
            auto paid = [&](uint32 firstRank)
            {
                uint32 const id = KnownRank(bot, firstRank);
                SpellInfo const* si = id && OffCd(bot, id) ? sSpellMgr->GetSpellInfo(id) : nullptr;
                return si && int32(bot->GetPower(POWER_RAGE)) >= si->CalcPowerCost(bot, si->GetSchoolMask());
            };
            bool const melee = PlayerbotAI::IsMelee(t->ToPlayer());
            bool const ownStrike = paid(SHIELD_SLAM) || paid(DEVASTATE) || (paid(REVENGE) && bot->HasAuraState(AURA_STATE_DEFENSE));
            int32 lean = 10;
            lean -= !melee ? 40 : 0;
            lean -= t->isMoving() && (t->GetVictim() != bot || !t->HasInArc(float(M_PI), bot)) ? 35 : 0;
            lean -= melee && bot->GetHealthPct() < 40.f ? 15 : 0;
            lean += Controlled(t) || t->HasAuraType(SPELL_AURA_MOD_ROOT) ? 40 : 0;
            lean += ownStrike ? 15 : 0;
            lean += MeleeLands(bot, t, true) < STRIKE_POOR ? 10 : 0;
            return Judges(bot, CH_HAMSTRING, lean);
        }
        if (!bot->HasSpell(47486))
            return false;
        if (!bot->IsWithinMeleeRange(t) || (t->isMoving() && t->GetVictim() != bot))
            return false;
        // A warrior's opening Hamstring: waiting for the DEBUFF let a
        // dodged, parried or blocked Mortal Strike keep the snare off the target. Once Mortal Strike is on cooldown it has been tried: release.
        if (bot->GetSpellHistory()->HasCooldown(47486))
            return OverpowerFirst(bot, t);
        if (t->IsPlayer() && !PlayerbotAI::IsMelee(t->ToPlayer()))
            return false;
        return !t->HasAura(47486, bot->GetGUID());
    }

    constexpr float INVIS_HP = 35.f, INVIS_SAFE_YD = 30.f, INVIS_HIT_PCT = 1.f;
    uint32 InvisFadeMs(Player* bot)
    {
        uint32 cloak = bot->HasAura(54354) ? 3 : bot->HasAura(31575) ? 2 : bot->HasAura(31574) ? 1 : 0;   // Prismatic Cloak rank
        return 3000 - 1000 * cloak;
    }
    bool InvisFadeSafe(Player* bot, Unit* t)
    {
        uint32 fade = InvisFadeMs(bot);
        if (!fade)
            return true;   // instant: nothing to finish
        if (!t->IsPlayer())
            return false;
        if (bot->GetDistance(t) >= INVIS_SAFE_YD || !bot->IsWithinLOSInMap(t))
            return true;
        if (!Controlled(t))
            return false;
        for (AuraType type : { SPELL_AURA_MOD_STUN, SPELL_AURA_MOD_FEAR, SPELL_AURA_MOD_CONFUSE })
            for (AuraEffect const* eff : t->GetAuraEffectsByType(type))
                if (eff->GetBase()->GetDuration() >= 0 && uint32(eff->GetBase()->GetDuration()) < fade)
                    return false;
        return true;
    }
    bool InvisFadeHold(Player* bot, PlayerbotAI* ai, St& s)
    {
        if (!bot->HasAura(66))
        {
            s.invisHp = 0.f;   // also clears on death / duel end (the aura is gone)
            s.invisReleased = false;
            return false;
        }
        if (s.invisHp <= 0.f)
        {
            s.invisHp = bot->GetHealthPct();
            Note(bot, Acore::StringFormat("INVIS fade hold ({} ms fade, hp {}%)", InvisFadeMs(bot), uint32(s.invisHp)));
        }
        if (s.invisReleased)
            return false;
        if (bot->GetHealthPct() < s.invisHp - INVIS_HIT_PCT)
        {
            s.invisReleased = true;
            s.nextDef = 0;   // the low-health defensives may fire this tick
            Note(bot, Acore::StringFormat("INVIS fade hold released (hit: hp {}% from {}%)", uint32(bot->GetHealthPct()), uint32(s.invisHp)));
            return false;
        }
        if (bot->GetVictim())
            bot->AttackStop();
        Pause(ai, 300);
        return true;
    }

    float WalkAway(Player* bot, Unit* from, float d);
    bool MageInvisWalk(Player* bot, PlayerbotAI* ai, St& s, uint64 now)
    {
        constexpr float INVIS_WALK_YD = 25.f;
        if (bot->getClass() != CLASS_MAGE || !(bot->HasAura(32612) || (bot->HasAura(66) && !s.invisReleased)) || bot->IsRooted() || Controlled(bot))
            return false;
        Unit* foe = bot->duel ? static_cast<Unit*>(bot->duel->Opponent) : s.lastTarget ? ObjectAccessor::GetUnit(*bot, s.lastTarget) : nullptr;
        if (!foe || !foe->IsPlayer() || !foe->IsAlive() || !foe->IsInMap(bot) || bot->GetDistance(foe) >= INVIS_WALK_YD)
            return false;
        if (now < s.invisWalkAt)
            return true;
        float const walked = WalkAway(bot, foe, 12.f);
        if (walked <= 0.f)
            return false;
        uint32 const ms = uint32(walked / std::max(1.f, bot->GetSpeed(MOVE_RUN)) * 1000.f);
        s.invisWalkAt = now + ms;
        Pause(ai, ms + 100);
        Hit(bot, R_INVIS_WALK);
        return true;
    }

    bool EnemyBreakerReady(Unit* t, uint32 mask)
    {
        Player* p = t ? t->ToPlayer() : nullptr;
        if (!p)
            return false;
        auto rdy = [&](uint32 id) { return p->HasSpell(id) && !p->GetSpellHistory()->HasCooldown(id); };
        if (rdy(59752))
            return true;
        if (rdy(18499) && (mask & ((1u << MECHANIC_FEAR) | (1u << MECHANIC_SAPPED) | (1u << MECHANIC_KNOCKOUT))))
            return true;
        if (rdy(7744) && (mask & ((1u << MECHANIC_FEAR) | (1u << MECHANIC_CHARM) | (1u << MECHANIC_SLEEP))))
            return true;
        if (!p->GetSpellHistory()->HasCooldown(42292))
            for (uint8 slot : { EQUIPMENT_SLOT_TRINKET1, EQUIPMENT_SLOT_TRINKET2 })
                if (Item* it = p->GetItemByPos(INVENTORY_SLOT_BAG_0, slot))
                    if (ItemTemplate const* proto = it->GetTemplate())
                        for (uint8 i = 0; i < MAX_ITEM_PROTO_SPELLS; ++i)
                            if (proto->Spells[i].SpellId == 42292)
                                return true;
        return false;
    }

    uint32 SpellCdMs(SpellInfo const* si) { return si ? std::max(si->RecoveryTime, si->CategoryRecoveryTime) : 0; }

    // the wait ends after CC_BAIT_MAX_WAIT_MS (a target that never spends its breaker must not hold the long CC all fight)
    constexpr uint64 CC_BAIT_MAX_WAIT_MS = 6000;
    bool LongCcWaitsForBait(Player* bot, PlayerbotAI* ai, St& st, Unit* t, KitSpell const& k)
    {
        if (!t->IsPlayer() || bot->GetHealthPct() < 40.f || (k.role != K_FEAR && k.role != K_STUN && k.role != K_INCAP))
            return false;
        SpellInfo const* mine = sSpellMgr->GetSpellInfo(SpellId(ai, k.name));
        if (SpellCdMs(mine) < 30000)
            return false;
        if (std::string who; bot->getClass() == CLASS_WARLOCK && !mine->CalcCastTime() && EnemyInterruptReady(bot, who))
            return false;
        uint32 mask = 0;
        if (mine->Mechanic)
            mask |= 1u << mine->Mechanic;
        for (uint8 e = 0; e < MAX_SPELL_EFFECTS; ++e)
            if (mine->Effects[e].Mechanic)
                mask |= 1u << mine->Effects[e].Mechanic;
        if (!EnemyBreakerReady(t, mask))
        {
            st.baitSince = 0;
            st.baitLogged = false;
            return false;
        }
        uint64 now = NowMs();
        if (!st.baitSince)
            st.baitSince = now;
        if (now - st.baitSince > CC_BAIT_MAX_WAIT_MS)
        {
            if (AmdwowBotVerifyActive() && st.baitLogged)
            {
                AmdwowBotVerifyMark(Acore::StringFormat("CCBAIT release {}: {} on {}, waited over {} ms, target breaker still unspent", bot->GetName(), k.name, t->GetName(), CC_BAIT_MAX_WAIT_MS));
                st.baitLogged = false;
            }
            return false;
        }
        for (KitSpell const& o : KIT)
        {
            if (&o == &k || o.role != k.role || (o.cls && o.cls != bot->getClass()) || !o.cls)
                continue;
            uint32 oid = SpellId(ai, o.name);
            SpellInfo const* osi = sSpellMgr->GetSpellInfo(oid);
            if (!osi || SpellCdMs(osi) > 15000 || !Ready(bot, oid) || t->IsImmunedToSpell(osi))
                continue;
            DiminishingGroup dg = GetDiminishingReturnsGroupForSpell(osi, false);
            if (dg != DIMINISHING_NONE && t->GetDiminishing(dg) >= DIMINISHING_LEVEL_IMMUNE)
                continue;
            if (AmdwowBotVerifyActive() && !st.baitLogged)
            {
                AmdwowBotVerifyMark(Acore::StringFormat("CCBAIT hold {}: {} on {} waits, target breaker ready (mask {:#x}), bait {} first", bot->GetName(), k.name, t->GetName(), mask, o.name));
                st.baitLogged = true;
            }
            return true;
        }
        if (AmdwowBotVerifyActive() && !st.baitLogged)
        {
            AmdwowBotVerifyMark(Acore::StringFormat("CCBAIT release {}: {} on {} goes out, target breaker ready but no cheaper same-role CC castable", bot->GetName(), k.name, t->GetName()));
            st.baitLogged = true;
        }
        return false;
    }

    // The pressure step must not spend its 8-18 s roll before knowing
    // that something can go out, else a roll that falls inside the global cooldown (or a cast) is lost. Some row of these roles is castable right now:
    // known, off cooldown, off the global cooldown, and in its range.
    bool KitRowReady(Player* bot, PlayerbotAI* ai, Unit* t, std::initializer_list<uint8> roles)
    {
        for (KitSpell const& k : KIT)
        {
            if ((k.cls && k.cls != bot->getClass()) || std::find(roles.begin(), roles.end(), k.role) == roles.end())
                continue;
            uint32 id = SpellId(ai, k.name);
            SpellInfo const* si = id ? sSpellMgr->GetSpellInfo(id) : nullptr;
            if (!si || !Ready(bot, id))
                continue;
            float range = si->GetMaxRange(false);
            if ((k.flags & KF_PB) && bot->GetDistance(t) > 8.f)
                continue;
            if (range <= 0.f || ((k.flags & KF_MELEE) ? bot->IsWithinMeleeRange(t) : bot->IsWithinCombatRange(t, range)))
                return true;
        }
        return false;
    }

    void WarlockKitWhy(Player* bot, char const* spell, char const* why, char const* reason, uint32 code = 0)
    {
        if (bot->getClass() != CLASS_WARLOCK || !AmdwowBotVerifyActive())
            return;
        thread_local std::unordered_map<std::string, uint64> last;
        uint64 const now = NowMs();
        uint64& at = last[Acore::StringFormat("{}|{}|{}", bot->GetGUID().GetCounter(), spell, reason)];
        if (at && now - at < 4000)
            return;
        if (last.size() > 2048)
            last.clear();
        last[Acore::StringFormat("{}|{}|{}", bot->GetGUID().GetCounter(), spell, reason)] = now;
        AmdwowBotVerifyMark(Acore::StringFormat("WARLOCKWHY {}: {} refused ({}) by [{}] {}", bot->GetName(), spell, why, reason, code));
    }

    float DangerShift(Player* bot, St const& s);   // below, with HpDrop

    bool SoonInReach(Player* bot, Unit* t)
    {
        constexpr float SOON_S = 2.f, LEAP_YD = 25.f, SPREE_YD = 10.f;
        float const gap = bot->GetDistance(t);
        if (bot->IsWithinMeleeRange(t) || (gap <= LEAP_YD && OffCd(bot, 36554)) || (gap <= SPREE_YD && OffCd(bot, 51690)))
            return true;
        if (bot->HasAuraType(SPELL_AURA_MOD_ROOT))
            return false;
        bool const runsOff = t->isMoving() && !t->HasInArc(float(M_PI), bot);
        float const speed = bot->GetSpeed(MOVE_RUN) - (runsOff ? t->GetSpeed(MOVE_RUN) : 0.f);
        return speed > 0.f && gap / speed <= SOON_S;
    }

    constexpr uint32 SHADOW_DANCE = 51713, HYSTERIA = 49016, UNBREAKABLE_ARMOR = 51271;
    bool DanceStrikeFirst(Player* bot, Unit* t, uint32 first)
    {
        constexpr uint32 AMBUSH = 8676, CHEAP_SHOT = 1833, ADRENALINE_RUSH = 13750;
        if (!bot->HasAura(SHADOW_DANCE) || !t || !t->IsPlayer() || !bot->IsWithinMeleeRange(t) || BreaksOnHit(t) || ImmuneTarget(bot, t))
            return false;
        auto paid = [&](uint32 rank)
        {
            SpellInfo const* si = KnownRank(bot, rank) ? sSpellMgr->GetSpellInfo(KnownRank(bot, rank)) : nullptr;
            return si && int32(bot->GetPower(POWER_ENERGY)) >= si->CalcPowerCost(bot, si->GetSchoolMask());
        };
        SpellInfo const* cheap = sSpellMgr->GetSpellInfo(CHEAP_SHOT);   // the third stun in a row does nothing
        bool const stuns = !Controlled(t) && !t->IsImmunedToSpell(cheap) && t->GetDiminishing(GetDiminishingReturnsGroupForSpell(cheap, false)) < DIMINISHING_LEVEL_3;
        bool const now = (HasDagger(bot) && !t->HasInArc(float(M_PI), bot) && paid(AMBUSH)) || (stuns && paid(CHEAP_SHOT));
        bool const plate = t->getClass() == CLASS_WARRIOR || t->getClass() == CLASS_PALADIN || t->getClass() == CLASS_DEATH_KNIGHT;
        int32 lean = now ? 40 : first == ADRENALINE_RUSH ? -30 : 10;
        lean -= plate && t->GetHealthPct() >= 75.f ? 20 : 0;   // lives through the Dance
        return Judges(bot, CH_DANCE, lean);
    }
    int32 BurstLean(Player* bot, uint32 first, Unit* t)
    {
        int32 lean = StyleOf(bot).burstEarly ? 10 : -10;
        if (Controlled(t))   // Shadow Dance brings a stun of its own, so it is kept for later there
            lean += first == SHADOW_DANCE ? -15 : 20;
        lean += EnemyBreakerReady(t, 1u << MECHANIC_STUN) ? -10 : 15;
        lean += t->GetHealthPct() < 45.f ? 35 : t->GetHealthPct() < 70.f ? 15 : 0;
        if (first == UNBREAKABLE_ARMOR)   // armor too: worth more under a melee's swings
            lean += t->GetVictim() == bot && PlayerbotAI::IsMelee(t->ToPlayer()) ? 15 : 0;
        else if (bot->GetHealthPct() < 60.f && first == SHADOW_DANCE)   // now or never
            lean += 15;
        return lean;
    }
    constexpr int32 DANCE_ENERGY = 70, DANCE_ENERGY_MIN = 60;   // MIN: one Ambush
    constexpr uint64 DANCE_POOL_MS = 5000, DANCE_POOL_AGAIN_MS = 12000;
    std::mutex poolLock;   // the kit pass can run on map threads
    std::unordered_map<ObjectGuid::LowType, uint64> poolSince;
    bool PoolTimeLeft(Player* bot)   // starts the wait at the first question; so it is asked last
    {
        uint64 const now = NowMs();
        std::lock_guard l(poolLock);
        uint64& since = poolSince[bot->GetGUID().GetCounter()];
        if (!since || now - since >= DANCE_POOL_AGAIN_MS)
            since = now;
        return now - since < DANCE_POOL_MS;
    }
    bool DancePools(Player* bot, Unit* t)
    {
        return (cfg.newOrder & 4) && bot->getClass() == CLASS_ROGUE && t && t->IsPlayer() && HasDagger(bot) && OffCd(bot, SHADOW_DANCE) && !bot->HasAura(SHADOW_DANCE)
            && int32(bot->GetPower(POWER_ENERGY)) < DANCE_ENERGY && bot->IsWithinMeleeRange(t) && !Controlled(bot) && !BreaksOnHit(t) && !ImmuneTarget(bot, t)
            && Judges(bot, CH_BURST_NOW, BurstLean(bot, SHADOW_DANCE, t)) && PoolTimeLeft(bot);
    }
    // In the Dance: can an Ambush or a Cheap Shot still go, now or once the energy is back? Behind the enemy, or behind it in a step because it is held or
    // fights somebody else (not with rooted legs), or in front with a stun that still holds it.
    bool DanceChance(Player* bot, Unit* t)
    {
        constexpr uint32 AMBUSH = 8676, CHEAP_SHOT = 1833;
        Aura const* dance = bot->GetAura(SHADOW_DANCE);
        if (!dance || !t || !t->IsPlayer() || !HasDagger(bot) || bot->HasAuraType(SPELL_AURA_MOD_DISARM) || Controlled(bot) || !bot->IsWithinMeleeRange(t)
            || BreaksOnHit(t) || ImmuneTarget(bot, t))
            return false;
        auto paidInTime = [&](uint32 rank)
        {
            SpellInfo const* si = KnownRank(bot, rank) ? sSpellMgr->GetSpellInfo(KnownRank(bot, rank)) : nullptr;
            return si && si->CalcPowerCost(bot, si->GetSchoolMask()) - int32(bot->GetPower(POWER_ENERGY)) < dance->GetDuration() / 100;   // 10 energy a second
        };
        bool const behind = !t->HasInArc(float(M_PI), bot), elsewhere = t->GetVictim() && t->GetVictim() != bot;
        if (behind || ((Controlled(t) || elsewhere) && !bot->HasUnitState(UNIT_STATE_ROOT)))
            return paidInTime(AMBUSH);
        SpellInfo const* cheap = sSpellMgr->GetSpellInfo(CHEAP_SHOT);
        return !Controlled(t) && !t->IsImmunedToSpell(cheap) && t->GetDiminishing(GetDiminishingReturnsGroupForSpell(cheap, false)) < DIMINISHING_LEVEL_3
            && paidInTime(CHEAP_SHOT);
    }
    bool DanceHolds(Player* bot, Unit* t, SpellInfo const* si)
    {
        if (!(cfg.newOrder & 4) || bot->getClass() != CLASS_ROGUE || !si)
            return false;
        switch (si->GetFirstRankSpell()->Id)
        {
            case 1776: case 2094: case 51722:   // Gouge, Blind, Dismantle
                if (bot->GetHealthPct() < 35.f)
                    return false;
                break;
            case 16511: case 1752: case 53: case 5938: case 14278:   // Hemorrhage, Sinister Strike, Backstab, Shiv, Ghostly Strike
            case 5171: case 1943: case 2098: case 703: case 13877:   // Slice and Dice, Rupture, Eviscerate, Garrote, Blade Flurry
                break;
            default:
                return false;
        }
        Unit* foe = t && t != bot ? t : bot->GetVictim();
        return bot->HasAura(SHADOW_DANCE) ? DanceChance(bot, foe) : !Stealthed(bot) && DancePools(bot, foe);
    }
    bool BurstWaits(Player* bot, uint32 first, Unit* t)
    {
        if (!t || !t->IsPlayer())
            return false;
        if (first == 13750 || first == 13877)
        {
            constexpr int32 RUSH_ENERGY = 70;
            return !SoonInReach(bot, t) || StunStrike(bot, t, first == 13877) || DanceStrikeFirst(bot, t, first)   // Blade Flurry costs energy, the rush brings it
                || (first == 13750 && Judges(bot, CH_RUSH, int32(bot->GetPower(POWER_ENERGY)) - RUSH_ENERGY));
        }
        if (first != SHADOW_DANCE && first != HYSTERIA && first != UNBREAKABLE_ARMOR)
            return false;
        if (!bot->IsWithinMeleeRange(t))
            return true;
        if (first == SHADOW_DANCE && (cfg.newOrder & 4) && int32(bot->GetPower(POWER_ENERGY)) < DANCE_ENERGY_MIN)
            return true;
        int32 const pool = first == SHADOW_DANCE && (cfg.newOrder & 4) ? std::clamp(int32(bot->GetPower(POWER_ENERGY)) - DANCE_ENERGY, -40, 20) : 0;
        return !Judges(bot, CH_BURST_NOW, BurstLean(bot, first, t) + pool);
    }

    // TryKit draws the order of a role by lot. A lot is right where players differ (which stun,
    // which burst button); it is wrong where one button is simply better. At KIT_CRITICAL_HP or less the defensive and heal rows go by this list instead:
    // a mage at 7 % would press Mana Shield, Invisibility or Cold Snap with Ice Block ready.
    // 1-9 = a lifesaver (LastResort presses only these), KIT_RANK_SMALL = not listed, above = only when nothing else goes. Equal rank: the lot, as before.
    // From the class guides: Mage, Icy Veins Frost: Ice Block for lethal pressure, Cold Snap resets it, Ice Barrier the "strongest
    // defensive you can reliably" use, Mana Shield "filler". Rogue, Warcraft Tavern: a damage over time on you negates Vanish, so Cloak of Shadows is before it;
    // Preparation once the key cooldowns are spent. Priest, Warcraft Tavern / Icy Veins Disc and Shadow: Pain Suppression, Dispersion, Desperate Prayer below
    // 35 %. Warrior, Warcraft Tavern Prot: Shield Wall when focused, Last Stand critical. Druid, Warcraft Tavern Resto: Swiftmend and Nature's Swiftness are
    // the emergency heals. Death knight: Icebound Fortitude and Vampiric Blood below 35 %, Death Pact last. Lay on Hands before Divine Protection and Hand of
    // Protection: their Forbearance would lock it. The order between two buttons that a guide names without ranking them is our choice.
    constexpr uint32 KIT_RANK_SMALL = 10;
    uint32 KitRank(uint8 cls, char const* name)
    {
        struct R { uint8 cls; char const* name; uint8 rank; };
        static constexpr R RANK[] = {
            { CLASS_WARRIOR, "shield wall", 1 }, { CLASS_WARRIOR, "last stand", 2 }, { CLASS_WARRIOR, "enraged regeneration", 3 },
            { CLASS_PALADIN, "divine shield", 1 }, { CLASS_PALADIN, "lay on hands", 2 }, { CLASS_PALADIN, "divine protection", 3 },
            { CLASS_PALADIN, "hand of protection", 4 }, { CLASS_PALADIN, "holy shock", 5 },
            { CLASS_HUNTER, "deterrence", 1 },
            { CLASS_ROGUE, "evasion", 1 }, { CLASS_ROGUE, "cloak of shadows", 2 }, { CLASS_ROGUE, "vanish", 3 }, { CLASS_ROGUE, "preparation", 4 },
            { CLASS_PRIEST, "pain suppression", 1 }, { CLASS_PRIEST, "dispersion", 1 }, { CLASS_PRIEST, "guardian spirit", 2 }, { CLASS_PRIEST, "desperate prayer", 3 },
            { CLASS_PRIEST, "power word: shield", 4 }, { CLASS_PRIEST, "penance", 5 },
            { CLASS_SHAMAN, "shamanistic rage", 1 }, { CLASS_SHAMAN, "tidal force", 1 }, { CLASS_SHAMAN, "nature's swiftness", 2 }, { CLASS_SHAMAN, "riptide", 5 },
            { CLASS_MAGE, "ice block", 1 }, { CLASS_MAGE, "cold snap", 2 }, { CLASS_MAGE, "ice barrier", 3 }, { CLASS_MAGE, "mana shield", 11 },
            { CLASS_MAGE, "invisibility", 12 },
            { CLASS_DRUID, "survival instincts", 1 }, { CLASS_DRUID, "barkskin", 2 }, { CLASS_DRUID, "frenzied regeneration", 3 },
            { CLASS_DRUID, "nature's swiftness", 1 }, { CLASS_DRUID, "swiftmend", 2 },
            { CLASS_DEATH_KNIGHT, "icebound fortitude", 1 }, { CLASS_DEATH_KNIGHT, "vampiric blood", 2 }, { CLASS_DEATH_KNIGHT, "anti-magic shell", 3 },
            { CLASS_DEATH_KNIGHT, "rune tap", 4 }, { CLASS_DEATH_KNIGHT, "death pact", 5 },
            { 0, "shadowmeld", 12 },
        };
        for (R const& r : RANK)
            if (r.cls == cls && !std::strcmp(r.name, name))
                return r.rank;
        return KIT_RANK_SMALL;
    }

    bool HunterBurstRunning(Player const* bot) { return bot->HasAura(34471) || bot->HasAura(3045); }   // Bestial Wrath itself sits on the pet; on the hunter it is The Beast Within

    bool TryKit(Player* bot, PlayerbotAI* ai, St& s, Unit* t, std::initializer_list<uint8> roles, bool allowBreak, char const* why,
                uint32 need = 0)
    {
        float const danger = DangerShift(bot, s);
        float dist = bot->GetDistance(t);
        // a bot fighting a player while on a ground mount gets off it to use its kit
        // (never on a flying mount: it would fall)
        if (bot->IsMounted() && bot->IsInCombat() && t->ToPlayer() && dist < 40.f && !bot->HasAuraType(SPELL_AURA_FLY)
            && !bot->HasAuraType(SPELL_AURA_MOD_INCREASE_MOUNTED_FLIGHT_SPEED) && !bot->IsFlying())
        {
            bot->RemoveAurasByType(SPELL_AURA_MOUNTED);
            ++kitDismounts;
        }
        bool const lastResort = !std::strcmp(why, "last resort");   // LastResort: only the lifesavers of KitRank
        for (uint8 role : roles)
        {
            if (role == K_DEF && DefenseWaits(bot))   // or a small button would go first and lock the big one out
                continue;
            // this bot's favourites first, with a little randomness each time
            std::vector<std::pair<uint32, KitSpell const*>> order;
            for (size_t i = 0; i < std::size(KIT); ++i)
                if ((KIT[i].cls == 0 || KIT[i].cls == bot->getClass()) && KIT[i].role == role)
                {
                    bool mf = role == K_INT && KIT[i].cls == CLASS_DEATH_KNIGHT && !std::strcmp(KIT[i].name, "mind freeze");
                    uint32 tier = 0;
                    // Nature's Swiftness must not be spent on Nourish: if the three druid cast-time heals are ordered by
                    // the per-bot draw below, Regrowth or Nourish eats the buff right after the press. So with it up Healing Touch
                    // is first. SOURCE: WT-RESTO panic macro "Nature's Swiftness then Healing Touch".
                    bool const nsHt = role == K_HEAL && KIT[i].cls == CLASS_DRUID && bot->HasAura(17116) && !std::strcmp(KIT[i].name, "healing touch");
                    if ((role == K_DEF || role == K_IHEAL) && bot->GetHealthPct() <= KIT_CRITICAL_HP + danger)
                    {
                        uint32 const rank = KitRank(KIT[i].cls, KIT[i].name);
                        if (lastResort && rank >= KIT_RANK_SMALL)
                            continue;
                        tier = 1000u * rank;
                    }
                    // the racial interrupt (2 min) after the class's own kick
                    else if (role == K_INT && !KIT[i].cls)
                        tier = 1000u;

                    order.push_back({ (mf || nsHt) ? 0u : tier + 1u + (AmdwowDuelLabNeutral(bot) ? 50u : Hash(bot->GetGUID().GetCounter(), 100 + uint32(i)) % 100) + urand(0, 45), &KIT[i] });
                }
            std::sort(order.begin(), order.end(), [](auto const& a, auto const& b) { return a.first < b.first; });
            for (auto const& [prio, kp] : order)
            {
                KitSpell const& k = *kp;
                if ((k.cls && k.cls != bot->getClass()) || k.role != role || (need && !(k.flags & need)))
                    continue;
                if ((k.flags & KF_MELEEONLY) && !MeleeHittingBot(bot, t, t->IsPlayer() && t->getClass() != CLASS_HUNTER && !std::strcmp(k.name, "evasion")))
                    continue;
                if ((k.flags & KF_CRITICAL) && bot->GetHealthPct() >= KIT_CRITICAL_HP + danger)
                    continue;
                if ((k.flags & KF_BREAKS) && !allowBreak)
                    continue;
                if (std::strcmp(why, "bursted") && std::strcmp(why, "kill window") && LongCcWaitsForBait(bot, ai, s, t, k))
                {
                    Hit(bot, R_CC_BAIT_FIRST);
                    WarlockKitWhy(bot, k.name, why, "waits for a cheaper crowd control to draw the breaker");
                    continue;
                }
                if (t->IsPlayer() && (role == K_STUN || role == K_INCAP || role == K_FEAR || role == K_ROOT))
                    if (SpellInfo const* csi = sSpellMgr->GetSpellInfo(SpellId(ai, k.name)))
                    {
                        DiminishingGroup cdg = GetDiminishingReturnsGroupForSpell(csi, false);
                        if (t->IsImmunedToSpell(csi) || (cdg != DIMINISHING_NONE && t->GetDiminishing(cdg) >= DIMINISHING_LEVEL_IMMUNE))
                            { WarlockKitWhy(bot, k.name, why, "target immune or DR immune", 0); continue; }
                    }
                if (role == K_INT && t->IsPlayer() && InterruptImmune(t, sSpellMgr->GetSpellInfo(SpellId(ai, k.name))))
                {
                    Hit(bot, R_INTO_DEFENSE);
                    continue;
                }
                if ((k.flags & KF_MAGICDMG) && !(need & KF_MAGICDMG))
                    continue;
                if ((k.flags & KF_ANTICAST) && !(need & KF_ANTICAST) && NoSpellsFoe(t))
                    continue;
                if (k.cls == CLASS_ROGUE && !std::strcmp(k.name, "evasion") && EvasionIdle(bot, t))
                    continue;
                // no Cloak of Shadows while its own Dismantle holds the enemy's weapon (a crowd control cast is still answered)
                if (role == K_DEF && !(need == KF_ANTICAST && s.antiCcMech) && ShieldDoubled(bot, t, SpellId(ai, k.name)))
                    continue;
                // Spell Reflection: the "low health" / "bursted" passes let every K_DEF row through, e.g.
                // against a paladin or an enhancement shaman with nothing to reflect). Those passes now press it only while the enemy is casting, or
                // pre-emptively against a priest, mage or warlock (WT Prot PvP: an answer to casts). The CC-cast and magic-damage passes ask for KF_ANTICAST and stay.
                if (k.cls == CLASS_WARRIOR && !std::strcmp(k.name, "spell reflection") && !(need & KF_ANTICAST) && !CastNoticed(bot, t, CurrentCast(t)))
                {
                    Player* tp = t->ToPlayer();
                    if (!tp || (tp->getClass() != CLASS_PRIEST && tp->getClass() != CLASS_MAGE && tp->getClass() != CLASS_WARLOCK))
                        continue;
                }
                if (k.cls == CLASS_PRIEST && !std::strcmp(k.name, "inner focus") && bot->GetHealthPct() > 50.f && t->GetHealthPct() > 35.f)
                    continue;
                // Psychic Horror from the "pressure" roll on healthy, not casting healers / casters at 16-18 yd, before any Silence, wastes
                // the 2 min cooldown and its disarm for 3 s of stun. Icy Veins Shadow PvP: "offensively to crowd control someone, or defensively as a
                // disarm against a melee damage dealer"; Warcraft Tavern Shadow PvP: use it "after the silence is complete". The random pressure roll keeps it
                // for those: a melee (disarm), a cast to cut, or a silenced target. Kill window, peel and escape passes are unchanged. Reading of "pressure": our choice.
                if (k.cls == CLASS_PRIEST && !std::strcmp(k.name, "psychic horror") && !std::strcmp(why, "pressure") && !t->IsNonMeleeSpellCast(false)
                    && !t->HasAura(15487) && !(t->IsPlayer() && PlayerbotAI::IsMelee(t->ToPlayer())))
                    continue;
                // Gift of the Naaru has one health line for every class, the stock racial trigger's "medium health"
                // (AiPlayerbot.MediumHealth, 65; our choice, no guide number). Without it the instant-heal pass pressed it above 70 %.
                if (!std::strcmp(k.name, "gift of the naaru") && bot->GetHealthPct() >= sPlayerbotAIConfig.MediumHealth)
                    continue;
                // Death Pact needs a live
                // ghoul or gargoyle (tempsummon 26125 / 27829).
                if (k.cls == CLASS_DEATH_KNIGHT && !std::strcmp(k.name, "death pact"))
                {
                    bool minion = false;
                    for (Unit* c : bot->m_Controlled)
                        if (c && c->IsAlive() && c->ToCreature() && (c->GetEntry() == 26125 || c->GetEntry() == 27829))
                            minion = true;
                    if (!minion)
                        continue;
                }
                if (role == K_STUN && !std::strcmp(k.name, "dismantle") && !std::strncmp(why, "interrupt", 9))
                {
                    Hit(bot, R_DISMANTLE_NO_INT);
                    continue;
                }
                if (bot->getClass() == CLASS_ROGUE && k.role == K_INCAP)
                {
                    bool blind = std::strcmp(k.name, "blind") == 0;
                    if (OwnDotOn(bot, t))
                        continue;
                    if (!blind && std::strcmp(why, "reset") == 0)
                        continue;
                }
                // Repentance breaks within a second if the paladin's own damage over time ticks on the target, e.g.
                // Blood Corruption (53742, the Seal of Corruption DoT),
                // which wastes the GCD, the 60 s cooldown and the window. Same rule as the rogue / hunter windows: no
                // Repentance on a target with the paladin's own periodic damage, also as the panic window (no exemption: our choice).
                if (bot->getClass() == CLASS_PALADIN && k.role == K_INCAP && (k.flags & KF_BREAKS) && OwnDotOn(bot, t))
                {
                    Hit(bot, R_CC_OWN_DOT);
                    continue;
                }
                if (bot->getClass() == CLASS_HUNTER && k.role == K_INCAP && (k.flags & KF_BREAKS) && OwnDotOn(bot, t)
                    && bot->GetHealthPct() >= 30.f && std::strcmp(why, "get out of melee") != 0)
                {
                    Hit(bot, R_CC_OWN_DOT);
                    continue;
                }
                // a damage over time breaks the Stealth of Vanish at its next tick (Warcraft Tavern Subtlety: it "negates" Vanish)
                if (bot->getClass() == CLASS_ROGUE && !std::strcmp(k.name, "vanish"))
                {
                    bool dot = false;
                    for (AuraEffect const* e : bot->GetAuraEffectsByType(SPELL_AURA_PERIODIC_DAMAGE))
                        dot = dot || e->GetCasterGUID() != bot->GetGUID();
                    if (dot)
                        continue;
                }
                // Preparation resets Vanish and Evasion (Spell.dbc 14185): never before one of them has been used
                if (bot->getClass() == CLASS_ROGUE && !std::strcmp(k.name, "preparation") && OffCd(bot, KnownRank(bot, 1856)) && OffCd(bot, KnownRank(bot, 5277)))
                    continue;
                if ((k.flags & KF_LAST) && bot->GetHealthPct() > ((!std::strcmp(k.name, "divine shield") || !std::strcmp(k.name, "lay on hands") || !std::strcmp(k.name, "desperate prayer")) ? 35.f
                        : !std::strcmp(k.name, "invisibility") ? INVIS_HP : 20.f) + danger)
                    continue;
                if (bot->getClass() == CLASS_DRUID && !std::strcmp(k.name, "nature's swiftness") && bot->GetHealthPct() >= 35.f)
                    continue;
                if (bot->getClass() == CLASS_DRUID && !std::strcmp(k.name, "healing touch") && !bot->HasAura(17116) && !bot->HasAura(69369))
                    continue;
                if (!std::strcmp(k.name, "invisibility") && !InvisFadeSafe(bot, t))
                    continue;
                // Divine Shield is always refused under the Forbearance of a Divine Protection or Hand of
                // Protection cast first. The bubble comes first (at 35 %, above); Divine Protection and Hand of Protection only once the
                // bubble is on cooldown, so it is never locked out by our own Forbearance (WotLK PvP practice). None under Forbearance.
                if (bot->getClass() == CLASS_PALADIN && k.role == K_DEF
                    && (!std::strcmp(k.name, "divine shield") || !std::strcmp(k.name, "divine protection") || !std::strcmp(k.name, "hand of protection")))
                {
                    if (bot->HasAura(SPELL_FORBEARANCE) || bot->HasAura(SPELL_AW_MARKER))   // Avenging Wrath locks them 30 s
                        continue;
                    bool bubbleReady = OffCd(bot, SpellId(ai, "divine shield"));
                    if ((!std::strcmp(k.name, "divine protection") || !std::strcmp(k.name, "hand of protection")) && bubbleReady)
                        continue;
                    // in every pass, not only the last resort: Divine Protection has no global cooldown and Lay on Hands has one, so right after a heal the
                    // ordinary "low health" pass could press it and its Forbearance would lock Lay on Hands
                    if (std::strcmp(k.name, "divine shield") && LayOnHandsReady(bot))
                        continue;   // Lay on Hands is in the heal role, which comes after this one
                }
                // Aura Mastery is not a plain "low health" button: its use is the interrupt /
                // silence immunity with Concentration Aura (WT Holy PvP: "When combined with Concentration Aura, it provides immunity to silence and
                // interrupt effects"), so: that aura up and such an opponent
                if (bot->getClass() == CLASS_PALADIN && !std::strcmp(k.name, "aura mastery")
                    && (!bot->HasAura(19746, bot->GetGUID()) || (t->IsPlayer() && (t->getClass() == CLASS_PALADIN || t->getClass() == CLASS_DRUID))))
                    continue;
                if (!std::strcmp(k.name, "enraged regeneration") && !RegenerationPays(bot, s, t))
                    continue;
                if (k.cls == CLASS_WARRIOR && (!std::strcmp(k.name, "retaliation") || !std::strcmp(k.name, "intimidating shout")) && OverpowerFirst(bot, t))
                    continue;
                if (!std::strcmp(k.name, "bladestorm") && BladestormWaits(bot, t))
                {
                    Hit(bot, R_BLADESTORM_HELD);
                    continue;
                }
                if (bot->getClass() == CLASS_ROGUE && !std::strcmp(k.name, "shiv") && bot->IsWithinMeleeRange(t)
                    && !(t->isMoving() && !t->HasInArc(float(M_PI), bot)))
                {
                    Hit(bot, R_SHIV_HELD);
                    continue;
                }
                // ...and keeps Avenging Wrath for when the bubble is spent or the fight is going its way
                // Avenging Wrath: never under Forbearance or the Divine Shield marker (they
                // lock each other in 3.3.5), and with the bubble ready only above AW_MIN_HP_WITH_BUBBLE, since it locks the bubble 30 s
                if (std::strcmp(k.name, "avenging wrath") == 0
                    && (HolyAwWaits(bot, t) || bot->HasAura(SPELL_FORBEARANCE) || bot->HasAura(SPELL_IMMUNE_SHIELD_MARKER)
                        || (bot->GetHealthPct() < AW_MIN_HP_WITH_BUBBLE && OffCd(bot, SpellId(ai, "divine shield")))))
                    continue;
                if (bot->getClass() == CLASS_PALADIN && bot->GetMostPointsTalentTree() == 1 && t->IsPlayer() && !std::strcmp(k.name, "avenging wrath")
                    && RetAwWaits(bot, t))
                {
                    Hit(bot, R_RET_AW_HELD);   // Protection: the Retribution rule (see RetAwWaits)
                    continue;
                }
                if (bot->getClass() == CLASS_PALADIN && bot->GetMostPointsTalentTree() == 2 && t->IsPlayer())
                {
                    constexpr float RET_ATTACK_FIRST_HP = 50.f;
                    if (!std::strcmp(k.name, "avenging wrath") && RetAwWaits(bot, t))
                    {
                        Hit(bot, R_RET_AW_HELD);
                        continue;
                    }
                    if ((!std::strcmp(k.name, "sacred shield") || !std::strcmp(k.name, "cleanse")) && bot->IsWithinMeleeRange(t)
                        && bot->GetHealthPct() > RET_ATTACK_FIRST_HP && !bot->HasAuraType(SPELL_AURA_MOD_ROOT)
                        && (Ready(bot, SpellId(ai, "crusader strike")) || Ready(bot, SpellId(ai, "divine storm"))
                            || Ready(bot, SpellId(ai, "judgement of wisdom")) || Ready(bot, SpellId(ai, "judgement of light"))))
                    {
                        Hit(bot, R_RET_ATTACK_FIRST);
                        continue;
                    }
                }
                // Spell Reflection / Shield Wall need a shield: covered by KitPreSkip "equipment"
                // War Stomp: a tauren druid in a form or a shaman in Ghost Wolf does not stomp
                if (!std::strcmp(k.name, "war stomp") && bot->GetShapeshiftForm() != FORM_NONE)
                    continue;
                // The kit row serves every
                // druid spec, but the cited Balance PvP guide (WTB) has Regrowth + Rejuvenation as the self-heal and no Lifebloom. Restoration
                // only (Lifebloom is a Restoration talent spell; Feral and Balance builds do not carry it as a heal of choice).
                if (!std::strcmp(k.name, "lifebloom") && AiFactory::GetPlayerSpecTab(bot) != DRUID_TAB_RESTORATION)
                    continue;
                if (!std::strcmp(k.name, "nature's grasp") && (AiFeralGraspHeld(bot) || DruidGraspUseless(bot, t)))
                    continue;
                // Tiger's Fury: not under Berserk, and only when energy is low
                if (!std::strcmp(k.name, "tiger's fury")
                    && (bot->HasAura(SPELL_BERSERK_CAT) || bot->GetPower(POWER_ENERGY) > TIGERS_FURY_MAX_ENERGY))
                    continue;
                if (!std::strcmp(k.name, "hysteria") && bot->GetHealthPct() < HYSTERIA_MIN_HP)
                    continue;
                if (!std::strcmp(k.name, "deterrence") && s.deterAt && NowMs() - s.deterAt < 180000)
                {
                    constexpr float DETER_AGAIN_HP = 25.f;
                    Spell* tc = t->GetCurrentSpell(CURRENT_GENERIC_SPELL);
                    bool castAtMe = tc && tc->m_targets.GetUnitTarget() == bot && CastNoticed(bot, t, tc);
                    if (bot->GetHealthPct() >= DETER_AGAIN_HP || !castAtMe)
                    {
                        Hit(bot, R_DETERRENCE_HELD);
                        continue;
                    }
                }
                if (!std::strcmp(k.name, "readiness"))
                {
                    bool worth = false;
                    if (!bot->HasAura(19263))
                        for (uint32 cd : { 3045u, 19263u, 19503u })   // long cooldowns only: a 3 minute reset is not spent on Chimera / Silencing Shot (10-20 s)
                            if (!(cd == 3045u && bot->HasAura(3045)) && bot->HasSpell(cd) && bot->GetSpellHistory()->HasCooldown(cd)) { worth = true; break; }
                    if (!worth)
                    {
                        Hit(bot, R_READINESS_HELD);
                        continue;
                    }
                }
                if (role == K_INT && !std::strcmp(k.name, "heroic throw") && !bot->HasAura(12958))
                    continue;
                if (bot->getClass() == CLASS_WARRIOR && t->IsPlayer())
                {
                    if (!std::strcmp(k.name, "sweeping strikes"))
                    {
                        constexpr float SWEEPING_YD = 8.f;
                        bool second = false;
                        for (Unit* a : bot->getAttackers())
                            if (a && a != t && a->IsAlive() && bot->GetDistance(a) <= SWEEPING_YD && bot->IsValidAttackTarget(a))
                            { second = true; break; }
                        if (!second)
                        {
                            Hit(bot, R_SWEEPING_HELD);
                            continue;
                        }
                    }
                    if (!std::strcmp(k.name, "piercing howl") && bot->IsWithinMeleeRange(t) && (!t->isMoving() || t->GetVictim() == bot))
                    {
                        Hit(bot, R_PIERCING_HELD);
                        continue;
                    }
                    if (!std::strcmp(k.name, "hamstring") && WarHamstringHeld(bot, t))
                    {
                        Hit(bot, R_HAMSTRING_HELD);
                        continue;
                    }
                    if (!std::strcmp(k.name, "recklessness"))
                    {
                        bool landed = false;
                        for (auto const& [id, app] : t->GetAppliedAuras())
                            if (app->GetBase()->GetCasterGUID() == bot->GetGUID() && !app->GetBase()->GetSpellInfo()->IsPositive())
                            { landed = true; break; }
                        if (!landed)
                        {
                            Hit(bot, R_RECK_HELD);
                            continue;
                        }
                    }
                }
                if (!std::strcmp(k.name, "ice block") && bot->duel && (bot->duel->OutOfBoundsTime || NowMs() < s.leashUntil))
                    continue;
                if (!FormOk(bot, k.flags) || ((k.flags & KF_MELEE) && !bot->IsWithinMeleeRange(t)) || ((k.flags & KF_PB) && dist > 8.f)
                    || ((k.flags & KF_RANGE) && (dist < 8.f || dist > 30.f)) || ((k.flags & KF_CP) && bot->GetComboPoints(t) < 3)
                    || ((k.flags & KF_FROZEN) && !t->HasAuraState(AURA_STATE_FROZEN)))
                    { WarlockKitWhy(bot, k.name, why, "form, range or point-blank distance (8 yd)", uint32(dist)); continue; }
                if (!std::strcmp(k.name, "cold blood") && (bot->GetComboPoints(t) < 4 || KidneyShotDue(bot, t)))
                    continue;
                if ((!std::strcmp(k.name, "shadow dance") || !std::strcmp(k.name, "killing spree")
                    || !std::strcmp(k.name, "adrenaline rush") || !std::strcmp(k.name, "blade flurry")) && bot->HasStealthAura())
                    continue;
                if (!std::strcmp(k.name, "shadow dance") && !bot->IsWithinMeleeRange(t))
                    continue;
                uint32 id = SpellId(ai, k.name);
                if (role == K_BURST && BurstWaits(bot, id, t))
                {
                    Hit(bot, R_BURST_WAITS);
                    continue;
                }
                if (!Ready(bot, id))
                    { WarlockKitWhy(bot, k.name, why, "not ready: cooldown, global cooldown or unknown", 0); continue; }
                SpellInfo const* si = sSpellMgr->GetSpellInfo(id);
                if (!si)
                    continue;
                if (si->HasAura(SPELL_AURA_MOD_DISARM) || si->HasAura(SPELL_AURA_MOD_DISARM_OFFHAND) || si->HasAura(SPELL_AURA_MOD_DISARM_RANGED))
                {
                    Player* tp = t->ToPlayer();
                    if (!DisarmTakesWeapon(tp, si))
                        continue;
                    if (ShieldDoubled(bot, t, id))
                        { WarlockKitWhy(bot, k.name, why, "own Cloak of Shadows still up", 0); continue; }
                    if (bot->getClass() == CLASS_WARRIOR && tp && !DisarmPays(bot, tp))
                    {
                        ++kitPre["disarm: not worth it now"];
                        continue;
                    }
                }
                if (role == K_DEF && need != KF_ANTIFEAR && !(need == KF_ANTICAST && s.antiCcMech) && s.lastDefAt && NowMs() < s.lastDefAt + 5000
                    && bot->GetHealthPct() >= 40.f)
                {
                    ++kitPre["defensive stagger: another defensive within 5 s, health 40 % or more"];
                    continue;
                }
                if ((k.flags & KF_ANTICAST) && role == K_DEF)
                {
                    uint32 immMech = 0;
                    bool otherEffect = false;
                    for (SpellEffectInfo const& e : si->GetEffects())
                    {
                        if (!e.IsEffect())
                            continue;
                        if (e.ApplyAuraName == SPELL_AURA_MECHANIC_IMMUNITY && e.MiscValue > 0 && e.MiscValue < 32)
                            immMech |= 1u << e.MiscValue;
                        else
                            otherEffect = true;
                    }
                    if (immMech && !otherEffect && !(need == KF_ANTICAST && (immMech & s.antiCcMech)))
                    {
                        ++kitPre["anticast: mechanic immunity does not counter this"];
                        continue;
                    }
                }
                if (!(k.flags & (KF_SELF | KF_IMMUNE)) && !(si->GetSchoolMask() & SPELL_SCHOOL_MASK_NORMAL)
                    && (t->HasAura(31224) || t->HasAura(48707) || (t->HasAuraType(SPELL_AURA_DEFLECT_SPELLS) && !t->HasUnitState(UNIT_STATE_STUNNED) && (t->HasInArc(M_PI, bot) || t->HasIgnoreHitDirectionAura())) || t->IsImmunedToSchool(si->GetSchoolMask())))
                    { WarlockKitWhy(bot, k.name, why, "target under a spell immunity", 0); continue; }
                if ((role == K_INCAP || role == K_FEAR || role == K_ROOT) && t->GetHealthPct() <= INSTANT_KILL_HP && si->CalcCastTime(bot) > 0)
                    continue;
                if (role == K_STUN || role == K_INCAP || role == K_FEAR || role == K_ROOT)
                {
                    DiminishingGroup dg = GetDiminishingReturnsGroupForSpell(si, false);
                    if (Controlled(t) || (dg != DIMINISHING_NONE && t->GetDiminishing(dg) >= DIMINISHING_LEVEL_3))
                        { WarlockKitWhy(bot, k.name, why, "target already controlled or DR level 3", 0); continue; }   // already locked down, or almost immune (diminishing returns)
                }
                if (role == K_SNARE && k.cls == CLASS_HUNTER && (k.flags & KF_MELEE) && cfg.hunterKite && ClipLocked(bot))
                    continue;
                if (role == K_SNARE && Snared(t))
                    { WarlockKitWhy(bot, k.name, why, "target already snared", 0); continue; }
                if (cfg.kitYieldGcd && !allowBreak && role == K_SNARE && (k.flags & KF_MELEE) && k.cls != CLASS_HUNTER && bot->IsWithinMeleeRange(t)
                    && !t->isMoving() && t->GetVictim() == bot && EngineWantsGcd(bot))
                {
                    ++kitPre["engine rotation first"];
                    continue;
                }
                if ((k.flags & KF_IMMUNE) != 0 && !BreakerWorth(bot, t))
                    continue;   // also not on an immunity about to end
                if (role == K_PURGE && !(k.flags & KF_IMMUNE) && !PurgeWorthy(t, bot))
                    continue;
                if (role == K_CLEANSE && !(CleanseMask(k.name) & HostileDispels(bot, true)))
                    continue;
                if (role == K_FREE && !Snared(bot))
                    continue;
                if ((k.flags & KF_ANTIFEAR) && (!FearClass(t) || need != KF_ANTIFEAR))
                    continue;
                // A buff/HoT/shield of ours still on is not cast again.
                if ((k.flags & KF_SELF) && bot->HasAura(id, bot->GetGUID()))
                    continue;
                if (!(k.flags & (KF_SELF | KF_PB | KF_GROUND)) && role != K_INT && t->HasAura(id, bot->GetGUID()))
                    { WarlockKitWhy(bot, k.name, why, "our aura already on the target", 0); continue; }
                // a spell aimed at the caster's pet (Bestial Wrath,
                // Demonic Empowerment, Mend Pet...) goes to the pet, or not at all without one
                Unit* castT = (k.flags & (KF_SELF | KF_PB)) ? static_cast<Unit*>(bot) : t;
                bool petSpell = false;
                for (SpellEffectInfo const& e : si->GetEffects())
                    if (e.IsEffect() && e.TargetA.GetTarget() == TARGET_UNIT_PET)
                        petSpell = true;
                if (petSpell)
                {
                    Pet* pet = bot->GetPet();
                    if (!pet || !pet->IsAlive() || !pet->IsInWorld())
                        continue;
                    castT = pet;
                }
                // an offensive spell only at a target the bot may attack
                // (not a former duel opponent of its own faction, nor a friendly unit picked up as "target")
                // the spell-aware check also
                // asks whether the bot can see the target (stealth, invisibility) and the spell's own target rules
                else if (castT == t && !(k.flags & KF_GROUND) && (!bot->IsValidAttackTarget(t, si) || !bot->CanSeeOrDetect(t)))
                {
                    ++kitBadTarget;
                    WarlockKitWhy(bot, k.name, why, "not a valid or visible target");
                    continue;
                }
                // a warrior spell in the wrong stance dances into its stance first, but only when the swap will really happen (stance
                // ready, 10 rage, for Pummel no shield); facing is set right before the cast
                if (char const* why = KitPreSkip(bot, si, castT))
                {
                    ++kitPre[why];
                    continue;
                }
                bool needStand = KitNeedsStand(bot, si);
                // an immunity breaker stops to cast too (Shattering Throw, Mass Dispel): a chasing warrior is nearly always moving
                if (needStand && role != K_HEAL && role != K_IHEAL && !(k.flags & KF_IMMUNE))
                {
                    WarlockKitWhy(bot, k.name, why, "cast time while moving");
                    ++kitPre["moving"];
                    continue;
                }
                // a bait Fear into a ready Pummel locks the whole Shadow school for 4 s and delays
                // Corruption. The kit's cast-time spells wait for the interrupt like the stock ones (JukeHeld).
                if (castT != bot && role != K_HEAL && role != K_IHEAL && JukeHeld(bot, si, castT))
                {
                    WarlockKitWhy(bot, k.name, why, "held for the enemy interrupt (juke)");
                    KitPreBump("juke");
                    continue;
                }
                // no area spell in a duel while a bystander (hostile, not the opponent) is in its reach
                if (OwnKitUnsafe(bot, si, (k.flags & (KF_SELF | KF_PB)) ? static_cast<Unit*>(bot) : t))
                {
                    WarlockKitWhy(bot, k.name, why, "area spell held in a duel");
                    ++duelAoeHeld;
                    continue;
                }
                uint32 danceStance = 0;
                {
                    SpellCastResult dry = DryCast(bot, si, castT, (k.flags & KF_GROUND) != 0);
                    if (dry == SPELL_FAILED_ONLY_SHAPESHIFT)
                        danceStance = WarriorDanceStance(bot, si);
                    if (dry != SPELL_CAST_OK && dry != SPELL_FAILED_UNIT_NOT_INFRONT && !danceStance)
                    {
                        WarlockKitWhy(bot, k.name, why, "cast check", uint32(dry));
                    ++kitDryRejects[dry];
                        ++kitDrySpells[{ id, uint32(dry) }];
                        if (AmdwowBotVerifyActive() && (role == K_STUN || role == K_INCAP || role == K_FEAR || role == K_ROOT || role == K_SNARE))
                        {
                            thread_local std::unordered_map<uint64, uint64> kitRejLast;
                            uint64 nowR = NowMs();
                            uint64 keyR = (uint64(bot->GetGUID().GetCounter()) << 32) ^ (uint64(id) << 8) ^ uint64(dry);
                            uint64& atR = kitRejLast[keyR];
                            if (!atR || nowR - atR >= 4000)
                            {
                                atR = nowR;
                                if (kitRejLast.size() > 1024)
                                    kitRejLast.clear();
                                AmdwowBotVerifyMark(Acore::StringFormat("KITREJECT {}: {} on {} result {} (why {}; d {:.1f}; valid_attack {}; can_see {}; duel_state {}; dueling {}; boss_shield {}/{})",
                                    bot->GetName(), k.name, castT->GetName(), uint32(dry), why, bot->GetDistance(castT),
                                    bot->IsValidAttackTarget(castT, si) ? 1 : 0, bot->CanSeeOrDetect(castT) ? 1 : 0,
                                    bot->duel ? int(bot->duel->State) : -1, bot->duel ? 1 : 0,
                                    AmdwowBossShielded(bot) ? 1 : 0, AmdwowBossShielded(castT->GetCharmerOrOwnerPlayerOrPlayerItself()) ? 1 : 0));
                            }
                        }
                        if (dry == SPELL_FAILED_BAD_TARGETS)   // logging only: which stage of CheckCast says BAD_TARGETS
                        {
                            std::lock_guard<std::mutex> lk(kitBadTargetWhyLock);
                            ++kitBadTargetWhy[Acore::StringFormat("{} {}: explicit={} checkTarget={} validAttack={} see={} mask={:x}", id, si->SpellName[0],
                                uint32(si->CheckExplicitTarget(bot, castT)), uint32(si->CheckTarget(bot, castT, false)),
                                bot->IsValidAttackTarget(castT, si) ? 1 : 0, bot->CanSeeOrDetect(castT) ? 1 : 0, si->GetExplicitTargetMask())];
                        }
                        continue;
                    }
                }
                if (needStand && (!AmdwowStopToCast(bot, si) || bot->isMoving()))
                {
                    ++kitPre["moving"];
                    continue;
                }
                // Pummel (Berserker), Disarm (Defensive), Shattering Throw / Retaliation (Battle) are never cast outside their
                // stance. Stances are off the GCD; Tactical Mastery keeps rage; the strategies put their own stance back afterwards.
                if (danceStance)
                {
                    if (bot->CastSpell(bot, danceStance, false) != SPELL_CAST_OK)
                        continue;
                    Cov(bot, "note", Acore::StringFormat("STANCE {} for {}", danceStance == 71 ? "defensive" : danceStance == 2457 ? "battle" : "berserker", k.name));
                }
                if (!std::strcmp(k.name, "avenging wrath") && AiFactory::GetPlayerSpecTab(bot) == PALADIN_TAB_HOLY)
                    if (uint32 di = SpellId(ai, "divine illumination"); Ready(bot, di))
                        bot->CastSpell(bot, di, false);
                SpellCastResult r;
                if (k.flags & KF_GROUND)
                    r = bot->CastSpell(t->GetPositionX(), t->GetPositionY(), t->GetPositionZ(), id, false);
                else if (castT != t)
                    r = bot->CastSpell(castT, id, false);   // itself, or its pet
                else
                {
                    FaceNow(bot, t);
                    clipPath = 1;
                    r = bot->CastSpell(t, id, false);
                    clipPath = 2;
                }
                if (r != SPELL_CAST_OK)
                {
                    WarlockKitWhy(bot, k.name, why, "cast refused", uint32(r));
                    continue;
                }
                ++kitCasts[role];
                if (role == K_DEF)
                    s.lastDefAt = NowMs();
                if (!std::strcmp(k.name, "deterrence"))
                {
                    s.deterAt = NowMs();
                    Hit(bot, R_DETERRENCE);
                }
                Note(bot, Acore::StringFormat("{} {} ({}; hp {}%, target hp {}%)", ROLE_NAMES[role], si->SpellName[0], why,
                                              uint32(bot->GetHealthPct()), uint32(t->GetHealthPct())));
                if ((k.flags & KF_BREAKS) && bot->getClass() != CLASS_WARLOCK && !(k.role == K_FEAR && cfg.ownCcHold == 2)
                    && (s.lastTarget ? t->GetGUID() == s.lastTarget : bot->GetVictim() == t))
                {
                    // hold off so our own hits do not break it: heal / reset meanwhile
                    s.holdTarget = t->GetGUID();
                    s.holdUntil = NowMs() + (si->Id == SPELL_BLIND ? 10500 : 5000);   // the whole Blind, not half of it
                    bot->AttackStop();
                    Pause(ai, 800);
                }
                return true;
            }
        }
        return false;
    }

    float HealHp(Player* bot, Style const& st)
    {
        if (cfg.healStartPct && Amdwow::TalentVariants::IsHealerSpec(bot))
            return std::max(st.healHp, float(cfg.healStartPct));
        return st.healHp;
    }

    bool MeleeThreat(Unit* t);

    // The opponent can't press the bot right now: controlled, immune (its own shield, our Cyclone), 30 yd off, out of sight, unseen, or a melee held by
    // roots out of its reach. Only then does a Balance druid leave Moonkin Form to heal, or a Shadow priest Shadowform (a healing spec doesn't press
    // that hard, there it pays too). Measured, health lost and healed until the form was back:
    //  Balance, most leaves were from a free enemy: against melee 25 % lost, 1 % healed; ranged 11 and 5. Leaves from a controlled one: 12 % healed, none lost.
    //   Shadow: melee 16 % lost, 5 % healed; ranged 14 and 7; healers 33 % healed, none lost.
    // SOURCES: Engadget "Shifting Perspectives: Balance 101, a PvP primer, part 2" (2010-02-19): "you should not be shifting out of Moonkin Form all that
    // much", "When you are healing, you are not dealing damage"; WT-BAL: Typhoon, Roots or Cyclone first, then the heals over time; Warcraft Tavern Shadow
    // PvP: heal "if you manage to utilize LoS properly", Power Word: Shield goes in Shadowform.
    bool FoeRespite(Player* bot, Unit* t)
    {
        return Controlled(t) || ImmuneTarget(bot, t) || !bot->IsWithinDistInMap(t, 30.f) || !bot->IsWithinLOSInMap(t) || !bot->CanSeeOrDetect(t)
            || (MeleeThreat(t) && t->HasAuraType(SPELL_AURA_MOD_ROOT) && !bot->IsWithinMeleeRange(t));
    }

    // A Restoration druid with nothing to heal: itself at or above its heal mark with a heal over time of its own running, and no group member near
    // below the mark.
    bool RestoDruidHealthy(Player* bot)
    {
        float const mark = HealHp(bot, StyleOf(bot));
        if (bot->GetHealthPct() < mark)
            return false;
        auto const& hots = bot->GetAuraEffectsByType(SPELL_AURA_PERIODIC_HEAL);
        if (std::none_of(hots.begin(), hots.end(), [bot](AuraEffect const* e) { return e->GetCasterGUID() == bot->GetGUID(); }))
            return false;
        if (Group* g = bot->GetGroup())
            for (GroupReference* r = g->GetFirstMember(); r; r = r->next())
                if (Player* m = r->GetSource(); m && m != bot && m->IsAlive() && !(bot->duel && bot->duel->Opponent == m) && m->IsInMap(bot)
                    && bot->GetDistance(m) < 40.f && m->GetHealthPct() < mark)
                    return false;
        return true;
    }

    bool RestoDruidAttacks(Player* bot, Unit* foe)
    {
        if (!foe || !foe->IsAlive() || !foe->GetCharmerOrOwnerPlayerOrPlayerItself() || !bot->IsValidAttackTarget(foe) || !bot->CanSeeOrDetect(foe)
            || AiFactory::GetPlayerSpecTab(bot) != DRUID_TAB_RESTORATION || !RestoDruidHealthy(bot))
            return false;
        PlayerbotAI* ai = GET_PLAYERBOT_AI(bot);
        if (!ai || !ai->HasStrategy("healer dps", BOT_STATE_COMBAT) || (bot->GetGroup() && ai->HasStrategy("blanketing", BOT_STATE_COMBAT)))
            return false;
        return ai->GetNearGroupMemberCount(sPlayerbotAIConfig.SightDistance) <= 1 || bot->GetPowerPct(POWER_MANA) >= sPlayerbotAIConfig.HighMana;
    }

    bool Hybrid(Player* bot)
    {
        switch (bot->getClass())
        {
            case CLASS_PALADIN: case CLASS_PRIEST: case CLASS_SHAMAN: case CLASS_DRUID: case CLASS_WARLOCK: case CLASS_DEATH_KNIGHT: return true;
            default: return false;
        }
    }


    bool RangedBot(Player* bot)
    {
        switch (bot->getClass())
        {
            case CLASS_MAGE: case CLASS_HUNTER: case CLASS_WARLOCK: return true;
            case CLASS_PRIEST: return true;
            case CLASS_SHAMAN: case CLASS_DRUID: return !PlayerbotAI::IsMelee(bot);
            default: return false;
        }
    }

    bool MeleeThreat(Unit* t)
    {
        Player* tp = t->ToPlayer();
        return tp && PlayerbotAI::IsMelee(tp);
    }

    // point `d` yards from the bot, away from `from`, stopped in front of the first wall/pillar (AmdwowMove: a spot
    // inside a pillar must not be walked to in a straight line); a blocked direction
    // tries the angles beside it. Returns the yards it will walk (0: no way out).
    float WalkAway(Player* bot, Unit* from, float d)
    {
        float base = from->GetAbsoluteAngle(bot) + frand(-0.6f, 0.6f);
        constexpr float FLAG_KEEP_YD = 25.f;
        GameObject* flag = DuelFlag(bot);
        for (int pass = flag ? 0 : 1; pass < 2; ++pass)
        {
            if (pass == 1 && flag)
            {
                float bestFlag = 1e9f, bx = 0, by = 0, bz = 0;
                for (float turn : { 0.f, 0.7f, -0.7f, 1.4f, -1.4f, 2.1f, -2.1f })
                {
                    float cx = bot->GetPositionX() + d * std::cos(base + turn), cy = bot->GetPositionY() + d * std::sin(base + turn), cz = bot->GetPositionZ();
                    if (!AmdwowMove::Clip(bot, cx, cy, cz) || bot->GetExactDist2d(cx, cy) < d * 0.5f)
                        continue;
                    if (float fd = flag->GetExactDist2d(cx, cy); fd < bestFlag && from->GetExactDist2d(cx, cy) >= bot->GetExactDist2d(from))
                    {
                        bestFlag = fd; bx = cx; by = cy; bz = cz;
                    }
                }
                if (bestFlag <= FLAG_KEEP_YD + 5.f)
                {
                    ++kiteWalkNearFlag;
                    bot->GetMotionMaster()->Clear();
                    AmdwowMove::MovePoint(bot, bx, by, bz);
                    return bot->GetExactDist2d(bx, by);
                }
            }
            for (float turn : { 0.f, 0.7f, -0.7f, 1.4f, -1.4f })
            {
                float a = base + turn;
                float x = bot->GetPositionX() + d * std::cos(a), y = bot->GetPositionY() + d * std::sin(a), z = bot->GetPositionZ();
                float cx = x, cy = y, cz = z;
                if (!AmdwowMove::Clip(bot, cx, cy, cz) || bot->GetExactDist2d(cx, cy) < d * 0.5f)
                    continue;   // a wall within half the way: try another direction
                if (pass == 0 && (flag->GetExactDist2d(cx, cy) > FLAG_KEEP_YD || from->GetExactDist2d(cx, cy) < bot->GetExactDist2d(from) + d * 0.25f))
                    continue;
                if (pass == 0)
                    ++kiteWalkNearFlag;
                bot->GetMotionMaster()->Clear();
                AmdwowMove::MovePoint(bot, cx, cy, cz);
                return bot->GetExactDist2d(cx, cy);
            }
        }
        return 0.f;
    }

    // a hunter's walk-off holds the AI (and so its shots) until it arrives: the stock 1-1.2 s pause ends mid-walk, and the
    // rotation then shot while facing away (UNIT_NOT_INFRONT). Afterwards it turns back to the target (main loop).
    void HunterWalkHold(Player* bot, PlayerbotAI* ai, St& s, float yards, uint64 now)
    {
        float speed = std::max(1.f, bot->GetSpeed(MOVE_RUN));
        uint32 ms = std::min<uint32>(3500, uint32(yards / speed * 1000.f) + 150);
        Pause(ai, std::max<uint32>(ms, 1000));
        s.kiteUntil = std::max<uint64>(s.kiteUntil, now + ms);
        s.nextMove = std::max<uint64>(s.nextMove, now + ms);
    }

    std::mutex meleeHitLock;
    std::unordered_map<uint64, uint64> lastMeleeHitAt;   // victim player guid -> NowMs of the last melee hit by a player
    uint64 warlockWalkOffsSkipped = 0, warlockDotsFirst = 0;
    uint64 castFinishHolds = 0;                // walk-offs held for a cast about to finish
    constexpr int32 CAST_FINISH_MS = 1000;
    bool MeleeHitWithin(Player* bot, uint64 ms)
    {
        std::lock_guard l(meleeHitLock);
        auto it = lastMeleeHitAt.find(bot->GetGUID().GetRawValue());
        return it != lastMeleeHitAt.end() && NowMs() - it->second <= ms;
    }
    bool ImmolateReplacesUA(Player* bot, Unit* t)
    {
        uint32 const ua = KnownRank(bot, 30108);
        return ua && t && t->HasAura(ua, bot->GetGUID());
    }
    // 0 = no walk-off now, 1 = a DoT was cast instead (handled), 2 = walk off
    int WarlockWalkOffGate(Player* bot, PlayerbotAI* ai, Unit* t)
    {
        float hp = bot->GetHealthPct();
        bool losing = hp < t->GetHealthPct() || hp < 60.f;
        if (!MeleeThreat(t) || !(losing || MeleeHitWithin(bot, 2000)))
        {
            ++warlockWalkOffsSkipped;
            return 0;
        }
        bool const affliction = bot->GetMostPointsTalentTree() == 0;
        if (hp >= 50.f && !t->HasAura(31224) && !t->IsImmunedToSchool(SpellSchoolMask(SPELL_SCHOOL_MASK_SHADOW | SPELL_SCHOOL_MASK_FIRE)))
        {
            for (char const* dot : { "corruption", "unstable affliction", "immolate" })
            {
                if (affliction && std::strcmp(dot, "corruption"))
                    break;
                uint32 id = SpellId(ai, dot);
                if (!id || t->HasAura(id, bot->GetGUID()) || !Ready(bot, id) || (!std::strcmp(dot, "immolate") && ImmolateReplacesUA(bot, t)))
                    continue;
                if (bot->CastSpell(t, id, false) == SPELL_CAST_OK)
                {
                    ++warlockDotsFirst;
                    Note(bot, Acore::StringFormat("DOT {} on {} before the walk-off (hp {:.0f}%)", dot, t->GetName(), hp));
                    return 1;
                }
            }
            if (affliction)
                return 0;
        }
        return 2;
    }

    bool CastSelf(Player* bot, uint32 id);

    uint32 hunterDeadZone[6] = {};   // disengage, wing clip, walk-off, frost trap, scatter/intimidation, deterrence

    uint32 CdLeft(Player* bot, uint32 id) { return id && bot->HasSpell(id) ? bot->GetSpellHistory()->GetRemainingCooldown(id) : 1000000000u; }
    uint32 FreezeCdLeft(Player* bot, PlayerbotAI* ai)
    {
        return std::min(CdLeft(bot, SpellId(ai, "freezing arrow")), CdLeft(bot, SpellId(ai, "freezing trap")));
    }
    static constexpr uint32 HUNTER_CHAIN_IMMINENT_MS = 1000, HUNTER_DOT_HOLD_CAP_MS = 3000;
    static constexpr float HUNTER_HOLD_NEAR_YD = 10.f;
    struct DotHold { uint64 first = 0, last = 0; bool nearSeen = false, started = false, spent = false; };
    std::mutex dotHoldLock;
    std::unordered_map<uint32, DotHold> dotHolds;   // bot guid low -> its DoT hold
    bool HunterDotHoldLeft(Player* bot, bool nearFoe, uint32 spellId)
    {
        uint64 nowMs = uint64(GameTime::GetGameTimeMS().count());
        bool left = false;
        char const* what = nullptr;
        uint32 heldMs = 0;
        {
            std::lock_guard l(dotHoldLock);
            if (dotHolds.size() > 2000)
                dotHolds.clear();
            auto& h = dotHolds[bot->GetGUID().GetCounter()];
            if (!h.first || nowMs - h.last > 20000)
            {
                h = DotHold();
                h.first = nowMs;
            }
            if (nearFoe && !h.nearSeen)
            {
                h.nearSeen = true;
                h.first = nowMs;
                h.spent = false;
                what = "foe within hold range, cap restarts";
            }
            h.last = nowMs;
            heldMs = uint32(nowMs - h.first);
            left = heldMs < HUNTER_DOT_HOLD_CAP_MS;
            if (!what && left && !h.started)
                what = "hold started";
            if (!what && !left && !h.spent)
                what = "cap spent, spell goes";
            h.started = true;
            if (!left)
                h.spent = true;
        }
        // One duel-log line per hold start, per arrival restart and when the cap runs out, so the
        // log shows when the cap was spent against when the foe arrived (Note() after the lock, as AmdwowPolyHeldNote).
        if (what)
            Note(bot, Acore::StringFormat("DOT hold: {} (spell {}, {} ms into the cap, foe {})", what, spellId, heldMs, nearFoe ? "near" : "far"));
        return left;
    }
    bool HunterFreezeScattered(Player* bot, PlayerbotAI* ai, St& s, Unit* t, uint64 now)
    {
        if (!cfg.hunterKite || !t->HasAura(19503, bot->GetGUID()))
            return false;
        if (t->HasAuraType(SPELL_AURA_PERIODIC_DAMAGE))
        {
            ++kiteFreezeDot;
            return false;
        }
        if (FreezeCdLeft(bot, ai) > 2500)
            return false;
        bot->AttackStop();
        bot->InterruptSpell(CURRENT_AUTOREPEAT_SPELL);
        bool froze = false;
        if (uint32 fa = SpellId(ai, "freezing arrow"); fa && Ready(bot, fa) && bot->IsWithinLOSInMap(t))
            froze = bot->CastSpell(t->GetPositionX(), t->GetPositionY(), t->GetPositionZ(), fa, false) == SPELL_CAST_OK;
        if (!froze && bot->GetDistance(t) < 5.f)
            froze = CastSelf(bot, SpellId(ai, "freezing trap"));
        Pause(ai, 600);
        if (!froze)
        {
            ++kiteFreezeWait;   // global cooldown still running: hold fire, try again next tick
            s.nextMove = now + 200;
            return true;
        }
        ++kiteFreezes;
        s.holdTarget = t->GetGUID();
        s.holdUntil = now + cfg.freezeHoldMs;
        s.nextWalkOff = 0;
        s.nextMove = now + 300;
        Note(bot, Acore::StringFormat("MOVE freeze the scattered {} ({:.0f} yd)", t->GetName(), bot->GetDistance(t)));
        return true;
    }
    uint32 hunterFaceBacks = 0;      // turned back to the target after a walk-off / Disengage
    void CcBreakAllowance(Unit* target, Aura* aura)
    {
        if (!cfg.ccBreakPct || !target || !aura || !target->IsPlayer())
            return;
        SpellInfo const* si = aura->GetSpellInfo();
        if (!si->ProcFlags || si->HasAura(SPELL_AURA_PROC_TRIGGER_SPELL))
            return;
        Unit* caster = aura->GetCaster();
        if (!caster)
            return;
        float base = sObjectMgr->GetCreatureBaseStats(caster->GetLevel(), CLASS_WARRIOR)->BaseHealth[EXPANSION_WRATH_OF_THE_LICH_KING] / 4.75f;
        if (base < 1.f)
            return;
        for (uint8 i = 0; i < MAX_SPELL_EFFECTS; ++i)
        {
            AuraEffect* e = aura->GetEffect(i);
            if (!e)
                continue;
            switch (e->GetAuraType())
            {
                case SPELL_AURA_MOD_CONFUSE: case SPELL_AURA_MOD_FEAR: case SPELL_AURA_MOD_STUN: case SPELL_AURA_MOD_ROOT: case SPELL_AURA_TRANSFORM:
                    break;
                default:
                    continue;
            }
            float stock = float(e->GetAmount());
            if (stock <= 0.f || stock > base * 2.5f)   // not the stock allowance (already raised, or another kind of amount)
                continue;
            int32 raised = int32(stock / base * float(target->CountPctFromMaxHealth(int32(cfg.ccBreakPct))));
            if (raised > e->GetAmount())
            {
                e->SetAmount(raised);
                Hit(target->ToPlayer(), R_CC_ALLOWANCE);
                if (++ccAllowanceSet == 1)
                    LOG_INFO("server.loading", "AMDWoW botpvp: crowd control break allowance in use: {} on {} raised from {:.0f} to {} damage ({} % of max health)",
                             si->SpellName[0], target->GetName(), stock, raised, cfg.ccBreakPct);
            }
        }
    }

    constexpr uint64 ARENA_ACCEPT_MS = 3000;
    std::unordered_map<uint32, uint64> arenaAcceptAt;
    void ArenaInviteAccept(Player* bot, uint64 now)
    {
        if (!sRandomPlayerbotMgr.IsRandomBot(bot) || !bot->InBattlegroundQueue() || bot->InBattleground() || !bot->IsAlive() || bot->duel || bot->IsBeingTeleported()
            || bot->GetMap()->Instanceable() || bot->GetCombatManager().HasPvPCombat())
            return;
        for (uint32 i = 0; i < PLAYER_MAX_BATTLEGROUND_QUEUES; ++i)
        {
            BattlegroundQueueTypeId qt = bot->GetBattlegroundQueueTypeId(i);
            uint8 arenaType = qt != BATTLEGROUND_QUEUE_NONE ? BattlegroundMgr::BGArenaType(qt) : 0;
            if (!arenaType || !bot->IsInvitedForBattlegroundQueueType(qt))
                continue;
            uint64& at = arenaAcceptAt[bot->GetGUID().GetCounter()];
            if (now < at)
                return;
            bool first = at == 0 || now - at > 120000;
            at = now + ARENA_ACCEPT_MS;
            if (first)
                return;   // the stock answer goes out with the invitation; this is the retry
            if (bot->IsInCombat())
            {
                bot->AttackStop();
                bot->CombatStop(true);
                if (Pet* pet = bot->GetPet())
                    pet->CombatStop(true);
            }
            if (bot->IsMounted())
                bot->RemoveAurasByType(SPELL_AURA_MOUNTED);
            WorldPacket packet(CMSG_BATTLEFIELD_PORT, 20);
            packet << uint8(arenaType) << uint8(0) << uint32(BATTLEGROUND_AA) << uint16(0x1F90) << uint8(1);
            bot->GetSession()->QueuePacket(new WorldPacket(packet));
            Hit(bot, R_ARENA_ACCEPT);
            Cov(bot, "note", "ARENA invitation answered again");
            return;
        }
    }

    struct ElemLife { ObjectGuid guid; uint64 since = 0, seen = 0; uint32 hp = 0, maxHp = 0; };
    std::unordered_map<uint32, ElemLife> elemLife;
    void MageElementalWatch(Player* bot, uint64 now)
    {
        if (bot->getClass() != CLASS_MAGE || !(bot->duel && bot->duel->State == DUEL_STATE_IN_PROGRESS))
        {
            if (bot->getClass() == CLASS_MAGE && !bot->duel)
                elemLife.erase(bot->GetGUID().GetCounter());
            return;
        }
        ElemLife& e = elemLife[bot->GetGUID().GetCounter()];
        Creature* elem = ObjectAccessor::GetCreature(*bot, bot->GetPetGUID());
        bool alive = elem && elem->IsAlive();
        if (alive && e.guid != elem->GetGUID())
        {
            e.guid = elem->GetGUID();
            e.since = now;
            Note(bot, Acore::StringFormat("PET Water Elemental out (entry {}, health {})", elem->GetEntry(), elem->GetMaxHealth()));
        }
        else if (!alive && e.guid)
        {
            Note(bot, Acore::StringFormat("PET Water Elemental gone after {:.1f} s ({}); last seen {} ms earlier with {} of {} health",
                                          (now - e.since) / 1000.0, elem ? "dead, corpse still there" : "no longer in the world",
                                          now - e.seen, e.hp, e.maxHp));
            if (!elem)
                Note(bot, Acore::StringFormat("PET gone: glyph aura {}, pet GUID {}, temporarily unsummoned {}, mounted {}, mage alive {}, dist to target {:.0f} yd",
                    bot->HasAura(70937) ? "on" : "OFF", bot->GetPetGUID() ? "set" : "empty", bot->GetTemporaryUnsummonedPetNumber(),
                    bot->IsMounted() ? "yes" : "no", bot->IsAlive() ? "yes" : "no", bot->GetVictim() ? bot->GetDistance(bot->GetVictim()) : -1.f));
            e.guid.Clear();
        }
        if (alive)
        {
            e.seen = now;
            e.hp = elem->GetHealth();
            e.maxHp = elem->GetMaxHealth();
        }
    }

    struct ElemFill { uint64 since = 0; float added = 0.f; uint32 lastMax = 0; float lastPct = 1.f; };
    std::unordered_map<ObjectGuid, ElemFill> elemFill;
    void MagePermElementalFill(Player* mage, uint64 now)
    {
        Creature* pet = ObjectAccessor::GetCreature(*mage, mage->GetPetGUID());
        if (!pet || (pet->GetEntry() != 37994 && pet->GetEntry() != 510) || !pet->IsAlive() || pet->GetOwnerGUID() != mage->GetGUID())
            return;
        ElemFill& f = elemFill[pet->GetGUID()];
        if (!f.since)
        {
            if (elemFill.size() > 4096)
            {
                elemFill.clear();
                return;
            }
            f.since = now;
        }
        if (now - f.since > 10000)
            return;
        if (cfg.elemHealthPct)
        {
            float want = float(uint64(mage->GetMaxHealth()) * cfg.elemHealthPct / 100);
            float cur = float(pet->GetMaxHealth());
            if (want > cur - f.added && std::fabs(want - cur) > 1000.f)
            {
                pet->HandleStatFlatModifier(UNIT_MOD_HEALTH, TOTAL_VALUE, want - cur, true);
                f.added += want - cur;
                if (mage->duel)
                    Note(mage, Acore::StringFormat("PET Water Elemental (entry {}) health {} {} % of the mage: {:.0f} -> {} (own {:.0f} + added {:.0f})", pet->GetEntry(),
                        want < cur ? "corrected after its own scaling landed, back to" : "raised to", cfg.elemHealthPct, cur, pet->GetMaxHealth(), cur - (f.added - (want - cur)), f.added));
            }
        }
        uint32 mx = pet->GetMaxHealth();
        if (f.lastMax && mx != f.lastMax)
        {
            uint32 was = pet->GetHealth();
            pet->SetHealth(std::max<uint32>(1, uint32(double(mx) * f.lastPct)));
            if (mage->duel && !cfg.elemHealthPct)
                Note(mage, Acore::StringFormat("PET Water Elemental (entry {}) health kept at its share after the scaling: {} -> {} of {}", pet->GetEntry(), was, pet->GetHealth(), mx));
        }
        else if (!f.lastMax && f.added > 0.f)
            pet->SetFullHealth();
        f.lastMax = mx;
        f.lastPct = mx ? float(double(pet->GetHealth()) / double(mx)) : 1.f;
    }

    char const* MageProcInstant(Player* bot, PlayerbotAI* ai, Unit* t)
    {
        if (!ai || !t)
            return nullptr;
        for (char const* name : { "pyroblast", "arcane missiles" })
        {
            bool hs = name[0] == 'p';
            if (!bot->HasAura(hs ? 48108 : 44401) || (!hs && bot->isMoving()))
                continue;
            uint32 id = SpellId(ai, name);
            SpellInfo const* si = id ? sSpellMgr->GetSpellInfo(id) : nullptr;
            if (!si || !bot->HasSpell(id) || !Ready(bot, id) || !bot->IsWithinLOSInMap(t) || ImmuneTarget(bot, t))
                continue;
            if (SpellCastResult r = DryCast(bot, si, t, false); r == SPELL_CAST_OK || r == SPELL_FAILED_UNIT_NOT_INFRONT)
                return name;
        }
        return nullptr;
    }

    bool MagePolyOpenerDue(Player* bot, Unit* t);
    bool MageLivingBomb(Player* bot, PlayerbotAI* ai, Unit* t)
    {
        if (bot->GetMostPointsTalentTree() != 1 || BreaksOnHit(t) || MagePolyOpenerDue(bot, t))
            return false;
        uint32 id = SpellId(ai, "living bomb");
        SpellInfo const* si = id ? sSpellMgr->GetSpellInfo(id) : nullptr;
        if (!si || !bot->HasSpell(id) || !Ready(bot, id) || !bot->IsWithinLOSInMap(t) || ImmuneTarget(bot, t) || MagicWastedOn(bot, t, si)
            || OwnKitUnsafe(bot, si, t))
            return false;
        for (auto const& [aid, app] : t->GetAppliedAuras())
            if (app->GetBase()->GetCasterGUID() == bot->GetGUID() && app->GetBase()->GetSpellInfo()->GetFirstRankSpell()->Id == 44457)
                return false;
        FaceNow(bot, t);
        if (DryCast(bot, si, t, false) != SPELL_CAST_OK || bot->CastSpell(t, id, false) != SPELL_CAST_OK)
            return false;
        Hit(bot, R_MAGE_WINDOW);
        Note(bot, Acore::StringFormat("INSTANT Living Bomb (not on the target; {:.0f} yd)", bot->GetDistance(t)));
        return true;
    }

    constexpr float FIRE_BLAST_FINISH_HP = 20.f;
    bool MageDuelInstants(Player* bot, PlayerbotAI* ai, St& s, Unit* t, uint64 now)
    {
        if (bot->IsNonMeleeSpellCast(false, false, true) || BreaksOnHit(t) || !bot->IsWithinLOSInMap(t))
            return false;
        auto Fire = [&](char const* name, std::atomic<uint32>& counter, char const* why, Rule rule)
        {
            uint32 id = SpellId(ai, name);
            SpellInfo const* si = id ? sSpellMgr->GetSpellInfo(id) : nullptr;
            if (!si || !Ready(bot, id) || ImmuneTarget(bot, t) || MagicWastedOn(bot, t, si))
                return false;
            FaceNow(bot, t);
            if (DryCast(bot, si, t, false) != SPELL_CAST_OK || bot->CastSpell(t, id, false) != SPELL_CAST_OK)
                return false;
            ++counter;
            Hit(bot, rule);
            Note(bot, Acore::StringFormat("INSTANT {} ({}; {:.0f} yd)", si->SpellName[0], why, bot->GetDistance(t)));
            return true;
        };
        if (char const* proc = MageProcInstant(bot, ai, t))
        {
            bool hs = proc[0] == 'p';
            if (hs ? Fire("pyroblast", mageHotStreak, "Hot Streak", R_HOT_STREAK) : Fire("arcane missiles", mageMissiles, "Missile Barrage", R_MISSILES))
                return true;
        }
        if (MageLivingBomb(bot, ai, t))
            return true;
        if (t->IsPlayer() && !PlayerbotAI::IsMelee(t->ToPlayer()) && bot->HasSpell(31589) && !t->HasAura(31589) && !t->HasAura(31224)
            && now >= s.nextSnare && bot->GetDistance(t) < 30.f && Fire("slow", mageSlow, "caster or healer without it", R_ARCANE_SLOW))
        {
            s.nextSnare = now + 3000;
            return true;
        }
        if (bot->isMoving() && Fire("arcane barrage", mageBarrage, "moving", R_BARRAGE))
            return true;
        // (an interrupted Fire cast locks Fire Blast too, so "after an interrupt" is not a case of its own)
        if (bot->isMoving() && Fire("fire blast", mageFireBlast, "moving", R_FIRE_BLAST))
            return true;
        if (bot->isMoving() && bot->GetMostPointsTalentTree() == 2 && t->IsPlayer() && !BreaksOnHit(t))
        {
            constexpr uint32 FINGERS_OF_FROST = 44544, FINGERS_OF_FROST_CHARGES = 74396;
            if ((bot->HasAura(FINGERS_OF_FROST) || bot->HasAura(FINGERS_OF_FROST_CHARGES) || t->HasAuraState(AURA_STATE_FROZEN))
                && !ShatterWasted(bot, t, SpellId(ai, "deep freeze")) && Fire("deep freeze", mageShatterMoving, "moving, shatter", R_MAGE_WINDOW))
                return true;
            if (!(t->HasAuraType(SPELL_AURA_MOD_ROOT) && PlayerbotAI::IsMelee(t->ToPlayer()) && bot->GetHealthPct() < 60.f)
                && Fire("ice lance", mageShatterMoving, "moving", R_ICE_LANCE_RUN))
                return true;
        }
        if (bot->HasAura(64343) && !Controlled(t) && Fire("fire blast", mageFireBlast, "Impact: stun", R_FIRE_BLAST))
            return true;
        if (t->GetHealthPct() < FIRE_BLAST_FINISH_HP && Fire("fire blast", mageFireBlast, "finisher", R_FIRE_BLAST))
            return true;
        if (t->IsPlayer() && !BreaksOnHit(t) && Fire("fire blast", mageFireBlast, "on cooldown", R_FIRE_BLAST))
            return true;
        return false;
    }

    constexpr float MAGE_OPEN_YD = 28.f;
    uint32 MageNuke(Player* bot, PlayerbotAI* ai)
    {
        uint8 tree = bot->GetMostPointsTalentTree();
        for (char const* n : { tree == 0 ? "arcane blast" : tree == 1 ? "fireball" : "frostbolt", "frostbolt", "fireball" })
            if (uint32 id = SpellId(ai, n); id && bot->HasSpell(id))
                return id;
        return 0;
    }
    constexpr uint64 POLY_OPEN_MS = 4000, MAGE_FIGHT_GAP_MS = 15000, POLY_RECOVER_GAP_MS = 20000, POLY_RECOVER_FOR_MS = 12000;
    constexpr float POLY_RECOVER_HP = 35.f, POLY_RECOVER_DONE_HP = 80.f, POLY_OPEN_MELEE_YD = 10.f, POLY_WORLD_HP = 90.f;
    constexpr float BARRAGE_FINISH_HP = 30.f;
    constexpr uint32 BARRAGE_STACKS = 3;
    struct MageFight { uint32 target = 0; uint64 first = 0, last = 0, dmg = 0, recoverAt = 0; bool opened = false; };
    std::mutex mageFightLock;
    std::unordered_map<uint32, MageFight> mageFight;
    MageFight MageFightTouch(Player* bot, Unit* t, bool opened = false, bool recover = false)
    {
        uint64 now = NowMs();
        std::lock_guard l(mageFightLock);
        if (mageFight.size() > 3000)
            mageFight.clear();
        MageFight& f = mageFight[bot->GetGUID().GetCounter()];
        uint32 tl = t->GetGUID().GetCounter();
        if (f.target != tl || now - f.last > MAGE_FIGHT_GAP_MS)
        {
            uint64 r = f.recoverAt;
            f = MageFight();
            f.recoverAt = r;
            f.target = tl;
            f.first = now;
        }
        f.last = now;
        if (opened) f.opened = true;
        if (recover) f.recoverAt = now;
        return f;
    }
    void MageFightDamage(Unit* attacker, Player* victim, uint32 damage)   // from the damage hook
    {
        if (!attacker || !attacker->IsPlayer() || attacker->getClass() != CLASS_MAGE || attacker == victim)
            return;
        std::lock_guard l(mageFightLock);
        auto it = mageFight.find(attacker->GetGUID().GetCounter());
        if (it != mageFight.end() && it->second.target == victim->GetGUID().GetCounter())
            it->second.dmg += damage;
    }
    bool PolyLands(Player* bot, Unit* t, uint32 poly, bool fresh)
    {
        SpellInfo const* si = sSpellMgr->GetSpellInfo(poly);
        if (!si || !t->IsPlayer() || !t->IsAlive() || Controlled(t) || ImmuneTarget(bot, t) || t->IsImmunedToSpell(si)
            || bot->GetDistance(t) > 30.f || !bot->IsWithinLOSInMap(t) || bot->HasUnitFlag(UNIT_FLAG_SILENCED))
            return false;
        DiminishingGroup dg = GetDiminishingReturnsGroupForSpell(si, false);
        DiminishingLevels lvl = dg != DIMINISHING_NONE ? t->GetDiminishing(dg) : DIMINISHING_LEVEL_1;
        return fresh ? lvl == DIMINISHING_LEVEL_1 : lvl < DIMINISHING_LEVEL_IMMUNE;
    }
    bool MagePolyOpenerDue(Player* bot, Unit* t)
    {
        // the windows are
        // per class, not per tree; Frost opens on its own Polymorph like the others (IV-FR: Polymorph
        // as the main CC in duels). Frost PvP builds carry Glyph of Evocation (56380), so the recovery window opens for them too.
        if (!cfg.on || bot->getClass() != CLASS_MAGE || !t || !t->IsPlayer() || t == bot
            || !bot->IsValidAttackTarget(t) || Controlled(bot))
            return false;
        uint32 poly = KnownRank(bot, 118);
        if (!poly || bot->GetSpellHistory()->HasCooldown(poly) || !PolyLands(bot, t, poly, true))
            return false;
        bool duel = bot->duel && bot->duel->Opponent == t;
        if (!duel && (!cfg.scope || t->GetHealthPct() < POLY_WORLD_HP))
            return false;
        if (PlayerbotAI::IsMelee(t->ToPlayer()) && bot->GetDistance(t) < POLY_OPEN_MELEE_YD)
            return false;
        if (t->getClass() == CLASS_HUNTER)   // it goes in instead (MageOnHunter): Silencing Shot or Scatter Shot reliably cut the opener
            return false;
        for (auto const& [id, app] : t->GetAppliedAuras())
            if (app->GetBase()->GetCasterGUID() == bot->GetGUID() && !app->GetBase()->GetSpellInfo()->IsPositive())
                return false;
        MageFight f = MageFightTouch(bot, t);
        return !f.opened && !f.dmg && NowMs() - f.first < POLY_OPEN_MS;
    }
    uint32 MageNuke(Player* bot, PlayerbotAI* ai);
    constexpr float POLY_HIT_PCT = 1.f;
    bool PolyWaitReleased(Player* bot, St& s, Unit* t)
    {
        if (s.polyHp <= 0.f)
        {
            s.polyHp = std::max(bot->GetHealthPct(), 1.f);
            s.polyReleased = false;
        }
        if (s.polyReleased)
            return true;
        bool other = false;
        for (Unit* a : bot->getAttackers())
            if (a && a != t && a->IsAlive())
                other = true;
        if (other || bot->GetHealthPct() < s.polyHp - POLY_HIT_PCT)
        {
            s.polyReleased = true;
            Note(bot, Acore::StringFormat("POLY wait released ({}; hp {}% from {}%)", other ? "another attacker" : "hit", uint32(bot->GetHealthPct()), uint32(s.polyHp)));
            return true;
        }
        return false;
    }
    bool MagePoly(Player* bot, PlayerbotAI* ai, St& s, Unit* t, uint64 now)
    {
        if (!t->IsPlayer())   // all three trees
            return false;
        Aura* sheep = nullptr;
        for (auto const& [id, app] : t->GetAppliedAuras())
            if (app->GetBase()->GetCasterGUID() == bot->GetGUID() && app->GetBase()->GetSpellInfo()->GetFirstRankSpell()->Id == 118)
                sheep = app->GetBase();
        if (Spell* ch = bot->GetCurrentSpell(CURRENT_CHANNELED_SPELL); ch && ch->GetSpellInfo()->Id == 12051 && sheep)
        {
            Pause(ai, 400);   // Evocation running behind its own Polymorph
            return true;
        }
        if (!sheep)
        {
            s.polyHp = 0.f;
            s.polyReleased = false;
        }
        if (bot->IsNonMeleeSpellCast(false, false, true))
            return false;
        float d = bot->GetDistance(t);
        MageFight f = MageFightTouch(bot, t);
        auto Still = [&]
        {
            if (bot->isMoving())
            {
                bot->GetMotionMaster()->Clear();
                bot->StopMoving();
            }
        };
        if (sheep)
        {
            if (f.recoverAt && now - f.recoverAt < POLY_RECOVER_FOR_MS && bot->GetHealthPct() < POLY_RECOVER_DONE_HP
                && bot->HasAura(56380) && Ready(bot, 12051))
            {
                Still();
                if (bot->CastSpell(bot, 12051, false) == SPELL_CAST_OK)
                {
                    Hit(bot, R_POLY_EVOC);
                    Note(bot, Acore::StringFormat("POLY recovery: Evocation behind its own Polymorph (hp {}%, {:.1f} s of it left)",
                        uint32(bot->GetHealthPct()), sheep->GetDuration() / 1000.f));
                    Pause(ai, 400);
                    return true;
                }
            }
            if (PlayerbotAI::IsMelee(t->ToPlayer()))
                return false;   // MageWindows walks out and times the nuke
            uint32 nuke = MageNuke(bot, ai);
            SpellInfo const* nsi = nuke ? sSpellMgr->GetSpellInfo(nuke) : nullptr;
            // A hard cast started
            // on a fresh sheep lands inside it and breaks it (most often a Frostbolt). Same timing as MageWindows:
            // the nuke starts so that it lands as the Polymorph ends (cast time + 400 ms before the end), not at once.
            if (nsi && sheep->GetDuration() > int32(nsi->CalcCastTime(bot)) + 400 && !PolyWaitReleased(bot, s, t))
            {
                Pause(ai, 300);
                return true;
            }
            if (nsi && Ready(bot, nuke))
            {
                Still();
                FaceNow(bot, t);
                if (DryCast(bot, nsi, t, false) == SPELL_CAST_OK && bot->CastSpell(t, nuke, false) == SPELL_CAST_OK)
                {
                    Hit(bot, R_MAGE_SHEEP_OPEN);
                    Pause(ai, uint32(nsi->CalcCastTime(bot)) + 200);
                    Note(bot, Acore::StringFormat("NUKE {} (opening on its own Polymorph; {:.0f} yd)", nsi->SpellName[0], d));
                    return true;
                }
            }
            Pause(ai, 300);   // no instant that would break it
            return true;
        }
        uint32 poly = SpellId(ai, "polymorph");
        SpellInfo const* psi = poly ? sSpellMgr->GetSpellInfo(poly) : nullptr;
        if (!psi || !Ready(bot, poly))
            return false;
        bool opener = MagePolyOpenerDue(bot, t), recover = false;
        constexpr float POLY_RECOVER_TARGET_HP = 30.f;
        if (!opener && bot->GetHealthPct() < POLY_RECOVER_HP && t->GetHealthPct() >= POLY_RECOVER_TARGET_HP
            && (!f.recoverAt || now - f.recoverAt > POLY_RECOVER_GAP_MS)
            && bot->HasAura(56380) && OffCd(bot, 12051) && PolyLands(bot, t, poly, false)
            && (bot->GetVictim() == t || bot->GetTarget() == t->GetGUID() || (bot->duel && bot->duel->Opponent == t)))
        {
            recover = true;
            if (!bot->HasAura(56375))
                for (auto const& [id, app] : t->GetAppliedAuras())
                    if (app->GetBase()->GetCasterGUID() == bot->GetGUID() && app->GetBase()->GetDuration() > 1000
                        && app->GetBase()->HasEffectType(SPELL_AURA_PERIODIC_DAMAGE))
                        recover = false;
        }
        if (!opener && !recover)
            return false;
        Still();
        FaceNow(bot, t);
        if (DryCast(bot, psi, t, false) != SPELL_CAST_OK || bot->CastSpell(t, poly, false) != SPELL_CAST_OK)
            return false;
        MageFightTouch(bot, t, true, recover);
        Hit(bot, opener ? R_POLY_OPEN : R_POLY_RECOVER);
        Pause(ai, uint32(psi->CalcCastTime(bot)) + 200);
        Note(bot, opener
            ? Acore::StringFormat("POLY opener (first cast, target not damaged by the mage; hp {}%, target hp {}%, {:.0f} yd)",
                uint32(bot->GetHealthPct()), uint32(t->GetHealthPct()), d)
            : Acore::StringFormat("POLY recovery (hp {}% with Evocation ready, target hp {}%, {:.0f} yd)",
                uint32(bot->GetHealthPct()), uint32(t->GetHealthPct()), d));
        return true;
    }
    bool MageBarrageStanding(Player* bot, PlayerbotAI* ai, Unit* t)
    {
        if (bot->GetMostPointsTalentTree() != 0 || bot->IsNonMeleeSpellCast(false, false, true) || !t->IsPlayer())
            return false;
        uint32 ab = SpellId(ai, "arcane barrage");
        float d = bot->GetDistance(t);
        if (!Ready(bot, ab) || d > 30.f || Controlled(t) || ImmuneTarget(bot, t) || !bot->IsWithinLOSInMap(t) || bot->HasUnitFlag(UNIT_FLAG_SILENCED))
            return false;
        if (MagicWastedOn(bot, t, sSpellMgr->GetSpellInfo(ab)))
            return false;
        uint32 stacks = bot->GetAuraCount(36032);
        bool finish = t->GetHealthPct() < BARRAGE_FINISH_HP;
        if (!finish && (stacks < BARRAGE_STACKS || bot->HasAura(44401)))
            return false;
        // Barrage to finish with Missile Barrage up: a standing mage finishes with the free Missiles
        if (bot->HasAura(44401) && !bot->isMoving() && MageProcInstant(bot, ai, t))
            return false;
        FaceNow(bot, t);
        if (bot->CastSpell(t, ab, false) != SPELL_CAST_OK)
            return false;
        Hit(bot, R_BARRAGE_STAND);
        Note(bot, finish ? Acore::StringFormat("NUKE Arcane Barrage (to finish; target hp {}%)", uint32(t->GetHealthPct()))
                         : Acore::StringFormat("NUKE Arcane Barrage ({} Arcane Blast stacks, no Missile Barrage)", stacks));
        return true;
    }
    bool MageWindows(Player* bot, PlayerbotAI* ai, St& s, Unit* t, uint64 now)
    {
        if (bot->IsNonMeleeSpellCast(false, false, true))
            s.mageBusyAt = now;
        if (!t->IsPlayer() || !PlayerbotAI::IsMelee(t->ToPlayer()) || bot->IsNonMeleeSpellCast(false, false, true) || !bot->IsWithinLOSInMap(t))
            return false;
        float d = bot->GetDistance(t);
        {
            uint32 fb = SpellId(ai, "frostbolt"), ae = SpellId(ai, "arcane explosion");
            bool frostLocked = fb && bot->HasSpell(fb) && bot->GetSpellHistory()->HasCooldown(fb);
            if (frostLocked && d <= 8.f && !Controlled(t) && ae && Ready(bot, ae) && CastSelf(bot, ae))
            {
                Hit(bot, R_MAGE_LOCKED);
                Note(bot, "LOCKED OUT Arcane Explosion (Frost locked by an interrupt, melee player within 8 yd)");
                return true;
            }
            // duel-log line: every 2 s that the mage has had no cast and no global cooldown and is not controlled, what the
            // main buttons are waiting on (like the hunter's STAND line)
            SpellInfo const* fbi = fb ? sSpellMgr->GetSpellInfo(fb) : nullptr;
            if (!s.mageBusyAt || bot->isMoving() || Controlled(bot) || (fbi && bot->GetSpellHistory()->HasGlobalCooldown(fbi)))
                s.mageBusyAt = now;
            if (now - s.mageBusyAt >= 2000 && now >= s.nextIdleNote && bot->duel)
            {
                s.nextIdleNote = now + 2000;
                auto state = [&](char const* n)
                {
                    uint32 id = SpellId(ai, n);
                    if (!id || !bot->HasSpell(id)) return std::string("not known");
                    if (bot->GetSpellHistory()->HasCooldown(id)) return Acore::StringFormat("cd {:.1f}s", bot->GetSpellHistory()->GetRemainingCooldown(id) / 1000.f);
                    return std::string("ready");
                };
                Note(bot, Acore::StringFormat("IDLE 2 s, {:.0f} yd, target {}{}: Frostbolt {}, Fireball {}, Fire Blast {}, Ice Lance {}, Frost Nova {}, Blink {}, Cone of Cold {}, Arcane Explosion {}; silenced {}, pacified {}, mana {:.0f}%",
                    d, t->HasAuraType(SPELL_AURA_MOD_ROOT) ? "rooted" : "free", Controlled(t) ? " controlled" : "",
                    state("frostbolt"), state("fireball"), state("fire blast"), state("ice lance"), state("frost nova"), state("blink"), state("cone of cold"), state("arcane explosion"),
                    bot->HasUnitFlag(UNIT_FLAG_SILENCED) ? "yes" : "no", bot->HasUnitFlag(UNIT_FLAG_PACIFIED) ? "yes" : "no", bot->GetPowerPct(POWER_MANA)));
            }
        }
        constexpr float BARRAGE_FINISH_HP = 15.f;
        if (uint32 ab = SpellId(ai, "arcane barrage"); Ready(bot, ab) && d < 30.f && !Controlled(t) && !ImmuneTarget(bot, t)
            && !bot->HasUnitFlag(UNIT_FLAG_SILENCED) && !bot->IsNonMeleeSpellCast(false) && bot->IsWithinLOSInMap(t)
            && (bot->isMoving() || t->GetHealthPct() < BARRAGE_FINISH_HP)
            && !MagicWastedOn(bot, t, sSpellMgr->GetSpellInfo(ab)))   // the same ward on the second direct Barrage
        {
            bool moving = bot->isMoving();
            FaceNow(bot, t);
            if (bot->CastSpell(t, ab, false) == SPELL_CAST_OK)
            {
                s.mageBusyAt = now;
                Hit(bot, R_ARCANE_BARRAGE);
                Note(bot, Acore::StringFormat("NUKE Arcane Barrage ({}; target hp {:.0f}%)", moving ? "moving" : "finisher", t->GetHealthPct()));
                return true;
            }
        }
        if (uint32 ae = SpellId(ai, "arcane explosion"); t->IsPlayer() && t->GetHealthPct() < 10.f && d < 8.f
            && ae && bot->HasSpell(ae) && !bot->IsNonMeleeSpellCast(false) && !ImmuneTarget(bot, t) && CastWhy(bot, t, ae, "finisher", s))
        {
            s.mageBusyAt = now;
            return true;
        }
        if (now - s.mageBusyAt >= 1500 && d < 30.f && !Controlled(t) && !bot->HasUnitFlag(UNIT_FLAG_SILENCED))
        {
            FaceNow(bot, t);
            auto idleNuke = [&]() -> bool
            {
                uint32 nuke = MageNuke(bot, ai);
                if (!nuke || !CastWhy(bot, t, nuke, "idle nuke", s))
                    return false;
                s.mageBusyAt = now;
                Hit(bot, R_MAGE_IDLE_CAST);
                Note(bot, Acore::StringFormat("IDLE FILL nuke (no cast for 1.5 s, {:.0f} yd)", d));
                Pause(ai, 300);
                return true;
            };
            for (char const* n : { "fire blast", "ice lance", "cone of cold" })
            {
                uint32 id = SpellId(ai, n);
                if (!id || !bot->HasSpell(id) || (!std::strcmp(n, "cone of cold") && d > 8.f))
                    continue;
                if (CastWhy(bot, !std::strcmp(n, "cone of cold") ? static_cast<Unit*>(bot) : t, id, "idle filler", s))
                {
                    s.mageBusyAt = now;
                    Hit(bot, R_MAGE_IDLE_CAST);
                    Note(bot, Acore::StringFormat("IDLE FILL {} (no cast for 1.5 s, {:.0f} yd)", n, d));
                    return true;
                }
            }
            if (idleNuke())
                return true;
        }
        if (bot->HasSpell(31589) && d < 30.f && now >= s.nextSnare && !t->HasAura(31589) && !t->HasAuraType(SPELL_AURA_MOD_ROOT)
            && !Controlled(t) && !SnareImmune(bot, t) && !t->HasAura(31224))
        {
            FaceNow(bot, t);
            if (CastWhy(bot, t, 31589, "Slow", s))
            {
                s.nextSnare = now + 3000;
                Hit(bot, R_ARCANE_SLOW);
                Note(bot, "SNARE Slow (melee player, own Slow not on it)");
                return true;
            }
        }
        if (d <= 8.f && !Controlled(t) && !t->HasAuraType(SPELL_AURA_MOD_ROOT) && !Ready(bot, SpellId(ai, "frost nova")))
        {
            uint32 bw = SpellId(ai, "blast wave"), db = SpellId(ai, "dragon's breath");
            if (bot->HasSpell(11113))   // the talent's first rank: this mage has Blast Wave
            {
                FaceNow(bot, t);
                if (CastWhy(bot, bot, bw, "Blast Wave", s))
                {
                    Hit(bot, R_BLAST_WAVE);
                    Note(bot, "SNARE Blast Wave (melee player within 8 yd, Frost Nova down)");
                    return true;
                }
            }
            if (bot->HasSpell(31661) && !Ready(bot, SpellId(ai, "blink")))
            {
                FaceNow(bot, t);
                if (CastWhy(bot, bot, db, "Dragon's Breath", s))
                {
                    Hit(bot, R_DRAGON_PEEL);
                    Note(bot, Acore::StringFormat("INCAP Dragon's Breath (peel; hp {}%)", uint32(bot->GetHealthPct())));
                    return true;
                }
            }
        }
        Aura* sheep = nullptr;
        for (auto const& [id, app] : t->GetAppliedAuras())
            if (app->GetBase()->GetCasterGUID() == bot->GetGUID() && app->GetBase()->GetSpellInfo()->GetFirstRankSpell()->Id == 118)
                sheep = app->GetBase();
        if (!sheep)
        {
            s.polyHp = 0.f;
            s.polyReleased = false;
        }
        auto Cast = [&](uint32 id, Rule rule, char const* why)
        {
            SpellInfo const* si = id ? sSpellMgr->GetSpellInfo(id) : nullptr;
            if (!si || !Ready(bot, id))
                return false;
            if (MagicWastedOn(bot, t, si))
            {
                Hit(bot, R_MAGIC_WASTED);
                return false;
            }
            if (bot->isMoving())
            {
                bot->GetMotionMaster()->Clear();
                bot->StopMoving();
            }
            FaceNow(bot, t);
            if (DryCast(bot, si, t, false) != SPELL_CAST_OK || bot->CastSpell(t, id, false) != SPELL_CAST_OK)
                return false;
            Hit(bot, rule);
            Pause(ai, uint32(si->CalcCastTime(bot)) + 200);   // the stock rotation does not move it out of the cast
            Note(bot, Acore::StringFormat("NUKE {} ({}; {:.0f} yd)", si->SpellName[0], why, d));
            return true;
        };
        if (sheep)
        {
            if (d < MAGE_OPEN_YD)
            {
                if (!bot->isMoving() && now >= s.nextWalkOff && sheep->GetDuration() > 3000)
                {
                    s.nextWalkOff = now + 2000;
                    WalkAway(bot, t, MAGE_OPEN_YD - d + 2.f);
                    Pause(ai, 1500);
                    s.kiteUntil = now + 1500;
                    Note(bot, Acore::StringFormat("MOVE out to {:.0f} yd from its own Polymorph", MAGE_OPEN_YD));
                    return true;
                }
                if (sheep->GetDuration() > 3000)
                    return bot->isMoving();   // on its way out
            }
            uint32 nuke = MageNuke(bot, ai);
            SpellInfo const* si = nuke ? sSpellMgr->GetSpellInfo(nuke) : nullptr;
            int32 castMs = si ? int32(si->CalcCastTime(bot)) : 0;
            if (sheep->GetDuration() <= castMs + 400 || d < 10.f || PolyWaitReleased(bot, s, t))
            {
                s.holdUntil = 0;
                return Cast(nuke, R_MAGE_SHEEP_OPEN, "opening on its own Polymorph");
            }
            return true;   // waiting at range: no instant that would break it
        }
        if (t->HasBreakableByDamageAuraType(SPELL_AURA_MOD_CONFUSE) || t->HasBreakableByDamageAuraType(SPELL_AURA_MOD_FEAR))
            return false;
        if (bot->HasAura(57761))   // Brain Freeze: an instant Frostfire Bolt / Fireball
            for (char const* n : { "frostfire bolt", "fireball" })
                if (uint32 id = SpellId(ai, n); id && bot->HasSpell(id) && Cast(id, R_MAGE_WINDOW, "Brain Freeze"))
                    return true;
        bool stopped = t->HasAuraType(SPELL_AURA_MOD_ROOT) || t->HasAuraType(SPELL_AURA_MOD_STUN) || t->HasAuraState(AURA_STATE_FROZEN);
        bool slowedFar = Snared(t) && d >= 15.f;
        if ((stopped && !bot->IsWithinMeleeRange(t)) || slowedFar)
        {
            if (bot->HasAura(44401) && bot->isMoving())   // Arcane Missiles needs a standing mage
            {
                bot->GetMotionMaster()->Clear();
                bot->StopMoving();
            }
            if (MageProcInstant(bot, ai, t))
                return false;   // MageDuelInstants casts it in this pass
            if (bot->GetMostPointsTalentTree() == 2 && t->HasAuraState(AURA_STATE_FROZEN) && !ImmuneTarget(bot, t))
                if (uint32 df = SpellId(ai, "deep freeze"); df && bot->HasSpell(df) && !ShatterWasted(bot, t, df) && Cast(df, R_MAGE_WINDOW, "shatter: target frozen"))
                    return true;
            return MageLivingBomb(bot, ai, t) || Cast(MageNuke(bot, ai), R_MAGE_WINDOW, stopped ? "target rooted or stunned" : "target slowed, at range");
        }
        return false;
    }

    bool EnemyPlayerNear(Player* bot, float yd)
    {
        static std::mutex lock;
        static std::unordered_map<uint64, std::pair<uint64, bool>> cache;
        uint64 now = uint64(GameTime::GetGameTimeMS().count());
        {
            std::lock_guard l(lock);
            if (cache.size() > 16384)   // some 500 bots times the radii asked for
                cache.clear();
            auto it = cache.find((uint64(bot->GetGUID().GetCounter()) << 8) | uint64(std::min(255.f, yd)));
            if (it != cache.end() && now - it->second.first < 1000)
                return it->second.second;
        }
        std::list<Player*> nearOne;
        Acore::AnyPlayerInObjectRangeCheck check(bot, yd);
        Acore::PlayerListSearcher<Acore::AnyPlayerInObjectRangeCheck> searcher(bot, nearOne, check);
        Cell::VisitObjects(bot, searcher, yd);
        bool found = false;
        for (Player* x : nearOne)
            if (x != bot && x->IsAlive() && !x->IsGameMaster() && bot->IsValidAttackTarget(x) && bot->CanSeeOrDetect(x) && PvpAllowed(bot, x))
            {
                found = true;
                break;
            }
        std::lock_guard l(lock);
        cache[(uint64(bot->GetGUID().GetCounter()) << 8) | uint64(std::min(255.f, yd))] = { now, found };
        return found;
    }
    // The same test as EnemyPlayerNear, but who it is; not cached
    Player* NearestEnemyPlayer(Player* bot, float yd)
    {
        std::list<Player*> nearOne;
        Acore::AnyPlayerInObjectRangeCheck check(bot, yd);
        Acore::PlayerListSearcher<Acore::AnyPlayerInObjectRangeCheck> searcher(bot, nearOne, check);
        Cell::VisitObjects(bot, searcher, yd);
        Player* best = nullptr;
        for (Player* x : nearOne)
            if (x != bot && x->IsAlive() && !x->IsGameMaster() && bot->IsValidAttackTarget(x) && bot->CanSeeOrDetect(x) && PvpAllowed(bot, x)
                && (!best || bot->GetDistance(x) < bot->GetDistance(best)))
                best = x;
        return best;
    }
    bool RestoSolo(Player* bot)
    {
        if (bot->getClass() != CLASS_SHAMAN || AiFactory::GetPlayerSpecTab(bot) != 2 || !KnownRank(bot, 974) || RealMaster(bot))
            return false;
        Group* g = bot->GetGroup();
        return !g || g->GetMembersCount() <= 1;
    }
    bool OwnEarthShieldOn(Player* bot, Unit* u)
    {
        for (uint32 es : { 974u, 32593u, 32594u, 49283u, 49284u })
            if (u->HasAura(es, bot->GetGUID()))
                return true;
        return false;
    }
    void SetTotemBars(Player* bot, PlayerbotAI* ai)
    {
        static std::pair<char const*, char const*> const MAP[] = {
            { "strength of earth", "set strength of earth totem" }, { "stoneskin", "set stoneskin totem" }, { "tremor", "set tremor totem" },
            { "earthbind", "set earthbind totem" }, { "searing", "set searing totem" }, { "magma", "set magma totem" },
            { "flametongue", "set flametongue totem" }, { "wrath", "set totem of wrath" }, { "frost resistance", "set frost resistance totem" },
            { "healing stream", "set healing stream totem" }, { "mana spring", "set mana spring totem" }, { "cleansing", "set cleansing totem" },
            { "fire resistance", "set fire resistance totem" }, { "wrath of air", "set wrath of air totem" }, { "windfury", "set windfury totem" },
            { "nature resistance", "set nature resistance totem" }, { "grounding", "set grounding totem" } };
        for (auto const& [strat, action] : MAP)
            if (ai->HasStrategy(strat, BOT_STATE_COMBAT))
            {
                char const* use = action;
                if (!strcmp(strat, "wrath") && !KnownRank(bot, 30706))
                    use = "set flametongue totem";
                else if (!strcmp(strat, "cleansing") && !KnownRank(bot, 8170))
                    use = "set mana spring totem";
                ai->DoSpecificAction(use, Event(), true);
            }
    }
    // The enemy player this bot has picked while it is out of combat (its victim, else its selection), seen and within 40 yd. Outside duels only.
    Player* PickedEnemy(Player* bot)
    {
        if (!cfg.scope || bot->duel || bot->IsInCombat() || RealMaster(bot) || LabDuellist(bot))
            return nullptr;
        Unit* u = bot->GetVictim() ? bot->GetVictim() : bot->GetTarget() ? ObjectAccessor::GetUnit(*bot, bot->GetTarget()) : nullptr;
        Player* p = u ? u->ToPlayer() : nullptr;
        return p && p != bot && p->IsAlive() && p->IsInMap(bot) && bot->IsWithinDist(p, 40.f) && bot->IsValidAttackTarget(p) && bot->CanSeeOrDetect(p)
            && PvpAllowed(bot, p) ? p : nullptr;
    }
    struct ShieldMeet { uint64 at = 0; bool yes = false; };
    std::unordered_map<uint64, ShieldMeet> shieldMeet;   // bot and enemy; world thread only
    bool ShieldBeforeFight(Player* bot, PlayerbotAI* ai, uint64 now)
    {
        constexpr uint64 SHIELD_MEET_MS = 60000;
        uint8 const cls = bot->getClass();
        if (!cfg.openFirst || (cls != CLASS_PRIEST && cls != CLASS_MAGE && cls != CLASS_PALADIN) || bot->IsMounted() || bot->IsNonMeleeSpellCast(false)
            || bot->HasUnitState(UNIT_STATE_CONTROLLED) || bot->getStandState() != UNIT_STAND_STATE_STAND)
            return false;
        uint32 const shield = SpellId(ai, cls == CLASS_PRIEST ? "power word: shield" : cls == CLASS_MAGE ? "ice barrier" : "sacred shield");
        if (!shield || !bot->HasSpell(shield) || bot->HasAura(shield) || (cls == CLASS_PRIEST && bot->HasAura(6788)) || !Ready(bot, shield))
            return false;
        Player* foe = PickedEnemy(bot);
        if (!foe)
            return false;
        if (shieldMeet.size() > 8192)
            shieldMeet.clear();
        ShieldMeet& m = shieldMeet[(uint64(bot->GetGUID().GetCounter()) << 32) | foe->GetGUID().GetCounter()];
        if (!m.at || now - m.at > SHIELD_MEET_MS)
        {
            int32 lean = MeleeThreat(foe) ? 10 : 0;
            lean += foe->GetVictim() == bot || foe->GetTarget() == bot->GetGUID() ? 15 : -5;
            lean += bot->GetHealthPct() < 70.f ? 10 : 0;
            lean -= foe->GetHealthPct() < 35.f ? 30 : 0;
            m = { now, Judges(bot, CH_SHIELD_FIRST, lean) };
        }
        if (!m.yes || !CastSelf(bot, shield))
            return false;
        m.yes = false;   // once per meeting
        Hit(bot, R_COUNTDOWN_PREP);
        Note(bot, Acore::StringFormat("PREP {} before the fight with {}", sSpellMgr->GetSpellInfo(shield)->SpellName[0], foe->GetName()));
        return true;
    }
    std::unordered_map<uint32, uint64> selfBuffCheck;
    std::unordered_map<uint32, uint64> selfBuffHeld;   // the first look of a countdown that waited for the global cooldown
    void SelfBuffs(Player* bot, PlayerbotAI* ai, uint64 now)
    {
        uint8 cls = bot->getClass();
        if (cls == CLASS_HUNTER && cfg.hunterOpeners && bot->duel && bot->duel->State == DUEL_STATE_COUNTDOWN && bot->duel->Opponent
            && bot->duel->Opponent->getClass() == CLASS_WARRIOR && !bot->IsInCombat() && !bot->IsMounted() && !bot->isMoving()
            && !bot->IsNonMeleeSpellCast(false) && DuelMsLeft(bot) <= 2000)
        {
            if (CastSelf(bot, SpellId(ai, "freezing trap")))
                Note(bot, "PREP Freezing Trap at its feet in the duel countdown");
            return;
        }
        if (cls != CLASS_MAGE && cls != CLASS_PRIEST && cls != CLASS_WARLOCK && cls != CLASS_SHAMAN && cls != CLASS_PALADIN && cls != CLASS_DEATH_KNIGHT
            && cls != CLASS_WARRIOR && cls != CLASS_DRUID)
            return;
        bool const countdown = bot->duel && bot->duel->State == DUEL_STATE_COUNTDOWN;
        if (countdown && bot->duel->Opponent && !bot->IsInCombat() && !bot->IsMounted() && !bot->IsNonMeleeSpellCast(false)
            && !bot->HasUnitState(UNIT_STATE_CONTROLLED) && bot->getStandState() == UNIT_STAND_STATE_STAND)
        {
            uint8 const tr = bot->GetMostPointsTalentTree();
            auto known = [&](char const* n) -> uint32 { uint32 id = SpellId(ai, n); return id && bot->HasSpell(id) ? id : 0u; };
            uint32 pick = 0;
            if (cls == CLASS_PRIEST)
            {
                if (uint32 id = known("power word: shield"); id && !bot->HasAura(id) && !bot->HasAura(6788))
                    pick = id;
            }
            else if (cls == CLASS_MAGE)
            {
                if (uint32 id = known("ice barrier"); id && !bot->HasAura(id) && Ready(bot, id))
                    pick = id;
                else if (bot->HasSpell(31687) && !bot->GetTemporaryUnsummonedPetNumber())
                {
                    Creature* elem = ObjectAccessor::GetCreature(*bot, bot->GetPetGUID());
                    if (!elem || !elem->IsAlive())
                        pick = 31687;
                }
                if (!pick || !Ready(bot, pick))
                {
                    Unit* o = bot->duel->Opponent;
                    if (uint32 ice = known("ice armor"); ice && !bot->HasAura(ice) && MeleeThreat(o))
                        pick = ice;
                    else if (uint32 dm = known("dampen magic"); dm && !bot->HasAura(dm)
                        && (o->getClass() == CLASS_PRIEST || o->getClass() == CLASS_MAGE || o->getClass() == CLASS_WARLOCK))
                        pick = dm;
                    // Slow Fall: a cheap buff that a dispel or a purge
                    // may take instead of a real one. SOURCE: Warcraft Tavern Arcane PvP tips (covers buffs from dispel / purge). Lasts 30 s,
                    // so only in the countdown, after everything else.
                    else if (uint32 sf = known("slow fall"); sf && !bot->HasAura(sf)
                        && (o->getClass() == CLASS_PRIEST || o->getClass() == CLASS_SHAMAN || o->getClass() == CLASS_MAGE || o->getClass() == CLASS_WARLOCK))
                        pick = sf;
                }
            }
            else if (cls == CLASS_PALADIN)
            {
                if (uint32 id = known("sacred shield"); id && !bot->HasAura(id))
                    pick = id;
            }
            else if (cls == CLASS_DEATH_KNIGHT)
            {
                if (uint32 id = known("bone shield"); id && !bot->HasAura(id))
                    pick = id;
            }
            else if (cls == CLASS_DRUID && tr == 0)
            {
                // Moonkin Form before the duel: the 3 s-throttled rule below waits behind the
                // countdown step-back (no casts while moving there). Moonkin Form is instant: here it goes on during the step-back too.
                if (bot->HasSpell(24858) && bot->GetShapeshiftForm() == FORM_NONE)
                    pick = 24858;
                // Grasp up before a duel
                // against a class that comes into melee, as players prepare it (45 s buff). SOURCE: WT-BAL Nature's Grasp "procs
                // Entangling Roots on a melee attacker", to distance or line-of-sight; the countdown timing is our choice.
                else if (uint32 g = known("nature's grasp"); g && !bot->HasAura(g, bot->GetGUID())
                    && !DruidGraspUseless(bot, bot->duel->Opponent))
                    pick = g;
            }
            else if (cls == CLASS_DRUID && tr == 1)
            {
                uint32 prowl = known("prowl");
                if (uint32 g = known("nature's grasp"); g && !bot->HasAura(53312) && bot->GetShapeshiftForm() == FORM_CAT
                    && !(bot->duel && DruidGraspUseless(bot, bot->duel->Opponent))
                    && (!Stealthed(bot) || (prowl && !bot->GetSpellHistory()->HasCooldown(prowl))))
                    pick = g;
                else if (prowl && bot->HasAura(53312) && !Stealthed(bot) && bot->GetShapeshiftForm() == FORM_CAT)
                    pick = prowl;
            }
            else if (cls == CLASS_DRUID && tr == 2)
            {
                Aura const* lbAura = nullptr;
                if (uint32 lb = known("lifebloom"))
                    lbAura = bot->GetAura(lb, bot->GetGUID());
                uint32 lbId = known("lifebloom");
                int64 msLeft = DuelMsLeft(bot);
                uint32 rgId = known("regrowth");
                SpellInfo const* rgi = rgId ? sSpellMgr->GetSpellInfo(rgId) : nullptr;
                bool rgFits = rgi && msLeft >= int64(rgi->CalcCastTime(bot)) + 250;
                if (rgId && rgFits && !bot->HasAura(rgId, bot->GetGUID()))
                    pick = rgId;
                else if (lbId && !lbAura)
                    pick = lbId;
                else if (uint32 id2 = known("rejuvenation"); id2 && !bot->HasAura(id2, bot->GetGUID()))
                    pick = id2;
                else if (lbId && lbAura && lbAura->GetStackAmount() < 3)
                    pick = lbId;
            }
            if (pick && Ready(bot, pick) && CastSelf(bot, pick))
            {
                Hit(bot, R_COUNTDOWN_PREP);
                if (pick == 31687)
                    Hit(bot, R_WE_PREP);
                else if (cls == CLASS_MAGE && std::string_view(sSpellMgr->GetSpellInfo(pick)->SpellName[0]) == "Ice Armor")
                    Hit(bot, R_ARMOR_FIT);
                Note(bot, Acore::StringFormat("PREP {} in the duel countdown", sSpellMgr->GetSpellInfo(pick)->SpellName[0]));
                return;
            }
        }
        if (cls == CLASS_PRIEST && AnswersPlayers(bot) && (bot->duel || !RealMaster(bot)) && bot->HasAura(SPELL_SHADOWFORM)
            && !bot->IsNonMeleeSpellCast(false) && !bot->HasUnitState(UNIT_STATE_CONTROLLED) && bot->getStandState() == UNIT_STAND_STATE_STAND)
            if (uint32 ve = bot->HasSpell(15286) ? 15286u : 0u; ve && !bot->HasAura(ve) && Ready(bot, ve) && CastSelf(bot, ve))
            {
                Hit(bot, R_SELF_BUFF);
                Note(bot, "SELF-BUFF Vampiric Embrace put up in the fight (missing)");
                return;
            }
        // The arena's own countdown: Ice Barrier goes up in the last 3 s before the gates open, as in a duel's. It lasts 60 s; the core takes off what has 30 s
        // or less left at the gates, so one put on earlier is renewed if it would go. The delay is 0 for a moment when the arena is made: that isn't the end.
        if (cls == CLASS_MAGE && bot->InArena() && !RealMaster(bot) && !bot->IsNonMeleeSpellCast(false) && !bot->HasUnitState(UNIT_STATE_CONTROLLED)
            && bot->getStandState() == UNIT_STAND_STATE_STAND)
            if (Battleground* bg = bot->GetBattleground(); bg && bg->GetStatus() == STATUS_WAIT_JOIN && bg->GetStartDelayTime() > 0 && bg->GetStartDelayTime() <= 3000)
                if (uint32 const barrier = KnownRank(bot, 11426); barrier && Ready(bot, barrier))
                    if (Aura const* up = bot->GetAura(barrier); (!up || up->GetDuration() < 35000) && CastSelf(bot, barrier))
                    {
                        Hit(bot, R_COUNTDOWN_PREP);
                        Note(bot, "PREP Ice Barrier before the arena gates open");
                        return;
                    }
        if (ShieldBeforeFight(bot, ai, now))
            return;
        // Outside duels these instants go on the move too: a paladin's always (aura, seal and Righteous Fury on the way back from a graveyard or out of a
        // gate), the others' when an enemy player is about, because a bot that ran into one came without them. No shaman: its totems would stay behind.
        if (bot->IsInCombat() || bot->IsMounted())   // before the look round for enemies
            return;
        bool const onTheMove = bot->isMoving() && (bot->duel || LabDuellist(bot) || !cfg.scope || cls == CLASS_SHAMAN || (cls != CLASS_PALADIN && !EnemyPlayerNear(bot, 40.f)));
        if (onTheMove || bot->IsNonMeleeSpellCast(false) || bot->HasUnitState(UNIT_STATE_CONTROLLED)
            || bot->getStandState() != UNIT_STAND_STATE_STAND || (bot->duel && bot->duel->State == DUEL_STATE_IN_PROGRESS))
            return;
        if (cls == CLASS_SHAMAN && !bot->duel && !RealMaster(bot) && !LabDuellist(bot) && EnemyPlayerNear(bot, 35.f))
        {
            bool totemNear = false;
            for (uint8 slot : { SUMMON_SLOT_TOTEM_FIRE, SUMMON_SLOT_TOTEM_EARTH, SUMMON_SLOT_TOTEM_WATER, SUMMON_SLOT_TOTEM_AIR })
                if (Creature* tot = bot->m_SummonSlot[slot] ? bot->GetMap()->GetCreature(bot->m_SummonSlot[slot]) : nullptr)
                    totemNear = totemNear || (tot->IsAlive() && tot->GetDistance(bot) <= 30.f);
            uint32 call = SpellId(ai, "call of the elements");
            if (!totemNear && call && bot->HasSpell(call) && Ready(bot, call) && (SetTotemBars(bot, ai), CastSelf(bot, call)))
            {
                Hit(bot, R_TOTEMS_SPOT);
                Note(bot, "PREP Call of the Elements (enemy player spotted)");
                return;
            }
        }
        if (cls == CLASS_SHAMAN && bot->duel && bot->duel->State == DUEL_STATE_COUNTDOWN)
        {
            bool totemUp = false;
            for (uint8 slot : { SUMMON_SLOT_TOTEM_FIRE, SUMMON_SLOT_TOTEM_EARTH, SUMMON_SLOT_TOTEM_WATER, SUMMON_SLOT_TOTEM_AIR })
                totemUp = totemUp || bool(bot->m_SummonSlot[slot]);
            uint32 call = SpellId(ai, "call of the elements");
            if (!totemUp && call && bot->HasSpell(call) && Ready(bot, call) && (SetTotemBars(bot, ai), CastSelf(bot, call)))
            {
                Hit(bot, R_ELE_TOTEMS_PRE);
                Note(bot, "PREP Call of the Elements in the duel countdown");
                return;
            }
        }
        uint64& next = selfBuffCheck[bot->GetGUID().GetCounter()];
        if (now < next)
            return;
        // A pass that falls into the global cooldown of the shield above it could cast nothing and still used up the next 1.5 s of a 3 s countdown.
        // It waits for the cooldown instead. Not for a warrior: Bloodrage has none. This is probably, not proven, why a Retribution paladin
        // sometimes began without Righteous Fury; the line below reports the next case.
        if (countdown && cls != CLASS_WARRIOR && bot->GetSpellHistory()->HasGlobalCooldown(sSpellMgr->GetSpellInfo(25780)))
        {
            uint64& held = selfBuffHeld[bot->GetGUID().GetCounter()];
            if (now - held > 3500)
            {
                held = now;
                if (int64 const left = DuelMsLeft(bot); left < 1500)
                    LOG_INFO("module", "AMDWoW bot PvP: {} (class {}) look held by the global cooldown {} ms before go, the old rule would have looked "
                        "again after go; Righteous Fury {}, Fear Ward {}", bot->GetName(), cls, left, bot->HasAura(25780) ? 1 : 0, bot->HasAura(6346) ? 1 : 0);
            }
            return;
        }
        next = now + (bot->duel || DuelLab::Used(bot->GetGUID().GetRawValue()) ? 1500 : 3000);
        if (cls == CLASS_DRUID)
        {
            if (bot->GetMostPointsTalentTree() == 0 && bot->HasSpell(24858) && bot->GetShapeshiftForm() == FORM_NONE
                && (bot->duel || bot->InBattleground() || bot->InArena() || (cfg.scope && !RealMaster(bot) && EnemyPlayerNear(bot, 40.f))) && CastSelf(bot, 24858))
            {
                Hit(bot, R_MOONKIN_PREP);
                if (bot->duel)
                    Note(bot, "PREP Moonkin Form before the fight");
                return;
            }
            ShapeshiftForm const form = bot->GetShapeshiftForm();
            if ((form == FORM_NONE || form == FORM_MOONKIN) && !Stealthed(bot))
                if (uint32 th = SpellId(ai, "thorns"); th && bot->HasSpell(th) && !bot->HasAura(th) && CastSelf(bot, th))
                {
                    Hit(bot, R_SELF_BUFF);
                    Note(bot, "PREP self-buff Thorns before the fight");
                    return;
                }
            return;
        }
        if (cls == CLASS_WARRIOR)
        {
            uint32 bs = SpellId(ai, "battle shout"), cs = SpellId(ai, "commanding shout");
            // a Protection warrior puts Commanding Shout up (sources WTP/IVP), the other specs Battle Shout (the stock
            // tank strategy casts Commanding Shout only 6 s into the fight)
            if (bot->GetMostPointsTalentTree() == 2 && cs && bot->HasSpell(cs))
                bs = cs;
            bool needShout = bs && bot->HasSpell(bs) && !bot->HasAura(bs) && !(cs && bot->HasAura(cs));
            uint32 mainStance = 0;
            if (cls == CLASS_WARRIOR)
            {
                uint8 wt = bot->GetMostPointsTalentTree();
                // A ranged bot steps back out of that range in the countdown: Battle from the start then, not Berserker first and the rage lost.
                Player* o = bot->duel ? bot->duel->Opponent : nullptr;
                // Nobody can charge a rogue or cat in stealth: Berserker against those.
                if (!o && wt == 1 && cfg.scope && !RealMaster(bot) && !LabDuellist(bot) && EnemyPlayerNear(bot, 40.f))
                    o = NearestEnemyPlayer(bot, 20.f);   // outside duels the one it would meet first; it is seen, so its stealth is no question
                bool const close = o && ((bot->duel && OpensStealthed(o)) || (bot->IsWithinCombatRange(o, !bot->duel && bot->HasAura(2458) ? 11.f : 8.f) && !(GET_PLAYERBOT_AI(o) && PlayerbotAI::IsRanged(o, true))));
                mainStance = wt == 1 && close ? 2458u : 2457u;
                if (!bot->HasSpell(mainStance) || bot->HasAura(mainStance))
                    mainStance = 0;
            }
            if (!needShout && !mainStance)
                return;
            if (!bot->duel && !bot->InBattleground())
            {
                constexpr float WAR_PREP_ENEMY_YD = 40.f;
                std::list<Player*> nearOne;
                Acore::AnyPlayerInObjectRangeCheck check(bot, WAR_PREP_ENEMY_YD);
                Acore::PlayerListSearcher<Acore::AnyPlayerInObjectRangeCheck> searcher(bot, nearOne, check);
                Cell::VisitObjects(bot, searcher, WAR_PREP_ENEMY_YD);
                bool enemy = false;
                for (Player* x : nearOne)
                    if (x != bot && x->IsAlive() && bot->IsValidAttackTarget(x)) { enemy = true; break; }
                if (!enemy)
                    return;
            }
            next = now + 500;
            if (mainStance)
            {
                if (CastSelf(bot, mainStance))
                {
                    Hit(bot, R_WAR_PREP);
                    Note(bot, Acore::StringFormat("PREP main stance {} before the fight", sSpellMgr->GetSpellInfo(mainStance)->SpellName[0]));
                }
                return;
            }
            if (bot->GetPower(POWER_RAGE) < 100)
            {
                if (CastDry(bot, bot, 2687))
                {
                    Hit(bot, R_WAR_PREP);
                    Note(bot, "PREP Bloodrage before the fight (rage for Battle Shout)");
                }
                return;
            }
            if (CastSelf(bot, bs))
            {
                Hit(bot, R_SELF_BUFF);
                Note(bot, "PREP self-buff battle shout before the fight");
            }
            return;
        }
        uint8 tree = bot->GetMostPointsTalentTree();
        {
            uint32 extra[3] = { 0, 0, 0 };
            if (cls == CLASS_PRIEST) { extra[0] = 15473; extra[1] = 15286; }
            else if (cls == CLASS_PALADIN && tree == 1) extra[0] = 25780;
            else if (cls == CLASS_PALADIN && (bot->HasTalent(20468, bot->GetActiveSpec()) || bot->HasTalent(20469, bot->GetActiveSpec())
                || bot->HasTalent(20470, bot->GetActiveSpec())))
            {
                // Stock casts Righteous Fury only
                // from TankPaladinStrategy: a Holy / Retribution paladin whose build took Improved Righteous Fury keeps it up for its 2/4/6 % damage taken cut
                // (Warcraft Tavern Ret PvP, first build: "keep up Righteous Fury due to the 6% damage reduction"; Icy Veins WotLK PvP). PvP only:
                // in a PvE group the extra Holy threat would pull the boss off the tank, so it comes off again in an instance.
                bool pvp = bot->duel || bot->InBattleground() || bot->InArena() || bot->GetCombatManager().HasPvPCombat();
                if (!pvp && !bot->HasAura(25780))
                {
                    constexpr float RF_PREP_ENEMY_YD = 40.f;
                    std::list<Player*> nearOne;
                    Acore::AnyPlayerInObjectRangeCheck check(bot, RF_PREP_ENEMY_YD);
                    Acore::PlayerListSearcher<Acore::AnyPlayerInObjectRangeCheck> searcher(bot, nearOne, check);
                    Cell::VisitObjects(bot, searcher, RF_PREP_ENEMY_YD);
                    for (Player* x : nearOne)
                        if (x != bot && x->IsAlive() && !x->IsGameMaster() && bot->IsValidAttackTarget(x) && bot->CanSeeOrDetect(x)) { pvp = true; break; }
                }
                if (pvp)
                    extra[0] = 25780;
                else if (bot->GetMap()->IsDungeon() && bot->GetGroup() && bot->HasAura(25780))
                    bot->RemoveAurasDueToSpell(25780);
            }
            for (uint32 e : extra)
                if (e && bot->HasSpell(e) && !bot->HasAura(e) && CastSelf(bot, e))
                {
                    Hit(bot, R_SELF_BUFF);
                    if (bot->duel)
                        Note(bot, Acore::StringFormat("PREP self-buff {} before the fight", sSpellMgr->GetSpellInfo(e)->SpellName[0]));
                    return;
                }
            auto hasAny = [&](std::initializer_list<char const*> names)
            {
                for (char const* n : names)
                    if (uint32 id = SpellId(ai, n); id && bot->HasAura(id, n[0] == 's' ? bot->GetGUID() : ObjectGuid::Empty))
                        return true;
                return false;
            };
            auto put = [&](std::initializer_list<char const*> names)
            {
                for (char const* n : names)
                    if (uint32 id = SpellId(ai, n); id && bot->HasSpell(id) && CastSelf(bot, id))
                    {
                        Hit(bot, R_SELF_BUFF);
                        if (bot->duel)
                            Note(bot, Acore::StringFormat("PREP self-buff {} before the fight", n));
                        return true;
                    }
                return false;
            };
            if (cls == CLASS_PALADIN)
            {
                bool ownAura = false;
                for (char const* n : { "devotion aura", "retribution aura", "concentration aura", "crusader aura", "fire resistance aura",
                                       "frost resistance aura", "shadow resistance aura" })
                    if (uint32 id = SpellId(ai, n); id && bot->HasAura(id, bot->GetGUID()))
                        ownAura = true;
                // a Retribution paladin in PvP stands in Devotion Aura (Icy Veins WotLK Ret PvP: used "almost exclusively", a
                // resistance aura only when that damage gets too high); Retribution Aura must not come first, here or in the stock
                // strategy (held in the playerbots patch). PvE keeps Retribution Aura.
                // In the open world and City Battle when an attackable enemy player is within 35 yd, as a shaman's totems.
                if (tree == 2 && (bot->duel || bot->InBattleground() || bot->InArena() || (cfg.scope && !RealMaster(bot) && EnemyPlayerNear(bot, 35.f)))
                    && !hasAny({ "devotion aura" })
                    && put({ "devotion aura" }))
                    return;
                if (!ownAura && (tree == 0 ? put({ "concentration aura", "devotion aura" }) : tree == 1 ? put({ "devotion aura" })
                                                                                           : put({ "retribution aura", "devotion aura" })))
                    return;
                // the Holy PvP builds carry Glyph of Seal of Light (aura 54943: +5 % healing while that seal is up;
                // named by Icy Veins and Warcraft Tavern Holy PvP), so with the glyph the seal is Light, also over a Seal of Wisdom already up
                if (tree == 0 && bot->HasAura(54943) && !hasAny({ "seal of light" }) && put({ "seal of light" }))
                    return;
                if (!hasAny({ "seal of vengeance", "seal of corruption", "seal of command", "seal of righteousness", "seal of wisdom",
                              "seal of light", "seal of justice" })
                    && (tree == 0 ? put({ "seal of righteousness", "seal of wisdom", "seal of light" })
                                  : put({ "seal of vengeance", "seal of corruption", "seal of command", "seal of righteousness" })))
                    return;
                return;
            }
            if (cls == CLASS_DEATH_KNIGHT)
            {
                {
                    bool const pvp = bot->duel || bot->InBattleground() || bot->InArena() || AmdwowDuelLabBusy(bot)
                        || (cfg.scope && !RealMaster(bot) && EnemyPlayerNear(bot, bot->HasAura(48265) ? 60.f : 40.f));
                    uint32 wantId = tree == 0 ? (IsBloodDpsSpec(bot) ? 48266 : 48263) : cfg.unholyPresence && (tree == 2 || pvp) ? 48265 : tree == 1 ? 48266 : 0;
                    if (uint32 lab = AmdwowDuelLabPresence(bot))
                        wantId = lab;
                    if (wantId && !bot->HasAura(wantId) && bot->HasSpell(wantId)
                        && put({ wantId == 48263 ? "frost presence" : wantId == 48265 ? "unholy presence" : "blood presence" }))
                    {
                        Hit(bot, R_PRESENCE_SET);
                        return;
                    }
                }
                if (!bot->HasAura(48266) && !bot->HasAura(48263) && !bot->HasAura(48265) && put({ "blood presence" }))
                    return;
                if (bot->HasSpell(52143) && !bot->GetPet() && !bot->GetTemporaryUnsummonedPetNumber() && put({ "raise dead" }))
                    return;
                return;
            }
        }
        char const* any[3] = { nullptr, nullptr, nullptr };   // having any of these counts as buffed
        char const* want = nullptr;
        switch (cls)
        {
            case CLASS_MAGE:    want = tree == 2 ? "mage armor" : "molten armor"; any[0] = "mage armor"; any[1] = "molten armor"; any[2] = "ice armor"; break;
            case CLASS_PRIEST:  want = "inner fire"; any[0] = want; break;
            case CLASS_WARLOCK: want = "fel armor"; any[0] = want; any[1] = "demon armor"; break;
            default:            want = tree == 1 ? "lightning shield" : "water shield"; any[0] = "lightning shield"; any[1] = "water shield"; break;
        }
        if (cls == CLASS_MAGE && bot->duel && bot->duel->State == DUEL_STATE_COUNTDOWN && bot->HasSpell(31687)
            && !bot->GetTemporaryUnsummonedPetNumber())
        {
            Creature* elem = ObjectAccessor::GetCreature(*bot, bot->GetPetGUID());
            if ((!elem || !elem->IsAlive()) && Ready(bot, 31687))
            {
                if (CastDry(bot, bot, 31687))
                {
                    Hit(bot, R_WE_PREP);
                    Note(bot, "PREP Summon Water Elemental in the duel countdown");
                    next = now + 400;
                    return;
                }
                next = now + 250;
                return;
            }
        }
        if (cls == CLASS_PRIEST && !bot->HasAura(6346) && (bot->duel ? bot->duel->State != DUEL_STATE_IN_PROGRESS && bot->duel->Opponent && FearClass(bot->duel->Opponent)
            : PickedEnemy(bot) && FearClass(PickedEnemy(bot))))
            if (uint32 fw = SpellId(ai, "fear ward"); fw && bot->HasSpell(fw) && Ready(bot, fw))
            {
                if (CastSelf(bot, fw))
                {
                    Hit(bot, R_SELF_BUFF);
                    Note(bot, "PREP self-buff fear ward before the fight (fear-class opponent)");
                }
                return;
            }
        if (cls == CLASS_MAGE)
        {
            constexpr float ARMOR_OPP_YD = 40.f;
            Unit* opp = bot->duel ? bot->duel->Opponent : ObjectAccessor::GetUnit(*bot, bot->GetTarget());
            if (opp && opp != bot && opp->IsPlayer() && opp->IsAlive() && (bot->duel || bot->IsValidAttackTarget(opp))   // a duel opponent is not attackable before the countdown ends
                && (bot->duel || bot->IsWithinDist(opp, ARMOR_OPP_YD)) && MeleeThreat(opp))
                if (uint32 ice = SpellId(ai, "ice armor"); ice && bot->HasSpell(ice) && !bot->HasAura(ice) && Ready(bot, ice))
                {
                    if (CastSelf(bot, ice))
                    {
                        Hit(bot, R_ARMOR_FIT);
                        if (bot->duel)
                            Note(bot, "PREP self-buff ice armor before the fight (melee opponent)");
                        next = now + 400;
                    }
                    return;
                }
            if (opp && opp != bot && opp->IsPlayer() && opp->IsAlive() && (bot->duel ? bot->duel->State != DUEL_STATE_IN_PROGRESS : !bot->IsInCombat())
                && (bot->duel || (bot->IsValidAttackTarget(opp) && bot->IsWithinDist(opp, ARMOR_OPP_YD)))
                && (opp->getClass() == CLASS_PRIEST || opp->getClass() == CLASS_MAGE || opp->getClass() == CLASS_WARLOCK))
                if (uint32 dm = SpellId(ai, "dampen magic"); dm && bot->HasSpell(dm) && !bot->HasAura(dm) && Ready(bot, dm))
                {
                    if (CastSelf(bot, dm))
                    {
                        Hit(bot, R_SELF_BUFF);
                        Note(bot, "PREP self-buff dampen magic before the fight (caster opponent)");
                        next = now + 400;
                    }
                    else
                        next = now + 250;
                    return;
                }
        }
        if (cls == CLASS_SHAMAN && tree == 2 && RestoSolo(bot))   // grouped: Earth Shield is for a teammate, Water Shield for itself
        {
            for (uint32 es : { 974u, 32593u, 32594u, 49283u, 49284u })
                if (bot->HasAura(es, bot->GetGUID()))
                    return;
            if (uint32 es = ((bot->duel || (cfg.scope && !LabDuellist(bot) && EnemyPlayerNear(bot, 35.f))) && !bot->GetGroup() && !RealMaster(bot)) ? KnownRank(bot, 974) : 0u)
            {
                if (Ready(bot, es) && CastSelf(bot, es))
                {
                    Hit(bot, R_SELF_BUFF);
                    if (bot->duel)
                        Note(bot, "PREP self-buff earth shield before the fight");
                }
                return;
            }
        }
        for (char const* n : any)
            if (n)
                if (uint32 id = SpellId(ai, n); id && bot->HasAura(id))
                    return;
        uint32 id = SpellId(ai, want);
        if (!id || !Ready(bot, id))
            return;
        if (CastSelf(bot, id))
        {
            Hit(bot, R_SELF_BUFF);
            if (bot->duel)
                Note(bot, Acore::StringFormat("PREP self-buff {} before the fight", want));
        }
    }

    bool CombatControlBuild(Player* bot)
    {
        return bot->getClass() == CLASS_ROGUE && bot->GetMostPointsTalentTree() == 1
            && (bot->HasTalent(13792, bot->GetActiveSpec()) || bot->HasSpell(13792));
    }
    std::unordered_map<uint32, uint64> roguePoisonCheck;
    void RoguePoisons(Player* bot, uint64 now)
    {
        if (bot->getClass() != CLASS_ROGUE || bot->IsInCombat() || (bot->duel && bot->duel->State == DUEL_STATE_IN_PROGRESS))
            return;
        uint64& next = roguePoisonCheck[bot->GetGUID().GetCounter()];
        if (now < next)
            return;
        next = now + 3000;
        // the poison items, highest rank first
        static std::vector<uint32> const INSTANT = { 43231, 43230, 21927, 8928, 8927, 8926, 6950, 6949, 6947 }, DEADLY = { 43233, 43232, 22054, 22053, 20844, 8985, 8984, 2893, 2892 },
            WOUND = { 43235, 43234, 22055, 10922, 10921, 10920, 10918 }, CRIPPLING = { 3775 };
        static std::vector<uint32> const* const PVP[3][2] = { { &WOUND, &DEADLY }, { &INSTANT, &WOUND }, { &WOUND, &CRIPPLING } };   // main hand, off hand
        static std::vector<uint32> const* const PVE[2] = { &INSTANT, &DEADLY };
        constexpr uint64 POISON_KEEP_MS = 300000;
        static std::unordered_map<uint32, uint64> metPlayersAt;   // world thread only
        uint64& met = metPlayersAt[bot->GetGUID().GetCounter()];
        if (cfg.scope && !RealMaster(bot) && (bot->InBattleground() || EnemyPlayerNear(bot, 40.f)))
            met = now;
        bool const pvp = AmdwowDuelLabBusy(bot) || (met && now - met < POISON_KEEP_MS)
            || Amdwow::TalentVariants::BuildName(CLASS_ROGUE, Amdwow::TalentVariants::SavedIndex(bot)).find("pvp") != std::string::npos;
        for (int h = 0; h < 2; ++h)
        {
            Item* w = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, h ? EQUIPMENT_SLOT_OFFHAND : EQUIPMENT_SLOT_MAINHAND);
            if (!w || w->GetTemplate()->Class != ITEM_CLASS_WEAPON)
                continue;
            uint32 ench = 0;
            for (uint32 entry : pvp ? *PVP[bot->GetMostPointsTalentTree()][h] : *PVE[h])
            {
                ItemTemplate const* pr = sObjectMgr->GetItemTemplate(entry);
                if (SpellInfo const* psi = pr && pr->RequiredLevel <= bot->GetLevel() ? sSpellMgr->GetSpellInfo(pr->Spells[0].SpellId) : nullptr)
                    for (SpellEffectInfo const& e : psi->GetEffects())
                        if (e.Effect == SPELL_EFFECT_ENCHANT_ITEM_TEMPORARY && e.MiscValue && sSpellItemEnchantmentStore.LookupEntry(e.MiscValue))
                            ench = e.MiscValue;
                if (ench)
                    break;
            }
            if (!ench || w->GetEnchantmentId(TEMP_ENCHANTMENT_SLOT) == ench)
                continue;
            bot->ApplyEnchantment(w, TEMP_ENCHANTMENT_SLOT, false);
            w->SetEnchantment(TEMP_ENCHANTMENT_SLOT, ench, 3600 * IN_MILLISECONDS, 0);   // one hour, as the poison itself
            bot->ApplyEnchantment(w, TEMP_ENCHANTMENT_SLOT, true);
            ++poisonsApplied;
            Hit(bot, R_POISON_ON);
        }
    }

    std::unordered_map<uint32, uint64> shamanImbueCheck;
    void ShamanImbues(Player* bot, uint64 now)
    {
        if (bot->getClass() != CLASS_SHAMAN || bot->IsInCombat() || (bot->duel && bot->duel->State == DUEL_STATE_IN_PROGRESS)
            || bot->GetMostPointsTalentTree() > 2)
            return;
        bool restoTree = bot->GetMostPointsTalentTree() == 2;
        bool eleTree = bot->GetMostPointsTalentTree() == 0;
        uint64& next = shamanImbueCheck[bot->GetGUID().GetCounter()];
        if (now < next)
            return;
        next = now + 3000;
        // In a PvP build the off hand takes Frostbrand Weapon for its slow.
        // SOURCE: Warcraft Tavern, "PvP Enhancement Shaman Rotation, Cooldowns, & Abilities" (WotLK): "Windfury should always be
        // paired up with Frostbrand Weapon in PvP scenarios, due to the slowing effect it offers". The PvP build is told by its
        // Frozen Power talent (63373/63374: every Enhancement PvP variant has it, the PvE variant has none), the same build test
        // the rogue poisons use. PvE builds keep Flametongue on the off hand (Icy Veins WotLK PvE Enhancement).
        bool pvpBuild = bot->HasTalent(63373, bot->GetActiveSpec()) || bot->HasTalent(63374, bot->GetActiveSpec());
        uint32 const firstRank[2] = { restoTree ? 51730u : eleTree ? 8024u : 8232u, pvpBuild ? 8033u : 8024u };   // Windfury Weapon (main hand), Frostbrand / Flametongue (off hand); Ele Flametongue, Resto Earthliving
        for (int h = 0; h < (eleTree || restoTree ? 1 : 2); ++h)
        {
            Item* w = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, h ? EQUIPMENT_SLOT_OFFHAND : EQUIPMENT_SLOT_MAINHAND);
            // An imbue already on stays. A masterless PvP-build bot swaps any other off-hand imbue for Frostbrand; a bot led by a
            // person (RealMaster) only gets an empty hand filled, so a player's own imbue order wins.
            bool swapOff = h && pvpBuild && !RealMaster(bot);
            if (!w || w->GetTemplate()->Class != ITEM_CLASS_WEAPON || (w->GetEnchantmentId(TEMP_ENCHANTMENT_SLOT) && !swapOff))
                continue;
            uint32 id = KnownRank(bot, firstRank[h]);
            SpellInfo const* si = id ? sSpellMgr->GetSpellInfo(id) : nullptr;
            if (!si)
                continue;
            for (SpellEffectInfo const& e : si->GetEffects())
                if (e.Effect == SPELL_EFFECT_ENCHANT_ITEM_TEMPORARY && e.MiscValue && sSpellItemEnchantmentStore.LookupEntry(e.MiscValue)
                    && w->GetEnchantmentId(TEMP_ENCHANTMENT_SLOT) != uint32(e.MiscValue))
                {
                    bot->ApplyEnchantment(w, TEMP_ENCHANTMENT_SLOT, false);
                    w->SetEnchantment(TEMP_ENCHANTMENT_SLOT, e.MiscValue, 1800 * IN_MILLISECONDS, 0);
                    bot->ApplyEnchantment(w, TEMP_ENCHANTMENT_SLOT, true);
                    Hit(bot, R_ENH_IMBUE);
                    break;
                }
        }
    }

    std::unordered_map<uint32, uint64> warlockStoneCheck;
    void WarlockStone(Player* bot, uint64 now)
    {
        if (bot->getClass() != CLASS_WARLOCK || bot->IsInCombat() || (bot->duel && bot->duel->State == DUEL_STATE_IN_PROGRESS))
            return;
        uint64& next = warlockStoneCheck[bot->GetGUID().GetCounter()];
        if (now < next)
            return;
        next = now + 3000;
        constexpr uint32 SHARD = 6265, SHARDS = 10, KEEP_FREE = 5;
        if (ItemPosCountVec dest; !RealMaster(bot) && !LabDuellist(bot) && bot->GetItemCount(SHARD) < SHARDS
            && bot->CanStoreNewItem(NULL_BAG, NULL_SLOT, dest, SHARD, KEEP_FREE) == EQUIP_ERR_OK)
            bot->AddItem(SHARD, 1);
        bool const destro = bot->GetMostPointsTalentTree() == 2;
        uint32 const create = destro ? 60220u : 47888u, enchant = destro ? 3614u : 3620u;
        if (!bot->HasSpell(create) || !sSpellItemEnchantmentStore.LookupEntry(enchant))
            return;
        Item* w = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, EQUIPMENT_SLOT_MAINHAND);
        if (!w || w->GetTemplate()->Class != ITEM_CLASS_WEAPON || w->GetEnchantmentId(TEMP_ENCHANTMENT_SLOT) == enchant
            || (w->GetEnchantmentId(TEMP_ENCHANTMENT_SLOT) && RealMaster(bot)))   // a player's own choice on a led bot stays
            return;
        bot->ApplyEnchantment(w, TEMP_ENCHANTMENT_SLOT, false);
        w->SetEnchantment(TEMP_ENCHANTMENT_SLOT, enchant, 3600 * IN_MILLISECONDS, 0);
        bot->ApplyEnchantment(w, TEMP_ENCHANTMENT_SLOT, true);
        Hit(bot, R_WARLOCK_STONE);
    }

    bool HunterCanOutrun(Player* bot, Unit* t)
    {
        if (bot->HasAuraType(SPELL_AURA_MOD_ROOT))
            return false;
        if (Controlled(t) || t->HasAuraType(SPELL_AURA_MOD_ROOT))
            return true;
        return bot->GetSpeed(MOVE_RUN) > t->GetSpeed(MOVE_RUN) * 1.15f;
    }

    bool SurvivalSteady(Player* bot, PlayerbotAI* ai, Unit* t, char const* why)
    {
        constexpr float ARROW_FIRST_HP = 60.f;
        uint32 const steady = KnownRank(bot, 53301) ? KnownRank(bot, 56641) : 0;
        if (!steady || !t->IsPlayer() || !Ready(bot, steady) || Ready(bot, SpellId(ai, "explosive shot")) || Ready(bot, SpellId(ai, "aimed shot"))
            || (t->HealthBelowPct(20) && Ready(bot, SpellId(ai, "kill shot"))))
            return false;
        bool const on = cfg.newOrder & 1;
        float const d = bot->GetDistance(t);
        bool const meleeHeld = d >= 8.f && d <= 35.f && !bot->isMoving() && (Controlled(t) || t->HasAuraType(SPELL_AURA_MOD_ROOT))
            && !(on ? JukeWouldHold(bot, sSpellMgr->GetSpellInfo(steady), t) : InterruptWaiting(bot));
        if (!SteadyOpen(bot, t) && !meleeHeld)
            return false;
        uint32 const arrow = SpellId(ai, "black arrow");
        SpellInfo const* arrowInfo = arrow ? sSpellMgr->GetSpellInfo(arrow) : nullptr;
        if (on && arrowInfo && t->GetHealthPct() >= ARROW_FIRST_HP && Ready(bot, arrow) && !t->HasAura(arrow, bot->GetGUID()) && !OwnKitUnsafe(bot, arrowInfo, t))
            return false;
        SpellInfo const* si = sSpellMgr->GetSpellInfo(steady);
        if (!si || !Judges(bot, CH_STEADY, CastLikelyCut(bot, t, on ? si : nullptr) ? -25 : 25) || OwnKitUnsafe(bot, si, t) || MagicWastedOn(bot, t, si))
            return false;
        FaceNow(bot, t);
        if (DryCast(bot, si, t, false) != SPELL_CAST_OK || bot->CastSpell(t, steady, false) != SPELL_CAST_OK)
            return false;
        Note(bot, Acore::StringFormat("SHOT Steady Shot {} ({:.0f} yd)", why, d));
        return true;
    }

    // One ready instant shot at the target, turning to it first (works mid-walk: the stutter step). Not into our own breakable
    // crowd control. Without it the hunter walks with its back turned much of the time and fires few instant shots.
    bool HunterInstant(Player* bot, PlayerbotAI* ai, Unit* t, char const* why)
    {
        float d = bot->GetDistance(t);
        if (d < 5.f || d > 40.f || BreaksOnHit(t) || !bot->IsWithinLOSInMap(t))
            return false;
        bool stung = false, marked = false, arrowed = false;
        for (auto const& [aid, app] : t->GetAppliedAuras())
        {
            uint32 f = app->GetBase()->GetSpellInfo()->GetFirstRankSpell()->Id;
            if (f == 1130)
                marked = true;   // any hunter's mark: a second one would only replace it
            if (app->GetBase()->GetCasterGUID() != bot->GetGUID())
                continue;
            stung = stung || f == 1978 || f == 3034 || f == 3043;
            arrowed = arrowed || f == 3674;
        }
        static std::vector<char const*> const STING_FIRST = { "kill shot", "serpent sting", "hunter's mark", "chimera shot", "explosive shot", "black arrow", "aimed shot", "arcane shot" };
        static std::vector<char const*> const SHOTS_FIRST = { "kill shot", "explosive shot", "aimed shot", "black arrow", "serpent sting", "hunter's mark", "arcane shot" };
        if (SurvivalSteady(bot, ai, t, why))
            return true;
        for (char const* n : KnownRank(bot, 53209) ? STING_FIRST : SHOTS_FIRST)
        {
            bool sting = !std::strcmp(n, "serpent sting"), mark = !std::strcmp(n, "hunter's mark"), arrow = !std::strcmp(n, "black arrow");
            bool once = sting || mark || arrow;
            if (once && (!t->IsPlayer() || (sting && stung) || (mark && marked) || (arrow && arrowed)))
                continue;
            if (!std::strcmp(n, "arcane shot") && KnownRank(bot, 53301))
                continue;   // Explosive Shot has the same cooldown (SpellUnsafeInner has the rule for the stock rotation)
            if ((!std::strcmp(n, "aimed shot") || !std::strcmp(n, "arcane shot")) && ChimeraDue(bot, t))
                continue;
            uint32 id = SpellId(ai, n);
            if (!Ready(bot, id))
                continue;
            SpellInfo const* si = sSpellMgr->GetSpellInfo(id);
            if (!si || si->CalcCastTime() > 0 || (once && OwnKitUnsafe(bot, si, t)) || MagicWastedOn(bot, t, si))   // not into AMS / Cloak / Deterrence
                continue;
            FaceNow(bot, t);
            if (DryCast(bot, si, t, false) != SPELL_CAST_OK || bot->CastSpell(t, id, false) != SPELL_CAST_OK)
                continue;
            ++kiteStutter;
            Note(bot, Acore::StringFormat("SHOT {} {} ({:.0f} yd{})", si->SpellName[0], why, d, bot->isMoving() ? ", moving" : ""));
            return true;
        }
        return false;
    }

    // Standing at range and facing: Auto Shot on
    void HunterAutoShot(Player* bot, Unit* t)
    {
        if (bot->isMoving() || bot->GetCurrentSpell(CURRENT_AUTOREPEAT_SPELL) || BreaksOnHit(t))
            return;
        float d = bot->GetDistance(t);
        if (d < 5.f || d > 40.f || !bot->IsWithinLOSInMap(t))
            return;
        FaceNow(bot, t);
        if (bot->CastSpell(t, 75, false) == SPELL_CAST_OK)
            ++kiteAutoShot;
    }

    // Main pass, every tick, kiting hunter against a melee duel target. true: this tick is used up.
    bool HunterRangePlay(Player* bot, PlayerbotAI* ai, St& s, Unit* t, uint64 now)
    {
        if (s.holdTarget == t->GetGUID() && now < s.holdUntil)
            return false;   // walking out on a frozen target: the freeze hold owns the movement
        if (now < s.leashUntil)
        {
            HunterInstant(bot, ai, t, "on the way back inside the duel area");
            return false;
        }
        float d = bot->GetDistance(t);
        if (cfg.hunterKite && d > 8.f && d < 30.f && now >= s.nextTrapAhead && t->IsPlayer() && !bot->isMoving()
            && !bot->IsNonMeleeSpellCast(false, false, true))
        {
            s.nextTrapAhead = now + 2000;
            Player* tp = t->ToPlayer();
            bool closer = LeapWithin(t);
            uint32 trap = SpellId(ai, "frost trap");
            char const* trapName = "Frost Trap";
            uint32 freeze = SpellId(ai, "freezing trap");
            if (cfg.hunterOpeners && tp->getClass() == CLASS_WARRIOR && freeze && Ready(bot, freeze))
            {
                trap = freeze;
                trapName = "Freezing Trap";
            }
            else if (OffCd(bot, SpellId(ai, "scatter shot")) && (OffCd(bot, SpellId(ai, "freezing arrow")) || OffCd(bot, freeze)))
                closer = false;
            if (closer && Ready(bot, trap) && CastSelf(bot, trap))
            {
                Hit(bot, R_TRAP_AHEAD);
                Note(bot, Acore::StringFormat("MOVE {} laid ahead of {}'s gap closer ({:.0f} yd)", trapName, t->GetName(), d));
                return true;
            }
        }
        bool closing = s.lastDistAt && now - s.lastDistAt < 2000 && d < s.lastDist - 0.3f;
        if (now - s.lastDistAt >= 500)
        {
            s.lastDist = d;
            s.lastDistAt = now;
        }
        if (now < s.kiteUntil && bot->isMoving())
        {
            // a walk-off ends rangeStopYd away (or once the melee no longer follows): turn, stand, shoot
            if (d >= float(cfg.rangeStopYd) || (d >= float(cfg.earlyStopYd) && !closing && !t->isMoving()))
            {
                bot->GetMotionMaster()->Clear();
                bot->StopMoving();
                s.kiteUntil = 0;
                s.nextMove = now + 400;
                Pause(ai, 0);
                FaceNow(bot, t);
                ++kiteStopAtRange;
                Hit(bot, R_STOP_SHOOT);
                Note(bot, Acore::StringFormat("MOVE stop and shoot at {:.0f} yd{}", d, closing ? " (it is closing)" : ""));
                HunterInstant(bot, ai, t, "after the walk-off");
                HunterAutoShot(bot, t);
                return true;
            }
            // still has to move: stutter step
            if (HunterInstant(bot, ai, t, "on the move"))
                return true;
            return false;
        }
        if (!bot->isMoving() && !bot->IsNonMeleeSpellCast(false, false, true))
        {
            if (!bot->HasInArc(float(M_PI), t))
                FaceNow(bot, t);
            if (d >= 5.f)
            {
                HunterAutoShot(bot, t);
                if (HunterInstant(bot, ai, t, "standing"))
                    return true;
            }
        }
        return false;
    }

    bool HunterDeadZone(Player* bot, PlayerbotAI* ai, St& s, Unit* t)
    {
        uint64 now = NowMs();
        bool arrived = cfg.hunterKite ? (bot->GetDistance(t) < float(cfg.arriveYd) || bot->IsWithinMeleeRange(t)) : true;
        bool escapeOk = !cfg.hunterKite || (arrived && now >= s.escapeUntil);
        constexpr float TRAP_AHEAD_YD = 12.f, DIS_ARRIVE_YD = 8.f;
        float dNow = bot->GetDistance(t);
        if (s.scatterGap && s.scatterGap == s.escapeUntil && now + cfg.escapeGapMs >= s.scatterGap + 500
            && !t->HasAura(19503, bot->GetGUID()) && !Controlled(t) && !BreaksOnHit(t))
        {
            s.escapeUntil = 0;
            s.scatterGap = 0;
            escapeOk = !cfg.hunterKite || arrived;
        }
        bool gapOk = now >= s.escapeUntil;
        bool closingIn = t->isMoving() && t->HasInArc(float(M_PI) / 2, bot);
        bool disOk = !cfg.hunterKite || (gapOk && (arrived || dNow < DIS_ARRIVE_YD));
        if (cfg.hunterKite && cfg.hunterDisSlowed && t->IsPlayer() && !Snared(t) && !Controlled(t) && !ImmuneTarget(bot, t))
            disOk = false;
        bool trapOk = !cfg.hunterKite || (gapOk && (arrived || (dNow < TRAP_AHEAD_YD && closingIn)));
        auto Spent = [&]() { s.escapeUntil = now + cfg.escapeGapMs; };
        if (cfg.hunterKite && !escapeOk && !disOk && !trapOk)
        {
            ++kiteEscapeHeld;
            Hit(bot, R_ESCAPE_ONE);
        }
        auto Self = [&](char const* name, uint8 i, char const* what) -> bool
        {
            if (!std::strcmp(name, "deterrence") && bot->GetHealthPct() >= KIT_CRITICAL_HP && HunterBurstRunning(bot))
                return false;   // this lambda does not pass SpellUnsafeInner, where every other path is held
            if (!CastSelf(bot, SpellId(ai, name)))
                return false;
            ++hunterDeadZone[i];
            Note(bot, Acore::StringFormat("MOVE dead zone: {} ({:.0f} yd from {})", what, bot->GetDistance(t), t->GetName()));
            return true;
        };
        auto On = [&](char const* name, uint8 i, char const* what) -> bool
        {
            uint32 id = SpellId(ai, name);
            if (!Ready(bot, id))
                return false;
            SpellInfo const* si = sSpellMgr->GetSpellInfo(id);
            if (!si || DryCast(bot, si, t, false) != SPELL_CAST_OK)
                return false;
            FaceNow(bot, t);
            clipPath = 0;
            SpellCastResult cr = bot->CastSpell(t, id, false);
            clipPath = 2;
            if (cr != SPELL_CAST_OK)
                return false;
            ++hunterDeadZone[i];
            Note(bot, Acore::StringFormat("MOVE dead zone: {} on {}", what, t->GetName()));
            return true;
        };
        if (bot->GetHealthPct() < 50.f && t->IsWithinMeleeRange(bot) && Self("deterrence", 5, "Deterrence"))
        {
            s.nextMove = now + 1500;
            return true;
        }
        bool chainReady = cfg.hunterKite && OffCd(bot, SpellId(ai, "scatter shot"))
            && (OffCd(bot, SpellId(ai, "freezing arrow")) || OffCd(bot, SpellId(ai, "freezing trap"))) && !t->HasAuraType(SPELL_AURA_PERIODIC_DAMAGE);
        if (chainReady && cfg.hunterTrapFirst && gapOk && t->IsPlayer() && t->IsWithinMeleeRange(bot) && TrapHelps(bot, t) && !Controlled(t) && !SnareImmune(bot, t))
            ++kiteTrapSaved;   // counted only where trap-first would have fired
        if (cfg.hunterKite && cfg.hunterTrapFirst && !chainReady && gapOk && t->IsPlayer() && t->IsWithinMeleeRange(bot) && TrapHelps(bot, t) && !Controlled(t)
            && !SnareImmune(bot, t) && (Self("frost trap", 3, "Frost Trap (first escape in melee)") || Self("snake trap", 3, "Snake Trap (Frost Trap not ready)")))
        {
            Spent();
            s.nextDzWalk = s.nextWalkOff = 0;
            s.nextMove = now + 300;
            return true;
        }
        constexpr float DIS_LEAP_YD = 15.f, DIS_SAFE_YD = 32.f, DIS_EDGE_YD = 36.f, DIS_GAIN_YD = 10.f;
        float away = t->GetAngle(bot), leap = away;
        bool leapOk = true, turned = false;
        if (GameObject* flag = DuelFlag(bot))
        {
            leapOk = false;
            float cur = bot->GetExactDist2d(t);
            for (float limit : { DIS_SAFE_YD, DIS_EDGE_YD })
            {
            for (float mag : { 0.f, 0.25f, 0.5f, 0.75f, 1.0f, 1.25f, 1.5f })
            {
                float bestFlag = 0.f;
                for (float sign : { 1.f, -1.f })
                {
                    if (mag == 0.f && sign < 0.f)
                        continue;
                    float a = away + mag * sign;
                    float lx = bot->GetPositionX() + DIS_LEAP_YD * std::cos(a), ly = bot->GetPositionY() + DIS_LEAP_YD * std::sin(a);
                    float fd = flag->GetExactDist2d(lx, ly);
                    if (fd > limit || t->GetExactDist2d(lx, ly) < std::max(DIS_GAIN_YD, cur))
                        continue;
                    if (!leapOk || fd < bestFlag)
                    {
                        bestFlag = fd;
                        leap = a;
                        turned = mag != 0.f;
                        leapOk = true;
                    }
                }
                if (leapOk)
                    break;
            }
            if (leapOk)
                break;
            }
        }
        if (disOk && Ready(bot, SpellId(ai, "disengage")))
        {
            if (!leapOk)
            {
                ++kiteDisengageArea;
                Hit(bot, R_DIS_HELD);
            }
            else
            {
                bot->SetOrientation(Position::NormalizeOrientation(leap + float(M_PI)));   // back to the landing spot
                if (!bot->IsRooted())
                    bot->SendMovementFlagUpdate(true);
                if (Self("disengage", 0, turned ? "Disengage (turned to land inside the duel area)" : "Disengage"))
                {
                    if (turned)
                    {
                        ++kiteDisengageTurned;
                        Hit(bot, R_DIS_TURN);
                    }
                    Spent();
                    ++blinks;
                    s.nextMove = now + 1500;
                    return true;
                }
            }
        }
        FaceNow(bot, t);
        bool tDot = t->HasAuraType(SPELL_AURA_PERIODIC_DAMAGE);
        bool freezeOff = cfg.hunterKite && (OffCd(bot, SpellId(ai, "freezing arrow")) || OffCd(bot, SpellId(ai, "freezing trap")));
        if (escapeOk && freezeOff && !tDot && !Controlled(t) && now >= s.nextCtrl && On("scatter shot", 4, "Scatter Shot"))
        {
            Spent();
            s.scatterGap = s.escapeUntil;
            ++kiteScatterFirst;
            bot->AttackStop();
            bot->InterruptSpell(CURRENT_AUTOREPEAT_SPELL);
            Pause(ai, 600);
            s.nextCtrl = now + 4000;
            s.nextMove = now + 300;   // the next ticks freeze it (HunterFreezeScattered)
            return true;
        }
        if (HunterFreezeScattered(bot, ai, s, t, now))
            return true;
        uint32 meleeOnMe = 0;
        if (!bot->duel)
            HunterMeleeFoe(bot, &meleeOnMe);
        bool outrun = !cfg.hunterKite || meleeOnMe >= 2 || HunterCanOutrun(bot, t);
        if ((Snared(t) || Controlled(t)) && !outrun)
            ++kiteNoOutrun;
        if ((Snared(t) || Controlled(t)) && outrun && now >= s.nextDzWalk)
        {
            s.nextDzWalk = s.nextWalkOff = now + urand(1500, 2500);
            bool onlySlowed = cfg.hunterKite && !Controlled(t) && !t->HasAuraType(SPELL_AURA_MOD_ROOT);
            float walked = WalkAway(bot, t, onlySlowed ? frand(20.f, 24.f) : frand(12.f, 16.f));
            Pause(ai, 1000);
            ++kites;
            ++hunterDeadZone[2];
            s.nextMove = now + 1500;
            s.kiteUntil = now + 1500;
            HunterWalkHold(bot, ai, s, walked, now);
            Note(bot, Acore::StringFormat("MOVE dead zone: walk off the slowed {}", t->GetName()));
            return true;
        }
        bool saveTrap = cfg.hunterKite && CdLeft(bot, SpellId(ai, "scatter shot")) <= cfg.dotHoldMs;
        if (saveTrap)
            ++kiteTrapSaved;
        if (!saveTrap && trapOk && Self("frost trap", 3, "Frost Trap"))
        {
            Spent();
            s.nextDzWalk = s.nextWalkOff = 0;
            s.nextMove = now + 300;
            return true;
        }
        if (bot->IsWithinMeleeRange(t) && now >= s.nextWingClip && !Snared(t) && !Controlled(t) && !SnareImmune(bot, t)
            && !(cfg.hunterKite && ClipLocked(bot)) && escapeOk && On("wing clip", 1, "Wing Clip"))
        {
            s.escapeUntil = now + 1500;   // the walk-off follows; the next real escape a little later
            s.nextWingClip = now + 6000;
            s.nextDzWalk = s.nextWalkOff = 0;   // the next tick walks off
            s.nextMove = now + 300;
            return true;
        }
        constexpr float SCATTER_ANY_HP = 35.f;
        bool ownDot = false;
        for (AuraEffect const* e : t->GetAuraEffectsByType(SPELL_AURA_PERIODIC_DAMAGE))
            ownDot = ownDot || e->GetCasterGUID() == bot->GetGUID();
        // the same for its own Snake Trap. Venomous Snake 19833, Viper 19921
        for (Unit* a : t->getAttackers())
            ownDot = ownDot || (a && a->IsAlive() && (a->GetEntry() == 19833 || a->GetEntry() == 19921) && a->GetOwnerGUID() == bot->GetGUID());
        bool const scatterOk = !ownDot || bot->GetHealthPct() < SCATTER_ANY_HP;
        if (escapeOk && now >= s.nextCtrl && ((scatterOk && On("scatter shot", 4, "Scatter Shot")) || (bot->GetPet() && Self("intimidation", 4, "Intimidation"))))
        {
            Spent();
            s.nextCtrl = now + 4000;
            s.nextDzWalk = s.nextWalkOff = 0;
            s.nextMove = now + 300;
            return true;
        }
        ++kiteNoWalkUnslowed;
        if (cfg.hunterKite && !outrun)
        {
            if (bot->isMoving() && now >= s.kiteUntil && now >= s.leashUntil)
            {
                bot->GetMotionMaster()->Clear();
                bot->StopMoving();
            }
            FaceNow(bot, t);
            ++kiteStandFight;
            Hit(bot, R_STAND);
            if (bot->duel && now >= s.nextStandNote)
            {
                s.nextStandNote = now + 3000;
                uint32 clip = SpellId(ai, "wing clip");
                SpellInfo const* csi = clip ? sSpellMgr->GetSpellInfo(clip) : nullptr;
                auto Cd = [&](char const* name) -> std::string
                {
                    uint32 id = SpellId(ai, name);
                    return !id || !bot->HasSpell(id) ? std::string("not known") : Acore::StringFormat("cd {} s", CdLeft(bot, id) / 1000);
                };
                Note(bot, Acore::StringFormat("STAND no escape: one-at-a-time {}, Wing Clip [{}{}{}{}{}{}{} dry {}], Disengage {}, Scatter {}, Frost Trap {}, target speed {:.2f} vs {:.2f}",
                    escapeOk ? "ok" : "holds", !clip ? "unknown " : "", bot->IsWithinMeleeRange(t) ? "" : "out-of-melee ",
                    now >= s.nextWingClip ? "" : "own-6s-timer ", Snared(t) ? "target-slowed " : "", Controlled(t) ? "target-controlled " : "",
                    SnareImmune(bot, t) ? "target-immune " : "", clip && !Ready(bot, clip) ? "not-ready " : "",
                    csi ? uint32(DryCast(bot, csi, t, false)) : 0u,
                    Cd("disengage"), Cd("scatter shot"), Cd("frost trap"),
                    t->GetSpeed(MOVE_RUN), bot->GetSpeed(MOVE_RUN)));
            }
            if (HunterInstant(bot, ai, t, "standing its ground"))
            {
                s.nextMove = now + 300;
                return true;
            }
        }
        return false;
    }

    uint32 catBehindMoves = 0, catShreds = 0;
    bool CatBehind(Player* bot, PlayerbotAI* ai, St& s, Unit* t)
    {
        constexpr uint32 SPELL_CAT_FORM = 768;
        if (bot->getClass() != CLASS_DRUID || !bot->HasAura(SPELL_CAT_FORM) || !t->IsPlayer() || bot->GetDistance(t) > 6.f)
            return false;
        // Cyclone sets the stunned state, so
        // the stunned-target Shred below fires on the druid's own Cyclone target unless checked. CheckCast (DryCast) does not test immunity.
        if (ImmuneTarget(bot, t))
            return false;
        uint64 now = NowMs();
        uint32 shred = SpellId(ai, "shred");
        SpellInfo const* si = shred ? sSpellMgr->GetSpellInfo(shred) : nullptr;
        if (!si)
            return false;
        if (!t->HasInArc(float(M_PI), bot))   // behind it
        {
            if (bot->GetComboPoints() >= 5
                || (!t->HasAuraType(SPELL_AURA_MOD_MECHANIC_DAMAGE_TAKEN_PERCENT) && !t->HasUnitState(UNIT_STATE_STUNNED))   // finisher / Mangle first
                || int32(bot->GetPower(POWER_ENERGY)) < si->CalcPowerCost(bot, si->GetSchoolMask()))
                return false;
            FaceNow(bot, t);
            if (DryCast(bot, si, t, false) != SPELL_CAST_OK || bot->CastSpell(t, shred, false) != SPELL_CAST_OK)
                return false;
            ++catShreds;
            return true;
        }
        bool cannotTurn = Controlled(t) || (t->GetVictim() && t->GetVictim() != bot);
        if (!cannotTurn || t->isMoving() || now < s.nextCatMove)
            return false;
        float a = t->GetOrientation() + float(M_PI) + frand(-0.5f, 0.5f);
        float d = t->GetCombatReach() + 1.0f;
        float x = t->GetPositionX() + d * std::cos(a), y = t->GetPositionY() + d * std::sin(a), z = t->GetPositionZ();
        if (!AmdwowMove::Clip(bot, x, y, z) || t->GetExactDist2d(x, y) < d * 0.5f)
            return false;
        bot->GetMotionMaster()->Clear();
        AmdwowMove::MovePoint(bot, x, y, z, t);
        Pause(ai, 700);
        s.nextCatMove = now + 1500;
        ++catBehindMoves;
        Note(bot, Acore::StringFormat("MOVE cat: behind {} for Shred ({})", t->GetName(), Controlled(t) ? "it is controlled" : "it fights someone else"));
        return true;
    }

    // pets can have unspent talent points; the same playerbots call that the bot's own
    // level-up/respec/tame runs (PlayerbotFactory::InitPetTalents) spends them.
    uint32 petAutocastFixed = 0, petTalentsFixed = 0;
    bool OwnCcPetOurs(Player* bot);   // defined with the own-CC record below
    void HunterPetBleedHold(Player* bot, PlayerbotAI* ai, St& s, Player* foe, Pet* pet)
    {
        if (RealMaster(bot) || pet->getPetType() != HUNTER_PET)
            return;   // a party hunter's pet bar is its master's
        uint32 scatter = SpellId(ai, "scatter shot");
        bool hold = cfg.hunterKite && foe && MeleeThreat(foe) && OffCd(bot, scatter)
            && (OffCd(bot, SpellId(ai, "freezing arrow")) || OffCd(bot, SpellId(ai, "freezing trap")));
        if (s.petBleedPet != pet->GetGUID())
        {
            s.petBleedPet = pet->GetGUID();
            s.petBleedOff.clear();
        }
        auto Set = [&](uint32 id, bool on)
        {
            SpellInfo const* si = sSpellMgr->GetSpellInfo(id);
            if (!si)
                return;
            pet->ToggleAutocast(si, on);
            if (pet->GetCharmInfo())
                pet->GetCharmInfo()->SetSpellAutocast(si, on);
        };
        if (!hold)
        {
            for (uint32 id : s.petBleedOff)
                Set(id, true);
            s.petBleedOff.clear();
            return;
        }
        std::vector<uint32> off;
        for (auto const& [id, ps] : pet->m_spells)
        {
            SpellInfo const* si = ps.state != PETSPELL_REMOVED && ps.active == ACT_ENABLED ? sSpellMgr->GetSpellInfo(id) : nullptr;
            if (!si || !si->IsAutocastable())
                continue;
            for (SpellEffectInfo const& e : si->GetEffects())
                if (e.IsEffect() && e.ApplyAuraName == SPELL_AURA_PERIODIC_DAMAGE)
                {
                    off.push_back(id);
                    break;
                }
        }
        for (uint32 id : off)
        {
            Set(id, false);
            // the stock non-combat toggle turns it back on outside combat (countdown): held again, listed and noted once
            if (std::find(s.petBleedOff.begin(), s.petBleedOff.end(), id) != s.petBleedOff.end())
                continue;
            s.petBleedOff.push_back(id);
            Note(bot, Acore::StringFormat("PET {} off autocast while the freeze chain is ready", sSpellMgr->GetSpellInfo(id)->SpellName[0]));
        }
    }

    // What the pet does by itself (AmdwowPetAutocast). The stock non-combat toggle asks the same; this is for a pet that comes out or whose owner meets a
    // player during a fight, where that toggle doesn't run. On every pass: a pet comes back with its saved choices, and a summon's abilities load late.
    void PetAutocastPvp(Player* bot, St& s, Pet* pet)
    {
        PlayerbotAI* ai = GET_PLAYERBOT_AI(bot);
        bool const hunter = pet->getPetType() == HUNTER_PET;
        if (!ai || (!hunter && bot->getClass() != CLASS_WARLOCK))
            return;
        // a pet saved Passive inside an own-CC window (crash / restart / logout, abdata keeps the action bar) must not stay so:
        // PetAssist returns for Passive pets. Master-less bots only (a party hunter's master may have set Passive himself). Demons too: the
        // Succubus of a warlock with a saved Passive would never attack.
        if ((!hunter || s.petChecked != pet->GetGUID()) && pet->GetReactState() == REACT_PASSIVE && !RealMaster(bot) && !OwnCcPetOurs(bot))
        {
            pet->SetReactState(REACT_DEFENSIVE);
            Hit(bot, R_OWN_CC_PET_BACK);
        }
        if (ai->HasGameClientMaster())   // a player's commands win
            return;
        if (uint64 const t = NowMs(); !hunter && pet->getPetType() == SUMMON_PET && t >= s.nextForeign)
        {
            s.nextForeign = t + 3000;
            AmdwowDropForeignDemonSpells(pet);
        }
        if (hunter && s.petChecked != pet->GetGUID() && pet->GetFreeTalentPoints() >= 4)
        {
            uint8 before = pet->GetFreeTalentPoints();
            PlayerbotFactory(bot, bot->GetLevel()).InitPetTalents();
            if (pet->GetFreeTalentPoints() < before)
                ++petTalentsFixed;
        }
        s.petChecked = pet->GetGUID();
        std::vector<SpellInfo const*> change;
        for (auto const& [id, ps] : pet->m_spells)
            if (SpellInfo const* si = ps.state != PETSPELL_REMOVED ? sSpellMgr->GetSpellInfo(id) : nullptr; si && si->IsAutocastable()
                && std::ranges::find(s.petBleedOff, id) == s.petBleedOff.end()   // HunterPetBleedHold has it off
                && AmdwowPetAutocast(pet, si, AmdwowPetTanks(bot)) != (ps.active == ACT_ENABLED))
                change.push_back(si);
        for (SpellInfo const* si : change)
        {
            bool const on = pet->m_spells[si->Id].active != ACT_ENABLED;
            pet->ToggleAutocast(si, on);
            if (pet->GetCharmInfo())
                pet->GetCharmInfo()->SetSpellAutocast(si, on);
        }
        if (!change.empty())
            ++petAutocastFixed;
    }

    uint32 petSends = 0, petHolds = 0;

    // Bots break their own
    // damage-breakable crowd control with their own damage (Blind, Intimidating Shout, Scatter Shot, Hex, Polymorph,
    // Repentance), mostly by an auto-attack swing, the hunter's auto-repeat Auto Shot
    // or the pet. The kit's KF_BREAKS hold (TryKit) covers kit casts only and
    // never stops an auto-repeat. So, whatever path cast it: when one of the class's KF_BREAKS kit spells (same list, same policy)
    // lands on a player-side unit, the caster stops its auto-repeat and auto-attack on that unit and its pet stops attacking it at
    // once, and the main pass puts the same hold on as the kit (Kit, below; the bot's fight target only). Warlocks keep
    // their own Fear logic (excluded as in the kit hold). Own DoT ticks are not touched here (the kit already skips Blind/Gouge on a
    // target with the rogue's DoT on it; other paths are class work).
    struct OwnCc
    {
        ObjectGuid target; uint32 aura = 0; uint64 until = 0; bool held = false;
        uint64 landing = 0;   // on its way: until then the shots and the pet stay off the target too
        // the pet taken off the target for the window (cfg.ownCcPetPassive): which pet, its react state before, and a pending restore for a pet
        // that was unsummoned / replaced meanwhile (its saved action bar would keep Passive)
        ObjectGuid pet; uint8 prevReact = REACT_DEFENSIVE; bool petPassive = false; bool petPending = false; uint64 pendingUntil = 0;
    };
    std::atomic<uint32> ownCcPetActive{ 0 };   // records with petPassive / petPending set: the aura-remove hook skips its lookup at 0
    std::mutex ownCcLock;
    std::unordered_map<uint32, OwnCc> ownCc;   // bot low guid -> its last own breakable CC on a player-side unit

    bool OwnBreakingKitSpell(Player* bot, SpellInfo const* si)
    {
        // by name: the aura's spell can be another id than the button (Intimidating Shout's main target aura), the rank differs
        std::string n = si->SpellName[0] ? si->SpellName[0] : "";
        std::transform(n.begin(), n.end(), n.begin(), ::tolower);
        for (KitSpell const& k : KIT)
            if (k.cls == bot->getClass() && (k.flags & KF_BREAKS) && n == k.name)
                return true;
        return false;
    }

    bool OwnCcPetOurs(Player* bot)   // the bot's pet is Passive for a live own-CC window right now
    {
        std::lock_guard l(ownCcLock);
        auto it = ownCc.find(bot->GetGUID().GetCounter());
        return it != ownCc.end() && it->second.petPassive;
    }
    // gives the pet its react state back (the record says which pet and what it was); a pet that is gone leaves a pending restore for the next one
    void OwnCcPetRestore(Player* bot, bool petGone)
    {
        ObjectGuid pg;
        uint8 prev = REACT_DEFENSIVE;
        bool was = false;
        {
            std::lock_guard l(ownCcLock);
            auto it = ownCc.find(bot->GetGUID().GetCounter());
            if (it == ownCc.end() || !(it->second.petPassive || it->second.petPending))
                return;
            OwnCc& o = it->second;
            pg = o.pet;
            prev = o.prevReact;
            was = o.petPassive;
            if (petGone && o.petPassive)
            {
                o.petPending = true;   // look again when the bot has a pet (Pass watch)
                o.pendingUntil = NowMs() + 120000;
            }
            else
            {
                o.petPending = false;
                --ownCcPetActive;
            }
            o.petPassive = false;
            if (petGone && was)
                return;
        }
        Pet* pet = bot->GetPet();
        if (!was && RealMaster(bot))   // a late (pending) restore never touches a party hunter's pet - its master's Passive stays
            return;
        if (pet && pet->IsAlive() && pet->GetReactState() == REACT_PASSIVE && (pet->GetGUID() == pg || !was))
        {
            pet->SetReactState(ReactStates(prev));
            Hit(bot, R_OWN_CC_PET_BACK);
        }
    }
    // Pass, every tick for every tracked bot: the window's end by any route (aura gone, bot dead, duel over, pet replaced) restores the pet
    // Blizzard, Hurricane, Volley, Mind Sear ... on an enemy that a friend has just put to sleep: the bot stops, as a player does.
    void AreaChannelStop(Player* bot)
    {
        Spell* channel = bot->GetCurrentSpell(CURRENT_CHANNELED_SPELL);
        if (!channel || RecentMasterOrder(bot))
            return;
        Position const* dst = channel->m_targets.HasDst() ? channel->m_targets.GetDstPos() : nullptr;
        if (!AreaBreaksControl(bot, channel->GetSpellInfo(), channel->m_targets.GetUnitTarget(), dst))
            return;
        bot->InterruptSpell(CURRENT_CHANNELED_SPELL);
        Hit(bot, R_AREA_CHANNEL);
    }

    void OwnCcPetWatch(Player* bot, uint64 now)
    {
        if (!ownCcPetActive.load(std::memory_order_relaxed))
            return;
        ObjectGuid pg, tg;
        uint32 auraId = 0;
        uint64 until = 0, pendUntil = 0;
        bool passive = false, pending = false;
        {
            std::lock_guard l(ownCcLock);
            auto it = ownCc.find(bot->GetGUID().GetCounter());
            if (it == ownCc.end())
                return;
            passive = it->second.petPassive;
            pending = it->second.petPending;
            pg = it->second.pet;
            tg = it->second.target;
            auraId = it->second.aura;
            until = it->second.until;
            pendUntil = it->second.pendingUntil;
        }
        Pet* pet = bot->GetPet();
        if (pending && !passive)
        {
            if (now > pendUntil)
            {
                std::lock_guard l(ownCcLock);
                auto it = ownCc.find(bot->GetGUID().GetCounter());
                if (it != ownCc.end() && it->second.petPending)
                {
                    it->second.petPending = false;
                    --ownCcPetActive;
                }
            }
            else if (pet && pet->IsAlive() && bot->IsAlive())
                OwnCcPetRestore(bot, false);   // the pet that came back Passive from its saved action bar
            return;
        }
        if (!passive)
            return;
        Unit* tu = ObjectAccessor::GetUnit(*bot, tg);
        bool petOk = pet && pet->IsAlive() && pet->GetGUID() == pg;
        bool keep = bot->IsAlive() && petOk && tu && tu->HasAura(auraId, bot->GetGUID()) && now < until + 500;
        if (!keep)
            OwnCcPetRestore(bot, !petOk);
    }

    // OnAuraRemove: the aura the pet was taken off for is gone from its unit
    void OwnCcPetOff(Unit* unit, Aura* base)
    {
        if (!ownCcPetActive.load(std::memory_order_relaxed) || !unit || !base)
            return;
        Unit* c = base->GetCaster();
        Player* bot = c ? c->ToPlayer() : nullptr;
        if (!bot)
            return;
        ObjectGuid pg;
        {
            std::lock_guard l(ownCcLock);
            auto it = ownCc.find(bot->GetGUID().GetCounter());
            if (it == ownCc.end() || !it->second.petPassive || it->second.target != unit->GetGUID() || it->second.aura != base->GetId())
                return;
            pg = it->second.pet;
        }
        Pet* pet = bot->GetPet();
        OwnCcPetRestore(bot, !(pet && pet->IsAlive() && pet->GetGUID() == pg));
    }

    // a shaman's Spirit Wolves stay off a target under its own Hex, as a pet does; they are Passive for that time and then as they were summoned
    // (Guardian::InitSummon and InitStats: Aggressive)
    void HoldWolves(Player* bot, Unit* t, bool hold)
    {
        constexpr uint32 SPIRIT_WOLF = 29264;
        if (bot->getClass() != CLASS_SHAMAN)
            return;
        for (Unit* u : bot->m_Controlled)
            if (Creature* wolf = u ? u->ToCreature() : nullptr; wolf && wolf->GetEntry() == SPIRIT_WOLF && wolf->IsAlive())
            {
                if (!hold)
                {
                    if (wolf->HasReactState(REACT_PASSIVE))
                        wolf->SetReactState(REACT_AGGRESSIVE);
                    continue;
                }
                wolf->SetReactState(REACT_PASSIVE);
                if (wolf->GetCharmInfo())
                    wolf->GetCharmInfo()->SetIsCommandAttack(false);
                if (wolf->GetVictim() == t)
                    wolf->AttackStop();
            }
    }

    void OwnCcLanded(Unit* target, Aura* aura)
    {
        if (!cfg.on || !cfg.ownCcHold || !target || !aura || !target->IsControlledByPlayer())
            return;
        Unit* caster = aura->GetCaster();
        Player* bot = caster ? caster->ToPlayer() : nullptr;
        if (!bot || bot == target || bot->getClass() == CLASS_WARLOCK || !GET_PLAYERBOT_AI(bot) || !bot->IsValidAttackTarget(target))
            return;
        SpellInfo const* si = aura->GetSpellInfo();
        if (!((si->AuraInterruptFlags & AURA_INTERRUPT_FLAG_TAKE_DAMAGE) || HexSpell(si) || StunEndsOnDamage(si)) || !OwnBreakingKitSpell(bot, si))
            return;
        // the aura types Unit::HasBreakableByDamageCrowdControlAura counts, without roots (a root is no window to keep)
        bool crowd = si->HasAura(SPELL_AURA_MOD_CONFUSE) || si->HasAura(SPELL_AURA_MOD_STUN) || si->HasAura(SPELL_AURA_TRANSFORM);
        bool fear = si->HasAura(SPELL_AURA_MOD_FEAR) || (si->GetAllEffectsMechanicMask() & (1ULL << MECHANIC_FEAR));
        if (!(crowd || fear) || (fear && cfg.ownCcHold == 2))
            return;
        bool stopped = false;
        // the bot's fight target (before the stops below clear it): only then the pet is taken off for the window
        Pet* ownPet = bot->GetPet();
        bool fightTarget = bot->GetVictim() == target || bot->GetTarget() == target->GetGUID() || (ownPet && ownPet->GetVictim() == target);
        if (Spell* ar = bot->GetCurrentSpell(CURRENT_AUTOREPEAT_SPELL); ar && ar->m_targets.GetUnitTargetGUID() == target->GetGUID())
        {
            bot->InterruptSpell(CURRENT_AUTOREPEAT_SPELL);
            stopped = true;
        }
        if (bot->GetVictim() == target)
        {
            bot->AttackStop();
            stopped = true;
        }
        if (Pet* pet = bot->GetPet(); pet && pet->GetVictim() == target)
        {
            pet->AttackStop();
            ++petHolds;
            stopped = true;
        }
        HoldWolves(bot, target, true);
        int32 left = aura->GetDuration();
        {
            std::lock_guard l(ownCcLock);
            OwnCc& o = ownCc[bot->GetGUID().GetCounter()];
            o.target = target->GetGUID();
            o.aura = aura->GetId();
            o.until = NowMs() + uint64(left > 0 ? left : 0);
            o.landing = 0;
            o.held = false;
            // Passive for the window: AttackStop alone does not reach a pet that hits without a victim (autocast ability, pending swing).
            // A second CC while Passive keeps the first record's earlier state.
            if (cfg.ownCcPetPassive && fightTarget && ownPet && ownPet->IsAlive() && ownPet->getPetType() == HUNTER_PET && !o.petPassive
                && ownPet->GetReactState() != REACT_PASSIVE)
            {
                o.pet = ownPet->GetGUID();
                o.prevReact = uint8(ownPet->GetReactState());
                o.petPassive = true;
                if (!o.petPending)
                    ++ownCcPetActive;
                o.petPending = false;
                ownPet->SetReactState(REACT_PASSIVE);
                ownPet->AttackStop();
                // for a Passive pet PetAI::CanAttack returns IsCommandAttack() (PetAI.cpp:744) and PetAssist sets that flag
                if (ownPet->GetCharmInfo())
                    ownPet->GetCharmInfo()->SetIsCommandAttack(false);
                Hit(bot, R_OWN_CC_PASSIVE);
            }
        }
        if (stopped)
            Hit(bot, R_OWN_CC_STOP);
    }

    bool DisarmTakesWeapon(Player* tp, SpellInfo const* si)
    {
        if (!tp)
            return false;
        ShapeshiftForm const form = tp->GetShapeshiftForm();
        if ((si->HasAura(SPELL_AURA_MOD_DISARM) || si->HasAura(SPELL_AURA_MOD_DISARM_OFFHAND)) && PlayerbotAI::IsMelee(tp)
            && form != FORM_CAT && form != FORM_BEAR && form != FORM_DIREBEAR && tp->GetWeaponForAttack(BASE_ATTACK))
            return true;
        return si->HasAura(SPELL_AURA_MOD_DISARM_RANGED) && si->HasAura(SPELL_AURA_MOD_DISARM_OFFHAND)
            && tp->getClass() == CLASS_HUNTER && tp->GetWeaponForAttack(RANGED_ATTACK);
    }
    // Is the warrior in Defensive Stance for its Disarm, or can it change now? A change keeps 10 rage, Tactical Mastery (12295, 12676, 12677) more; Disarm costs 15.
    bool DisarmStance(Player* bot)
    {
        SpellInfo const* si = sSpellMgr->GetSpellInfo(SPELL_DISARM);
        if (!si || int32(bot->GetPower(POWER_RAGE)) < si->CalcPowerCost(bot, si->GetSchoolMask()))
            return false;
        if (bot->GetShapeshiftForm() == FORM_DEFENSIVESTANCE)
            return true;
        uint32 const stance = bot->HasAura(12295) || bot->HasAura(12676) || bot->HasAura(12677) ? WarriorDanceStance(bot, si) : 0;
        return stance && bot->CastSpell(bot, stance, false) == SPELL_CAST_OK;
    }
    bool ShieldDoubled(Player* bot, Unit* foe, uint32 id)
    {
        if (!foe || bot->getClass() != CLASS_ROGUE || bot->GetHealthPct() < 40.f)
            return false;
        Aura const* other = id == SPELL_DISMANTLE ? bot->GetAura(SPELL_CLOAK) : id == SPELL_CLOAK ? foe->GetAura(SPELL_DISMANTLE, bot->GetGUID()) : nullptr;
        return other && other->GetDuration() >= 2000;
    }
    bool DismantleSaves(Player* bot, Unit* foe)
    {
        return bot->GetHealthPct() < 40.f && bot->GetPower(POWER_ENERGY) >= 25 && foe && foe->IsPlayer() && Ready(bot, SPELL_DISMANTLE) && bot->IsWithinMeleeRange(foe) && foe->GetVictim() == bot
            && DisarmTakesWeapon(foe->ToPlayer(), sSpellMgr->GetSpellInfo(SPELL_DISMANTLE)) && !foe->HasAuraType(SPELL_AURA_MOD_DISARM) && !Controlled(foe);
    }
    bool EvasionIdle(Player* bot, Unit* foe)
    {
        return bot->GetUnitDodgeChance() >= gAmdwowDodgeCap[bot->getClass()] && !(foe && foe->IsPlayer() && foe->getClass() == CLASS_HUNTER);
    }
    bool OwnStunOn(Player* bot, Unit* t, int32 minLeft)
    {
        for (AuraEffect const* e : t->GetAuraEffectsByType(SPELL_AURA_MOD_STUN))
            if (e && e->GetCasterGUID() == bot->GetGUID() && e->GetBase()->GetDuration() >= minLeft
                && !(e->GetSpellInfo()->AuraInterruptFlags & AURA_INTERRUPT_FLAG_TAKE_DAMAGE) && !StunEndsOnDamage(e->GetSpellInfo()))
                return true;
        return false;
    }
    bool OwnCcOn(Player* bot, Unit* u)
    {
        if (!cfg.ownCcHold || !bot || !u)
            return false;
        uint64 until = 0, landing = 0;
        uint32 auraId = 0;
        {
            std::lock_guard l(ownCcLock);
            auto it = ownCc.find(bot->GetGUID().GetCounter());
            if (it != ownCc.end() && it->second.target == u->GetGUID())
            {
                until = it->second.until;
                auraId = it->second.aura;
                landing = it->second.landing;
            }
        }
        return landing > NowMs() || (auraId && until > NowMs() && u->HasAura(auraId, bot->GetGUID()));
    }
    void OwnCcLeaves(Player* bot, Spell* spell)
    {
        constexpr uint64 LANDS_MS = 1000;
        Unit* t = spell->m_targets.GetUnitTarget();
        if (!cfg.on || !cfg.ownCcHold || bot->getClass() != CLASS_HUNTER || !t || t == bot || !t->IsControlledByPlayer() || !OwnBreakingKitSpell(bot, spell->GetSpellInfo()))
            return;
        {
            std::lock_guard l(ownCcLock);
            OwnCc& o = ownCc[bot->GetGUID().GetCounter()];
            if (o.target && o.target != t->GetGUID() && o.until > NowMs())
                return;   // another enemy is still held by this bot: that record stays
            o.target = t->GetGUID();
            o.landing = NowMs() + LANDS_MS;
        }
        bot->InterruptSpell(CURRENT_AUTOREPEAT_SPELL);
        if (Pet* pet = bot->GetPet(); pet && pet->GetVictim() == t)
            pet->AttackStop();
    }
    void FelhunterLock(Player* bot, St& s, Unit* t, uint64 now)
    {
        if (bot->getClass() != CLASS_WARLOCK || now < s.nextLock || !t || !t->IsPlayer() || !bot->IsValidAttackTarget(t))
            return;
        Pet* pet = bot->GetPet();
        if (!pet || !pet->IsAlive() || !pet->IsInWorld() || !pet->IsInMap(t))
            return;
        uint32 id = pet->HasSpell(19647) ? 19647 : pet->HasSpell(19244) ? 19244 : 0;
        Spell* c = CurrentCast(t);
        if (!id || !c || InterruptSavedForHeal(t) || pet->GetSpellHistory()->HasCooldown(id) || Controlled(pet) || pet->HasUnitState(UNIT_STATE_CASTING))
            return;
        SpellInfo const* csi = c->GetSpellInfo();
        if (csi->PreventionType != SPELL_PREVENTION_TYPE_SILENCE || t->IsImmunedToSpell(sSpellMgr->GetSpellInfo(id)))
            return;
        bool generic = c == t->GetCurrentSpell(CURRENT_GENERIC_SPELL);
        if (generic && (c->GetCastTimeRemaining() <= 200 || c->GetCastTime() - c->GetCastTimeRemaining() < int32(s.lockReact)))
            return;
        if (pet->GetDistance(t) > 30.f || !pet->IsWithinLOSInMap(t))
            return;
        pet->SetFacingToObject(t);
        if (pet->CastSpell(t, id, false) != SPELL_CAST_OK)
        {
            s.nextLock = now + 500;
            return;
        }
        s.nextLock = now + 24000;
        s.lockReact = ReactMs();
        Hit(bot, R_SPELL_LOCK);
        if (HealSpell(csi))
            Hit(bot, R_INT_HEAL);
        Note(bot, Acore::StringFormat("PET Spell Lock on {} ({})", csi->SpellName[0], HealSpell(csi) ? "a heal" : "a cast"));
    }

    void GhoulGnaw(Player* bot, St& s, Unit* t, uint64 now)
    {
        if (bot->getClass() != CLASS_DEATH_KNIGHT || !t || !t->IsPlayer() || !bot->IsValidAttackTarget(t))
            return;
        Pet* pet = bot->GetPet();
        if (!pet || !pet->IsAlive() || !pet->IsInWorld() || !pet->IsInMap(t))
            return;
        // Huddle and Leap are pressed by the rule below; on autocast (the stock toggle turns everything on) Huddle stops the ghoul for nothing
        if (!RealMaster(bot))
            for (uint32 id : { 47482u, 47484u })
                if (auto it = pet->m_spells.find(id); it != pet->m_spells.end() && it->second.state != PETSPELL_REMOVED && it->second.active == ACT_ENABLED)
                    if (SpellInfo const* si = sSpellMgr->GetSpellInfo(id))
                    {
                        pet->ToggleAutocast(si, false);
                        if (pet->GetCharmInfo())
                            pet->GetCharmInfo()->SetSpellAutocast(si, false);
                    }
        if (!RealMaster(bot))   // a bot leading bots gives no pet orders
            if (auto it = pet->m_spells.find(47481); it != pet->m_spells.end() && it->second.state != PETSPELL_REMOVED)
            {
                bool const want = t->getPowerType() != POWER_MANA || t->getClass() == CLASS_HUNTER;
                if ((it->second.active == ACT_ENABLED) != want)
                    if (SpellInfo const* si = sSpellMgr->GetSpellInfo(47481))
                    {
                        pet->ToggleAutocast(si, want);
                        if (pet->GetCharmInfo())
                            pet->GetCharmInfo()->SetSpellAutocast(si, want);
                    }
            }
        if (Controlled(pet) || pet->HasUnitState(UNIT_STATE_CASTING))
            return;
        if (pet->GetHealthPct() < 50.f && pet->HasSpell(47484) && !pet->GetSpellHistory()->HasCooldown(47484)
            && pet->CastSpell(pet, 47484, false) == SPELL_CAST_OK)
        {
            Hit(bot, R_GHOUL_HUDDLE);
            return;
        }
        if (pet->GetVictim() == t && !pet->IsWithinMeleeRange(t) && !BreaksOnHit(t) && pet->HasSpell(47482)
            && !pet->GetSpellHistory()->HasCooldown(47482) && pet->CastSpell(t, 47482, false) == SPELL_CAST_OK)
        {
            Hit(bot, R_GHOUL_LEAP);
            return;
        }
        if (now < s.nextLock || !pet->HasSpell(47481) || pet->GetSpellHistory()->HasCooldown(47481))
            return;
        Spell* c = t->GetCurrentSpell(CURRENT_GENERIC_SPELL);
        if (!c || (!HealSpell(c->GetSpellInfo()) && c->GetCastTime() < 1000) || c->GetCastTimeRemaining() <= 400
            || c->GetCastTime() - c->GetCastTimeRemaining() < int32(s.lockReact))
            return;
        if (!bot->GetSpellHistory()->HasCooldown(47528) && bot->HasSpell(47528) && bot->GetPower(POWER_RUNIC_POWER) >= 200 && bot->IsWithinMeleeRange(t))
            return;   // Mind Freeze can take this cast
        if (!pet->IsWithinMeleeRange(t) || pet->GetPower(POWER_ENERGY) < 30
            || t->IsImmunedToSpell(sSpellMgr->GetSpellInfo(47481)))
            return;
        pet->SetFacingToObject(t);
        s.lockReact = ReactMs();
        if (pet->CastSpell(t, 47481, false) != SPELL_CAST_OK)
        {
            s.nextLock = now + 500;
            return;
        }
        s.nextLock = now + 5000;
        Hit(bot, R_GNAW_INT);
        if (HealSpell(c->GetSpellInfo()))
            Hit(bot, R_INT_HEAL);
        Note(bot, Acore::StringFormat("PET Gnaw on {} (Mind Freeze not ready)", c->GetSpellInfo()->SpellName[0]));
    }

    constexpr float PET_FREEZE_PEEL_YD = 8.f;
    void WaterElementalFreeze(Player* bot, PlayerbotAI* ai, St& s, Unit* t, uint64 now)
    {
        if (bot->getClass() != CLASS_MAGE || now < s.nextLock || !t || !t->IsPlayer() || !bot->IsValidAttackTarget(t)
            || !bot->CanSeeOrDetect(t)
            || bot->HasAura(32612))      // invisible: nothing to peel or set up
            return;
        Creature* elem = ObjectAccessor::GetCreature(*bot, bot->GetPetGUID());
        if (!elem || elem->GetEntry() != 510 || elem->GetOwnerGUID() != bot->GetGUID() || !elem->IsAlive() || !elem->IsInWorld()
            || !elem->IsInMap(t) || !elem->HasSpell(33395) || elem->GetSpellHistory()->HasCooldown(33395))
            return;
        SpellInfo const* si = sSpellMgr->GetSpellInfo(33395);
        if (!si || Controlled(elem) || elem->HasUnitState(UNIT_STATE_CASTING)
            || elem->GetSpellHistory()->HasGlobalCooldown(si))
            return;
        if (t->HasAuraState(AURA_STATE_FROZEN) || t->HasAuraType(SPELL_AURA_MOD_ROOT) || Controlled(t) || ImmuneTarget(bot, t)
            || t->IsImmunedToSpell(si) || t->IsImmunedToSpellEffect(si, EFFECT_1))
            return;
        DiminishingGroup dg = GetDiminishingReturnsGroupForSpell(si, false);
        if (dg != DIMINISHING_NONE && t->GetDiminishing(dg) >= DIMINISHING_LEVEL_IMMUNE)
            return;
        if (elem->GetDistance(t) > 45.f)
            return;
        float dist = bot->GetDistance(t);
        uint32 nova = SpellId(ai, "frost nova"), df = SpellId(ai, "deep freeze"), il = SpellId(ai, "ice lance");
        char const* why = nullptr;
        if (MeleeThreat(t) && t->GetVictim() == bot && dist < PET_FREEZE_PEEL_YD
            && (Controlled(bot) || !nova || !bot->HasSpell(nova) || bot->GetSpellHistory()->HasCooldown(nova)))
            why = "peel: melee on the mage, Frost Nova down";
        else if (!Controlled(bot) && !bot->HasAura(66) && bot->GetVictim() == t && dist < 30.f && !bot->HasAura(74396) && !bot->HasAura(44544)
            && ((df && bot->HasSpell(df)) ? Ready(bot, df) : Ready(bot, il)))
            why = (df && bot->HasSpell(df)) ? "shatter setup: Deep Freeze ready" : "shatter setup: Ice Lance ready";
        if (!why)
            return;
        Position const spot = t->GetPosition();
        if (AreaBreaksControl(elem, si, t, &spot))
            return;
        if (OwnKitUnsafe(bot, si, t) || !elem->IsWithinLOSInMap(t))
            return;
        if (elem->CastSpell(t->GetPositionX(), t->GetPositionY(), t->GetPositionZ(), 33395, false) != SPELL_CAST_OK)
        {
            s.nextLock = now + 500;
            Hit(bot, R_PET_FREEZE_FAIL);
            return;
        }
        s.nextLock = now + 1000;
        Hit(bot, R_PET_FREEZE);
        Note(bot, Acore::StringFormat("PET Freeze on {} ({})", t->GetName(), why));
    }

    void PetAssist(Player* bot, St& s, Unit* t)
    {
        Pet* pet = bot->GetPet();
        if (!pet || !pet->IsAlive() || !pet->IsInWorld() || !pet->AI() || !pet->GetCharmInfo() || pet->HasReactState(REACT_PASSIVE))
            return;
        PetAutocastPvp(bot, s, pet);
        uint64 now = NowMs();
        if (now < s.nextPet)
            return;
        s.nextPet = now + 1000;
        if (BreaksOnHit(t) || OwnCcOn(bot, t))
        {
            if (pet->GetVictim() == t)
            {
                pet->AttackStop();   // our own Polymorph / Blind / Freezing Trap stays on
                ++petHolds;
            }
            return;
        }
        if (pet->GetVictim() == t || !pet->IsValidAttackTarget(t))
            return;
        pet->ClearUnitState(UNIT_STATE_FOLLOW);
        pet->AttackStop();
        pet->SetTarget(t->GetGUID());
        pet->GetCharmInfo()->SetIsCommandAttack(true);
        pet->GetCharmInfo()->SetIsAtStay(false);
        pet->GetCharmInfo()->SetIsFollowing(false);
        pet->GetCharmInfo()->SetIsCommandFollow(false);
        pet->GetCharmInfo()->SetIsReturning(false);
        pet->AI()->AttackStart(t);
        ++petSends;
        Cov(bot, "note", "PET sent at the target");
    }

    // A mage fights a hunter from beside it: no shot goes off inside 5 yd. Old WotLK mage PvP guide (vanilla-wow-archive, Mage PvP guide): not at range, no
    // Polymorph on hunter or pet, close in and stay in melee, Frost Nova and the instants; Wowhead's Classic duel guide: Blink as close to the hunter as
    // possible. Measured over 35 duels: 94 % of what the mage took were shots, 4 % the pet; hunters fired 0.7 to 1.3 shots a second from
    // outside 5 yd, at most 0.04 inside. Not beside other enemies of the mage, and not while the hunter is held.
    bool MageGoesIn(Player* bot, Unit* t)
    {
        Player* hunter = t->ToPlayer();
        if (bot->getClass() != CLASS_MAGE || !hunter || hunter->getClass() != CLASS_HUNTER || Controlled(t) || BreaksOnHit(t) || !bot->IsWithinLOSInMap(t))
            return false;
        for (auto const& ref : bot->GetMap()->GetPlayers())
            if (Player* o = ref.GetSource(); o && o != t && o != bot && o->IsAlive() && bot->IsValidAttackTarget(o) && o->GetExactDist(t) < 15.f)
                return false;
        return true;
    }

    // Blink carries 20 yd: from 15 to 25 yd it ends within 5 yd of the hunter. Out of a root too.
    bool MageBlinkIn(Player* bot, PlayerbotAI* ai, St& s, Unit* t, uint64 now)
    {
        float const d = bot->GetExactDist2d(t);
        uint32 const blink = SpellId(ai, "blink");
        if (d < 15.f || d > 25.f || !Ready(bot, blink) || BreakTooFast(bot, false))
            return false;
        TurnNow(bot, bot->GetAbsoluteAngle(t));
        if (bot->CastSpell(bot, blink, false) != SPELL_CAST_OK)
            return false;
        ++blinks;
        s.nextMove = now + 300;
        Note(bot, Acore::StringFormat("MOVE Blink to {} ({:.0f} yd), under its shots", t->GetName(), d));
        return true;
    }

    // true = something was pressed; the walk leaves the instants free
    bool MageOnHunter(Player* bot, PlayerbotAI* ai, St& s, Unit* t, uint64 now)
    {
        constexpr float UNDER_SHOTS_YD = 4.f, NOVA_YD = 8.f, WALK_YD = 15.f;   // a yard inside 5 (our choice); Frost Nova reaches 10; farther out it is Blink's work
        constexpr uint64 WALK_MS = 3000, WALK_AGAIN_MS = 6000;                 // a hunter that runs is as fast as the mage (our choice)
        if (MageBlinkIn(bot, ai, s, t, now))
            return true;
        float const dist = bot->GetDistance(t);
        if (dist <= NOVA_YD && !t->HasAuraType(SPELL_AURA_MOD_ROOT) && !SnareImmune(bot, t) && CastSelf(bot, SpellId(ai, "frost nova")))
        {
            ++kitCasts[K_ROOT];
            s.nextMove = now + 300;
            Note(bot, Acore::StringFormat("ROOT Frost Nova on {} ({:.0f} yd), stays beside it", t->GetName(), dist));
            return true;
        }
        if (dist <= UNDER_SHOTS_YD)
        {
            s.goInSince = 0;
            return false;
        }
        bool const tooSlow = Snared(bot) && bot->GetSpeed(MOVE_RUN) < t->GetSpeed(MOVE_RUN) && !(t->HasAuraType(SPELL_AURA_MOD_ROOT) && dist <= NOVA_YD);
        if (dist > WALK_YD || now < s.goInAgain || tooSlow)
        {
            s.goInSince = 0;
            return false;
        }
        if (!s.goInSince)
        {
            s.goInSince = now;
            Note(bot, Acore::StringFormat("MOVE walks up to {} ({:.0f} yd), under its shots", t->GetName(), dist));
        }
        else if (now - s.goInSince > WALK_MS)
        {
            s.goInSince = 0;
            s.goInAgain = now + WALK_AGAIN_MS;
            return false;
        }
        float x, y, z;
        t->GetNearPoint(bot, x, y, z, bot->GetCombatReach(), 1.5f, t->GetAngle(bot));
        bot->GetMotionMaster()->Clear();
        AmdwowMove::MovePoint(bot, x, y, z);
        Pause(ai, 450);
        s.nextMove = now + 400;
        return false;
    }

    bool Mobility(Player* bot, PlayerbotAI* ai, St& s, Unit* t)
    {
        uint64 now = NowMs();
        if (now < s.nextMove || (AnswersPlayers(bot) && !RecentMasterOrder(bot) && LeapTooFast(bot, t)))
            return false;
        float dist = bot->GetDistance(t);
        bool rooted = bot->HasAuraType(SPELL_AURA_MOD_ROOT), stunned = bot->HasAuraType(SPELL_AURA_MOD_STUN);
        // a) Blink out of a root (a mage's free break), away from the target; out of a stun see TakeWayOut
        bool const goesIn = MageGoesIn(bot, t);
        if (goesIn && rooted && !stunned && MageBlinkIn(bot, ai, s, t, now))
            return true;
        if (bot->getClass() == CLASS_MAGE && !goesIn && rooted && !stunned && (MeleeThreat(t) ? dist < 10.f : true))
        {
            uint32 blink = SpellId(ai, "blink");
            if (Ready(bot, blink) && !BreakTooFast(bot, false))   // asked before the turn
            {
                TurnNow(bot, t->GetAbsoluteAngle(bot));   // away from the target, before the cast
                if (bot->CastSpell(bot, blink, false) == SPELL_CAST_OK)
                {
                    ++blinks;
                    s.nextMove = now + 2000;
                    Note(bot, Acore::StringFormat("MOVE Blink out of root ({:.0f} yd from {})", dist, t->GetName()));
                    return true;
                }
            }
        }
        if (bot->getClass() == CLASS_WARRIOR && bot->HasAuraType(SPELL_AURA_MOD_FEAR) && CastSelf(bot, SpellId(ai, "berserker rage")))
        {
            ++kitCasts[K_FREE];
            s.nextMove = now + 1000;
            Note(bot, "FREEDOM Berserker Rage out of fear");
            return true;
        }
        if (cfg.hunterKite && bot->getClass() == CLASS_HUNTER && !stunned && !Controlled(bot) && (rooted || Snared(bot)) && MeleeThreat(t)
            && dist < 10.f && bot->GetPet() && bot->GetPet()->IsAlive())
            // Fails as STUNNED / FLEEING when the PET is stunned or feared, which the spell script
            // (spell_hun_masters_call::DoCheckCast) refuses; the dry check runs that script
            if (uint32 mc = SpellId(ai, "master's call"); mc && Ready(bot, mc) && DryCast(bot, sSpellMgr->GetSpellInfo(mc), bot, false) == SPELL_CAST_OK
                && bot->CastSpell(bot, mc, false) == SPELL_CAST_OK)
            {
                ++kiteMastersCall;
                s.nextMove = now + 300;
                Note(bot, "FREEDOM Master's Call (slowed/rooted with a melee on it)");
                return true;
            }
        if (stunned || rooted || Controlled(bot))
            return false;
        if (goesIn && MageOnHunter(bot, ai, s, t, now))
            return true;
        // a priest shields itself before the melee lands (casters do badly against melee); Weakened Soul 6788 blocks it
        if (bot->getClass() == CLASS_PRIEST && RangedBot(bot) && MeleeThreat(t) && dist < 12.f && t->GetVictim() == bot && !bot->HasAura(6788))
            if (uint32 pws = SpellId(ai, "power word: shield"); pws && !bot->HasAura(pws) && CastSelf(bot, pws))
            {
                ++kitCasts[K_DEF];
                s.nextMove = now + 300;
                Note(bot, Acore::StringFormat("DEFENSIVE Power Word: Shield before {} arrives ({:.0f} yd)", t->GetName(), dist));
                return true;
            }
        if (RangedBot(bot) && MeleeThreat(t))
            if (Spell* cs = bot->GetCurrentSpell(CURRENT_GENERIC_SPELL); cs && cs->getState() == SPELL_STATE_PREPARING
                && cs->GetCastTimeRemaining() > 0 && cs->GetCastTimeRemaining() <= CAST_FINISH_MS)
            {
                ++castFinishHolds;
                s.nextMove = now + cs->GetCastTimeRemaining() + 100;
                return true;
            }
        if (cfg.hunterKite && bot->getClass() == CLASS_HUNTER && MeleeThreat(t) && (t->GetVictim() == bot || (bot->duel && bot->duel->Opponent == t)) && t->isMoving()
            && dist >= float(cfg.concMinYd) && dist <= float(cfg.concMaxYd) && !Snared(t) && !Controlled(t) && !SnareImmune(bot, t)
            && !t->HasAura(48707))
            if (uint32 cs = SpellId(ai, "concussive shot"); cs && Ready(bot, cs) && bot->IsWithinLOSInMap(t))
            {
                FaceNow(bot, t);
                if (bot->CastSpell(t, cs, false) == SPELL_CAST_OK)
                {
                    s.escapeUntil = now + cfg.escapeGapMs;
                    ++kiteConcussive;
                    Note(bot, Acore::StringFormat("SNARE Concussive Shot on the closing {} ({:.0f} yd)", t->GetName(), dist));
                    return true;
                }
            }
        if (bot->getClass() == CLASS_HUNTER && HunterFreezeScattered(bot, ai, s, t, now))
            return true;
        if ((s.selfHeal == 1 || s.formMode == 5) && Controlled(t))
            return false;
        // shaman: root the melee with the totem, then walk off it (the step below) and hit from there: damage can end the root
        if (EarthRootDue(bot, t) && CastSelf(bot, KnownRank(bot, 2484)))
        {
            ++kitCasts[K_ROOT];
            s.nextMove = now + 300;
            s.nextWalkOff = 0;
            Note(bot, Acore::StringFormat("ROOT Earthbind Totem beside {} ({:.0f} yd)", t->GetName(), dist));
            return true;
        }
        bool hunterHugged = bot->getClass() == CLASS_HUNTER && t->IsPlayer() && t->IsWithinMeleeRange(bot);
        if (RangedBot(bot) && (MeleeThreat(t) || hunterHugged) && dist < (bot->getClass() == CLASS_HUNTER ? 8.f : 6.f)
            && (t->GetVictim() == bot || (bot->getClass() == CLASS_HUNTER && bot->IsWithinMeleeRange(t))))
        {
            bool tStuck = t->HasAuraType(SPELL_AURA_MOD_ROOT) || Controlled(t) || t->HasAuraState(AURA_STATE_FROZEN);
            // a moonkin that walks off a held warrior again and again never casts; one walk-off per 8-12 s, short pause
            int lockGate = (tStuck && now >= s.nextWalkOff && bot->getClass() == CLASS_WARLOCK) ? WarlockWalkOffGate(bot, ai, t) : 2;
            if (lockGate == 1)
            {
                s.nextMove = now + 600;
                return true;
            }
            if (tStuck && now >= s.nextWalkOff && lockGate == 2)
            {
                s.nextWalkOff = now + (bot->getClass() == CLASS_WARLOCK ? urand(4000, 6000) : urand(8000, 12000));
                constexpr float WALK_SEC = 2.f, WALK_MIN_YD = 8.f;
                float const yd = std::min(frand(12.f, 16.f), std::max(WALK_MIN_YD, bot->GetSpeed(MOVE_RUN) * WALK_SEC));
                float walked = WalkAway(bot, t, yd);
                if (bot->getClass() == CLASS_WARLOCK && walked > 0.f)
                {
                    s.walkFromHeld = t->GetGUID();
                    s.walkFromHeldUntil = now + 2500;
                }
                Pause(ai, 1200);
                ++kites;
                s.nextMove = now + 2200;
                s.kiteUntil = now + 2000;
                if (bot->getClass() == CLASS_HUNTER)
                    HunterWalkHold(bot, ai, s, walked, now);
                Note(bot, Acore::StringFormat("MOVE walk off the held {}", t->GetName()));
                return true;
            }
            if (bot->getClass() == CLASS_MAGE)
            {
                // Frost Nova first if it is up (then walk off next tick); else Blink straight away
                if (CastSelf(bot, SpellId(ai, "frost nova")))
                {
                    ++kitCasts[K_ROOT];
                    s.nextMove = now + 300;
                    Note(bot, "ROOT Frost Nova (to get out of melee)");
                    return true;
                }
                uint32 blink = SpellId(ai, "blink");
                if (Ready(bot, blink) && !BreakTooFast(bot, false))
                {
                    TurnNow(bot, t->GetAbsoluteAngle(bot));   // away from the target, before the cast
                    if (bot->CastSpell(bot, blink, false) == SPELL_CAST_OK)
                    {
                        ++blinks;
                        s.nextMove = now + 2500;
                        Note(bot, Acore::StringFormat("MOVE Blink out of melee ({})", t->GetName()));
                        return true;
                    }
                }
                if (uint32 bw = SpellId(ai, "blast wave"); bw && bot->HasSpell(bw) && Ready(bot, bw) && dist <= 8.f)
                {
                    FaceNow(bot, t);
                    if (CastSelf(bot, bw))
                    {
                        ++kitCasts[K_SNARE];
                        Hit(bot, R_BLAST_WAVE);
                        s.nextMove = now + 300;
                        Note(bot, "SNARE Blast Wave (melee on it, Frost Nova and Blink down)");
                        return true;
                    }
                }
                if (uint32 db = SpellId(ai, "dragon's breath"); db && bot->HasSpell(db) && Ready(bot, db) && dist <= 8.f && !Controlled(t))
                {
                    FaceNow(bot, t);
                    if (CastSelf(bot, db))
                    {
                        ++kitCasts[K_INCAP];
                        Hit(bot, R_DRAGON_PEEL);
                        s.nextMove = now + 300;
                        Note(bot, Acore::StringFormat("INCAP Dragon's Breath (peel; hp {}%)", uint32(bot->GetHealthPct())));
                        return true;
                    }
                }
            }
            if (bot->getClass() == CLASS_HUNTER && HunterDeadZone(bot, ai, s, t))
                return true;
            if (now >= s.nextCtrl && !ImmuneTarget(bot, t)
                && ((bot->getClass() == CLASS_DRUID && TryKit(bot, ai, s, t, { K_SNARE }, true, "get out of melee"))
                    || TryKit(bot, ai, s, t, { K_STUN, K_ROOT, K_FEAR, K_INCAP, K_SNARE }, true, "get out of melee")))
            {
                // a warlock peels again as soon as it can (Fear has no cooldown, Death Coil / Howl / Shadowfury their own); others 6 s
                s.nextCtrl = now + (bot->getClass() == CLASS_WARLOCK ? 2500 : 6000);
                s.nextMove = now + 400;
                ++meleeEscapes;
                return true;
            }
            // a warlock whose crowd control is down or useless (Cloak of Shadows, immunity, diminishing returns): Demonic Circle:
            // Teleport if the circle is away from the melee, else walk off and slow it with Curse of Exhaustion on the next tick
            if (bot->getClass() == CLASS_WARLOCK && !tStuck)
            {
                GameObject* circle = bot->GetGameObject(48018);
                uint32 port = SpellId(ai, "demonic circle: teleport");
                if (circle && circle->GetDistance(t) > 15.f && bot->GetDistance(circle) < 40.f && CastSelf(bot, port))
                {
                    ++blinks;
                    s.nextMove = now + 2000;
                    Note(bot, Acore::StringFormat("MOVE Demonic Circle: Teleport away from {} ({:.0f} yd from it)", t->GetName(), circle->GetDistance(t)));
                    return true;
                }
                int gate = (now >= s.nextWalkOff && !Snared(bot)) ? WarlockWalkOffGate(bot, ai, t) : 0;
                if (gate == 1)
                {
                    s.nextMove = now + 600;
                    return true;
                }
                if (gate == 2 && !Snared(t) && !Controlled(t) && bot->GetSpeed(MOVE_RUN) <= t->GetSpeed(MOVE_RUN) * 1.15f)
                {
                    uint32 coe = SpellId(ai, "curse of exhaustion");
                    if (coe && Ready(bot, coe) && !t->HasAura(coe, bot->GetGUID()) && !t->HasAura(31224)
                        && !t->IsImmunedToSchool(SPELL_SCHOOL_MASK_SHADOW))
                    {
                        FaceNow(bot, t);
                        if (bot->CastSpell(t, coe, false) == SPELL_CAST_OK)
                        {
                            ++kitCasts[K_SNARE];
                            s.nextMove = now + 300;
                            Note(bot, Acore::StringFormat("SNARE Curse of Exhaustion in place on the melee {} before any walk-off", t->GetName()));
                            return true;
                        }
                    }
                }
                if (gate == 2 && !Snared(t) && !Controlled(t) && bot->GetSpeed(MOVE_RUN) <= t->GetSpeed(MOVE_RUN) * 1.15f)
                {
                    Hit(bot, R_WL_NO_WALK);
                    gate = 0;
                }
                if (gate == 2)
                {
                    s.nextWalkOff = now + urand(3000, 4500);
                    float runYd = frand(8.f, 12.f);
                    if (GameObject* c2 = bot->GetGameObject(48018); c2 && bot->HasAura(48018) && OffCd(bot, SPELL_DEMONIC_CIRCLE_TELEPORT)
                        && bot->GetDistance(c2) < 15.f)
                        runYd = frand(17.f, 20.f);
                    if (WalkAway(bot, t, runYd) <= 0.f && runYd > 12.f)   // no clear 17-20 yd run (walls): the old short run
                    {
                        runYd = frand(8.f, 12.f);
                        WalkAway(bot, t, runYd);
                    }
                    Pause(ai, 900);
                    ++kites;
                    s.nextMove = now + 1200;
                    s.kiteUntil = now + 1000;
                    Note(bot, Acore::StringFormat("MOVE walk off {} (crowd control down, run {:.0f} yd)", t->GetName(), runYd));
                    return true;
                }
            }
            return false;
        }
        // a warlock with a melee chasing it (6-20 yd): Curse of Exhaustion (instant, 30 yd) so it cannot close in again
        if (bot->getClass() == CLASS_WARLOCK && MeleeThreat(t) && t->GetVictim() == bot && dist >= 6.f && dist < 20.f && !Snared(t)
            && !t->HasAura(31224) && !t->IsImmunedToSchool(SPELL_SCHOOL_MASK_SHADOW))
        {
            uint32 coe = SpellId(ai, "curse of exhaustion");
            if (Ready(bot, coe) && !t->HasAura(coe, bot->GetGUID()))
            {
                FaceNow(bot, t);
                if (bot->CastSpell(t, coe, false) == SPELL_CAST_OK)
                {
                    ++kitCasts[K_SNARE];
                    s.nextMove = now + 300;
                    Note(bot, Acore::StringFormat("SNARE Curse of Exhaustion on the chasing {} ({:.0f} yd)", t->GetName(), dist));
                    return true;
                }
            }
        }
        if (!RangedBot(bot) && dist > 10.f && dist < 25.f && bot->IsWithinLOSInMap(t) && !bot->HasUnitState(UNIT_STATE_CHARGING))
        {
            char const* names[3] = { nullptr, nullptr, nullptr };
            switch (bot->getClass())
            {
                case CLASS_ROGUE: names[0] = "shadowstep"; names[1] = "sprint"; break;
                case CLASS_WARRIOR: names[0] = "charge"; names[1] = "intercept"; break;
                case CLASS_DRUID: names[0] = bot->GetShapeshiftForm() == FORM_CAT ? "feral charge - cat" : "feral charge - bear"; names[1] = "dash"; break;
                case CLASS_DEATH_KNIGHT: names[0] = "death grip"; break;
                default: break;
            }
            for (char const* n : names)
            {
                if (!n)
                    continue;
                bool self = !strcmp(n, "sprint") || !strcmp(n, "dash");
                if (self && dist < 15.f)
                    continue;
                uint32 id = SpellId(ai, n);
                if (!Ready(bot, id))
                    continue;
                if (!self && IntoDefense(bot, sSpellMgr->GetSpellInfo(id), t))   // no Death Grip / Charge into an Ice Block
                {
                    ++kitPre["into a defence (gap close)"];
                    continue;
                }
                if (!strcmp(n, "intercept"))
                {
                    bool chargeJust = false;
                    if (uint32 ch = SpellId(ai, "charge"))
                        if (SpellInfo const* ci = sSpellMgr->GetSpellInfo(ch))
                            chargeJust = bot->GetSpellHistory()->HasCooldown(ch) && bot->GetSpellHistory()->GetRemainingCooldown(ch) + 1500 > std::max(ci->RecoveryTime, ci->CategoryRecoveryTime);
                    if (bot->GetPower(POWER_RAGE) < 100 || bot->HasAuraType(SPELL_AURA_MOD_ROOT) || bot->HasAuraType(SPELL_AURA_MOD_STUN)
                        || chargeJust || ImmuneTarget(bot, t) || !bot->HasSpell(2458))
                        continue;
                    if (!bot->HasAura(2458))
                    {
                        if (bot->GetSpellHistory()->HasCooldown(2458) || (!bot->HasSpell(12678) && !bot->HasAura(12295) && !bot->HasAura(12676) && !bot->HasAura(12677)))
                            continue;
                        bot->CastSpell(bot, 2458, false);   // Berserker Stance (instant, own 1 s stance cooldown, no global cooldown)
                        if (!bot->HasAura(2458))
                            continue;
                        Hit(bot, R_WAR_INTERCEPT);
                    }
                    FaceNow(bot, t);
                    if (CastWhy(bot, t, id, "Intercept (gap closer)", s))
                    {
                        ++gapClosers;
                        s.nextMove = now + 3000;
                        Note(bot, Acore::StringFormat("MOVE Intercept ({:.0f} yd to {})", dist, t->GetName()));
                        return true;
                    }
                    s.nextMove = now + 1500;   // not every tick: the stock rotation swaps back to its own stance
                    continue;
                }
                if (!strcmp(n, "dash") && bot->GetShapeshiftForm() != FORM_CAT)
                    continue;
                // warrior: Charge is Battle Stance only without Warbringer / Juggernaut, and nothing else dances for it
                // (only Intercept below has a swap), so a warrior left in Berserker or Defensive would never charge. Out of combat and past the minimum
                // range it goes to Battle Stance first; no rage is lost there worth keeping.
                if (!strcmp(n, "charge") && !bot->IsInCombat() && !bot->HasAura(2457) && !bot->IsWithinCombatRange(t, 8.f)
                    && !bot->HasAuraType(SPELL_AURA_MOD_ROOT) && !bot->HasAuraType(SPELL_AURA_MOD_STUN) && !ImmuneTarget(bot, t))
                    if (SpellInfo const* ci = sSpellMgr->GetSpellInfo(id); ci && DryCast(bot, ci, t, false) == SPELL_FAILED_ONLY_SHAPESHIFT
                        && Ready(bot, 2457))
                        bot->CastSpell(bot, 2457, false);
                SpellInfo const* gi = sSpellMgr->GetSpellInfo(id);
                SpellCastResult dr = gi ? DryCast(bot, gi, self ? static_cast<Unit*>(bot) : t, false) : SPELL_FAILED_UNKNOWN;
                if (dr != SPELL_CAST_OK && (self || dr != SPELL_FAILED_UNIT_NOT_INFRONT))
                    continue;
                FaceNow(bot, t);
                if ((self ? bot->CastSpell(bot, id, false) : bot->CastSpell(t, id, false)) == SPELL_CAST_OK)
                {
                    ++gapClosers;
                    s.nextMove = now + 3000;
                    Note(bot, Acore::StringFormat("MOVE {} ({:.0f} yd to {})", sSpellMgr->GetSpellInfo(id)->SpellName[0], dist, t->GetName()));
                    return true;
                }
            }
        }
        return false;
    }


    void SampleHp(Player* bot, St& s)
    {
        uint64 now = NowMs();
        if (now < s.hpAt + 750)
            return;
        if (!s.hpAt)
            for (float& v : s.hpS)
                v = bot->GetHealthPct();
        s.hpAt = now;
        s.hpI = (s.hpI + 1) % 4;
        s.hpS[s.hpI] = bot->GetHealthPct();
    }

    // share of health lost over the last ~2.25-3 s
    float HpDrop(Player* bot, St const& s) { return s.hpS[(s.hpI + 1) % 4] - bot->GetHealthPct(); }

    float DangerShift(Player* bot, St const& s)
    {
        float const drop = HpDrop(bot, s);
        float shift = AmdwowDuelLabNeutral(bot) ? 0.f : float(Hash(bot->GetGUID().GetCounter(), 9) % 13) - 6.f;
        if (drop < 5.f)
            return shift - 8.f;
        float const secondsLeft = bot->GetHealthPct() / (drop / 3.f);
        return shift + (secondsLeft < 2.f ? 20.f : secondsLeft < 3.f ? 12.f : secondsLeft < 5.f ? 5.f : 0.f);
    }

    // a crowd-control spell (polymorph, fear, cyclone, hex, sleep, seduction...) being cast at the bot; `left` = ms to go
    bool CcCastAt(Unit* t, Player* bot, uint32& left, uint32* mech = nullptr)
    {
        Spell* c = t->GetCurrentSpell(CURRENT_GENERIC_SPELL);
        if (!c || c->m_targets.GetUnitTarget() != bot)
            return false;
        SpellInfo const* si = c->GetSpellInfo();
        uint32 const cc = (1ULL << MECHANIC_POLYMORPH) | (1ULL << MECHANIC_FEAR) | (1ULL << MECHANIC_SLEEP) | (1ULL << MECHANIC_DISORIENTED)
            | (1ULL << MECHANIC_HORROR) | (1ULL << MECHANIC_CHARM) | (1ULL << MECHANIC_BANISH);
        if (!(si->GetAllEffectsMechanicMask() & cc) && si->Id != 33786)   // 33786 Cyclone has no mechanic
            return false;
        left = c->GetCastTimeRemaining();
        if (mech)
            *mech = si->GetAllEffectsMechanicMask() & cc;
        return true;
    }

    // a damage spell with a long cast aimed at the bot; `left` = ms to go
    bool BigCastAt(Unit* t, Player* bot, uint32& left)
    {
        Spell* c = t->GetCurrentSpell(CURRENT_GENERIC_SPELL);
        if (!c || c->m_targets.GetUnitTarget() != bot || c->GetSpellInfo()->IsPositive() || c->GetSpellInfo()->CalcCastTime() <= 2000)
            return false;
        left = c->GetCastTimeRemaining();
        return true;
    }

    bool CastSelf(Player* bot, uint32 id)
    {
        if (!Ready(bot, id))
            return false;
        SpellInfo const* si = sSpellMgr->GetSpellInfo(id);
        return si && DryCast(bot, si, bot, false) == SPELL_CAST_OK && bot->CastSpell(bot, id, false) == SPELL_CAST_OK;
    }

    // a self cast that is dry-checked first (CheckCast, as the kit does)
    bool DryCastSelf(Player* bot, uint32 id)
    {
        if (!id || !bot->HasSpell(id))
            return false;
        SpellInfo const* si = sSpellMgr->GetSpellInfo(id);
        if (!si || DryCast(bot, si, bot, false) != SPELL_CAST_OK)
            return false;
        if (KitNeedsStand(bot, si) && (!AmdwowStopToCast(bot, si) || bot->isMoving()))
            return false;
        return bot->CastSpell(bot, id, false) == SPELL_CAST_OK;
    }

    // a living friendly healer of the bot's group within SELFHEAL_HEALER_YD (a duel has none)
    bool HealerNear(Player* bot)
    {
        Group* g = bot->GetGroup();
        if (!g)
            return false;
        for (GroupReference* r = g->GetFirstMember(); r; r = r->next())
        {
            Player* m = r->GetSource();
            if (m && m != bot && m->IsAlive() && m->IsInMap(bot) && bot->IsWithinDistInMap(m, SELFHEAL_HEALER_YD)
                && PlayerbotAI::IsHeal(m, true))
                return true;
        }
        return false;
    }

    bool Silenced(Player* bot) { return bot->HasAuraType(SPELL_AURA_MOD_SILENCE) || bot->HasUnitFlag(UNIT_FLAG_SILENCED); }

    // Shadowform blocks Renew and Flash/Greater Heal, so:
    // below SP_SELFHEAL_HP, with Dispersion spent, no healer near and a moment to heal (FoeRespite), drop Shadowform, Power Word: Shield (no Weakened Soul) and
    // Flash Heal, then back into Shadowform. True = acted or busy (the kit waits this tick).
    bool ShadowSelfHeal(Player* bot, PlayerbotAI* ai, St& s, Unit* t, float hp)
    {
        uint64 now = NowMs();
        bool const pays = FoeRespite(bot, t) || (t->IsPlayer() && Amdwow::TalentVariants::IsHealerSpec(t->ToPlayer()));
        if (s.selfHeal == 1)
        {
            if (bot->IsNonMeleeSpellCast(false, false, true))
                return true;
            bool done = hp >= SP_SELFHEAL_DONE_HP || s.selfHeals >= SP_SELFHEAL_MAX || now >= s.selfHealUntil || !pays;
            if (!done)
            {
                Pause(ai, 800);   // keep the playerbots engine from putting Shadowform straight back on
                if (!bot->HasAura(SPELL_WEAKENED_SOUL) && DryCastSelf(bot, SpellId(ai, "power word: shield")))
                {
                    ++s.selfHeals;
                    ++shadowHeals;
                    Note(bot, Acore::StringFormat("SELFHEAL Power Word: Shield out of Shadowform (hp {}%)", uint32(hp)));
                    return true;
                }
                if (DryCastSelf(bot, SpellId(ai, "flash heal")))
                {
                    ++s.selfHeals;
                    ++shadowHeals;
                    Note(bot, Acore::StringFormat("SELFHEAL Flash Heal out of Shadowform (hp {}%)", uint32(hp)));
                    return true;
                }
                if (!Silenced(bot) && bot->GetPower(POWER_MANA) >= bot->GetMaxPower(POWER_MANA) / 20)
                    return true;   // global cooldown: the next heal on a later tick (SP_SELFHEAL_MS ends it)
                // silenced or out of mana: back to Shadowform (below)
            }
            if (DryCastSelf(bot, SPELL_SHADOWFORM) || bot->HasAura(SPELL_SHADOWFORM) || now >= s.selfHealUntil + 4000)
            {
                Note(bot, Acore::StringFormat("SELFHEAL back into Shadowform after {} heal(s) (hp {}%)", uint32(s.selfHeals), uint32(hp)));
                s.selfHeal = 0;
                s.nextSelfHeal = now + SELFHEAL_AGAIN_MS;
                return true;
            }
            return true;   // Shadowform on the global cooldown: again next tick
        }
        if (!pays || hp >= SP_SELFHEAL_HP || now < s.nextSelfHeal || !bot->HasAura(SPELL_SHADOWFORM) || bot->HasAura(SPELL_DISPERSION)
            || OffCd(bot, SPELL_DISPERSION) || Silenced(bot) || HealerNear(bot) || bot->IsNonMeleeSpellCast(false, false, true))
            return false;
        uint32 fh = SpellId(ai, "flash heal");
        if (!fh || !bot->HasSpell(fh) || bot->GetPower(POWER_MANA) < bot->GetMaxPower(POWER_MANA) / 20)
            return false;
        bot->RemoveAurasDueToSpell(SPELL_SHADOWFORM);
        s.selfHeal = 1;
        s.selfHeals = 0;
        s.selfHealUntil = now + SP_SELFHEAL_MS;
        Note(bot, Acore::StringFormat("SELFHEAL drop Shadowform to heal (hp {}%, Dispersion spent, no healer)", uint32(hp)));
        return ShadowSelfHeal(bot, ai, s, t, hp);
    }

    // ---- Warlock demon by opponent (PvP guides). Warcraft Tavern Destruction PvP: the demon counters the enemy class, the Succubus
    // is "a valid choice when facing a melee class" (Soothing Kiss strongest on Warrior / Death Knight); Affliction PvP: Felhunter
    // against most classes, Succubus for "classes such as Warrior or Death Knight". So: Succubus against any melee opponent (by
    // spec: Warrior, Rogue, DK, Ret/Prot Paladin, Enhancement, Feral), else Felhunter. Demonology keeps the Felguard. A player knows
    // the opponent in a duel (challenge) and in a fight; before an arena or battleground, and walking the world, it does not.
    enum WarlockFoeKind : uint8 { FOE_UNKNOWN = 0, FOE_MELEE = 1, FOE_RANGED = 2 };
    uint8 WarlockFoeKindOf(Player* foe) { return PlayerbotAI::IsMelee(foe, true) ? FOE_MELEE : FOE_RANGED; }
    constexpr uint32 SPELL_SEDUCTION = 6358, GLYPH_SUCCUBUS_AURA = 56250;
    std::mutex warlockFoeLock;
    std::unordered_map<uint32, uint8> warlockFoePin;

    uint8 WarlockFoe(Player* bot)
    {
        {
            std::lock_guard l(warlockFoeLock);
            if (auto it = warlockFoePin.find(bot->GetGUID().GetCounter()); it != warlockFoePin.end())
                return it->second;
        }
        // a bot that sent the challenge did not change demon for it: its opponent counts only once the duel runs
        if (bot->duel && bot->duel->Opponent && (bot->duel->Initiator != bot || bot->duel->State == DUEL_STATE_IN_PROGRESS))
            return WarlockFoeKindOf(bot->duel->Opponent);
        if (bot->IsInCombat())
            if (Unit* v = bot->GetVictim(); v && v->IsPlayer())
                return WarlockFoeKindOf(v->ToPlayer());
        return 0;
    }

    char const* WarlockDemonName(uint32 entry)
    {
        return entry == 17252 ? "felguard" : entry == 1863 ? "succubus" : entry == 416 ? "imp" : entry == 1860 ? "voidwalker" : entry == 417 ? "felhunter" : nullptr;
    }

    // the pet strategy name of the demon this warlock wants now; our playerbots patch (AiFactory) asks the same function
    char const* WarlockWantDemon(Player* bot)
    {
        // once a duel is accepted the demon that is out stays: a player does not start a 10 s summon into the countdown or in front
        // of the opponent. Without this, resetting the strategies after accepting names the Succubus, and the stock "wrong pet"
        // trigger begins summoning it as the duel starts. A dead or missing demon is still replaced.
        if (bot->duel && bot->duel->State != DUEL_STATE_CHALLENGED)
            if (Pet* pet = bot->GetPet(); pet && pet->IsAlive())
                if (char const* out = WarlockDemonName(pet->GetEntry()))
                    return out;
        if (AiFactory::GetPlayerSpecTab(bot) == 1)
            return "felguard";
        uint8 const foe = WarlockFoe(bot);
        if (foe == FOE_MELEE && bot->HasSpell(712))
            return "succubus";
        if (!foe)
        {
            // no player opponent: a player keeps the demon that is out instead of spending a 10 s summon and a shard after every duel
            // (our choice: no guide asks for a swap while idle). Else it would summon the Succubus for the duel and the Imp again right after it. Where the build's
            // demon matters it still comes: a PvE Empowered Imp build takes the Imp in dungeons and raids (Warcraft Tavern PvE
            // Destruction), everyone else the Felhunter in battlegrounds and arenas.
            Map const* map = bot->GetMap();
            bool const battle = map->IsBattlegroundOrArena() || AmdwowInCityBattle(bot);   // the City Battle stands on the ordinary world map
            bool const imp = (bot->HasAura(47220) || bot->HasAura(47221) || bot->HasAura(47223)) && !battle;
            if (!battle && !(imp && map->IsDungeon()))
                if (Pet* pet = bot->GetPet(); pet && pet->IsAlive())
                    if (char const* out = WarlockDemonName(pet->GetEntry()))
                        return out;
            if (imp)
                return "imp";
        }
        return "felhunter";
    }

    uint32 WarlockDemonEntryOf(std::string const& n)
    {
        return n == "felguard" ? 17252 : n == "succubus" ? 1863 : n == "imp" ? 416 : n == "voidwalker" ? 1860 : 417;
    }

    // summon spells, the wanted demon first
    std::vector<char const*> WarlockDemonList(Player* bot)
    {
        std::string const want = WarlockWantDemon(bot);
        if (want == "felguard")
            return { "summon felguard", "summon felhunter", "summon imp" };
        if (want == "succubus")
            return { "summon succubus", "summon felhunter", "summon imp" };
        if (want == "imp")
            return { "summon imp", "summon felhunter" };
        return { "summon felhunter", "summon imp" };
    }

    void WarlockDemonStrategy(Player* bot, PlayerbotAI* ai, bool force = false)
    {
        // not while challenged either: the strategy named the Succubus as soon as the challenge came, and the stock trigger began the
        // summon by itself, also for a challenge the bot then refused. The swap before accepting casts it (WarlockDuelAccept).
        if (ai->HasGameClientMaster() || (!force && bot->duel))
            return;
        std::string const want = WarlockWantDemon(bot);
        if (ai->HasStrategy(want, BOT_STATE_NON_COMBAT))
            return;
        ai->ChangeStrategy("-imp,-voidwalker,-succubus,-felhunter,-felguard,+" + want, BOT_STATE_NON_COMBAT);
        Hit(bot, R_PET_CHOICE);
    }

    // Would the spell reach the target while our Seduction still holds it? The hold ends when it lands as the Seduction runs out: a cast-time
    // spell starts early (else Destruction would stand idle for up to 10 s and then start its first cast on a free enemy), an instant
    // waits (a Backlash Shadow Bolt or a Corruption would break the Seduction in its last seconds).
    constexpr int32 SEDUCE_END_MS = 500;
    bool SeducedByOwnPet(Player* bot, Unit* t, SpellInfo const* si)
    {
        if (bot->getClass() != CLASS_WARLOCK || !t || t->GetHealthPct() < 25.f)   // a kill is a kill
            return false;
        Pet* pet = bot->GetPet();
        Aura* a = pet ? t->GetAura(SPELL_SEDUCTION, pet->GetGUID()) : nullptr;
        int32 const travel = si->Speed > 0.f ? int32(bot->GetDistance(t) / si->Speed * 1000.f) : 0;
        return a && a->GetDuration() > int32(si->CalcCastTime(bot)) + travel + SEDUCE_END_MS;
    }

    // A real player challenged to a duel changes demon first and accepts afterwards. Called by our AcceptDuelAction patch: true =
    // do not accept now, WarlockDuelAccept does it when the demon is out (or after DUEL_SWAP_MAX_MS).
    constexpr uint64 DUEL_SWAP_MAX_MS = 24000;
    constexpr uint64 DUEL_SWAP_START_MS = 5000;
    constexpr uint32 DUEL_SWAP_TRIES = 2;
    struct DuelSwap { ObjectGuid flag; uint64 start; uint32 tries; uint32 lastResult; };
    std::unordered_map<uint32, DuelSwap> warlockDuelSwap;

    bool WarlockHasWantedDemon(Player* bot)
    {
        Pet* pet = bot->GetPet();
        return pet && pet->IsAlive() && pet->GetEntry() == WarlockDemonEntryOf(WarlockWantDemon(bot));
    }

    // What a player does before a summon: off the mount, on the feet, standing still, Fel Domination, then the cast. The engine is
    // paused by the caller: a summon is 10 s and movement cancels it (Spell.dbc 691 / 712 InterruptFlags 0xf). SPELL_CAST_OK =
    // the summon is being cast; anything else (global cooldown, another cast, silenced) is tried again on a later pass.
    SpellCastResult WarlockDuelSummon(Player* bot, PlayerbotAI* ai)
    {
        uint32 const id = SpellId(ai, WarlockDemonList(bot).front());
        SpellInfo const* si = id ? sSpellMgr->GetSpellInfo(id) : nullptr;
        if (!si || !bot->HasSpell(id))
            return SPELL_FAILED_NOT_KNOWN;
        if (bot->IsMounted() && !bot->IsFlying())
            bot->RemoveAurasByType(SPELL_AURA_MOUNTED);
        if (!bot->IsStandState())
            bot->SetStandState(UNIT_STAND_STATE_STAND);
        bot->StopMoving();
        SpellCastResult const dry = DryCast(bot, si, bot, false);   // the dry cast does not check the soul shard
        if (dry != SPELL_CAST_OK)
            return dry;
        CastSelf(bot, SpellId(ai, "fel domination"));   // off the global cooldown; shortens the summon
        return bot->CastSpell(bot, id, false);
    }

    // true = do not accept yet: the passes summon the demon and accept (WarlockDuelAccept)
    bool WarlockDuelSwapStart(Player* bot, ObjectGuid flag)
    {
        PlayerbotAI* ai = GET_PLAYERBOT_AI(bot);
        if (!cfg.on || !ai || bot->getClass() != CLASS_WARLOCK || !bot->duel || !bot->duel->Opponent)
            return false;
        std::string const want = WarlockWantDemon(bot);
        // a summon of another demon already being cast (the idle choice, just before the challenge) is dropped, as a player would
        if (Spell* cs = bot->GetCurrentSpell(CURRENT_GENERIC_SPELL); cs && !ai->HasGameClientMaster()
            && cs->GetSpellInfo()->HasEffect(SPELL_EFFECT_SUMMON_PET)
            && uint32(cs->GetSpellInfo()->Effects[EFFECT_0].MiscValue) != WarlockDemonEntryOf(want))
            bot->InterruptNonMeleeSpells(false);
        if (WarlockHasWantedDemon(bot))
            return false;
        uint32 const guid = bot->GetGUID().GetCounter();
        {
            std::lock_guard l(warlockFoeLock);   // never held across a cast (a cast hook may read the pin under it)
            if (auto it = warlockDuelSwap.find(guid); it != warlockDuelSwap.end() && it->second.flag == flag)
                return true;
        }
        uint32 const id = SpellId(ai, WarlockDemonList(bot).front());
        // the stock bot tops its shards up only at none, on its next idle tick; a challenge can come in between. Made here the same
        // way (stock CreateSoulShardAction), so the summon can start
        if (want != "imp" && !bot->GetItemCount(6265) && !ai->HasGameClientMaster() && !bot->IsInCombat())
        {
            ItemPosCountVec dest;
            if (bot->CanStoreNewItem(NULL_BAG, NULL_SLOT, dest, 6265, 1) == EQUIP_ERR_OK)
                bot->StoreNewItem(dest, 6265, true);
        }
        // every way out of the swap says why in the server log: the duel log only opens at the start of the duel
        char const* no = ai->HasGameClientMaster() ? "has a player master" : bot->IsInCombat() ? "in combat"
            : (!id || !bot->HasSpell(id)) ? "does not know the summon" : (want != "imp" && !bot->GetItemCount(6265)) ? "no soul shard" : nullptr;
        if (no)
        {
            LOG_INFO("module", "AMDWoW: {} keeps its demon for the duel with {} (wanted {}: {})", bot->GetName(), bot->duel->Opponent->GetName(), want, no);
            return false;
        }
        {
            std::lock_guard l(warlockFoeLock);
            warlockDuelSwap[guid] = DuelSwap{ flag, NowMs(), 0, 0 };
        }
        Pause(ai, 1000);
        LOG_INFO("module", "AMDWoW: {} summons its {} for the duel with {}, accepting when it is out", bot->GetName(), want, bot->duel->Opponent->GetName());
        return true;
    }

    // true = the swap is still running: the pass leaves this bot alone
    bool WarlockDuelAccept(Player* bot, PlayerbotAI* ai, uint64 now)
    {
        if (bot->getClass() != CLASS_WARLOCK)
            return false;
        DuelSwap sw;
        uint32 const guid = bot->GetGUID().GetCounter();
        {
            std::lock_guard l(warlockFoeLock);
            auto it = warlockDuelSwap.find(guid);
            if (it == warlockDuelSwap.end())
                return false;
            sw = it->second;
        }
        bool const open = bot->duel && bot->duel->State == DUEL_STATE_CHALLENGED;
        if (open && now - sw.start < DUEL_SWAP_MAX_MS && !bot->IsInCombat())
        {
            if (bot->IsNonMeleeSpellCast(false, false, true))
            {
                Pause(ai, 1000);
                return true;
            }
            // not casting: not started yet, or the summon was cancelled and the old demon is still out
            if (!WarlockHasWantedDemon(bot) && sw.tries < DUEL_SWAP_TRIES)
            {
                SpellCastResult const r = WarlockDuelSummon(bot, ai);
                if (r == SPELL_CAST_OK || sw.tries || now - sw.start < DUEL_SWAP_START_MS)
                {
                    std::lock_guard l(warlockFoeLock);
                    DuelSwap& e = warlockDuelSwap[guid];
                    if (r == SPELL_CAST_OK)
                        ++e.tries;
                    else
                        e.lastResult = uint32(r);
                    Pause(ai, 1000);
                    return true;
                }
                sw.lastResult = uint32(r);
            }
        }
        {
            std::lock_guard l(warlockFoeLock);
            warlockDuelSwap.erase(guid);
        }
        if (!open)
            return false;
        if (!WarlockHasWantedDemon(bot))
            LOG_INFO("module", "AMDWoW: {} accepts the duel without the demon it wanted ({} summons started, last cast result {}, {} ms)",
                     bot->GetName(), sw.tries, sw.lastResult, now - sw.start);
        WorldPacket packet(CMSG_DUEL_ACCEPTED, 8);
        packet << sw.flag;
        bot->GetSession()->HandleDuelAcceptedOpcode(packet);
        ai->ResetStrategies();   // as AcceptDuelAction does; the duel is past the challenge, so the pet strategy names the demon that is out
        return false;
    }

    void WarlockSeduce(Player* bot, St& s, Unit* t, uint64 now)
    {
        if (bot->getClass() != CLASS_WARLOCK || now < s.nextSeduce || !t || !t->IsPlayer() || !bot->IsValidAttackTarget(t))
            return;
        if (WarlockFoeKindOf(t->ToPlayer()) != FOE_MELEE)
            return;
        Pet* pet = bot->GetPet();
        if (!pet || !pet->IsAlive() || !pet->IsInWorld() || !pet->IsInMap(t) || pet->GetEntry() != 1863 || !pet->HasSpell(SPELL_SEDUCTION)
            || pet->GetSpellHistory()->HasCooldown(SPELL_SEDUCTION) || Controlled(pet) || pet->HasUnitState(UNIT_STATE_CASTING))
            return;
        if (t->GetHealthPct() < 25.f || bot->GetDistance(t) > 10.f || Controlled(t) || pet->GetDistance(t) > 30.f || !pet->IsWithinLOSInMap(t))
            return;
        SpellInfo const* si = sSpellMgr->GetSpellInfo(SPELL_SEDUCTION);
        if (!si || t->IsImmunedToSpell(si) || MagicWastedOn(bot, t, si))
            return;
        DiminishingGroup const dg = GetDiminishingReturnsGroupForSpell(si, false);
        if (dg != DIMINISHING_NONE && t->GetDiminishing(dg) >= DIMINISHING_LEVEL_3)
            return;
        if (!bot->HasAura(GLYPH_SUCCUBUS_AURA))
            for (AuraType type : { SPELL_AURA_PERIODIC_DAMAGE, SPELL_AURA_PERIODIC_LEECH, SPELL_AURA_PERIODIC_DAMAGE_PERCENT })
                for (AuraEffect const* e : t->GetAuraEffectsByType(type))
                    if (e->GetCasterGUID() == bot->GetGUID())
                        return;
        pet->AttackStop();
        pet->SetFacingToObject(t);
        if (pet->CastSpell(t, SPELL_SEDUCTION, false) != SPELL_CAST_OK)
        {
            s.nextSeduce = now + 500;
            return;
        }
        s.nextSeduce = now + 8000;
        Hit(bot, R_SEDUCE);
        Note(bot, Acore::StringFormat("PET Seduction on {}", t->GetName()));
    }

    bool WarlockPetBack(Player* bot, PlayerbotAI* ai, St& s, bool meleeOn)
    {
        uint64 now = NowMs();
        if (bot->getClass() != CLASS_WARLOCK || meleeOn || now < s.nextPetSummon || bot->IsNonMeleeSpellCast(false, false, true))
            return false;
        if (Pet* pet = bot->GetPet(); pet && pet->IsAlive())
            return false;
        for (uint32 sac : { 18789u, 18790u, 18791u, 18792u, 35701u })   // Demonic Sacrifice buffs: the pet was given up on purpose
            if (bot->HasAura(sac))
                return false;
        s.nextPetSummon = now + PET_RESUMMON_RETRY_MS;
        uint32 summon = 0;
        for (char const* n : WarlockDemonList(bot))
            if (uint32 id = SpellId(ai, n); id && bot->HasSpell(id)) { summon = id; break; }
        SpellInfo const* si = summon ? sSpellMgr->GetSpellInfo(summon) : nullptr;
        if (!si || DryCast(bot, si, bot, false) != SPELL_CAST_OK)   // soul shard, mana, silence
            return false;
        bool fd = bot->IsInCombat() && CastSelf(bot, SpellId(ai, "fel domination"));   // off the global cooldown
        if (bot->CastSpell(bot, summon, false) != SPELL_CAST_OK)
            return false;
        ++petResummons;
        Note(bot, Acore::StringFormat("PET resummon {}{}", si->SpellName[0], fd ? " with Fel Domination" : ""));
        return true;
    }

    bool WarlockSoulLink(Player* bot, PlayerbotAI* ai, St& s)
    {
        uint64 now = NowMs();
        if (bot->getClass() != CLASS_WARLOCK || now < s.nextSoulLink || bot->HasAura(25228) || Controlled(bot) || bot->IsNonMeleeSpellCast(false, false, true))
            return false;
        Pet* pet = bot->GetPet();
        uint32 id = SpellId(ai, "soul link");
        if (!pet || !pet->IsAlive() || !id || !bot->HasSpell(id) || bot->HasUnitFlag(UNIT_FLAG_SILENCED))
            return false;
        s.nextSoulLink = now + 2000;
        if (!DryCastSelf(bot, id))
            return false;
        Note(bot, Acore::StringFormat("SETUP Soul Link ({} is back)", pet->GetName()));
        return true;
    }

    std::unordered_map<uint32, uint64> warlockDemonCheck;
    void WarlockDemon(Player* bot, PlayerbotAI* ai, uint64 now)
    {
        if (bot->getClass() != CLASS_WARLOCK || bot->IsInCombat() || bot->IsMounted() || (bot->duel && bot->duel->State == DUEL_STATE_IN_PROGRESS))
            return;
        uint64& next = warlockDemonCheck[bot->GetGUID().GetCounter()];
        if (now < next)
            return;
        next = now + 3000;
        if (bot->GetPet() || bot->GetTemporaryUnsummonedPetNumber() || bot->IsNonMeleeSpellCast(false, false, true))
            return;   // a dead pet's corpse is still GetPet(): it goes on its own, the next check summons
        for (uint32 sac : { 18789u, 18790u, 18791u, 18792u, 35701u })   // Demonic Sacrifice buffs: the pet was given up on purpose
            if (bot->HasAura(sac))
                return;
        uint32 summon = 0;
        for (char const* n : WarlockDemonList(bot))
            if (uint32 id = SpellId(ai, n); id && bot->HasSpell(id)) { summon = id; break; }
        if (!summon)
            return;
        bot->CastSpell(bot, summon, true);
        if (Pet* pet = bot->GetPet(); pet && pet->IsAlive())
        {
            pet->SetFullHealth();
            ++demonsSummoned;
            Hit(bot, R_DEMON);
            Note(bot, "PET demon summoned at once (out of combat)");
        }
    }

    uint32 hunterPetCalls = 0;
    bool HunterPetBack(Player* bot, PlayerbotAI* ai, St& s, bool meleeOn)
    {
        uint64 now = NowMs();
        if (bot->getClass() != CLASS_HUNTER || meleeOn || bot->IsMounted() || now < s.nextPetSummon || bot->IsNonMeleeSpellCast(false, false, true))
            return false;
        Pet* pet = bot->GetPet();
        if (pet && pet->IsAlive())
            return false;
        PetStable const* stable = bot->GetPetStable();
        if (!pet && (!stable || (!stable->CurrentPet && !stable->GetUnslottedHunterPet())))
            return false;   // no tamed pet at all: nothing to call (taming is not a fight action)
        s.nextPetSummon = now + 1000;   // a failed try (global cooldown, silence) comes back soon: the countdown is only 3 s
        bool reviveOk = !bot->IsInCombat() || bot->GetHealthPct() > 60.f;
        for (char const* n : pet ? std::initializer_list<char const*>{ "revive pet" } : std::initializer_list<char const*>{ "call pet", "revive pet" })
        {
            if (!reviveOk && std::string(n) == "revive pet")
                continue;
            uint32 id = SpellId(ai, n);
            SpellInfo const* si = id && bot->HasSpell(id) ? sSpellMgr->GetSpellInfo(id) : nullptr;
            if (!si || DryCast(bot, si, bot, false) != SPELL_CAST_OK)   // Call Pet on a dead pet fails here: Revive Pet next
                continue;
            if (bot->CastSpell(bot, id, false) != SPELL_CAST_OK)
                continue;
            s.nextPetSummon = now + PET_RESUMMON_RETRY_MS;
            ++hunterPetCalls;
            Note(bot, Acore::StringFormat("PET {}", si->SpellName[0]));
            return true;
        }
        return false;
    }

    // Without this Affliction and Demonology
    // cast only Agony and Destruction only Elements. The curse follows the target, one curse per warlock per target.
    //   enemy caster or healer -> Curse of Tongues. WT-A "casters: Curse of Tongues"; IV-A "Curse of Tongues to healer and casters";
    //     Engadget 2008-06-29 "anti-caster curse ... slowing heals"; Engadget 2010-04-22 (Affliction warlocks vs casters).
    //  melee or hunter, Affliction or Demonology -> Curse of Weakness. WT-A "physical burst: Curse of Weakness" (the only source;
    //    our own judgement for Demonology, which WT-A does not cover). Destruction keeps Elements vs melee (IV-A "Elements ... melee").
    // Returns the first-rank id (1714 Tongues, 702 Weakness) or 0 for the stock curse (Agony / Elements). Players only.
    uint32 ChosenCurseFirst(Player* bot, Unit* t)
    {
        Player* tp = t ? t->ToPlayer() : nullptr;
        if (!tp || bot->getClass() != CLASS_WARLOCK || !bot->IsValidAttackTarget(tp))
            return 0;
        if (PlayerbotAI::IsHeal(tp, true) || PlayerbotAI::IsCaster(tp, true))
            return KnownRank(bot, 1714) ? 1714 : 0;
        return 0;
    }

    // the stock curse is held only while WarlockCurse itself can fire (same conditions: not in melee on the warlock, within
    // 30 yd, line of sight, target not immune); otherwise the stock Agony / Elements goes out as before
    bool CurseCanFire(Player* bot, Unit* t)
    {
        float d = bot->GetDistance(t);
        return !(MeleeThreat(t) && t->GetVictim() == bot && d < 8.f) && d <= 30.f && bot->IsWithinLOSInMap(t) && !ImmuneTarget(bot, t);
    }

    bool ChosenCurseUp(Player* bot, Unit* t, uint32 first)
    {
        for (uint32 r = first; r; r = sSpellMgr->GetNextSpellInChain(r))
            if (t->HasAura(r, bot->GetGUID()))
                return true;
        return false;
    }

    bool WarlockStunFear(Player* bot, PlayerbotAI* ai, St& s, Unit* t)
    {
        if (bot->getClass() != CLASS_WARLOCK || !t->IsPlayer() || bot->IsNonMeleeSpellCast(false, false, true))
            return false;
        int32 left = -1;
        for (AuraEffect const* e : t->GetAuraEffectsByType(SPELL_AURA_MOD_STUN))
            if (e->GetCasterGUID() == bot->GetGUID() && e->GetSpellInfo()->SpellFamilyName == SPELLFAMILY_WARLOCK && e->GetBase()->GetDuration() > 0)
                left = std::max(left, e->GetBase()->GetDuration());
        if (left < 0 || left > 1700)
            return false;
        uint32 fear = SpellId(ai, "fear");
        SpellInfo const* fsi = fear ? sSpellMgr->GetSpellInfo(fear) : nullptr;
        if (!fsi || !bot->HasSpell(fear) || t->HasAura(fear, bot->GetGUID()) || t->IsImmunedToSpell(fsi) || MagicWastedOn(bot, t, fsi))
            return false;
        DiminishingGroup dg = GetDiminishingReturnsGroupForSpell(fsi, false);
        if (dg != DIMINISHING_NONE && t->GetDiminishing(dg) >= DIMINISHING_LEVEL_3)
            return false;
        FaceNow(bot, t);
        if (!CastWhy(bot, t, fear, "Fear after Shadowfury", s))
            return false;
        Hit(bot, R_STUN_FEAR);
        Note(bot, Acore::StringFormat("CHAIN Fear on {} as the Shadowfury stun ends ({} ms left)", t->GetName(), left));
        return true;
    }

    bool WarlockDemonicEmpowerment(Player* bot, PlayerbotAI* ai, St& s)
    {
        uint64 now = NowMs();
        if (bot->getClass() != CLASS_WARLOCK || now < s.nextDE || bot->IsNonMeleeSpellCast(false, false, true) || Controlled(bot))
            return false;
        Pet* pet = bot->GetPet();
        if (!pet || !pet->IsAlive() || pet->GetEntry() != 17252)   // Felguard
            return false;
        if (!pet->HasAuraType(SPELL_AURA_MOD_STUN))   // 54508 (DE on a Felguard) is a STUN immunity only (Spell.dbc, aura 77 misc 12), roots/slows stay
            return false;
        uint32 id = SpellId(ai, "demonic empowerment");
        if (!id || !bot->HasSpell(id) || !OffCd(bot, id))
            return false;
        s.nextDE = now + 1500;
        if (!DryCastSelf(bot, id))
            return false;
        Hit(bot, R_DE_ANTICC);
        Note(bot, Acore::StringFormat("PET Demonic Empowerment frees the controlled {}", pet->GetName()));
        return true;
    }

    constexpr float WARLOCK_FINISH_HP = 35.f;

    constexpr float WARLOCK_DYING_HP = 25.f;

    bool WarlockRotation(Player* bot, PlayerbotAI* ai, St& s, Unit* t)
    {
        if (!t || !t->IsPlayer() || !bot->IsValidAttackTarget(t) || bot->IsNonMeleeSpellCast(false, false, true)
            || ImmuneTarget(bot, t) || !bot->IsWithinLOSInMap(t))
            return false;
        uint8 const tab = AiFactory::GetPlayerSpecTab(bot);
        float const hp = t->GetHealthPct(), d = bot->GetDistance(t);
        auto cast = [&](char const* n, char const* what)
        {
            uint32 const id = SpellId(ai, n);
            if (!id || !bot->HasSpell(id) || bot->GetSpellHistory()->HasCooldown(id))
                return false;
            FaceNow(bot, t);
            return CastWhy(bot, t, id, what, s);
        };
        auto lacks = [&](char const* n)
        {
            uint32 const id = SpellId(ai, n);
            return id && !t->HasAura(id, bot->GetGUID());
        };
        uint8 const c = t->getClass();
        if (tab != 0 && d <= 8.f && (c == CLASS_WARRIOR || c == CLASS_ROGUE || c == CLASS_DEATH_KNIGHT || c == CLASS_PALADIN) && cast("shadowflame", "Shadowflame on a melee"))
            return true;
        if (tab != 0 && hp < WARLOCK_FINISH_HP && d <= 20.f && bot->HasItemCount(6265) && cast("shadowburn", "Shadowburn finisher"))
            return true;
        // instant, right after Immolate (Warcraft Tavern / Icy Veins Destruction)
        if (tab == 2 && d <= 30.f && !lacks("immolate") && cast("conflagrate", "Conflagrate"))
            return true;
        // "Chaos Bolt must be on cooldown 24/7" (Legacy-WoW 3.3.5); nothing else in the module casts it
        if (tab == 2 && d <= 30.f && !lacks("immolate") && cast("chaos bolt", "Chaos Bolt"))
            return true;
        if (d > 30.f)
            return false;
        if (tab == 0 && bot->HasAura(17941) && cast("shadow bolt", "Shadow Trance"))
            return true;
        if (hp >= WARLOCK_DYING_HP)
        {
            if (tab == 2 && lacks("immolate") && cast("immolate", "Immolate up"))
                return true;
            if (lacks("corruption") && cast("corruption", "Corruption up"))
                return true;
            if (tab == 1 && lacks("immolate") && cast("immolate", "Immolate up"))
                return true;
            if (std::string who; tab == 0 && d <= 8.f && lacks("immolate") && !ImmolateReplacesUA(bot, t) && !OffCd(bot, SpellId(ai, "death coil")) && EnemyInterruptReady(bot, who)
                && cast("immolate", "Immolate as the bait"))
                return true;
            if (tab == 0 && lacks("unstable affliction") && cast("unstable affliction", "Unstable Affliction up"))
                return true;
            if (tab == 0 && cast("haunt", "Haunt on cooldown"))
                return true;
        }
        // Shadow Bolt is Affliction's filler at every health (see WarlockWeakCast)
        if (tab == 0 && cast("shadow bolt", "Shadow Bolt filler"))
            return true;
        return false;
    }

    bool WarlockCurse(Player* bot, PlayerbotAI* ai, St& s, Unit* t)
    {
        (void)ai;
        uint64 now = NowMs();
        if (bot->getClass() != CLASS_WARLOCK || now < s.nextCurse || !t || bot->IsNonMeleeSpellCast(false, false, true))
            return false;
        // Destruction "should always open up with" Immolate (Icy Veins): no curse ahead of it while it can be cast (standing)
        if (AiFactory::GetPlayerSpecTab(bot) == 2 && t->IsPlayer() && !bot->isMoving())
            if (uint32 const imm = SpellId(ai, "immolate"); imm && !t->HasAura(imm, bot->GetGUID()) && DryCast(bot, sSpellMgr->GetSpellInfo(imm), t, false) == SPELL_CAST_OK && !MagicWastedOn(bot, t, sSpellMgr->GetSpellInfo(imm))
                && !JukeHeld(bot, sSpellMgr->GetSpellInfo(imm), t))
                return false;
        uint32 first = t->GetHealthPct() < WARLOCK_FINISH_HP ? 0 : ChosenCurseFirst(bot, t);   // no curse on a dying target
        if (!first)
            return false;
        uint32 id = KnownRank(bot, first);
        if (!id || bot->GetSpellHistory()->HasCooldown(id) || bot->GetDistance(t) > 30.f || !bot->IsWithinLOSInMap(t) || ImmuneTarget(bot, t))
            return false;
        for (uint32 c : { 980u, 1490u, 702u, 1714u, 18223u, 603u })
            for (uint32 r = c; r; r = sSpellMgr->GetNextSpellInChain(r))
                if (t->HasAura(r, bot->GetGUID()))
                    return false;
        s.nextCurse = now + 1500;
        FaceNow(bot, t);
        if (!CastWhy(bot, t, id, "curse by target", s))
            return false;
        Hit(bot, R_CURSE_PICK);
        Note(bot, Acore::StringFormat("CURSE Tongues on {}", t->GetName()));
        return true;
    }

    // The module has no other path for Banish and the stock one only takes a raid-marked target ("banish on cc").
    // SOURCE: Warcraft Tavern Affliction and Destruction PvP (Banish against other Warlocks or Shamans): their demon
    // or elemental. Timing is our choice (the guides give none): own health 40 % or more, no melee on the warlock, at most once per 30 s.
    bool WarlockBanish(Player* bot, PlayerbotAI* ai, St& s, Unit* t, float hp)
    {
        uint64 now = NowMs();
        Player* foe = t ? t->ToPlayer() : nullptr;
        if (!foe || now < s.nextBanish || hp < 40.f || (foe->getClass() != CLASS_WARLOCK && foe->getClass() != CLASS_SHAMAN)
            || bot->IsNonMeleeSpellCast(false, false, true) || (MeleeThreat(foe) && foe->GetVictim() == bot && bot->GetDistance(foe) < 8.f))
            return false;
        uint32 const id = SpellId(ai, "banish");
        if (!id || !bot->HasSpell(id))
            return false;
        for (Unit* u : foe->m_Controlled)
        {
            if (!u || !u->IsAlive() || (u->GetCreatureType() != CREATURE_TYPE_DEMON && u->GetCreatureType() != CREATURE_TYPE_ELEMENTAL)
                || !bot->IsValidAttackTarget(u) || u->HasAura(710) || u->HasAura(18647) || bot->GetDistance(u) > 30.f
                || !bot->IsWithinLOSInMap(u) || ImmuneTarget(bot, u))
                continue;
            FaceNow(bot, u);
            if (!CastWhy(bot, u, id, "Banish", s))
                continue;
            s.nextBanish = now + 30000;
            Hit(bot, R_WARLOCK_BANISH);
            Note(bot, Acore::StringFormat("BANISH {} of {}", u->GetName(), foe->GetName()));
            return true;
        }
        return false;
    }

    // Stock casts Immolation Aura only from the "medium aoe"
    // trigger (3+ enemies), Demon Charge only while the aura is up ("meta melee"), and Shadow Cleave from no trigger at all, so none
    // of them can start in a 1v1. In Metamorphosis, against a player within reach: Immolation Aura when it is not up, Shadow Cleave on its
    // cooldown. Demon Charge then follows from the stock "meta melee" node once the aura is up.
    // Sources: Engadget 2010-11-23 "Demonology and the art of closing the gap" (Metamorphosis abilities push the warlock into melee,
    // Immolation Aura "probably the best spell among the bunch", Demonology deals its best damage up close); Engadget 2010-04-22
    // (Demonology deals more damage up close with Shadow Cleave and Immolation Aura; "most warlocks hesitate to use Metamorphosis in
    // battle because it invites focus fire"). No guide gives numbers: using both on cooldown in reach is our choice (mana cost: the core's
    // CheckCast refuses what the warlock cannot pay).
    bool WarlockMeta(Player* bot, PlayerbotAI* ai, St& s, Unit* t)
    {
        uint64 now = NowMs();
        if (bot->getClass() != CLASS_WARLOCK || now < s.nextMeta || !t || !t->IsPlayer() || !bot->HasAura(47241) || !bot->IsValidAttackTarget(t)
            || bot->IsNonMeleeSpellCast(false, false, true) || Controlled(t) || ImmuneTarget(bot, t) || bot->GetDistance(t) > 8.f
            || !bot->IsWithinLOSInMap(t))
            return false;
        s.nextMeta = now + 700;
        FaceNow(bot, t);
        if (uint32 aura = SpellId(ai, "immolation aura"); aura && !bot->HasAura(aura) && CastWhy(bot, bot, aura, "Meta Immolation Aura", s))
        {
            Hit(bot, R_META_AURA);
            Note(bot, Acore::StringFormat("META Immolation Aura ({:.0f} yd from {})", bot->GetDistance(t), t->GetName()));
            return true;
        }
        // Shadow Cleave (50581, Spell.dbc Attributes 0x40014 = ON_NEXT_SWING) is queued as the pending melee spell and its
        // cooldown only starts when the swing lands, so a quick retry re-casts it and every cast cancels the one
        // pending before it. One pending cleave at a time, and
        // auto attack on the target so the swing can happen.
        if (uint32 cleave = SpellId(ai, "shadow cleave"); cleave && !bot->GetCurrentSpell(CURRENT_MELEE_SPELL)
            && int32(bot->getAttackTimer(BASE_ATTACK)) <= 900)   // queue it right before the swing (a staff swings every 3+ s, so a short hold cap would never hold)
        {
            if (bot->GetVictim() != t || !bot->HasUnitState(UNIT_STATE_MELEE_ATTACKING))   // a ranged-mode Attack never swings
                bot->Attack(t, true);
            bool queued = CastWhy(bot, t, cleave, "Meta Shadow Cleave", s);
            if (AmdwowBotVerifyActive())
                AmdwowBotVerifyMark(Acore::StringFormat("CLEAVE queue {} {}: attackTimer {} ms speed {} ms victim==target {} meleeState {} casting {}", bot->GetName(),
                    queued ? "ok" : "refused", bot->getAttackTimer(BASE_ATTACK), bot->GetAttackTime(BASE_ATTACK), bot->GetVictim() == t ? 1 : 0,
                    bot->HasUnitState(UNIT_STATE_MELEE_ATTACKING) ? 1 : 0, bot->IsNonMeleeSpellCast(false, false, true) ? 1 : 0));
            if (queued)
            {
                Hit(bot, R_META_CLEAVE);
                Note(bot, Acore::StringFormat("META Shadow Cleave on {} ({:.0f} yd)", t->GetName(), bot->GetDistance(t)));
                return true;
            }
        }
        return false;
    }

    // Our own design (sources only say "keep a circle prepared", Engadget 2010-03-26, and "a Demonic Circle
    // gives escape, regen time or line of sight", WT-A): when low or bursted against a player, Demonic Circle: Teleport if the
    // circle is a real escape: (a) out of the enemy's line of sight, (b) 15+ yd from a melee, or (c) with a friendly player within
    // 12 yd of it and the enemy 12+ yd from it (behind allies). Never to a circle that is nearer the enemy than where we stand.
    bool WarlockCircleEscape(Player* bot, PlayerbotAI* ai, St& s, Unit* t, float hp, bool bursted)
    {
        uint64 now = NowMs();
        if (bot->getClass() != CLASS_WARLOCK || now < s.nextMove || !t->IsPlayer() || !(hp < 40.f || (bursted && hp < 60.f)))
            return false;
        if (bot->HasUnitFlag(UNIT_FLAG_SILENCED) || Controlled(bot))
            return false;
        GameObject* circle = bot->GetGameObject(SPELL_DEMONIC_CIRCLE);
        uint32 port = SpellId(ai, "demonic circle: teleport");
        if (!circle || !bot->HasAura(SPELL_DEMONIC_CIRCLE) || !port || !OffCd(bot, port) || bot->GetDistance(circle) >= CIRCLE_MAX_YD)
            return false;
        float cdist = circle->GetDistance(t);
        if (cdist <= bot->GetDistance(t) + 5.f)
            return false;
        char const* why = nullptr;
        if (!t->IsWithinLOSInMap(circle))
            why = "out of its line of sight";
        else if (MeleeThreat(t) && cdist > 15.f)
            why = "15+ yd from the melee";
        else if (cdist > 12.f)
        {
            Group* g = bot->GetGroup();
            if (g)
                for (GroupReference* r = g->GetFirstMember(); r && !why; r = r->next())
                {
                    Player* m = r->GetSource();
                    if (m && m != bot && m->IsAlive() && m->IsInMap(bot) && m->GetDistance(circle) < 12.f)
                        why = "behind an ally";
                }
        }
        if (!why)
            return false;
        if (DefenseWaits(bot))
            return false;
        s.nextMove = now + 1000;
        if (!CastSelf(bot, port))
            return false;
        Hit(bot, R_CIRCLE_ESCAPE);
        ++blinks;
        s.nextMove = now + 2000;
        Note(bot, Acore::StringFormat("MOVE Demonic Circle: Teleport at {}% hp from {} ({}; circle {:.0f} yd from it)", uint32(hp), t->GetName(), why, cdist));
        return true;
    }

    // Soulstone Resurrection of the seven stones, Minor to Demonic. By id: these spells have spell family 0 in Spell.dbc, not the warlock's.
    bool IsSoulstoneCast(SpellInfo const* si)
    {
        switch (si ? si->Id : 0)
        {
            case 20707: case 20762: case 20763: case 20764: case 20765: case 27239: case 47883:
                return true;
            default:
                return false;
        }
    }

    // Demonic Circle: Teleport fails with no circle down: place a circle when
    // none is down or the old one is out of teleport range; never with melee on the warlock
    bool WarlockCircle(Player* bot, PlayerbotAI* ai, St& s, bool meleeOn, bool countdown = false)
    {
        uint64 now = NowMs();
        if (bot->getClass() != CLASS_WARLOCK || meleeOn || now < s.nextCircle)
            return false;
        if (bot->IsNonMeleeSpellCast(false, false, true))
        {
            Spell* cur = bot->GetCurrentSpell(CURRENT_GENERIC_SPELL);
            if (!countdown || !cur || !IsSoulstoneCast(cur->GetSpellInfo()))
                return false;
            uint32 dcs = SpellId(ai, "demonic circle: summon");
            GameObject* c2 = bot->GetGameObject(SPELL_DEMONIC_CIRCLE);
            if (!dcs || !bot->HasSpell(dcs) || (c2 && bot->HasAura(SPELL_DEMONIC_CIRCLE) && bot->IsWithinDistInMap(c2, CIRCLE_MAX_YD)))
                return false;   // no circle needed: let the Soulstone finish
            bot->InterruptNonMeleeSpells(false);
            Note(bot, "SETUP Soulstone dropped in the countdown: the Demonic Circle goes first");
        }
        uint32 dc = SpellId(ai, "demonic circle: summon");
        if (!dc || !bot->HasSpell(dc))
            return false;
        GameObject* circle = bot->GetGameObject(SPELL_DEMONIC_CIRCLE);
        if (circle && bot->HasAura(SPELL_DEMONIC_CIRCLE) && bot->IsWithinDistInMap(circle, CIRCLE_MAX_YD))
            return false;
        s.nextCircle = now + (countdown ? 1000 : CIRCLE_RETRY_MS);
        if (!DryCastSelf(bot, dc))
            return false;
        ++circlesPlaced;
        Note(bot, Acore::StringFormat("SETUP Demonic Circle: Summon ({})", circle ? "old one out of range" : "none down"));
        return true;
    }

    struct MainForm { ShapeshiftForm form; uint32 spell; char const* name; };
    MainForm DruidMainForm(Player* bot, PlayerbotAI* ai, bool feral)
    {
        if (!feral && AiFactory::GetPlayerSpecTab(bot) == DRUID_TAB_RESTORATION && bot->HasSpell(33891))
            return { FORM_TREE, 33891u, "tree" };
        return feral ? MainForm{ FORM_CAT, SpellId(ai, "cat form"), "cat" } : MainForm{ FORM_MOONKIN, SpellId(ai, "moonkin form"), "moonkin" };
    }

    constexpr float  RESTO_BEAR_HP_BURST = 60.f;
    constexpr float  RESTO_BEAR_HP_MELEE = 35.f;
    constexpr float  FERAL_BEAR_HP_BURST = 50.f;
    constexpr float  FERAL_BEAR_HP_PRESS = 30.f;
    constexpr float  RESTO_BEAR_NS_HP = 25.f;
    constexpr uint32 RESTO_BEAR_MIN_MS = 4500, RESTO_BEAR_MAX_MS = 6500;

    bool PhysicalAttacker(Unit* t)
    {
        switch (t->getClass())
        {
            case CLASS_WARRIOR: case CLASS_ROGUE: case CLASS_HUNTER: case CLASS_DEATH_KNIGHT: return true;
            case CLASS_DRUID: return t->IsPlayer() && AiFactory::GetPlayerSpecTab(t->ToPlayer()) == DRUID_TAB_FERAL;
            case CLASS_SHAMAN: return t->IsPlayer() && AiFactory::GetPlayerSpecTab(t->ToPlayer()) == 1;
            case CLASS_PALADIN: return t->IsPlayer() && AiFactory::GetPlayerSpecTab(t->ToPlayer()) == 2;
            default: return false;
        }
    }

    bool RestoNsHeal(Player* bot, PlayerbotAI* ai, float hp)
    {
        if (hp >= RESTO_BEAR_NS_HP || AiFactory::GetPlayerSpecTab(bot) != DRUID_TAB_RESTORATION)
            return false;
        uint32 ns = SpellId(ai, "nature's swiftness");
        return ns && bot->HasSpell(ns) && !bot->GetSpellHistory()->HasCooldown(ns);
    }

    bool RestoBearPanic(Player* bot, PlayerbotAI* ai, Unit* t, float hp, bool bursted, bool meleeOn)
    {
        if (!PhysicalAttacker(t) || Controlled(t) || RestoNsHeal(bot, ai, hp))
            return false;
        if (!((bursted && hp < RESTO_BEAR_HP_BURST) || (meleeOn && hp < RESTO_BEAR_HP_MELEE)))
            return false;
        if (bot->GetPower(POWER_MANA) < bot->GetMaxPower(POWER_MANA) / 10)
            return false;   // no mana for the shift back
        if (bot->HasUnitState(UNIT_STATE_STUNNED) || bot->HasAuraType(SPELL_AURA_MOD_STUN))
            return false;   // the shift is refused anyway
        if (Group* g = bot->GetGroup())
            for (GroupReference* r = g->GetFirstMember(); r; r = r->next())
                if (Player* m = r->GetSource(); m && m != bot && m->IsAlive() && m->IsInMap(bot) && bot->GetDistance(m) < 40.f && m->GetHealthPct() < hp)
                    return false;
        return true;
    }

    // the early exits of a Restoration bear panic (true = leave now): the pressure is off (the attacker is controlled, immune, out of
    // reach or no longer on it), or health is low enough that only an instant heal helps (Nature's Swiftness ready). The
    // time cap and the healed-up mark are in DruidForms. Feral and other druids keep their own rules.
    bool RestoBearLeave(Player* bot, PlayerbotAI* ai, Unit* t, float hp, bool feral)
    {
        bool resto = !feral && AiFactory::GetPlayerSpecTab(bot) == DRUID_TAB_RESTORATION;
        if (!t->IsPlayer() || (!resto && !feral))
            return false;   // every bear soak against a creature keeps the old rule
        if (Controlled(t) || ImmuneTarget(bot, t) || bot->GetDistance(t) > 40.f)
            return true;
        return resto && RestoNsHeal(bot, ai, hp);
    }

    int RestoBearNsStep(Player* bot, PlayerbotAI* ai, float hp, bool feral)
    {
        ShapeshiftForm f = bot->GetShapeshiftForm();
        if (feral || (f != FORM_BEAR && f != FORM_DIREBEAR) || !RestoNsHeal(bot, ai, hp))
            return 0;
        uint32 ht = SpellId(ai, "healing touch");
        SpellInfo const* hi = ht ? sSpellMgr->GetSpellInfo(ht) : nullptr;
        if (!hi || !bot->HasSpell(ht))
            return 0;
        if (Controlled(bot) || Silenced(bot) || bot->GetSpellHistory()->HasCooldown(ht)
            || int32(bot->GetPower(POWER_MANA)) < hi->CalcPowerCost(bot, hi->GetSchoolMask()))
            return 2;
        return bot->GetSpellHistory()->HasGlobalCooldown(hi) ? 1 : 3;
    }

    // Balance: low, alone and left in peace for a moment, so healing out of the form pays
    bool MoonkinHealDue(Player* bot, PlayerbotAI* ai, St& s, Unit* t)
    {
        if (AiFactory::GetPlayerSpecTab(bot) != DRUID_TAB_BALANCE || NowMs() < s.nextSelfHeal || Silenced(bot) || HealerNear(bot))
            return false;
        float const hp = bot->GetHealthPct();
        if (!(hp < MK_SELFHEAL_HP && FoeRespite(bot, t)) && !(hp < MK_SELFHEAL_DONE_HP && t->IsPlayer() && ImmuneLeftMs(bot, t) >= 4000))
            return false;
        uint32 rj = SpellId(ai, "rejuvenation");
        return rj && bot->HasSpell(rj) && bot->GetPower(POWER_MANA) >= bot->GetMaxPower(POWER_MANA) / 20;
    }

    void StartMoonkinHeal(Player* bot, PlayerbotAI* ai, St& s)
    {
        ReactedScope planned;   // it was left in peace: nothing to react to
        CastSelf(bot, SpellId(ai, "barkskin"));   // off the global cooldown, usable in every form
        DropForm(bot, __LINE__);
        s.formMode = 5;
        s.formUntil = NowMs() + MK_SELFHEAL_MS;
        Note(bot, Acore::StringFormat("SELFHEAL leave the form to heal (hp {}%, no healer)", uint32(bot->GetHealthPct())));
        Pause(ai, 800);
    }

    void BackToMainForm(Player* bot, PlayerbotAI* ai, St& s, Unit* t, bool feral, char const* why)
    {
        s.formMode = 0;
        if (MoonkinHealDue(bot, ai, s, t))
        {
            StartMoonkinHeal(bot, ai, s);
            return;
        }
        MainForm mf = DruidMainForm(bot, ai, feral);
        uint32 back = mf.spell;
        bool has = back && bot->HasSpell(back);
        ShapeshiftForm want = mf.form;
        // Taking the old form off before looking at the global cooldown would leave the druid 1-1.5 s in
        // caster form in the middle of an attack. So it keeps the old form until the new one can be cast (the retry step does that).
        if (has && bot->GetShapeshiftForm() != want && bot->GetShapeshiftForm() != FORM_NONE)
            if (SpellInfo const* bi = sSpellMgr->GetSpellInfo(back); bi && bot->GetSpellHistory()->HasGlobalCooldown(bi))
            {
                s.formMode = 4;
                s.formUntil = NowMs() + 4000;
                HandOver(bot, ai, t);
                return;
            }
        if (bot->GetShapeshiftForm() != want)
            DropForm(bot, __LINE__);
        SpellCastResult r = has && bot->GetShapeshiftForm() != want ? bot->CastSpell(bot, back, false) : SPELL_FAILED_DONT_REPORT;
        bool ok = r == SPELL_CAST_OK || bot->GetShapeshiftForm() == want;
        if (has && !ok)
        {
            // the moonkin can end up in caster form. Try again on the next ticks (global cooldown, mana) for up to 4 s.
            s.formMode = 4;
            s.formUntil = NowMs() + 4000;
        }
        Note(bot, Acore::StringFormat("FORM back to {} ({}; hp {}%{})", ok ? mf.name : "caster", why, uint32(bot->GetHealthPct()),
            has && !ok ? Acore::StringFormat(", cast result {}, will retry", uint32(r)) : ""));
        HandOver(bot, ai, t);
    }

    // true when it acted (the kit stops for this tick)
    bool DruidForms(Player* bot, PlayerbotAI* ai, St& s, Unit* t, float hp, bool bursted, bool meleeOn)
    {
        uint64 now = NowMs();
        ShapeshiftForm f = bot->GetShapeshiftForm();
        bool bear = f == FORM_BEAR || f == FORM_DIREBEAR;
        bool feral = AiFactory::GetPlayerSpecTab(bot) == DRUID_TAB_FERAL;
        if (s.wasTree && f != FORM_TREE)
        {
            Spell* cur = bot->GetCurrentSpell(CURRENT_GENERIC_SPELL);
            uint64 lc = LastOwnCast(bot);
            Note(bot, Acore::StringFormat("FORM Tree of Life lost: now form {}, form mode {}, casting {}, {:.1f} s since the last own cast, hp {}%",
                uint32(f), uint32(s.formMode), cur ? cur->GetSpellInfo()->SpellName[0] : "nothing", lc && now >= lc ? (now - lc) / 1000.f : -1.f, uint32(hp)));
            // the way back below goes past the out window of the leave (TREE_OUT_MS): it took the form again in the same tick
            if (f == FORM_NONE && hp >= HealHp(bot, StyleOf(bot)))
                s.nextTree = std::max(s.nextTree, now + 2500);
        }
        s.wasTree = f == FORM_TREE;
        if (!feral && f == FORM_NONE && !s.formMode && now >= s.nextTree && t->IsPlayer() && bot->HasSpell(33891)
            && AiFactory::GetPlayerSpecTab(bot) == DRUID_TAB_RESTORATION && !bot->IsNonMeleeSpellCast(false, true, true) && !RestoDruidAttacks(bot, t))
        {
            s.nextTree = now + 3000;
            if (CastSelf(bot, 33891))
            {
                Note(bot, Acore::StringFormat("FORM Tree of Life (main form; hp {}%)", uint32(hp)));
                return true;
            }
        }
        // holding bear: until healed up, the pressure is off, or 6-10 s; the kit meanwhile casts Frenzied Regeneration / Barkskin / Bash
        if (s.formMode == 1)
        {
            if (!bear)
                s.formMode = 0;
            else if (now < s.formUntil && hp < 65.f && !RestoBearLeave(bot, ai, t, hp, feral))
            {
                Pause(ai, 700);   // keep the playerbots engine from shifting straight back
                if (bot->GetVictim() != t)
                    bot->Attack(t, true);
                return false;
            }
            else if (int ns = RestoBearNsStep(bot, ai, hp, feral))
            {
                if (ns < 3)
                {
                    Pause(ai, 700);
                    if (bot->GetVictim() != t)
                        bot->Attack(t, true);
                    return ns == 1;   // stunned or silenced: the kit still runs (Barkskin)
                }
                s.nextForm = now + urand(12000, 20000);
                DropForm(bot, __LINE__);
                if (bot->CastSpell(bot, SpellId(ai, "nature's swiftness"), false) == SPELL_CAST_OK
                    && bot->CastSpell(bot, SpellId(ai, "healing touch"), false) == SPELL_CAST_OK)
                    Note(bot, "HEAL Nature's Swiftness + Healing Touch out of bear form");
                s.formMode = 4;   // Tree of Life once the global cooldown is free
                s.formUntil = now + 4000;
                HandOver(bot, ai, t);
                return true;
            }
            else
            {
                s.nextForm = now + urand(12000, 20000);
                BackToMainForm(bot, ai, s, t, feral, hp >= 65.f ? "healed up" : (!feral && AiFactory::GetPlayerSpecTab(bot) == DRUID_TAB_RESTORATION && now < s.formUntil) ? "Resto bear panic over" : "bear time over");
                return true;
            }
        }
        // kiting in Travel/Cat Form, or a caster-form heal on a Predatory Swiftness proc: back to the main form when done
        if ((s.formMode == 2 || s.formMode == 3) && now >= s.formUntil)
        {
            BackToMainForm(bot, ai, s, t, feral, s.formMode == 2 ? "kite over" : "healed");
            return true;
        }
        if (s.formMode == 4)
        {
            MainForm mf = DruidMainForm(bot, ai, feral);   // Tree of Life for Restoration, as in BackToMainForm
            if (f == mf.form)
                s.formMode = 0;
            else if (RestoBearNsStep(bot, ai, hp, feral))
            {
                s.formMode = 1;
                s.formUntil = 0;
                Pause(ai, 700);
                return true;
            }
            else if (!bot->IsNonMeleeSpellCast(false, false, true))
            {
                if (f != FORM_NONE)
                    if (SpellInfo const* mi = mf.spell ? sSpellMgr->GetSpellInfo(mf.spell) : nullptr; mi && bot->HasSpell(mf.spell)
                        && !bot->GetSpellHistory()->HasCooldown(mf.spell) && !bot->GetSpellHistory()->HasGlobalCooldown(mi)
                        && int32(bot->GetPower(POWER_MANA)) >= mi->CalcPowerCost(bot, mi->GetSchoolMask()))
                        DropForm(bot, __LINE__);
                if (bot->GetShapeshiftForm() == FORM_NONE && CastSelf(bot, mf.spell))
                {
                    s.formMode = 0;
                    Note(bot, Acore::StringFormat("FORM back to {} (retry)", mf.name));
                    return true;
                }
            }
            if (now >= s.formUntil)
                s.formMode = 0;
            return false;
        }
        // Moonkin Form blocks heals: out of
        // Moonkin, Rejuvenation + Regrowth (+ Nourish with a HoT up) until MK_SELFHEAL_DONE_HP, then back
        if (s.formMode == 5)
        {
            if (bot->IsNonMeleeSpellCast(false, false, true))
                return true;
            if (hp >= MK_SELFHEAL_DONE_HP || now >= s.formUntil)
            {
                s.nextSelfHeal = now + SELFHEAL_AGAIN_MS;
                BackToMainForm(bot, ai, s, t, false, hp >= MK_SELFHEAL_DONE_HP ? "healed" : "heal time over");
                return true;
            }
            if (!FoeRespite(bot, t))
            {
                s.nextSelfHeal = now + SELFHEAL_AGAIN_MS;
                BackToMainForm(bot, ai, s, t, false, "under pressure again");
                return true;
            }
            Pause(ai, 800);
            if (bot->GetShapeshiftForm() == FORM_MOONKIN)
            {
                DropForm(bot, __LINE__);
                Hit(bot, R_MK_REDROP);
            }
            uint32 rj = SpellId(ai, "rejuvenation"), rg = SpellId(ai, "regrowth");
            bool rjOn = rj && bot->HasAura(rj, bot->GetGUID()), rgOn = rg && bot->HasAura(rg, bot->GetGUID());
            for (uint32 id : { rjOn ? 0u : rj, rgOn ? 0u : rg, rjOn || rgOn ? SpellId(ai, "nourish") : 0u })
                if (DryCastSelf(bot, id))
                {
                    ++moonkinHeals;
                    Note(bot, Acore::StringFormat("SELFHEAL {} out of Moonkin Form (hp {}%)", sSpellMgr->GetSpellInfo(id)->SpellName[0], uint32(hp)));
                    return true;
                }
            return true;   // global cooldown or no mana: wait (the timer ends it)
        }
        if (s.formMode == 6)
        {
            if (!bear || now >= s.formUntil)
            {
                BackToMainForm(bot, ai, s, t, true, "heal not stopped");
                return true;
            }
            Spell* hc = t->GetCurrentSpell(CURRENT_GENERIC_SPELL);
            if (!hc || hc->getState() != SPELL_STATE_PREPARING)
            {
                BackToMainForm(bot, ai, s, t, true, "no cast left to stop");
                return true;
            }
            uint32 bash = SpellId(ai, "bash");
            if (bash && Ready(bot, bash) && bot->IsWithinMeleeRange(t) && !ImmuneTarget(bot, t))
            {
                FaceNow(bot, t);
                if (bot->CastSpell(t, bash, false) == SPELL_CAST_OK)
                {
                    Note(bot, Acore::StringFormat("STUN Bash (stop {}'s heal)", t->GetName()));
                    BackToMainForm(bot, ai, s, t, true, "heal stopped");
                    return true;
                }
            }
            Pause(ai, 400);
            return true;
        }
        if (s.formMode)
            return false;
        // Balance, low and pressed: Barkskin, which every form can use, and it fights on
        if (!feral && f == FORM_MOONKIN && hp < MK_SELFHEAL_HP && t->GetVictim() == bot && !FoeRespite(bot, t))
            CastSelf(bot, SpellId(ai, "barkskin"));
        // Balance: drop Moonkin Form to heal when low, alone and left in peace for a moment
        if (f == FORM_MOONKIN && !bot->IsNonMeleeSpellCast(false, false, true) && MoonkinHealDue(bot, ai, s, t))
        {
            StartMoonkinHeal(bot, ai, s);
            return true;
        }
        if (feral && f == FORM_CAT && !Stealthed(bot) && !s.formMode && t->IsPlayer() && !bot->HasAura(69369) && hp >= 35.f && !Controlled(t)
            && !ImmuneTarget(bot, t) && !bot->IsNonMeleeSpellCast(false, true, true) && bot->IsWithinLOSInMap(t))
        {
            Spell* hc = t->GetCurrentSpell(CURRENT_GENERIC_SPELL);
            if (hc && hc->getState() == SPELL_STATE_PREPARING && hc->GetSpellInfo()->HasEffect(SPELL_EFFECT_HEAL) && CastNoticed(bot, t, hc)
                && !(bot->GetComboPoints(t) >= 5 && t->GetHealthPct() < FB_KILL_HP))   // the kill is in reach: stay and bite
            {
                int32 left = hc->GetCastTimeRemaining();
                uint32 maim = SpellId(ai, "maim"), charge = SpellId(ai, "feral charge - bear"), bash = SpellId(ai, "bash");
                uint32 bearId = SpellId(ai, "dire bear form");
                SpellInfo const* bi = bearId ? sSpellMgr->GetSpellInfo(bearId) : nullptr;
                bool maimReady = maim && Ready(bot, maim) && bot->GetComboPoints(t) >= 3 && bot->GetPower(POWER_ENERGY) >= 35
                    && bot->IsWithinMeleeRange(t);
                float d = bot->GetExactDist(t);
                bool byCharge = charge && bot->HasSpell(charge) && !bot->GetSpellHistory()->HasCooldown(charge) && !bot->IsWithinMeleeRange(t)
                    && d >= 8.f && d <= 25.f && left > 400;
                bool byBash = bash && bot->HasSpell(bash) && !bot->GetSpellHistory()->HasCooldown(bash) && bot->IsWithinMeleeRange(t) && left > 1700;
                if (!maimReady && (byCharge || byBash) && bi && bot->HasSpell(bearId) && !bot->GetSpellHistory()->HasGlobalCooldown(bi)
                    && int32(bot->GetPower(POWER_MANA)) >= 2 * bi->CalcPowerCost(bot, bi->GetSchoolMask()))   // there and back
                {
                    DropForm(bot, __LINE__);
                    if (bot->CastSpell(bot, bearId, false) == SPELL_CAST_OK)
                    {
                        s.formMode = 6;
                        s.formUntil = now + 3500;
                        Note(bot, Acore::StringFormat("FORM bear to stop {} ({} casting {})", byCharge ? "with Feral Charge" : "with Bash",
                            t->GetName(), hc->GetSpellInfo()->SpellName[0]));
                        if (byCharge)
                        {
                            FaceNow(bot, t);
                            if (bot->CastSpell(t, charge, false) == SPELL_CAST_OK)
                            {
                                Note(bot, Acore::StringFormat("MOVE Feral Charge - Bear ({:.0f} yd, stops the heal)", d));
                                BackToMainForm(bot, ai, s, t, true, "heal stopped");   // keeps bear until Cat Form can be cast
                            }
                        }
                        return true;
                    }
                    if (uint32 cat = SpellId(ai, "cat form"))
                        bot->CastSpell(bot, cat, false);
                }
            }
        }
        bool swiftProc = bot->HasAura(69369);
        uint32 nsId = 0;
        if (feral && f == FORM_CAT && !swiftProc)
            if (uint32 n = SpellId(ai, "nature's swiftness"); n && bot->HasSpell(n) && !bot->GetSpellHistory()->HasCooldown(n))
                nsId = n;
        if (feral && f == FORM_CAT && (swiftProc || nsId) && !bot->HasUnitFlag(UNIT_FLAG_SILENCED))
        {
            Spell* tc = t->IsPlayer() ? t->GetCurrentSpell(CURRENT_GENERIC_SPELL) : nullptr;
            bool heal = hp < (swiftProc ? 55.f : NS_FERAL_HEAL_HP) && !(bot->GetComboPoints(t) >= 5 && t->GetHealthPct() < FB_KILL_HP);
            bool stop = !heal && swiftProc && tc && tc->getState() == SPELL_STATE_PREPARING && tc->GetCastTimeRemaining() > 500 && CastNoticed(bot, t, tc)
                        && !Controlled(t) && !ImmuneTarget(bot, t) && bot->GetDistance(t) < 20.f && bot->IsWithinLOSInMap(t);
            uint32 id = heal ? SpellId(ai, "healing touch") : stop ? SpellId(ai, "cyclone") : 0;
            SpellInfo const* psi = id ? sSpellMgr->GetSpellInfo(id) : nullptr;
            if (psi && nsId && psi->CalcPowerCost(bot, psi->GetSchoolMask()) > int32(bot->GetPower(POWER_MANA)))
                psi = nullptr;   // no mana for the heal - keep NS and Cat Form
            if (psi && bot->HasSpell(id) && !bot->GetSpellHistory()->HasCooldown(id) && !bot->HasPlayerFlag(PLAYER_ALLOW_ONLY_ABILITY))
            {
                if (bot->GetSpellHistory()->HasGlobalCooldown(psi) || bot->IsNonMeleeSpellCast(false, true, true))
                {
                    Pause(ai, 400);   // no new cat ability: let the global cooldown run out
                    Hit(bot, R_SWIFT_WAIT);
                    return true;
                }
                DropForm(bot, __LINE__);
                Unit* at = heal ? static_cast<Unit*>(bot) : t;
                if (!heal)
                    FaceNow(bot, t);
                SpellCastResult res = nsId ? bot->CastSpell(bot, nsId, false) : SPELL_CAST_OK;   // Nature's Swiftness first
                if (res == SPELL_CAST_OK)
                    res = bot->CastSpell(at, id, false);
                if (res == SPELL_CAST_OK)
                {
                    s.formMode = 3;
                    s.formUntil = now + 1600;
                    Pause(ai, 1200);   // or the stock cat trigger shifts back before the cast is out
                    if (heal)
                    {
                        ++swiftHeals;
                        Note(bot, Acore::StringFormat("FORM instant Healing Touch on {} (hp {}%)", nsId ? "Nature's Swiftness" : "Predatory Swiftness", uint32(hp)));
                    }
                    else
                    {
                        Hit(bot, R_SWIFT_CYCLONE);
                        Note(bot, Acore::StringFormat("FORM instant Cyclone on {} ({} casting {})", nsId ? "Nature's Swiftness" : "Predatory Swiftness", t->GetName(), tc->GetSpellInfo()->SpellName[0]));
                    }
                    return true;
                }
                Hit(bot, R_SWIFT_FAIL);
                if (nsId && bot->HasAura(nsId))
                    bot->RemoveAurasDueToSpell(nsId);
                Note(bot, Acore::StringFormat("FORM {}: {} failed (cast result {}), back to cat", nsId ? "Nature's Swiftness" : "Predatory Swiftness", psi->SpellName[0], uint32(res)));
                if (uint32 cat = SpellId(ai, "cat form"))
                    bot->CastSpell(bot, cat, false);
                s.nextForm = now + 3000;
            }
        }
        if (now < s.nextForm || bear)
            return false;
        bool resto = !feral && AiFactory::GetPlayerSpecTab(bot) == DRUID_TAB_RESTORATION;
        bool feralPvp = feral && t->IsPlayer() && ((bursted && hp < FERAL_BEAR_HP_BURST) || (hp < FERAL_BEAR_HP_PRESS && t->GetVictim() == bot))
                        && bot->GetPower(POWER_MANA) >= bot->GetMaxPower(POWER_MANA) / 10 && !bot->HasAuraType(SPELL_AURA_MOD_STUN) && !Controlled(t);
        bool soak = feral ? feralPvp || (!t->IsPlayer() && ((bursted && hp < 60.f) || (hp < 35.f && t->GetVictim() == bot)))
                          : !t->IsPlayer() && meleeOn && (bursted || hp < 45.f)
                            && !resto;
        if (resto && !soak && t->IsPlayer() && RestoBearPanic(bot, ai, t, hp, bursted, meleeOn))
            soak = true;
        if (soak && !DefenseWaits(bot) && urand(0, 99) < 80)
        {
            CastSelf(bot, SpellId(ai, "barkskin"));   // usable in every form, off the global cooldown
            uint32 db = SpellId(ai, "dire bear form");
            if (!db || !bot->HasSpell(db))
                db = SpellId(ai, "bear form");
            SpellInfo const* dbi = db ? sSpellMgr->GetSpellInfo(db) : nullptr;
            if (!dbi || bot->IsNonMeleeSpellCast(false, true, true) || bot->GetSpellHistory()->HasGlobalCooldown(dbi) || bot->GetSpellHistory()->HasCooldown(db)
                || dbi->CalcPowerCost(bot, dbi->GetSchoolMask()) > int32(bot->GetPower(POWER_MANA)))
                db = 0;
            else
                s.nextForm = now + 3000;
            if (db && bot->HasSpell(db))
            {
                DropForm(bot, __LINE__);
                if (bot->CastSpell(bot, db, false) == SPELL_CAST_OK)
                {
                    ++bearShifts;
                    s.formMode = 1;
                    s.formUntil = now + ((resto || (feral && t->IsPlayer())) ? urand(RESTO_BEAR_MIN_MS, RESTO_BEAR_MAX_MS) : urand(6000, 10000));
                    Note(bot, Acore::StringFormat("FORM bear to soak ({}; hp {}%, lost {}% in 3 s)", resto ? "Resto physical-burst panic" : (feral && t->IsPlayer()) ? "Feral bear panic" : bursted ? "bursted" : "low", uint32(hp), int32(HpDrop(bot, s))));
                    if (feral)
                        CastSelf(bot, SpellId(ai, "survival instincts"));
                    Pause(ai, 700);
                    bot->Attack(t, true);
                    return true;
                }
            }
        }
        if (!feral && f != FORM_TREE && meleeOn && (CanBeOutrun(t) || Controlled(t)) && t->GetHealthPct() >= 20.f && (Snared(bot) || hp < 70.f) && !BreakTooFast(bot, false)
            && urand(0, 99) < 60)
        {
            uint32 tf = SpellId(ai, "travel form"), cat = SpellId(ai, "cat form");
            auto shiftOk = [&](uint32 id)
            {
                SpellInfo const* si = id && bot->HasSpell(id) ? sSpellMgr->GetSpellInfo(id) : nullptr;
                return si && !bot->IsNonMeleeSpellCast(false, true, true) && !bot->GetSpellHistory()->HasGlobalCooldown(si) && !bot->GetSpellHistory()->HasCooldown(id)
                       && si->CalcPowerCost(bot, si->GetSchoolMask()) <= int32(bot->GetPower(POWER_MANA));
            };
            if (!shiftOk(tf) && !shiftOk(cat))
                return false;
            // the Nature's Grasp that was cast here first takes the global cooldown by construction (it would fail the shift checked above),
            // so it is left to the stock rotation, which casts it on its own.
            s.nextForm = now + urand(10000, 16000);
            DropForm(bot, __LINE__);
            bool travel = shiftOk(tf) && bot->CastSpell(bot, tf, false) == SPELL_CAST_OK;
            if (travel || (shiftOk(cat) && bot->CastSpell(bot, cat, false) == SPELL_CAST_OK))
            {
                if (!travel)
                    CastSelf(bot, SpellId(ai, "dash"));
                bot->AttackStop();
                WalkAway(bot, t, frand(18.f, 25.f));
                Pause(ai, 2600);
                ++formKites;
                s.formMode = 2;
                s.kiteUntil = s.formUntil = now + 2500;
                Note(bot, Acore::StringFormat("FORM {} away from {} (hp {}%{})", travel ? "Travel Form" : "Cat Form + Dash", t->GetName(), uint32(hp), Snared(bot) ? ", was slowed" : ""));
                return true;
            }
        }
        return false;
    }

    bool HunterFeign(Player* bot, PlayerbotAI* ai, St& /*s*/, uint32 left, char const* what)
    {
        uint32 fd = SpellId(ai, "feign death");
        if (!fd || left < 300 || !bot->HasSpell(fd) || bot->HasAura(5384) || Controlled(bot) || !CastSelf(bot, fd))
            return false;
        Hit(bot, R_HUNTER_FEIGN);
        Note(bot, Acore::StringFormat("DEFENSIVE Feign Death: {} at it ({} ms left)", what, left));
        return true;
    }
    // Flare at the hunter's feet on cooldown against a rogue or druid opponent (WT-MM / WT-SV: "constantly"); a stealth class that vanishes or prowls inside
    // 10 yd is revealed. Costs a global cooldown every 20 s: accepted as the guides' own advice. Not while casting, moving or controlled.
    bool HunterFlare(Player* bot, PlayerbotAI* ai, St& s, Unit* t, uint64 now)
    {
        if (now < s.nextFlare || !t->IsPlayer() || (t->getClass() != CLASS_ROGUE && t->getClass() != CLASS_DRUID) || bot->GetDistance(t) > 30.f)
            return false;
        uint32 fl = SpellId(ai, "flare");
        SpellInfo const* si = fl ? sSpellMgr->GetSpellInfo(fl) : nullptr;
        if (!si || !bot->HasSpell(fl) || !Ready(bot, fl) || Controlled(bot) || bot->IsNonMeleeSpellCast(false, false, true) || bot->isMoving())
            return false;
        s.nextFlare = now + 1500;   // a refused try is not repeated every tick
        if (DryCast(bot, si, bot, true) != SPELL_CAST_OK
            || bot->CastSpell(bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ(), fl, false) != SPELL_CAST_OK)
            return false;
        s.nextFlare = now + 20000;
        Hit(bot, R_HUNTER_FLARE);
        Note(bot, Acore::StringFormat("DEFENSIVE Flare at its feet against {}", t->GetName()));
        return true;
    }

    static constexpr uint64 OPENER_WINDOW_MS = 8000, IMP_PIN_MS = 12000;
    bool HunterOpener(Player* bot, PlayerbotAI* ai, St& s, Unit* t, uint64 now)
    {
        if (!cfg.hunterOpeners || !t->IsPlayer() || !bot->IsValidAttackTarget(t) || Controlled(bot))
            return false;
        Player* tp = t->ToPlayer();
        if (s.openerFor != t->GetGUID() || now - s.openerSeen > 20000)
        {
            s.openerFor = t->GetGUID();
            s.openerAt = now;
            s.openerWyvern = s.openerSilence = s.openerTrap = s.openerImp = false;
        }
        s.openerSeen = now;
        if (now - s.openerAt > OPENER_WINDOW_MS)
            return false;
        float d = bot->GetDistance(t);
        if (bot->IsNonMeleeSpellCast(false, false, true) || bot->isMoving() || ImmuneTarget(bot, t))
            return false;
        auto wyvernPays = [&]()
        {
            int32 lean = -5;
            lean += CastNoticed(bot, t, CurrentCast(t)) ? 30 : 0;
            lean += PowerUp(tp) ? 15 : 0;
            lean += bot->GetHealthPct() < 60.f ? 15 : 0;
            return Judges(bot, CH_WYVERN, lean);
        };
        if (tp->getClass() == CLASS_WARLOCK && !s.openerWyvern && d <= 30.f && !Controlled(t) && wyvernPays())
            if (uint32 id = SpellId(ai, "wyvern sting"); id && bot->HasSpell(id) && Ready(bot, id))
                if (SpellInfo const* si = sSpellMgr->GetSpellInfo(id))
                {
                    s.openerWyvern = true;
                    FaceNow(bot, t);
                    if (DryCast(bot, si, t, false) == SPELL_CAST_OK && bot->CastSpell(t, id, false) == SPELL_CAST_OK)
                    {
                        Hit(bot, R_HUNTER_OPENER);
                        Note(bot, Acore::StringFormat("OPENER Wyvern Sting on the warlock {}", t->GetName()));
                        return true;
                    }
                }
        // shadow priest: Silencing Shot
        if (tp->getClass() == CLASS_PRIEST && (tp->HasAura(15473) || tp->GetMostPointsTalentTree() == 2) &&   // Shadowform (15473) is visible to a player; the tree test is the fallback
            !s.openerSilence && d >= 5.f && d <= 35.f
            && !tp->HasAuraType(SPELL_AURA_MOD_SILENCE))
            if (uint32 id = SpellId(ai, "silencing shot"); id && bot->HasSpell(id) && Ready(bot, id))
                if (SpellInfo const* si = sSpellMgr->GetSpellInfo(id))
                {
                    s.openerSilence = true;
                    FaceNow(bot, t);
                    if (DryCast(bot, si, t, false) == SPELL_CAST_OK && bot->CastSpell(t, id, false) == SPELL_CAST_OK)
                    {
                        Hit(bot, R_HUNTER_OPENER);
                        Note(bot, Acore::StringFormat("OPENER Silencing Shot on the shadow priest {}", t->GetName()));
                        return true;
                    }
                }
        // warrior: Freezing Trap at the hunter's feet before it arrives
        if (tp->getClass() == CLASS_WARRIOR && !s.openerTrap && d > 8.f && d <= 30.f)
            if (uint32 id = SpellId(ai, "freezing trap"); id && bot->HasSpell(id) && Ready(bot, id))
            {
                s.openerTrap = true;
                if (CastSelf(bot, id))
                {
                    Hit(bot, R_HUNTER_OPENER);
                    Note(bot, Acore::StringFormat("OPENER Freezing Trap at its feet against the warrior {}", t->GetName()));
                    return true;
                }
            }
        // warlock imp first
        if (tp->getClass() == CLASS_WARLOCK && !s.impAdd && !s.openerImp)
        {
            Unit* imp = nullptr;
            if (Unit* pu = tp->GetPet(); pu && pu->IsAlive() && pu->GetEntry() == 416 && bot->IsValidAttackTarget(pu) && bot->GetDistance(pu) <= 35.f)
                imp = pu;
            if (imp)
            {
                s.openerImp = true;   // once per fight
                s.impFrom = t->GetGUID();
                s.impAdd = imp->GetGUID();
                s.impUntil = now + IMP_PIN_MS;
                HandOver(bot, ai, imp);
                Hit(bot, R_HUNTER_OPENER);
                Note(bot, Acore::StringFormat("OPENER imp first: onto {} of {}", imp->GetName(), t->GetName()));
                return true;
            }
        }
        return false;
    }

    bool ShamanGhostWolf(Player* bot, PlayerbotAI* ai, St& s, Unit* t)
    {
        constexpr uint32 GHOST_WOLF = 2645, RUN_MS = 3500;
        if (bot->getClass() != CLASS_SHAMAN || PlayerbotAI::IsMelee(bot) || !t || !t->IsPlayer())
            return false;
        if (Group* g = bot->GetGroup(); g && g->GetMembersCount() >= 2 && !bot->HasAura(GHOST_WOLF))
            return false;   // a healer in a group does not leave its group to kite (our choice)
        uint64 now = NowMs();
        float dist = bot->GetDistance(t);
        if (bot->HasAura(GHOST_WOLF))
        {
            if (!s.ghostWalked)
            {
                float walked = WalkAway(bot, t, frand(18.f, 25.f));
                if (walked <= 0.f)
                {
                    bot->RemoveAurasDueToSpell(GHOST_WOLF);
                    s.ghostUntil = 0;
                    s.nextGhost = now + urand(8000, 12000);
                    return true;
                }
                s.ghostWalked = true;
                s.ghostUntil = now + RUN_MS;
                s.nextMove = now + RUN_MS;
                Hit(bot, R_GHOST_WOLF);
                Note(bot, Acore::StringFormat("FORM Ghost Wolf away from {} ({:.0f} yd, hp {}%)", t->GetName(), dist, uint32(bot->GetHealthPct())));
            }
            else if (now >= s.ghostUntil || !bot->isMoving() || dist >= (JukeCastTime(bot, sSpellMgr->GetSpellInfo(GHOST_WOLF)) ? 22.f : 15.f))
            {
                bot->RemoveAurasDueToSpell(GHOST_WOLF);
                s.ghostWalked = false;
                s.ghostUntil = 0;
                s.nextGhost = now + urand(8000, 12000);
                Note(bot, Acore::StringFormat("FORM Ghost Wolf over ({:.0f} yd from {})", dist, t->GetName()));
                return true;
            }
            Pause(ai, 600);
            return true;
        }
        s.ghostWalked = false;
        if (now < s.nextGhost || !bot->HasSpell(GHOST_WOLF) || !Ready(bot, GHOST_WOLF) || !MeleeThreat(t) || Controlled(bot) || Snared(bot)
            || bot->IsNonMeleeSpellCast(false, true, true) || t->GetHealthPct() < 25.f || ImmuneTarget(bot, t)
            || MeleeSlowWanted(bot, t))   // the slow first, then the run
            return false;
        uint32 const castMs = JukeCastTime(bot, sSpellMgr->GetSpellInfo(GHOST_WOLF)), overMs = castMs + RUN_MS;
        bool const instant = castMs == 0;
        if (instant ? (dist >= 10.f || !(CanBeOutrun(t) || Controlled(t))) : (bot->isMoving() || dist < 10.f || !(CanBeOutrun(t) || Controlled(t) || dist >= 15.f)))
            return false;
        if (!(MeleeHitWithin(bot, 6000) || bot->GetHealthPct() < 70.f))
            return false;
        if (!Controlled(t) && (LeapWithin(t, overMs) || ReadyWithin(t->ToPlayer(), { 10308, 49576 }, overMs)))   // Hammer of Justice, Death Grip
        {
            s.nextGhost = now + 1000;
            Note(bot, Acore::StringFormat("FORM no Ghost Wolf: {} can leap, stun or grip within {} ms", t->GetName(), overMs));
            return false;
        }
        if (CastSelf(bot, GHOST_WOLF))
        {
            s.ghostUntil = now + 6000;   // the cast plus the run; the walk starts on the first tick in wolf form
            s.nextGhost = now + 12000;
            Pause(ai, instant ? 200 : 2200);
            return true;
        }
        return false;
    }

    // Ghost Wolf chase (WT-ENH "Ghost Wolf to kite/chase"; IV-ENH keeps targets in range with Frost Shock / Earthbind and the guides' Ghost Wolf
    // for the gap). An Enhancement shaman whose target keeps away from it (a caster or hunter that walks off a melee) shifts into Ghost Wolf
    // when the target is 18+ yd away and moving, and the bot is free: not casting, not rooted/controlled, target hp above 15 %,
    // not immune. In wolf form it chases (MoveChase) and shifts out within 8 yd of the target or after 8 s. Our choice: 18 yd, 8 yd, 8 s, 15 %,
    // 10 s between tries. With Improved Ghost Wolf 2/2 the shift is instant and made while running; with a cast time (no talent) a standing
    // bot starts it and a chasing bot whose gap keeps growing stops first. Not in a group of 2+ (the group's play has its own rules).
    bool ShamanGhostChase(Player* bot, PlayerbotAI* ai, St& s, Unit* t)
    {
        constexpr uint32 GHOST_WOLF = 2645;
        if (bot->getClass() != CLASS_SHAMAN || !PlayerbotAI::IsMelee(bot) || !t || !t->IsPlayer())
            return false;
        if (Group* g = bot->GetGroup(); g && g->GetMembersCount() >= 2 && !bot->HasAura(GHOST_WOLF))
            return false;
        uint64 now = NowMs();
        float dist = bot->GetDistance(t);
        if (bot->HasAura(GHOST_WOLF))
        {
            if (dist <= 8.f || now >= s.ghostUntil || !t->IsAlive())
            {
                bot->RemoveAurasDueToSpell(GHOST_WOLF);
                s.ghostUntil = 0;
                s.nextGhost = now + 10000;
                Note(bot, Acore::StringFormat("FORM Ghost Wolf chase over ({:.0f} yd from {})", dist, t->GetName()));
                return true;
            }
            bot->GetMotionMaster()->MoveChase(t);
            Pause(ai, 400);
            return true;
        }
        bool growing = false;
        if (!s.ghostPrevAt || now - s.ghostPrevAt >= 400)
        {
            growing = s.ghostPrevAt && now - s.ghostPrevAt <= 2000 && dist > s.ghostPrevDist + 1.f;
            s.ghostPrevAt = now;
            s.ghostPrevDist = dist;
        }
        if (now < s.nextGhost || dist < 18.f || !t->isMoving() || t->GetHealthPct() < 15.f || !bot->HasSpell(GHOST_WOLF) || !Ready(bot, GHOST_WOLF)
            || Controlled(bot) || bot->HasAuraType(SPELL_AURA_MOD_ROOT) || bot->IsNonMeleeSpellCast(false, true, true) || ImmuneTarget(bot, t))
            return false;
        bool const instant = JukeCastTime(bot, sSpellMgr->GetSpellInfo(GHOST_WOLF)) == 0;
        if (!instant && bot->isMoving())
        {
            if (!growing)
                return false;
            bot->StopMoving();
            Pause(ai, 250);
            return true;
        }
        if (CastSelf(bot, GHOST_WOLF))
        {
            s.ghostUntil = now + 8000;   // the cast plus the chase
            s.nextGhost = now + 10000;
            Hit(bot, R_GHOST_CHASE);
            Note(bot, Acore::StringFormat("FORM Ghost Wolf to chase {} ({:.0f} yd, moving)", t->GetName(), dist));
            Pause(ai, instant ? 200 : 2200);
            return true;
        }
        return false;
    }

    // Not below the health mark of its heals, a dead totem not again within 10 s (it has 5 health; both our choice), and never in the place of a Mana Tide.
    bool ShamanCleansingTotem(Player* bot, St& s, uint64 now)
    {
        constexpr uint32 CLEANSING_TOTEM = 8170, MANA_TIDE_TOTEM = 16190;
        if (now < s.nextCleansingTotem || bot->GetHealthPct() < HealHp(bot, StyleOf(bot)) || !bot->HasSpell(CLEANSING_TOTEM))
            return false;
        bool dirty = false;
        for (auto const& [id, app] : bot->GetAppliedAuras())
        {
            Aura const* a = app->GetBase();
            uint32 const d = a->GetSpellInfo()->Dispel;
            if (!app->IsPositive() && (d == DISPEL_POISON || d == DISPEL_DISEASE) && a->GetCasterGUID() != bot->GetGUID())
            {
                dirty = true;
                break;
            }
        }
        if (!dirty)
            return false;
        Creature* water = bot->m_SummonSlot[SUMMON_SLOT_TOTEM_WATER] ? bot->GetMap()->GetCreature(bot->m_SummonSlot[SUMMON_SLOT_TOTEM_WATER]) : nullptr;
        if (uint32 const by = water && water->IsAlive() && bot->GetDistance(water) <= 30.f ? water->GetUInt32Value(UNIT_CREATED_BY_SPELL) : 0;
            by == CLEANSING_TOTEM || by == MANA_TIDE_TOTEM)
            return false;
        if (!CastSelf(bot, CLEANSING_TOTEM))
            return false;
        s.nextCleansingTotem = now + 10000;
        Note(bot, "TOTEM Cleansing against a poison or disease");
        return true;
    }

    bool BurstControl(Player* bot, PlayerbotAI* ai, St& s, Unit* t, float hp, bool bursted)
    {
        uint64 const now = NowMs();
        if (!bursted || hp >= 75.f || !t->IsPlayer())
        {
            s.burstActAt = 0;
            return false;
        }
        if (now < s.nextCtrl)
            return false;
        // In a group the control goes on the one who hits the bot: its own target if that is one, then the nearest; the next one when no button reaches
        std::vector<Unit*> by;
        for (Unit* a : bot->getAttackers())
            if (a->IsPlayer() && a->GetVictim() == bot && (a == t || (bot->GetDistance(a) <= 20.f && bot->IsWithinLOSInMap(a))))
                by.push_back(a);
        if (by.empty())
            by.push_back(t);
        std::sort(by.begin(), by.end(), [&](Unit* a, Unit* b) { return a != b && (a == t || (b != t && bot->GetDistance(a) < bot->GetDistance(b))); });
        float const secondsLeft = hp / (HpDrop(bot, s) / 3.f);
        for (Unit* a : by)
        {
            if (Controlled(a) || ImmuneTarget(bot, a))
                continue;
            int32 lean = secondsLeft < 3.f ? 50 : secondsLeft < 5.f ? 30 : secondsLeft < 8.f ? 5 : -30;
            if (now < s.nextDef)   // a defensive button went just now
                lean -= 25;
            if (by.size() > 1)     // the others go on hitting
                lean -= 15;
            if (a->GetHealthPct() < 25.f && a->GetHealthPct() < hp)   // finish it off
                lean -= 45;
            if (!Judges(bot, CH_BURST_CONTROL, lean))
                continue;
            if (!s.burstActAt)
                s.burstActAt = now + ReactMs();
            if (now < s.burstActAt)
                return false;
            bool const rootHelps = !PlayerbotAI::IsMelee(bot) && PlayerbotAI::IsMelee(a->ToPlayer());
            if (!TryKit(bot, ai, s, a, { K_STUN, K_INCAP, K_FEAR }, true, "bursted") && !(rootHelps && TryKit(bot, ai, s, a, { K_ROOT }, true, "bursted")))
                continue;
            s.burstActAt = 0;
            s.nextCtrl = now + 6000;
            Hit(bot, R_BURST_CONTROL);
            return true;
        }
        return false;
    }

    bool Tactics(Player* bot, PlayerbotAI* ai, St& s, Unit* t)
    {
        uint64 now = NowMs();
        float hp = bot->GetHealthPct(), dist = bot->GetDistance(t);
        bool bursted = HpDrop(bot, s) >= 25.f;   // a quarter of its health gone in ~3 s
        bool meleeOn = MeleeThreat(t) && t->GetVictim() == bot && dist < 8.f;
        // a) a CC cast at it that nothing interrupted: Spell Reflection, Grounding Totem, Cloak of Shadows, Anti-Magic Shell, Lichborne
        uint32 left = 0;
        uint32 ccMech = 0;
        if (now >= s.nextAntiCc && CcCastAt(t, bot, left, &ccMech) && left < 1300 && CastNoticed(bot, t, t->GetCurrentSpell(CURRENT_GENERIC_SPELL)))
        {
            ReactedScope reacted;
            s.nextAntiCc = now + 1500;
            s.antiCcMech = ccMech;
            bool antiOk = TryKit(bot, ai, s, t, { K_DEF }, false, "CC cast at it", KF_ANTICAST);
            s.antiCcMech = 0;
            if (antiOk)
            {
                ++antiCc;
                return true;
            }
            if (bot->getClass() == CLASS_HUNTER && HunterFeign(bot, ai, s, left, "a CC cast"))
            {
                ++antiCc;
                return true;
            }
        }
        if (bot->getClass() == CLASS_HUNTER && now >= s.nextAntiCc && BigCastAt(t, bot, left) && left < 1300
            && CastNoticed(bot, t, t->GetCurrentSpell(CURRENT_GENERIC_SPELL)))
        {
            ReactedScope reacted;
            s.nextAntiCc = now + 1500;
            if (HunterFeign(bot, ai, s, left, "a damage cast"))
                return true;
        }
        if (bot->getClass() == CLASS_HUNTER && HunterFlare(bot, ai, s, t, now))
            return true;
        if (bot->getClass() == CLASS_HUNTER && HunterOpener(bot, ai, s, t, now))
            return true;
        if (bot->getClass() == CLASS_DRUID && DruidForms(bot, ai, s, t, hp, bursted, meleeOn))
            return true;
        if (bot->getClass() == CLASS_SHAMAN && (ShamanGhostWolf(bot, ai, s, t) || ShamanGhostChase(bot, ai, s, t)))
            return true;
        // warlock: a Demonic Circle within teleport range (whenever not in melee), the pet back when it died
        if (bot->getClass() == CLASS_WARLOCK && WarlockCircleEscape(bot, ai, s, t, hp, bursted))
            return true;
        if (bot->getClass() == CLASS_WARLOCK && (WarlockCircle(bot, ai, s, meleeOn) || WarlockPetBack(bot, ai, s, meleeOn)))
            return true;
        if (bot->getClass() == CLASS_WARLOCK && !meleeOn && WarlockSoulLink(bot, ai, s))
            return true;
        if (bot->getClass() == CLASS_WARLOCK && WarlockStunFear(bot, ai, s, t))
            return true;
        if (bot->getClass() == CLASS_WARLOCK && WarlockDemonicEmpowerment(bot, ai, s))
            return true;
        if (bot->getClass() == CLASS_WARLOCK && !meleeOn && WarlockCurse(bot, ai, s, t))
            return true;
        if (bot->getClass() == CLASS_WARLOCK && WarlockMeta(bot, ai, s, t))
            return true;
        if (bot->getClass() == CLASS_HUNTER && HunterPetBack(bot, ai, s, meleeOn))
            return true;
        // Shadow priest: drop Shadowform to heal when low, Dispersion spent, alone and not pressed
        if (bot->getClass() == CLASS_PRIEST && (s.selfHeal || AiFactory::GetPlayerSpecTab(bot) == PRIEST_TAB_SHADOW) && ShadowSelfHeal(bot, ai, s, t, hp))
            return true;
        // b) paladin inside Divine Shield: heal up before it runs out
        if (bot->getClass() == CLASS_PALADIN && bot->HasAura(642) && hp < 85.f && now >= s.nextHeal
            && TryKit(bot, ai, s, t, { K_IHEAL, K_HEAL }, false, "inside Divine Shield"))
        {
            s.nextHeal = now + HealWaitMs(bot);
            ++bubbleHeals;
            return true;
        }
        if (bot->getClass() == CLASS_DEATH_KNIGHT && hp < 30.f && !bot->HasSpell(52143) && Ready(bot, 48743) && Ready(bot, 46584)
            && bot->GetPower(POWER_RUNIC_POWER) >= 400 && std::none_of(bot->m_Controlled.begin(), bot->m_Controlled.end(),
                [](Unit* c) { return c && c->IsAlive() && (c->GetEntry() == 26125 || c->GetEntry() == 27829); })
            && !DefenseWaits(bot) && bot->CastSpell(bot, 46584, false) == SPELL_CAST_OK)
        {
            Hit(bot, R_DK_PACT_GHOUL);
            return true;
        }
        if (bot->getClass() == CLASS_DEATH_KNIGHT && (AiFactory::GetPlayerSpecTab(bot) != 0 || IsBloodDpsSpec(bot)) && !AmdwowDuelLabPresence(bot))
        {
            if (!bot->HasAura(48263))
            {
                uint32 players = 0, melee = 0;
                for (Unit* a : bot->getAttackers())
                    if (a && a->IsPlayer() && a->IsAlive())
                    {
                        ++players;
                        uint8 c = a->getClass();
                        melee += c != CLASS_MAGE && c != CLASS_PRIEST && c != CLASS_WARLOCK && bot->IsWithinMeleeRange(a) ? 1 : 0;
                    }
                if (hp < 40.f && (melee || players >= 2) && Ready(bot, 48263) && bot->CastSpell(bot, 48263, false) == SPELL_CAST_OK)
                {
                    Hit(bot, R_DK_FROST_PANIC);
                    Note(bot, Acore::StringFormat("DEFENSIVE Frost Presence (hp {}%)", uint32(hp)));
                    return true;
                }
            }
            else if (hp >= 60.f)
            {
                uint32 back = AiFactory::GetPlayerSpecTab(bot) == 0 || !cfg.unholyPresence ? 48266 : 48265;
                if (Ready(bot, back) && bot->CastSpell(bot, back, false) == SPELL_CAST_OK)
                    return true;
            }
        }
        if (bot->getClass() == CLASS_DEATH_KNIGHT && hp < 40.f && !bot->HasAura(49039) && Ready(bot, 49039) && bot->GetPower(POWER_RUNIC_POWER) >= 400
            && bot->CastSpell(bot, 49039, false) == SPELL_CAST_OK)
        {
            Hit(bot, R_LICHBORNE);
            Note(bot, Acore::StringFormat("DEFENSIVE Lichborne for Death Coil heals (hp {}%)", uint32(hp)));
            return true;
        }
        // c) death knight under Lichborne (undead): Death Coil heals itself
        if (bot->getClass() == CLASS_DEATH_KNIGHT && bot->HasAura(49039) && hp < 60.f && now >= s.nextHeal)
        {
            uint32 dc = SpellId(ai, "death coil");
            if (CastDry(bot, bot, dc))
            {
                s.nextHeal = now + HealWaitMs(bot);
                ++lichHeals;
                Note(bot, Acore::StringFormat("HEAL Death Coil on itself under Lichborne (hp {}%)", uint32(hp)));
                return true;
            }
        }
        // d) magic DoTs eating it: Cloak of Shadows / Anti-Magic Shell before it gets low
        if (now >= s.nextDef && hp < 55.f && (HostileDispels(bot) & (1u << DISPEL_MAGIC)) && !meleeOn
            && TryKit(bot, ai, s, t, { K_DEF }, false, "magic damage on it", KF_ANTICAST | KF_MAGICDMG))
        {
            s.nextDef = now + 4000;
            return true;
        }
        // e) being bursted: a defensive cooldown now, not only once it is low
        if (bursted && hp < 75.f && now >= s.nextDef
            && (TryKit(bot, ai, s, t, { K_DEF }, false, "bursted", meleeOn ? KF_ANTIMELEE : 0) || TryKit(bot, ai, s, t, { K_DEF }, false, "bursted")))
        {
            s.nextDef = now + 4000;
            ++burstDefs;
            return true;
        }
        // f) or it takes the attacker out of the fight for a moment
        return BurstControl(bot, ai, s, t, hp, bursted);
    }

    float FocusScore(Player* bot, Unit* c, std::vector<Player*> const& allies, Unit* cur, bool& healer, bool& peel)
    {
        Player* cp = c->ToPlayer();
        healer = cp && PlayerbotAI::IsHeal(cp, true);
        peel = false;
        float sc = 0.f;
        if (ImmuneTarget(bot, c))
            return -1000.f;
        if (BreaksOnHit(c))
            sc -= 80.f;                                   // our side's Polymorph / Sap / Fear: leave it alone
        if (healer)
            sc += 35.f;
        sc += (100.f - c->GetHealthPct()) * 0.7f;         // low health first
        uint32 on = 0;
        for (Player* a : allies)
        {
            if (a->GetVictim() == c)
                ++on;
            if (c->GetVictim() == a && (PlayerbotAI::IsHeal(a, true) || a->GetHealthPct() < 40.f))
                peel = true;                              // it is on our healer or on a dying teammate
        }
        bool const team = bot->InArena() || bot->InBattleground();
        sc += std::min<uint32>(on, team ? 5 : 2) * 10.f;  // focus fire; in the open world they are strangers, no team that calls a target
        if (c != cur && AmdwowTooCrowded(bot, c))
            sc -= 100.f;                                  // enough of us are on it: somebody else
        else if (!(cur && cur->GetVictim() == bot) && AmdwowFriendNeedsHelp(bot, c))
            sc += 25.f;                                   // two or more of them are on one of ours: help there
        if (peel)
            sc += 25.f;
        if (c->GetVictim() == bot)
            sc += 8.f;
        if (c == cur)
            sc += 15.f;                                   // stick with it unless something clearly better turns up
        float d = bot->GetDistance(c);
        sc -= PlayerbotAI::IsMelee(bot) ? std::max(0.f, d - 5.f) * 1.2f : std::max(0.f, d - 30.f) * 2.f;
        if (!bot->IsWithinLOSInMap(c))
            sc -= 40.f;
        return sc;
    }

    struct AllySpell { uint8 cls; char const* name; float hpBelow; bool needMelee; bool needSnare; uint32 blockAura; };
    AllySpell const ALLY_SAVES[] = {
        { CLASS_PALADIN, "hand of protection", 30.f, true, false, 25771 },   // Forbearance
        { CLASS_PALADIN, "hand of sacrifice", 35.f, false, false, 0 },
        { CLASS_PALADIN, "hand of freedom", 70.f, false, true, 0 },
        { CLASS_PALADIN, "divine sacrifice", 40.f, false, false, 0 },
        { CLASS_PRIEST, "pain suppression", 35.f, false, false, 0 },
        { CLASS_PRIEST, "guardian spirit", 25.f, false, false, 0 },
        { CLASS_PRIEST, "power word: shield", 40.f, false, false, 6788 },     // Weakened Soul
        { CLASS_WARRIOR, "intervene", 35.f, false, false, 0 },
        { CLASS_SHAMAN, "earth shield", 40.f, false, false, 0 },
    };

    bool AllySave(Player* bot, PlayerbotAI* ai, St& s, std::vector<Player*> const& allies, std::vector<Player*> const& enemies)
    {
        uint64 now = NowMs();
        if (now < s.nextAllySave)
            return false;
        for (Player* a : allies)
        {
            float d = bot->GetDistance(a);
            if (d > 30.f || !bot->IsWithinLOSInMap(a))
                continue;
            bool hit = false, melee = false;
            for (Player* e : enemies)
                if (e->GetVictim() == a)
                {
                    hit = true;
                    melee |= PlayerbotAI::IsMelee(e) && e->IsWithinMeleeRange(a);
                }
            if (!hit)
                continue;
            for (AllySpell const& as : ALLY_SAVES)
            {
                if (as.cls != bot->getClass() || a->GetHealthPct() >= as.hpBelow || (as.needMelee && !melee) || (as.needSnare && !Snared(a))
                    || (as.blockAura && a->HasAura(as.blockAura)))
                    continue;
                bool intervene = !strcmp(as.name, "intervene");
                if (!strcmp(as.name, "divine sacrifice") && (!bot->IsInSameGroupWith(a) || bot->GetHealthPct() < 50.f))
                    continue;
                // Intervene needs a party/raid member and Defensive Stance (71)
                if (intervene && (d < 8.f || d > 25.f || !bot->IsInSameRaidWith(a) || bot->GetPower(POWER_RAGE) < 100))
                    continue;
                uint32 id = SpellId(ai, as.name);
                if (!id || !Ready(bot, id) || a->HasAura(id))
                    continue;
                if (DefenseWaits(bot))   // for all rows at once, or a small button would go before the big one and take its turn
                    return false;
                if (intervene && bot->GetShapeshiftForm() != FORM_DEFENSIVESTANCE)
                {
                    if (!Ready(bot, 71) || bot->CastSpell(bot, 71, false) != SPELL_CAST_OK)
                        continue;
                    Cov(bot, "note", "STANCE defensive for Intervene");
                }
                if (bot->CastSpell(a, id, false) != SPELL_CAST_OK)
                    continue;
                ++allySaves;
                s.nextAllySave = now + 6000;
                Note(bot, Acore::StringFormat("SAVE {} on {} (hp {}%{})", as.name, a->GetName(), uint32(a->GetHealthPct()), melee ? ", melee on it" : ""));
                return true;
            }
        }
        s.nextAllySave = now + 1000;
        return false;
    }

    // true when it changed target, saved a teammate or sent CC to the enemy healer
    bool Focus(Player* bot, PlayerbotAI* ai, St& s, Unit* cur)
    {
        uint64 now = NowMs();
        if (now < s.nextFocus || bot->duel || bot->IsNonMeleeSpellCast(false, false, true))
            return false;
        s.nextFocus = now + urand(1500, 3000);           // a player's reaction, not every tick
        std::list<Player*> nearOne;
        Acore::AnyPlayerInObjectRangeCheck check(bot, 40.f);
        Acore::PlayerListSearcher<Acore::AnyPlayerInObjectRangeCheck> searcher(bot, nearOne, check);
        Cell::VisitObjects(bot, searcher, 40.f);
        std::vector<Player*> enemies, allies;
        for (Player* p : nearOne)
        {
            if (p == bot || !p->IsAlive() || p->IsGameMaster())
                continue;
            if (bot->IsValidAttackTarget(p) && bot->CanSeeOrDetect(p) && (p->IsInCombat() || p == cur) && PvpAllowed(bot, p))
                enemies.push_back(p);
            else if (bot->IsFriendlyTo(p) && p->IsInCombat())
                allies.push_back(p);
        }
        if (!allies.empty() && AllySave(bot, ai, s, allies, enemies))
            return true;
        // Restoration shaman in a group (arena, battleground, City Battle): Earth Shield on the teammate who is focused (flag carrier
        // first, then the most attackers, melee counted heavier, then the lowest health), renewed when it drops; Water Shield stays
        // on itself. SOURCE: WT-RESTO "Earth Shield at all times" on an ally; IV-RESTO names no target. The pick is our choice.
        if (bot->getClass() == CLASS_SHAMAN && AiFactory::GetPlayerSpecTab(bot) == 2 && bot->GetGroup() && bot->GetGroup()->GetMembersCount() >= 2
            && !RealMaster(bot) && !allies.empty() && !enemies.empty())
            if (uint32 es = KnownRank(bot, 974); es && Ready(bot, es))
            {
                bool have = false;
                Player* pick = nullptr;
                float best = -1e9f;
                for (Player* a : allies)
                {
                    if (!bot->IsInSameGroupWith(a))
                        continue;
                    have = have || OwnEarthShieldOn(bot, a);
                    if (bot->GetDistance(a) > 38.f || !bot->IsWithinLOSInMap(a))
                        continue;
                    float sc = (100.f - a->GetHealthPct()) * 0.1f;
                    if (a->HasAura(23333) || a->HasAura(23335) || a->HasAura(34976))   // Warsong flag (both), Eye of the Storm flag
                        sc += 100.f;
                    for (Player* e : enemies)
                        if (e->GetVictim() == a)
                            sc += PlayerbotAI::IsMelee(e) ? 4.f : 3.f;
                    if (sc > best)
                    {
                        best = sc;
                        pick = a;
                    }
                }
                if (!have && pick && now >= s.nextRestoShield)
                {
                    s.nextRestoShield = now + 2000;
                    if (CastWhy(bot, pick, es, "Earth Shield", s))
                    {
                        Hit(bot, R_RESTO_ES_ALLY);
                        Note(bot, Acore::StringFormat("SHIELD Earth Shield on {} (group fight, none up)", pick->GetName()));
                        return true;
                    }
                }
            }
        if (PlayerbotAI::IsHeal(bot, true))
            return false;                                 // healers heal: target switching is for damage dealers
        if (enemies.size() < 2 && allies.empty())
            return false;                                 // one on one: the kit handles it
        Unit* best = nullptr;
        float bestSc = -1e9f, curSc = -1e9f;
        bool bestHealer = false, bestPeel = false;
        Player* enemyHealer = nullptr;
        for (Player* e : enemies)
        {
            bool h, pl;
            float sc = FocusScore(bot, e, allies, cur, h, pl);
            if (e == cur)
                curSc = sc;
            if (h && (!enemyHealer || bot->GetDistance(e) < bot->GetDistance(enemyHealer)))
                enemyHealer = e;
            if (sc > bestSc)
            {
                bestSc = sc; best = e; bestHealer = h; bestPeel = pl;
            }
        }
        if (best && best != cur && bestSc > curSc + 12.f)
        {
            ++focusSwitches;
            focusHealer += bestHealer;
            focusPeel += bestPeel;
            Note(bot, Acore::StringFormat("FOCUS {} ({}{}hp {}%, score {:.0f} vs {:.0f}; {} enemies, {} teammates)", best->GetName(),
                bestHealer ? "healer, " : "", bestPeel ? "peel, " : "", uint32(best->GetHealthPct()), bestSc, curSc, enemies.size(), allies.size()));
            HandOver(bot, ai, best);
            return true;
        }
        // the kill target is going down and their healer is free: one teammate locks the healer (Polymorph, Fear, Cyclone, Hex, a stun)
        Unit* kill = best ? best : cur;
        if (kill && enemyHealer && enemyHealer != kill && kill->GetHealthPct() < 50.f && !Controlled(enemyHealer) && !ImmuneTarget(bot, enemyHealer)
            && bot->GetDistance(enemyHealer) < 30.f && bot->IsWithinLOSInMap(enemyHealer))
        {
            uint64 key = enemyHealer->GetGUID().GetRawValue();
            if (healerCcUntil.size() > 500)
                healerCcUntil.clear();
            if (healerCcUntil[key] > now)
                return false;                             // a teammate already has it
            // a Feral in Cat Form locks the healer with an instant Cyclone on Predator's Swiftness (the kit row skips Cyclone in a
            // form). SOURCES: Wowhead WotLK Feral PvP "fire off an instant cast Cyclone to completely shut down a chosen target";
            // Legacy-WoW "Used to prevent a healer from healing".
            if (bot->getClass() == CLASS_DRUID && bot->GetShapeshiftForm() == FORM_CAT && bot->HasAura(69369) && !bot->HasUnitFlag(UNIT_FLAG_SILENCED)
                && !Stealthed(bot) && bot->GetDistance(enemyHealer) < 20.f)
                if (uint32 cy = SpellId(ai, "cyclone"), cat = SpellId(ai, "cat form"); cy && cat && Ready(bot, cy))
                {
                    SpellInfo const* cyi = sSpellMgr->GetSpellInfo(cy);
                    SpellInfo const* cati = sSpellMgr->GetSpellInfo(cat);
                    DiminishingGroup cdg = cyi ? GetDiminishingReturnsGroupForSpell(cyi, false) : DIMINISHING_NONE;
                    bool payAndLand = cyi && cati && !enemyHealer->IsImmunedToSpell(cyi)
                        && !(cdg != DIMINISHING_NONE && enemyHealer->GetDiminishing(cdg) >= DIMINISHING_LEVEL_IMMUNE)
                        && int32(bot->GetPower(POWER_MANA)) >= cyi->CalcPowerCost(bot, cyi->GetSchoolMask()) + cati->CalcPowerCost(bot, cati->GetSchoolMask());
                    if (payAndLand)
                    {
                        bot->RemoveAurasByType(SPELL_AURA_MOD_SHAPESHIFT);
                        FaceNow(bot, enemyHealer);
                        bool ok = bot->CastSpell(enemyHealer, cy, false) == SPELL_CAST_OK;
                        if (!ok)
                            bot->CastSpell(bot, cat, false);
                        else
                        {
                            s.formMode = 4;   // back to Cat Form once the Cyclone's global cooldown is over (the retry step)
                            s.formUntil = now + 4000;
                        }
                        if (ok)
                        {
                            healerCcUntil[key] = now + 6000;
                            ++healerCcs;
                            Note(bot, Acore::StringFormat("HEALER CC on {} (instant Cyclone on Predatory Swiftness)", enemyHealer->GetName()));
                            bot->SetSelection(kill->GetGUID());
                            return true;
                        }
                    }
                }
            St dummy;
            if (TryKit(bot, ai, dummy, enemyHealer, { K_INCAP, K_FEAR, K_STUN, K_INT }, true, "lock the healer"))
            {
                healerCcUntil[key] = now + 6000;
                ++healerCcs;
                Note(bot, Acore::StringFormat("HEALER CC on {} while {} is at {}%", enemyHealer->GetName(), kill->GetName(), uint32(kill->GetHealthPct())));
                bot->SetSelection(kill->GetGUID());
                return true;
            }
        }
        return false;
    }

    bool UseGear(Player* bot, uint8 want);   // below: equipped on-use items
    bool UseHealthstone(Player* bot);        // below: a carried Healthstone
    bool UseItem(Player* bot, Item* it, uint32 spell);   // below

    uint32 gougeTries = 0, gougeWindows = 0, blindVanish = 0, blindPool = 0, ccReopens = 0;

    bool RogueCast(Player* bot, PlayerbotAI* ai, Unit* t, char const* name, bool self)
    {
        uint32 id = SpellId(ai, name);
        if (!Ready(bot, id))
            return false;
        if (!self)
            FaceNow(bot, t);
        // the dry check first (power, range, behind / in front, weapon), so "not enough energy yet" below is true and no try goes out
        return CastDry(bot, self ? static_cast<Unit*>(bot) : t, id);
    }

    // true = handled this tick (the caller returns)
    bool RogueCcWindow(Player* bot, PlayerbotAI* ai, St& s, Unit* t)
    {
        Aura* gouge = t->GetAura(SPELL_GOUGE, bot->GetGUID());
        Aura* blind = gouge ? nullptr : t->GetAura(SPELL_BLIND, bot->GetGUID());
        Aura* cc = gouge ? gouge : blind;
        if (!cc)
            return false;
        uint64 now = NowMs();
        int32 left = cc->GetDuration();   // ms
        uint32 seed = StyleOf(bot).seed;
        uint32 energy = bot->GetPower(POWER_ENERGY);
        uint8 tab = AiFactory::GetPlayerSpecTab(bot);
        bool behind = t->isInBack(bot), dagger = HasDagger(bot);
        bot->AttackStop();
        // a new window: decide once what to do with it
        int64 key = int64(cc->GetApplyTime()) * 4 + (gouge ? 1 : 2);
        if (s.rogueCcAt != key)
        {
            s.rogueCcAt = key;
            s.rogueMode = 0;
            if (gouge)
            {
                ++gougeWindows;
                Note(bot, Acore::StringFormat("gouge window: behind+pool ({:.1f} s, energy {})", left / 1000.f, energy));
            }
            else
            {
                bool vanishUp = OffCd(bot, SpellId(ai, "vanish")) && !HasBleedOn(bot)
                    && (!HasMagicDotOn(bot) || OffCd(bot, KnownRank(bot, 31224)));
                bool hurt = bot->GetHealthPct() < 70.f;
                if (vanishUp && (seed % 3 == 0 || (hurt && seed % 3 == 1) || CombatControlBuild(bot)))
                    s.rogueMode = 1;
                else
                    s.rogueMode = 3;
                ReactedScope planned;   // behind its own Blind: nothing to react to
                if (s.rogueMode == 1 && RogueCast(bot, ai, t, "vanish", true))
                {
                    ++blindVanish;
                    if (CombatControlBuild(bot))
                        Hit(bot, R_COMBAT_VANISH);
                    Note(bot, Acore::StringFormat("blind window: vanish ({:.1f} s left)", left / 1000.f));
                    Pause(ai, 600);
                    return true;
                }
                if (s.rogueMode == 1)
                    s.rogueMode = 3;
                ++blindPool;
                Note(bot, Acore::StringFormat("blind window: pool ({:.1f} s, energy {})", left / 1000.f, energy));
            }
        }
        if (bot->IsNonMeleeSpellCast(false, false, true))
            return true;   // a cast or channel of its own in the window
        // reopen just before the effect ends (Gouge: also at 80+ energy). Blind: the full 10 s are kept.
        bool reopen = gouge ? (left <= 900 || energy >= 80) : left <= 1200;
        bool const danceAmbush = (cfg.newOrder & 4) && !Stealthed(bot) && bot->HasAura(SHADOW_DANCE) && behind && dagger && energy >= uint32(DANCE_ENERGY_MIN);
        reopen = reopen || danceAmbush;
        if (!reopen)
        {
            // get behind it meanwhile (clipped: never into a wall)
            if ((!behind || bot->GetExactDist2d(t) > 3.f) && now >= s.nextMove && (gouge || left <= 4000 || Stealthed(bot)))
            {
                float a = t->GetOrientation() + float(M_PI);
                AmdwowMove::MovePoint(bot, t->GetPositionX() + 1.5f * std::cos(a), t->GetPositionY() + 1.5f * std::sin(a), t->GetPositionZ());
                s.nextMove = now + 800;
            }
            Pause(ai, 300);
            return true;
        }
        if (!bot->IsWithinMeleeRange(t))
        {
            bot->GetMotionMaster()->MoveChase(t);
            Pause(ai, 200);
            return true;
        }
        // the reopen: Slice and Dice first when it has combo points (a self buff, breaks nothing)
        if (!Stealthed(bot) && !danceAmbush && bot->GetComboPoints(t) >= 2 && (seed % 2) == 0 && !bot->HasAura(SpellId(ai, "slice and dice")) && RogueCast(bot, ai, t, "slice and dice", false))   // at the combo target
        {
            Note(bot, "cc window: Slice and Dice before the reopen");
            return true;
        }
        if (tab == 0 && energy >= 60 && (bot->GetComboPoints(t) >= 4 || (Stealthed(bot) && behind && dagger && (seed % 2))) && RogueCast(bot, ai, t, "cold blood", true))
            Note(bot, "cc window: Cold Blood for the reopen");
        char const* opener = nullptr;
        if (Stealthed(bot))
        {
            if (tab == 2)
                RogueCast(bot, ai, t, "premeditation", false);
            opener = (behind && dagger && seed % 2) ? "ambush" : "cheap shot";
        }
        else if (danceAmbush)
            opener = "ambush";
        else if (tab == 2)
            opener = behind && dagger ? "backstab" : "hemorrhage";
        else if (tab == 0 && dagger)
            opener = "mutilate";
        else
            opener = behind && dagger ? "backstab" : "sinister strike";
        if (!RogueCast(bot, ai, t, opener, false) && !RogueCast(bot, ai, t, "sinister strike", false))
        {
            if (left > 300)
            {
                Pause(ai, 200);
                return true;   // not enough energy yet: wait for it while the effect lasts
            }
            opener = "auto attack";
        }
        ++ccReopens;
        Note(bot, Acore::StringFormat("{} window: reopen with {} ({:.1f} s left, energy {})", gouge ? "gouge" : "blind", opener, left / 1000.f, energy));
        s.holdTarget.Clear();
        HandOver(bot, ai, t);
        return true;
    }


    constexpr int32 IMMUNE_PRECAST_MS = 1500;
    std::mutex pinLock;
    std::unordered_map<uint32, uint32> pins;   // bot -> the immune player it must not be put back on
    void PinSync(Player* bot, St& s)
    {
        uint32 want = s.immuneFrom ? s.immuneFrom.GetCounter() : 0;
        if (want == s.pinned)   // the forget loop erases the pin with its St, so a fresh St (pinned 0) has none
            return;
        s.pinned = want;
        std::lock_guard l(pinLock);
        if (want)
            pins[bot->GetGUID().GetCounter()] = want;
        else
            pins.erase(bot->GetGUID().GetCounter());
    }
    int32 ImmuneLeftMs(Player const* bot, Unit* t);
    int32 ShieldImmuneLeftMs(Player const* bot, Unit* t);
    bool ImmunePrecast(Player* bot, PlayerbotAI* ai, St& s, Player* ip, int32 left)
    {
        if (left <= 0 || left > IMMUNE_PRECAST_MS || bot->GetDistance(ip) >= 35.f || !bot->IsWithinLOSInMap(ip)
            || bot->IsNonMeleeSpellCast(false, false, true) || bot->HasUnitFlag(UNIT_FLAG_SILENCED))
            return false;
        std::vector<char const*> hard;
        switch (bot->getClass())
        {
            case CLASS_MAGE:    hard = { "frostbolt", "fireball", "arcane blast" }; break;
            case CLASS_WARLOCK: hard = { "unstable affliction", "shadow bolt", "incinerate" };
                                if (!OwnDotOn(bot, ip)) hard.insert(hard.begin(), "fear");
                                break;
            case CLASS_PRIEST:  hard = { "vampiric touch", "mind blast" }; break;
            case CLASS_DRUID:   hard = { "starfire", "wrath" }; break;
            case CLASS_SHAMAN:  hard = { "lava burst", "lightning bolt" }; break;
            case CLASS_HUNTER:  hard = { "steady shot" }; break;
            default: return false;
        }
        for (char const* n : hard)
        {
            uint32 id = SpellId(ai, n);
            SpellInfo const* si = id ? sSpellMgr->GetSpellInfo(id) : nullptr;
            if (!si || !bot->HasSpell(id) || !Ready(bot, id) || !LandsAfterImmunity(bot, si, ip))
                continue;
            FaceNow(bot, ip);
            if (CastWhy(bot, ip, id, "target immune: lands as it ends", s))
            {
                Hit(bot, R_IMMUNE_PRECAST);
                Note(bot, Acore::StringFormat("IMMUNE target ({} ms left): {} started at {} to land as it ends", left, n, ip->GetName()));
                return true;
            }
        }
        return false;
    }
    // true: the bot is back on the player (pre-cast) and the switch is over
    bool ImmuneAddFight(Player* bot, PlayerbotAI* ai, St& s, Unit* add, Player* ip, uint64 now)
    {
        if (PlayerbotAI::IsHeal(bot) || Controlled(bot) || Stealthed(bot))
            return false;
        if (bot->GetHealthPct() < 70.f && Hybrid(bot) && now >= s.nextHeal && !bot->IsNonMeleeSpellCast(false, false, true)
            && TryKit(bot, ai, s, ip, { K_IHEAL, K_HEAL }, false, "target immune"))
        {
            s.nextHeal = now + HealWaitMs(bot);
            Hit(bot, R_IMMUNE_HEAL);
            return false;
        }
        bool melee = PlayerbotAI::IsMelee(bot);
        if (melee)
        {
            if (bot->getClass() == CLASS_WARRIOR && now >= s.nextBreaker && bot->GetDistance(ip) < 30.f && bot->IsWithinLOSInMap(ip)
                && !bot->IsNonMeleeSpellCast(false, false, true) && BreakerWorth(bot, ip))
            {
                s.nextBreaker = now + 500;
                if (TryKit(bot, ai, s, ip, { K_PURGE }, false, "immunity", KF_IMMUNE))
                    return false;
            }
            if (bot->IsWithinMeleeRange(add) && now >= s.nextImmuneCast && !bot->IsNonMeleeSpellCast(false, false, true)
                && !bot->HasUnitFlag(UNIT_FLAG_PACIFIED))
            {
                std::vector<char const*> hits;
                switch (bot->getClass())
                {
                    case CLASS_WARRIOR:      hits = { "mortal strike", "bloodthirst", "whirlwind", "shield slam", "devastate", "heroic strike" }; break;
                    case CLASS_ROGUE:        hits = { "mutilate", "hemorrhage", "sinister strike" }; break;
                    case CLASS_DEATH_KNIGHT: hits = { "icy touch", "plague strike", "obliterate", "scourge strike", "heart strike", "frost strike", "blood strike", "death coil" }; break;
                    case CLASS_PALADIN:      hits = { "crusader strike", "divine storm", "hammer of the righteous", "judgement of light", "shield of righteousness" }; break;
                    case CLASS_SHAMAN:       hits = { "stormstrike", "lava lash", "earth shock" }; break;
                    case CLASS_DRUID:        hits = { "mangle (cat)", "claw", "mangle (bear)", "maul" }; break;
                    default: break;
                }
                for (char const* n : hits)
                    if (uint32 id = SpellId(ai, n); id && bot->HasSpell(id) && Ready(bot, id) && CastWhy(bot, add, id, "target immune: at his pet", s))
                    {
                        s.nextImmuneCast = now + 1000;
                        Hit(bot, R_IMMUNE_MELEE_ADD);
                        return false;
                    }
            }
            if (bot->GetVictim() != add)
                bot->Attack(add, true);
            if (!bot->IsWithinMeleeRange(add) && !bot->HasAuraType(SPELL_AURA_MOD_ROOT) && now >= s.nextImmuneCast)
            {
                s.nextImmuneCast = now + 1000;
                bot->GetMotionMaster()->MoveChase(add);
            }
            return false;
        }
        if (now < s.nextImmuneCast || bot->IsNonMeleeSpellCast(false, false, true) || bot->HasUnitFlag(UNIT_FLAG_SILENCED))
            return false;
        s.nextImmuneCast = now + 500;
        int32 left = ImmuneLeftMs(bot, ip);
        auto cast = [&](Unit* at, std::vector<char const*> const& names, bool needCastTime, bool onlyMissing, char const* why)
        {
            for (char const* n : names)
            {
                uint32 id = SpellId(ai, n);
                SpellInfo const* si = id ? sSpellMgr->GetSpellInfo(id) : nullptr;
                if (!si || !bot->HasSpell(id) || !Ready(bot, id) || (needCastTime && si->CalcCastTime(bot) <= 0)
                    || (onlyMissing && at->HasAura(id, bot->GetGUID())) || !bot->IsWithinLOSInMap(at))
                    continue;
                FaceNow(bot, at);
                if (CastWhy(bot, at, id, why, s))
                    return true;
            }
            return false;
        };
        std::vector<char const*> hard, dots, fill;
        switch (bot->getClass())
        {
            case CLASS_MAGE:    hard = { "frostbolt", "fireball", "arcane blast" }; dots = {}; fill = { "fire blast", "ice lance", "frostbolt", "fireball", "arcane blast" }; break;
            case CLASS_WARLOCK: hard = { "unstable affliction", "shadow bolt", "incinerate" }; dots = { "corruption" }; fill = { "shadow bolt", "incinerate" }; break;
            case CLASS_PRIEST:  hard = { "vampiric touch", "mind blast" }; dots = { "shadow word: pain" }; fill = { "mind blast", "mind flay", "smite" }; break;
            case CLASS_DRUID:   hard = { "starfire", "wrath" }; dots = { "moonfire" }; fill = { "wrath" }; break;
            case CLASS_SHAMAN:  hard = { "lava burst", "lightning bolt" }; dots = { "flame shock" }; fill = { "lightning bolt" }; break;
            case CLASS_HUNTER:  hard = { "aimed shot", "steady shot" }; dots = { "serpent sting" }; fill = { "arcane shot", "steady shot" }; break;
            default: return false;
        }
        if (ImmunePrecast(bot, ai, s, ip, left))
        {
            HandOver(bot, ai, ip);
            return true;
        }
        if (bot->getClass() == CLASS_HUNTER)
        {
            Pet* pet = bot->GetPet();
            if ((!pet || !pet->IsAlive()) && bot->HasSpell(982) && left >= 4000 && CastDry(bot, bot, 982))
            {
                Hit(bot, R_IMMUNE_REVIVE);
                Note(bot, "IMMUNE target: Revive Pet meanwhile");
                return false;
            }
            if (!bot->GetCurrentSpell(CURRENT_AUTOREPEAT_SPELL) && bot->GetDistance(add) > 5.f)
                bot->CastSpell(add, 75, false);
        }
        if (bot->GetDistance(add) < 35.f && (cast(add, dots, false, true, "target immune: at his pet") || cast(add, fill, false, false, "target immune: at his pet")))
            Hit(bot, R_IMMUNE_ADD_CAST);
        return false;
    }

    constexpr uint32 AVOID_WINDOW = 6, AVOID_MIN_SWINGS = 4, AVOID_MAX_LANDED = 1;
    constexpr uint64 AVOID_GAP_MS = 20000, AVOID_LAND_MS = 50;
    struct Avoid { uint32 target = 0; uint8 bits = 0, n = 0; uint64 rollAt = 0; };
    std::mutex avoidLock;
    std::unordered_map<uint32, Avoid> avoid;
    void AvoidRoll(Unit const* att, Unit const* vic)
    {
        if (!att || !vic || !att->IsPlayer() || !vic->IsPlayer())
            return;
        uint64 now = NowMs();
        std::lock_guard l(avoidLock);
        if (avoid.size() > 5000)
            avoid.clear();
        Avoid& a = avoid[att->GetGUID().GetCounter()];
        uint32 tl = vic->GetGUID().GetCounter();
        if (a.target != tl || now - a.rollAt > AVOID_GAP_MS)
        {
            a = Avoid();
            a.target = tl;
        }
        a.bits = uint8(a.bits << 1);   // the new swing, not landed until its damage is seen
        if (a.n < AVOID_WINDOW)
            ++a.n;
        a.rollAt = now;
    }
    void AvoidLanded(Unit* att, Player* vic)
    {
        if (!att || !att->IsPlayer())
            return;
        std::lock_guard l(avoidLock);
        auto it = avoid.find(att->GetGUID().GetCounter());
        if (it != avoid.end() && it->second.target == vic->GetGUID().GetCounter() && NowMs() - it->second.rollAt <= AVOID_LAND_MS)
            it->second.bits |= 1;
    }
    bool AvoidedMostly(Player* bot, Unit* t)
    {
        std::lock_guard l(avoidLock);
        auto it = avoid.find(bot->GetGUID().GetCounter());
        if (it == avoid.end())
            return false;
        Avoid const& a = it->second;
        if (a.target != t->GetGUID().GetCounter() || NowMs() - a.rollAt > AVOID_GAP_MS || a.n < AVOID_MIN_SWINGS)
            return false;
        uint32 landed = 0;
        for (uint8 i = 0; i < a.n; ++i)
            landed += (a.bits >> i) & 1;
        return landed <= AVOID_MAX_LANDED;
    }
    // Can the victim's dodge or parry stop this spell? From the core's own rules (Unit::MeleeSpellHitResult): magic spells use
    // the spell hit roll; ranged attacks can only miss or be deflected; a melee spell cannot be dodged with
    // SPELL_ATTR7_NO_ATTACK_DODGE, cannot be parried with SPELL_ATTR7_NO_ATTACK_PARRY, and neither with
    // SPELL_ATTR0_NO_ACTIVE_DEFENSE. The first check of each spell goes to the server log, so the list actually used can be read.
    bool Unavoidable(SpellInfo const* si)
    {
        bool ok = CannotBeAvoided(si);
        static std::mutex seenLock;
        static std::set<uint32> seen;
        std::lock_guard l(seenLock);
        if (seen.insert(si->Id).second)
            LOG_INFO("module", "AMDWoW bot PvP avoid mode: {} {} - {} (damage class {}, no-active-defense {}, no-dodge {}, no-parry {})", si->Id,
                si->SpellName[0], ok ? "cannot be dodged or parried, used" : "can be dodged or parried, not used", uint32(si->DmgClass),
                si->HasAttribute(SPELL_ATTR0_NO_ACTIVE_DEFENSE) ? 1 : 0, si->HasAttribute(SPELL_ATTR7_NO_ATTACK_DODGE) ? 1 : 0,
                si->HasAttribute(SPELL_ATTR7_NO_ATTACK_PARRY) ? 1 : 0);
        return ok;
    }
    std::vector<char const*> WarriorSureButtons(Player* bot, Unit* t)
    {
        constexpr float THROW_LINE = 45.f, OVERPOWER_ARMS = 85.f, OVERPOWER_FURY = 55.f;
        float const lands = MeleeLands(bot, t, true);
        uint8 const tree = AiFactory::GetPlayerSpecTab(bot);
        std::vector<char const*> list;
        if (lands < (tree == WARRIOR_TAB_ARMS ? OVERPOWER_ARMS : tree == WARRIOR_TAB_FURY ? OVERPOWER_FURY : StrikeLine(bot)))
            list.push_back("overpower");
        list.push_back("shockwave");
        if (lands < THROW_LINE)
            list.push_back("heroic throw");
        if (lands < STRIKE_POOR)
        {
            if (bot->HasAura(46916))   // Bloodsurge: Slam is instant
                list.push_back("slam");
            list.push_back("thunder clap");
        }
        return list;
    }
    // The buttons of a melee class that can't be dodged or parried, the best one first. One list for the rule that presses them (Kit) and for the hold
    // on the strikes that would take their global cooldown (StrikeDodged).
    std::vector<char const*> SureButtons(Player* bot, PlayerbotAI* ai, Unit* t)
    {
        bool poor = MeleeLands(bot, t, true) < STRIKE_POOR;   // Slam, Thunder Clap and Consecration beat a strike only while most strikes are avoided
        switch (bot->getClass())
        {
            case CLASS_PALADIN:
                if (!poor)
                    return { "hammer of wrath", "exorcism", "judgement of wisdom", "judgement of light" };
                return { "hammer of wrath", "exorcism", "judgement of wisdom", "judgement of light", "consecration" };
            case CLASS_DEATH_KNIGHT: return { "howling blast", "icy touch", "blood boil", "death coil" };
            case CLASS_SHAMAN:       return { "lightning bolt", t->HasAura(SpellId(ai, "flame shock"), bot->GetGUID()) || FlameShockWeak(bot, t) ? "earth shock" : "flame shock" };
            case CLASS_WARRIOR:
                return WarriorSureButtons(bot, t);
            case CLASS_ROGUE:        // at 5 combo points the energy is the finisher's
                if (bot->GetComboPoints(t) < 5)
                    return { "shiv" };
                return {};
            default:                 return {};
        }
    }
    bool SureButtonOnSelf(SpellInfo const* si)   // around the bot, not at the target: Consecration, Blood Boil, Thunder Clap
    {
        uint32 first = si->GetFirstRankSpell()->Id;
        return first == 26573 || first == 48721 || first == 6343;
    }
    // Known, sure, instant now, and allowed here; its cooldown, power and range are left to the cast check.
    SpellInfo const* SureButton(Player* bot, PlayerbotAI* ai, Unit* t, char const* name)
    {
        uint32 id = SpellId(ai, name);
        SpellInfo const* si = id ? sSpellMgr->GetSpellInfo(id) : nullptr;
        if (!si || !bot->HasSpell(id) || !Unavoidable(si) || si->CalcCastTime(bot) > 0)
            return nullptr;
        if (bot->getClass() == CLASS_DEATH_KNIGHT && !PlayerbotAI::BotHasDkPowerFor(bot, si))
            return nullptr;
        // around the bot: only in reach, not into the enemy's Anti-Magic Shell or Cloak of Shadows (the cast itself is checked against the bot, not
        // against the enemy), not beside an enemy in a control that damage breaks, and not onto a bystander of the duel
        if (SureButtonOnSelf(si) && (!bot->IsWithinMeleeRange(t) || IntoDefense(bot, si, t) || MagicWastedOn(bot, t, si)
            || AreaBreaksControl(bot, si, bot, nullptr) || OwnKitUnsafe(bot, si, bot)))
            return nullptr;
        return si;
    }
    // Overpower's window is open (a dodge gives the warrior a combo point for 5 s, Taste for Blood its aura) but the warrior stands in another stance:
    // Battle Stance, or 0. The dry cast alone can't tell, the core refuses the stance before it looks at the window. Measured on this server
    // in duels: Protection sat in Defensive Stance for most presses made with the window open, and danced to Battle Stance for a Hamstring
    // times without using it; Overpower 223,000 damage a press, Devastate 93,000, Thunder Clap 90,000. Fury used 0 of 4 windows from Berserker Stance.
    // The rule rests on these numbers: Overpower is far stronger here than on a normal server. No guide says to do it again and again while hard focused;
    // wowwiki "Warrior PvP guide", Rogue, has the single trip ("switch to Battle Stance for Overpower"; one Overpower during Evasion, "then immediately
    // switch to Defensive Stance"), but also "If they pop evasion again, you can just stay in your Defensive Stance and mitigate their damage".
    // https://www.icy-veins.com/wotlk-classic/protection-warrior-pvp-guide: Devastate is the filler. The stock strategy puts its own stance back afterwards.
    uint32 OverpowerStance(Player* bot, Unit* t, SpellInfo const* si, bool ignoreGcd)
    {
        if (si->GetFirstRankSpell()->Id != 7384 || !bot->IsWithinMeleeRange(t) || (!bot->GetComboPoints(t) && !bot->HasAura(60503)))
            return 0;
        return DryCast(bot, si, t, false, ignoreGcd) == SPELL_FAILED_ONLY_SHAPESHIFT ? WarriorDanceStance(bot, si) : 0;
    }
    bool SureButtonReady(Player* bot, Unit* t)
    {
        PlayerbotAI* ai = GET_PLAYERBOT_AI(bot);
        if (!ai)
            return false;
        for (char const* n : SureButtons(bot, ai, t))
            if (SpellInfo const* si = SureButton(bot, ai, t, n); si && si->GetFirstRankSpell()->Id != 26573   // Consecration is no better than Crusader Strike
                && (DryCast(bot, si, SureButtonOnSelf(si) ? static_cast<Unit*>(bot) : t, false, true) == SPELL_CAST_OK || OverpowerStance(bot, t, si, true)))
                return true;
        return false;
    }

    bool PaladinVsUnholy(Player* bot, PlayerbotAI* ai, St& s, Unit* t, uint64 now)
    {
        constexpr uint32 UNHOLY_TYPES = 1u << (CREATURE_TYPE_DEMON - 1) | 1u << (CREATURE_TYPE_UNDEAD - 1);
        constexpr uint32 TURN_EVIL = 10326;
        constexpr float TURN_YD = 20.f, WRATH_YD = 9.f, TURN_MIN_HP = 35.f;   // below that the heals and Divine Shield go first (our choice)
        if (bot->getClass() != CLASS_PALADIN || now < s.palEvilNext || !t || !t->IsPlayer() || !t->IsAlive() || !bot->IsAlive() || Controlled(bot)
            || !bot->IsValidAttackTarget(t) || bot->GetHealthPct() < TURN_MIN_HP || bot->IsNonMeleeSpellCast(false, true, true)
            || !(bot->duel ? bot->duel->State == DUEL_STATE_IN_PROGRESS : bot->IsInCombat()))
            return false;
        s.palEvilNext = now + 300;
        std::vector<Unit*> foes;
        bool turned = false;
        auto look = [&](Unit* u)
        {
            if (!u || !u->IsAlive() || !u->IsInWorld() || !u->IsInMap(bot) || !(u->GetCreatureTypeMask() & UNHOLY_TYPES) || !bot->IsValidAttackTarget(u)
                || !bot->CanSeeOrDetect(u) || bot->GetDistance(u) > TURN_YD || !bot->IsWithinLOSInMap(u))
                return;
            turned = turned || u->HasAura(TURN_EVIL, bot->GetGUID());
            foes.push_back(u);
        };
        look(t);
        for (Unit* u : t->m_Controlled)
            if (u->GetVictim() == bot)
                look(u);
        if (foes.empty() || turned)
            return false;
        uint32 const wrath = KnownRank(bot, 2812);
        if (SpellInfo const* wi = wrath && Ready(bot, wrath) ? sSpellMgr->GetSpellInfo(wrath) : nullptr; wi && !OwnKitUnsafe(bot, wi, bot))
        {
            bool strike = false;
            for (char const* n : { "crusader strike", "divine storm", "hammer of the righteous", "shield of righteousness" })
                strike = strike || Ready(bot, SpellId(ai, n));
            for (Unit* u : foes)
                if (bot->GetDistance(u) <= WRATH_YD && !Controlled(u) && !BreaksOnHit(u) && !u->IsImmunedToSpell(wi) && (u == t || !strike || !bot->IsWithinMeleeRange(t))
                    && CastDry(bot, bot, wrath))
                {
                    Hit(bot, R_HOLY_WRATH);
                    Note(bot, Acore::StringFormat("STUN Holy Wrath ({} {:.0f} yd)", u->GetName(), bot->GetDistance(u)));
                    return true;
                }
        }
        SpellInfo const* ti = bot->HasSpell(TURN_EVIL) && Ready(bot, TURN_EVIL) ? sSpellMgr->GetSpellInfo(TURN_EVIL) : nullptr;
        if (!ti)
            return false;
        for (Unit* u : foes)
        {
            if (Controlled(u) || !u->GetAuraEffectsByType(SPELL_AURA_PERIODIC_DAMAGE).empty() || u->IsImmunedToSpell(ti) || u->GetDiminishing(GetDiminishingReturnsGroupForSpell(ti, false)) >= DIMINISHING_LEVEL_3)
                continue;
            if (KitNeedsStand(bot, ti))
            {
                SpellCastResult const dry = DryCast(bot, ti, u, false);
                if ((dry != SPELL_CAST_OK && dry != SPELL_FAILED_UNIT_NOT_INFRONT) || JukeHeld(bot, ti, u))
                    continue;
                bot->StopMoving();
            }
            FaceNow(bot, u);
            if (!CastWhy(bot, u, TURN_EVIL, "Turn Evil", s))
                continue;
            s.palEvilNext = now + 3000;   // the cast and its landing
            Hit(bot, R_TURN_EVIL);
            Note(bot, Acore::StringFormat("FEAR Turn Evil on {}", u->GetName()));
            return true;
        }
        return false;
    }

    bool ManaBurnDue(Player* bot, Unit* t)
    {
        constexpr float MANA_BURN_MIN_PCT = 5.f, MANA_BURN_HP = 50.f, MANA_BURN_YD = 30.f, MANA_BURN_KILL_PCT = 35.f;
        Player* p = t ? t->ToPlayer() : nullptr;
        if (!p || bot->getClass() != CLASS_PRIEST || !bot->HasSpell(8129) || (bot->InBattleground() && !bot->InArena()) || p->getPowerType() != POWER_MANA
            || p->GetPowerPct(POWER_MANA) < MANA_BURN_MIN_PCT || p->GetHealthPct() < MANA_BURN_KILL_PCT || bot->GetHealthPct() < MANA_BURN_HP || bot->isMoving() || bot->HasUnitFlag(UNIT_FLAG_SILENCED)
            || bot->GetDistance(p) > MANA_BURN_YD || !Ready(bot, 8129) || BreaksOnHit(p) || !bot->IsWithinLOSInMap(p))
            return false;
        // in an arena a healer's teammate comes first (the numbers of the healers' damage hold in SpellUnsafeInner)
        if (bot->InArena() && Amdwow::TalentVariants::IsHealerSpec(bot))
            if (Group* g = bot->GetGroup())
                for (GroupReference* r = g->GetFirstMember(); r; r = r->next())
                    if (Player* m = r->GetSource(); m && m != bot && m->IsAlive() && m->IsInMap(bot) && bot->GetDistance(m) < 40.f && m->GetHealthPct() < 80.f)
                        return false;
        SpellInfo const* si = sSpellMgr->GetSpellInfo(8129);
        bool const shadow = bot->GetMostPointsTalentTree() == 2;
        if (!PlayerbotAI::IsHeal(p, true) && (shadow || !PlayerbotAI::IsCaster(p, true)))
            return false;
        for (uint32 rank1 : { 589u, 2944u, 34914u })   // Shadow Word: Pain, Devouring Plague, Vampiric Touch
            if (uint32 id = KnownRank(bot, rank1); id && (shadow ? rank1 != 34914u || bot->GetGroup() || !TicksUnder(bot, 34914, VT_TICKS_PCT) : rank1 == 589u) && !p->HasAura(id, bot->GetGUID()))   // Vampiric Touch only where it is pressed (WeakButtonHeld)
                return false;
        for (Unit* a : bot->getAttackers())
            if (a->IsPlayer() && MeleeThreat(a) && bot->IsWithinMeleeRange(a))
                return false;   // a 3 s cast under a melee's blows
        return HasPowerFor(bot, si) && si->CheckShapeshift(bot->GetShapeshiftForm()) == SPELL_CAST_OK && !MagicWastedOn(bot, p, si);
    }

    bool PaladinPlay(Player* bot, PlayerbotAI* ai, St& s, Unit* t, uint64 now)
    {
        constexpr uint32 HOJ_CHASE_MS = 4000, HOJ_CHASE_GAP_MS = 20000;
        constexpr uint32 AURA_JOJ = 20184;
        if (!cfg.paladinPlay || bot->getClass() != CLASS_PALADIN || !t || !t->IsPlayer() || !t->IsAlive() || !bot->IsAlive()
            || !bot->IsValidAttackTarget(t) || Controlled(bot))
            return false;
        if (!(bot->duel ? bot->duel->State == DUEL_STATE_IN_PROGRESS : bot->IsInCombat()))
            return false;
        float d = bot->GetDistance(t);
        if (!s.palDistAt || now - s.palDistAt >= 800)
        {
            s.palGrow = s.palDistAt && now - s.palDistAt <= 2500 && d > s.palDist + 1.0f;
            s.palDist = d;
            s.palDistAt = now;
        }
        uint8 tree = bot->GetMostPointsTalentTree();
        // Repentance (6 s breakable incapacitate, 20 yd, instant, 1 min): the kit row only
        // presses a breakable control for a heal window or a second attacker. One against one a Retribution paladin uses it (a) to stop a
        // cast when Hammer of Justice can't (out of reach or on cooldown), (b) to get a heal in, (c) to reach a ranged target. SOURCES: "L2P:
        // Ret paladin" (hambrgrhelpr, vengefulcosa forum: "Avoid using this spell offensively"; interrupt, heal, close a gap); Icy Veins Ret PvP
        // (close the gap; "it breaks on any damage dealt, including damage-over-time effects"). So never into a damage-over-time effect on the
        // target, nor with the target in the bot's own Consecration; while it lasts SpellUnsafeInner holds everything that would break it.
        // Protection takes the talent and gets the same rule (no Protection source: our choice). The 50 % heal mark is our choice.
        if ((tree == 1 || tree == 2) && now >= s.palRepNext)
            if (uint32 rep = KnownRank(bot, 20066); rep && Ready(bot, rep) && !bot->IsNonMeleeSpellCast(false, true, true))
            {
                constexpr float REPENT_HEAL_HP = 50.f;
                SpellInfo const* rsi = sSpellMgr->GetSpellInfo(rep);
                DiminishingGroup dg = GetDiminishingReturnsGroupForSpell(rsi, false);
                bool dotted = !t->GetAuraEffectsByType(SPELL_AURA_PERIODIC_DAMAGE).empty()
                    || !t->GetAuraEffectsByType(SPELL_AURA_PERIODIC_LEECH).empty();
                if (uint32 cons = KnownRank(bot, 26573); cons)
                    if (DynamicObject* ground = bot->GetDynObject(cons); ground && t->GetDistance(ground) <= 8.f)
                        dotted = true;
                if (rsi && !dotted && d <= 20.f && !Controlled(t) && !BreaksOnHit(t) && !ImmuneTarget(bot, t) && !t->IsImmunedToSpell(rsi)
                    && (dg == DIMINISHING_NONE || t->GetDiminishing(dg) < DIMINISHING_LEVEL_IMMUNE) && bot->IsWithinLOSInMap(t))
                {
                    char const* why = nullptr;
                    Spell* cast = CurrentCast(t);
                    uint32 hoj = KnownRank(bot, 853);
                    if (cast)
                        SeeCast(s, cast, now);
                    if (cast && now >= s.intAt && cast->GetCastTimeRemaining() > 400 && !InterruptSavedForHeal(t) && !IntSaved(bot, t, cast->GetSpellInfo())
                        && cast->GetSpellInfo()->PreventionType == SPELL_PREVENTION_TYPE_SILENCE
                        && (d > 10.f || !hoj || !Ready(bot, hoj)))
                        why = "interrupt";
                    else if (bot->GetHealthPct() < REPENT_HEAL_HP)
                        why = "to heal";
                    else if (d > 10.f && !PlayerbotAI::IsMelee(t->ToPlayer()))
                        why = "close the gap";
                    if (why)
                    {
                        s.palRepNext = now + 3000;
                        FaceNow(bot, t);
                        if (CastDry(bot, t, rep))
                        {
                            bot->AttackStop();
                            Note(bot, Acore::StringFormat("Repentance ({}): {} {:.1f} yd", why, t->GetName(), d));
                            return true;
                        }
                    }
                }
            }
        // Avenger's Shield would otherwise go out only as an interrupt (kit row; the stock tank strategy asks for two or more enemies), so a
        // Protection paladin would hold it against every melee opponent. SOURCE: Wowhead WotLK Protection Paladin PvP:
        // "a ranged slow, silence in Avenger's Shield". Against a melee opponent: on cooldown (damage and daze). Against a caster it stays
        // for the interrupt. The split is our choice.
        if (tree == 1 && now >= s.palShieldNext && PlayerbotAI::IsMelee(t->ToPlayer()))
            if (uint32 as = KnownRank(bot, 31935); as && Ready(bot, as) && d <= 30.f && !BreaksOnHit(t) && !ImmuneTarget(bot, t)
                && bot->IsWithinLOSInMap(t) && !bot->IsNonMeleeSpellCast(false, true, true))
            {
                s.palShieldNext = now + 1500;
                FaceNow(bot, t);
                if (CastDry(bot, t, as))
                {
                    Note(bot, Acore::StringFormat("Avenger's Shield: {} {:.1f} yd", t->GetName(), d));
                    return true;
                }
            }
        if (tree == 1 || tree == 2)
        {
            uint32 id = SpellId(ai, "judgement of justice");
            SpellInfo const* si = id ? sSpellMgr->GetSpellInfo(id) : nullptr;
            if (!si || ImmuneTarget(bot, t) || t->IsImmunedToSpell(si))
            {
                std::lock_guard l(palKiteLock);
                palKiteUntil.erase(bot->GetGUID().GetCounter());
                return false;
            }
            constexpr float KITE_SPEED_RATE = 1.2f;
            constexpr int32 KITE_SPEED_AURA = 25;
            bool bonus = t->GetSpeedRate(MOVE_RUN) > KITE_SPEED_RATE || t->HasUnitState(UNIT_STATE_FLEEING)
                || (t->HasAura(AURA_JOJ, bot->GetGUID()) && std::max({ t->GetMaxPositiveAuraModifier(SPELL_AURA_MOD_INCREASE_SPEED),
                    t->GetMaxPositiveAuraModifier(SPELL_AURA_MOD_SPEED_ALWAYS), t->GetMaxPositiveAuraModifier(SPELL_AURA_MOD_SPEED_NOT_STACK) }) >= KITE_SPEED_AURA);
            if (bonus && ((s.palGrow && d >= 5.f && d <= 40.f) || (t->isMoving() && t->GetSpeed(MOVE_RUN) > bot->GetSpeed(MOVE_RUN) + 0.5f)))
            {
                std::lock_guard l(palKiteLock);
                palKiteUntil[bot->GetGUID().GetCounter()] = { t->GetGUID().GetRawValue(), NowMs() + 20000 };
            }
            if (!PalKiting(bot, t) || d > 10.f || now < s.palJojNext || bot->IsNonMeleeSpellCast(false, true, true) || !Ready(bot, id))
                return false;
            s.palJojNext = now + 3000;
            FaceNow(bot, t);
            if (!CastDry(bot, t, id))
                return false;
            Note(bot, Acore::StringFormat("JoJ vs kiter: {} {:.1f} yd", t->GetName(), d));
            return true;
        }
        if (tree != 0)
            return false;
        uint32 hoj = SpellId(ai, "hammer of justice");
        SpellInfo const* hsi = hoj ? sSpellMgr->GetSpellInfo(hoj) : nullptr;
        bool chasing = now < s.palChaseUntil;
        auto abort = [&]() { s.palChaseUntil = 0; return false; };
        // developer log: why the Holy close-in did not (or no longer) run. One MARK per bot and reason per 5 s, only while the stun is ready. Reads only.
        auto why = [&](char const* reason)
        {
            if (!AmdwowBotVerifyActive())
                return;
            thread_local std::unordered_map<uint64, uint64> last;
            uint64 key = (bot->GetGUID().GetCounter() << 8) ^ std::hash<std::string_view>{}(reason);
            uint64& at = last[key];
            if (at && now - at < 5000)
                return;
            at = now;
            if (last.size() > 512)
                last.clear();
            AmdwowBotVerifyMark(Acore::StringFormat("PALPLAY {}: {} (d {:.1f}, chasing {})", bot->GetName(), reason, d, chasing ? 1 : 0));
        };
        if (!hsi || !Ready(bot, hoj))
            return abort();   // stun not ready / not known: not worth a line
        if (bot->GetHealthPct() < 50.f) { why("own hp < 50%"); return abort(); }
        if (t->HasUnitState(UNIT_STATE_STUNNED)) { why("target already stunned"); return abort(); }
        if (ImmuneTarget(bot, t) || t->IsImmunedToSpell(hsi)) { why("target immune"); return abort(); }
        if (d > 30.f) { why("target farther than 30 yd"); return abort(); }
        if (bot->IsNonMeleeSpellCast(false, true, true)) { why("bot is casting"); return abort(); }
        if (Group* g = bot->GetGroup())
            for (GroupReference* r = g->GetFirstMember(); r; r = r->next())
                if (Player* m = r->GetSource(); m && m != bot && m->IsAlive() && m->IsInMap(bot) && m->GetHealthPct() < 70.f && bot->GetDistance(m) < 40.f)
                { why("group member below 70% within 40 yd"); return abort(); }
        if (d <= 9.5f)
        {
            if (!chasing)
            {
                why("within 9.5 yd, not chasing: the kit's stun rules decide");
                return false;   // within reach on its own: the kit's stun rules decide
            }
            FaceNow(bot, t);
            bool ok = CastDry(bot, t, hoj);
            s.palChaseUntil = 0;
            if (ok)
                Note(bot, Acore::StringFormat("Holy close-in: stun on {} at {:.1f} yd", t->GetName(), d));
            else
                why("in reach, the stun cast was refused (CastDry false: range / LoS / facing / cost)");
            return ok;
        }
        if (!chasing)
        {
            // for a target standing at 9.5-11 yd: no dead band between the stun's reach and the chase
            if (now < s.palChaseNext)
            {
                why("chase cooldown (20 s since the last chase)");
                return false;
            }
            if (bot->duel)
                if (GameObject* flag = bot->GetMap()->GetGameObject(bot->GetGuidValue(PLAYER_DUEL_ARBITER)); flag && flag->GetExactDist2d(t) > 33.f)
                {
                    why("target near the edge of the duel zone (> 33 yd from the flag)");
                    return false;
                }
            for (auto const& ref : bot->GetMap()->GetPlayers())
                if (Player* o = ref.GetSource(); o && o != t && o != bot && o->IsAlive() && bot->IsValidAttackTarget(o) && o->GetExactDist(t) < 15.f)
                {
                    why("another hostile player within 15 yd of the target");
                    return false;
                }
            s.palChaseUntil = now + HOJ_CHASE_MS;
            s.palChaseNext = now + HOJ_CHASE_GAP_MS;
            Note(bot, Acore::StringFormat("Holy close-in: running at {} ({:.1f} yd) to stun", t->GetName(), d));
        }
        if (now >= s.nextMove || !bot->isMoving())
        {
            HandOver(bot, ai, t);
            bot->GetMotionMaster()->MoveChase(t);
            s.nextMove = now + 400;
        }
        Pause(ai, 150);
        return true;
    }

    // Avenging Wrath locks Divine Shield, Divine Protection and Lay on Hands for 30 s: damage now, or the way out kept? Ahead and unhurt speaks for it, an
    // enemy's burst or an own loss under way against it.
    int32 WrathLean(Player* bot, Unit* t)
    {
        int32 lean = std::clamp(int32((bot->GetHealthPct() - t->GetHealthPct()) * 0.75f), -40, 40);
        if (bot->GetHealthPct() >= 80.f)
            lean += 10;
        else if (bot->GetHealthPct() < 60.f)
            lean -= 20;
        if (PowerUp(t->ToPlayer()))
            lean -= 30;
        return lean;
    }

    bool RetAwWaits(Player* bot, Unit* t)
    {
        constexpr float RET_AW_MIN_HP = 50.f;
        if (bot->getClass() != CLASS_PALADIN || (bot->GetMostPointsTalentTree() != 2 && bot->GetMostPointsTalentTree() != 1) || !t || !t->IsPlayer())
            return false;
        if (bot->GetMostPointsTalentTree() == 1)
            return !bot->IsWithinMeleeRange(t) || (OffCd(bot, 642) && !bot->HasAura(SPELL_FORBEARANCE) && !Judges(bot, CH_WRATH, WrathLean(bot, t) + 15));
        if (!bot->IsWithinMeleeRange(t) || bot->GetHealthPct() < RET_AW_MIN_HP)
            return true;
        constexpr float RET_AW_FINISH_HP = 35.f;
        constexpr uint32 RET_AW_SHIELD_HOLD_MS = 30000;
        constexpr float RET_AW_RELEASE_HP = 70.f;
        uint32 const hoj = KnownRank(bot, 853);
        int32 const stunned = hoj && t->HasAura(hoj, bot->GetGUID()) ? 20 : 0;
        if (OffCd(bot, 642) && !bot->HasAura(SPELL_FORBEARANCE) && t->GetHealthPct() >= RET_AW_FINISH_HP
            && !Judges(bot, CH_WRATH, WrathLean(bot, t) - 20 + stunned))
        {
            struct Ep { uint32 first = 0, last = 0; uint64 target = 0; int64 duelStart = 0; };
            static std::mutex holdLock;
            static std::unordered_map<uint32, Ep> holdSince;   // low guid -> the current hold episode
            uint32 const nowMs = GameTime::GetGameTimeMS().count();
            int64 const duelStart = bot->duel ? int64(bot->duel->StartTime) : 0;
            bool release = false;
            {
                std::lock_guard l(holdLock);
                Ep& h = holdSince[bot->GetGUID().GetCounter()];
                if (!h.first || nowMs - h.last > 10000 || h.target != t->GetGUID().GetRawValue() || h.duelStart != duelStart
                    || !bot->IsInCombat())
                {
                    h.first = nowMs;
                    h.target = t->GetGUID().GetRawValue();
                    h.duelStart = duelStart;
                }
                h.last = nowMs;
                release = nowMs - h.first >= RET_AW_SHIELD_HOLD_MS && bot->GetHealthPct() >= RET_AW_RELEASE_HP;
            }
            if (!release)
            {
                Hit(bot, R_RET_AW_SHIELD);
                return true;
            }
        }
        for (auto const& [aid, app] : t->GetAppliedAuras())
            if (app->GetBase()->GetCasterGUID() == bot->GetGUID() && !app->GetBase()->GetSpellInfo()->IsPositive())
                return false;
        return true;
    }
    bool HolyAwWaits(Player* bot, Unit* t)
    {
        constexpr float HOLY_AW_FINISH_HP = 35.f;
        if (bot->getClass() != CLASS_PALADIN || bot->GetMostPointsTalentTree() != 0 || !t || !t->IsPlayer())
            return false;
        if (bot->HasAura(SPELL_FORBEARANCE) || t->GetHealthPct() < HOLY_AW_FINISH_HP)
            return false;
        if ((!OffCd(bot, 642) && !LayOnHandsReady(bot)) || Judges(bot, CH_WRATH, WrathLean(bot, t) - 30))
            return false;
        Hit(bot, R_HOLY_AW_HELD);
        return true;
    }
    // Can this player stun, fear, root or blind a melee on it at once?
    bool CloseControlReady(Player* p)
    {
        for (uint32 first : { 408u, 853u, 12809u, 46968u, 5246u, 44572u, 122u, 5484u, 6789u, 30283u, 8122u, 64044u, 5211u, 22570u, 19503u, 49203u, 2094u, 1776u, 51490u, 50516u })
            if (PlayerKnowsReady(p, first))
                return true;
        return false;
    }
    bool BladestormWaits(Player* bot, Unit* t)
    {
        constexpr float STORM_YD = 8.f;
        constexpr uint32 MORTAL_STRIKE = 47486;
        if (!t || !t->IsPlayer() || !bot->HasSpell(MORTAL_STRIKE))
            return false;
        // Bladestorm while the Intercept is still flying is wasted: the gap closer is already the answer to the snare
        if (bot->HasUnitState(UNIT_STATE_CHARGING) || bot->GetDistance(t) > STORM_YD || BreaksOnHit(t) || ImmuneTarget(bot, t))
            return true;
        Player* foe = t->ToPlayer();
        bool const held = Controlled(t) || t->HasAuraType(SPELL_AURA_MOD_ROOT);
        int32 lean = 0;
        if (t->HasAura(MORTAL_STRIKE, bot->GetGUID()))   // less healing for the enemy meanwhile
            lean += 10;
        if (OffCd(bot, MORTAL_STRIKE) && bot->IsWithinMeleeRange(t) && MeleeLands(bot, t, true) >= STRIKE_POOR)
            lean -= 20;
        if (Snared(bot))   // it ends the hold of a root or snare
            lean += 25;
        else if (!Controlled(t) && CloseControlReady(foe))
            lean += 10;
        if (!held && !PlayerbotAI::IsMelee(foe))   // whoever fights from range walks out of the storm
            lean += Snared(t) ? 10 : -20;
        else if (held)
            lean += 10;
        if (bot->GetHealthPct() < 50.f)   // now or never
            lean += 25;
        if (t->GetHealthPct() < 45.f)
            lean += 20;
        if (t->HasAura(48792) || t->HasAura(871) || t->HasAura(5277) || t->HasAura(22812) || t->HasAura(498))   // Icebound Fortitude, Shield Wall, Evasion, Barkskin, Divine Protection
            lean -= 20;
        if (PlayerKnowsReady(foe, 642) || PlayerKnowsReady(foe, 45438))
            lean -= 15;
        return !Judges(bot, CH_BLADESTORM, lean);
    }

    bool DisarmPays(Player* bot, Player* foe)
    {
        if (foe->HasAuraType(SPELL_AURA_MOD_DISARM))
            return false;
        int32 lean = int32(MeleeLands(bot, foe, true)) - 50;
        lean += BurstUp(foe) || foe->HasAura(UNBREAKABLE_ARMOR) ? 30 : bot->GetHealthPct() >= 85.f ? -25 : 0;
        lean += bot->GetHealthPct() < 60.f ? 20 : 0;
        lean -= bot->GetShapeshiftForm() != FORM_DEFENSIVESTANCE ? 10 : 0;
        lean -= foe->getClass() == CLASS_DEATH_KNIGHT ? 10 : 0;
        lean -= foe->GetVictim() != bot ? 30 : 0;
        return Judges(bot, CH_DISARM, lean);
    }

    bool EarlyStunPays(Player* bot, Unit* t)
    {
        constexpr int32 STRIKE_RAGE = 450;   // Concussion Blow and Mortal Strike after it
        Player* foe = t->ToPlayer();
        if (!foe || Controlled(t) || !bot->IsWithinMeleeRange(t) || BreaksOnHit(t) || ImmuneTarget(bot, t))
            return false;
        int32 lean = 5;
        lean += (100 - int32(MeleeLands(bot, t, true))) / 2;
        lean += PowerUp(foe) ? 25 : 0;
        lean += t->IsNonMeleeSpellCast(false) ? 15 : 0;
        lean += bot->GetHealthPct() < 70.f ? 15 : 0;
        lean += t->GetHealthPct() < 45.f ? 10 : 0;
        lean -= EnemyBreakerReady(t, 1u << MECHANIC_STUN) ? 15 : 0;
        lean -= int32(bot->GetPower(POWER_RAGE)) < STRIKE_RAGE ? 10 : 0;
        return Judges(bot, CH_EARLY_STUN, lean);
    }

    bool RegenerationPays(Player* bot, St const& s, Unit* t)
    {
        float const hp = bot->GetHealthPct(), lost = HpDrop(bot, s);   // in 3 s
        int32 lean = hp >= 85.f ? -60 : hp >= 70.f ? -15 : hp >= 35.f ? 15 : -10;
        lean += Controlled(t) || t->HasAuraType(SPELL_AURA_MOD_ROOT) || (Snared(t) && bot->GetDistance(t) > 8.f) ? 25 : 0;
        lean -= lost > 0.f && hp / lost < 1.f ? 40 : 0;                // dead within 3 s: a stun, a strike or Last Stand
        if (Aura const* wish = bot->GetAura(12292))   // it ends every Enrage and blocks new ones for 10 s, Death Wish too
            lean -= wish->GetDuration() > 10000 ? 30 : 10;
        return Judges(bot, CH_REGENERATION, lean);
    }

    bool OverpowerFirst(Player* bot, Unit* t)
    {
        if (bot->getClass() != CLASS_WARRIOR || bot->GetMostPointsTalentTree() != 0 || !t || !t->IsPlayer() || !bot->IsWithinMeleeRange(t) || BreaksOnHit(t)
            || bot->HasAura(46924) || (!bot->GetComboPoints(t) && !bot->HasAura(60503)))
            return false;
        SpellInfo const* si = sSpellMgr->GetSpellInfo(KnownRank(bot, 7384));
        if (!si || (DryCast(bot, si, t, false, true) != SPELL_CAST_OK && !OverpowerStance(bot, t, si, true)))
            return false;
        int32 lean = 25;
        lean += t->GetHealthPct() < 35.f ? 20 : 0;
        lean -= bot->GetHealthPct() < 35.f ? 45 : bot->GetHealthPct() < 50.f ? 15 : 0;
        lean -= t->isMoving() && t->GetVictim() != bot ? 20 : 0;   // it is leaving: the slow counts for more
        return Judges(bot, CH_OVERPOWER, lean);
    }

    uint32 StunStrike(Player* bot, Unit* t, bool withinStun)
    {
        constexpr int32 STUN_LEFT_MS = 300, KIDNEY_ENERGY = 25;
        constexpr uint32 MUTILATE = 1329, HEMORRHAGE = 16511, SINISTER_STRIKE = 1752, BACKSTAB = 53, SLICE_AND_DICE = 5171, ADRENALINE_RUSH = 13750, ENVENOM = 32645, EVISCERATE = 2098;
        if (bot->getClass() != CLASS_ROGUE || !t || !t->IsPlayer() || !bot->IsWithinMeleeRange(t) || Stealthed(bot) || BreaksOnHit(t) || ImmuneTarget(bot, t)
            || !OwnStunOn(bot, t, STUN_LEFT_MS) || bot->HasAura(SHADOW_DANCE))   // Shadow Dance has its own order
            return 0;
        uint8 const points = bot->GetComboPoints(t);
        bool const kidneyNext = points >= 4 && KidneyShotDue(bot, t);   // the points and its energy are kept
        uint32 id = 0;
        if (points >= 4 && !kidneyNext)
            id = KnownRank(bot, ENVENOM) && t->HasAuraState(AURA_STATE_DEADLY_POISON, sSpellMgr->GetSpellInfo(KnownRank(bot, ENVENOM)), bot) ? KnownRank(bot, ENVENOM) : KnownRank(bot, EVISCERATE);
        else if (uint32 const mutilate = KnownRank(bot, MUTILATE))
            id = mutilate;
        else if (uint32 const hemorrhage = KnownRank(bot, HEMORRHAGE))
            id = HasDagger(bot) && !t->HasInArc(float(M_PI), bot) ? KnownRank(bot, BACKSTAB) : hemorrhage;
        else
            id = KnownRank(bot, SINISTER_STRIKE);
        SpellInfo const* si = id ? sSpellMgr->GetSpellInfo(id) : nullptr;
        if (!si)
            return 0;
        int32 const missing = si->CalcPowerCost(bot, si->GetSchoolMask()) + (kidneyNext ? KIDNEY_ENERGY : 0) - int32(bot->GetPower(POWER_ENERGY));
        if (missing > 0 && (!withinStun || !OwnStunOn(bot, t, STUN_LEFT_MS + missing * (bot->HasAura(ADRENALINE_RUSH) ? 50 : 100))))   // 10 energy a second, 20 in the rush
            return 0;
        bool const plate = t->getClass() == CLASS_WARRIOR || t->getClass() == CLASS_PALADIN || t->getClass() == CLASS_DEATH_KNIGHT;
        int32 lean = 15 + 100 - int32(MeleeLands(bot, t, true, true));   // and what it avoids when it is free
        lean += t->GetHealthPct() < 45.f ? 20 : 0;
        lean -= plate && t->GetHealthPct() >= 75.f && points >= 2 && !bot->HasAura(KnownRank(bot, SLICE_AND_DICE)) ? 35 : 0;
        return Judges(bot, CH_STUN_STRIKE, lean) ? id : 0;
    }

    constexpr uint64 TRACE_IDLE_MS = 3000;
    void StockTrace(Player* bot, PlayerbotAI* ai, St& s, Unit* t, uint64 now)
    {
        if (!bot->duel || bot->duel->State != DUEL_STATE_IN_PROGRESS)
            return;
        if (!s.traceFrom || now - s.traceSeen > 1000)
            s.traceFrom = now;
        s.traceSeen = now;
        if (bot->IsNonMeleeSpellCast(false, false, true) || Controlled(bot) || bot->HasUnitState(UNIT_STATE_STUNNED)
            || bot->HasUnitFlag(UNIT_FLAG_SILENCED) || bot->HasUnitFlag(UNIT_FLAG_PACIFIED) || bot->HasUnitFlag(UNIT_FLAG_DISARMED)
            || bot->HasAura(46924) || bot->HasAura(19263) || Controlled(t) || ImmuneTarget(bot, t) || PlayerbotAI::IsHeal(bot))
        {
            s.traceFrom = now;
            return;
        }
        if (Aura* mw = bot->getClass() == CLASS_SHAMAN ? bot->GetAura(53817) : nullptr; mw && mw->GetStackAmount() >= 5)
        {
            if (!s.maelFrom)
                s.maelFrom = now, s.nextMael = now + 3000;
            else if (now >= s.nextMael)
            {
                s.nextMael = now + 3000;
                SpellInfo const* probe = sSpellMgr->GetSpellInfo(585);
                Note(bot, Acore::StringFormat("TRACE maelstrom 5 stacks unspent {:.1f} s: global cooldown {}, {:.0f} yd, hp {:.0f}%, moving {}, mana {:.0f}%",
                    (now - s.maelFrom) / 1000.f, probe && bot->GetSpellHistory()->HasGlobalCooldown(probe) ? "running" : "free",
                    bot->GetDistance(t), bot->GetHealthPct(), bot->isMoving() ? "yes" : "no", bot->GetPowerPct(POWER_MANA)));
            }
        }
        else
            s.maelFrom = 0;
        uint64 last = std::max(LastOwnCast(bot), s.traceFrom);
        if (now - last < TRACE_IDLE_MS || now < s.nextTrace)
            return;
        s.nextTrace = now + TRACE_IDLE_MS;
        Engine* e = ai->GetCurrentEngine();
        std::string strategies = e ? e->ListStrategies() : "";
        if (strategies.size() > 220)
            strategies.resize(220);
        Unit* stockT = ai->GetAiObjectContext()->GetValue<Unit*>("current target")->Get();
        Powers pw = bot->getPowerType();
        std::string runes;   // a pause of a death knight is a mistake only with runes to spend
        if (bot->getClass() == CLASS_DEATH_KNIGHT)
            for (uint8 i = 0; i < MAX_RUNES; ++i)
                runes += bot->GetRuneCooldown(i) ? '-' : "BUFD"[bot->GetCurrentRune(i)];
        SpellInfo const* gcdProbe = sSpellMgr->GetSpellInfo(585);
        Note(bot, Acore::StringFormat("TRACE idle {:.1f} s: global cooldown {}, in a group {}{}, stock target {}, victim {}, {:.0f} yd, in sight {}, "
            "moving {}, form {}, power {} of {}{}{}, combo points {}, silenced {}, pacified {}, rooted {}, target{}{}{}; strategies {}",
            (now - last) / 1000.f, gcdProbe && bot->GetSpellHistory()->HasGlobalCooldown(gcdProbe) ? "running" : "free",
            bot->GetGroup() ? "yes" : "no", e ? "" : " (no engine)", stockT ? stockT->GetName() : "none",
            bot->GetVictim() ? bot->GetVictim()->GetName() : "none", bot->GetDistance(t), bot->IsWithinLOSInMap(t) ? "yes" : "no",
            bot->isMoving() ? "yes" : "no", uint32(bot->GetShapeshiftForm()), bot->GetPower(pw), bot->GetMaxPower(pw),
            runes.empty() ? "" : ", runes ready ", runes, uint32(bot->GetComboPoints(t)), bot->HasUnitFlag(UNIT_FLAG_SILENCED) ? "yes" : "no", bot->HasUnitFlag(UNIT_FLAG_PACIFIED) ? "yes" : "no",
            bot->HasAuraType(SPELL_AURA_MOD_ROOT) ? "yes" : "no", Controlled(t) ? " controlled" : "", ImmuneTarget(bot, t) ? " immune" : "",
            (!Controlled(t) && !ImmuneTarget(bot, t)) ? " free" : "", strategies));
    }

    // A bot casting its own spell stops it to interrupt the target's heal or control cast (Polymorph,
    // Fear, Cyclone, Hex...) once the human reaction delay of that cast is over, when its own interrupt can go now. Damage casts are
    // not worth the own cast. Called from Kit before its "bot is casting" return; shares the reaction timer (intSeen/intSpell/intAt)
    // with the interrupt step, which runs when the bot is not casting. Source: Engadget 2010-02-11 (stop-cast to interrupt); timings are our choice.
    bool StopCastTick(Player* bot, St& s, Unit* t)
    {
        uint64 now = NowMs();
        if (!t->IsPlayer() || now < s.nextInt || Controlled(bot) || bot->HasUnitFlag(UNIT_FLAG_SILENCED))
            return false;
        Spell* cs = t->GetCurrentSpell(CURRENT_GENERIC_SPELL);
        Spell* ch = t->GetCurrentSpell(CURRENT_CHANNELED_SPELL);
        Spell* c = cs ? cs : ch;
        if (!c)
            return false;
        SeeCast(s, c, now);
        bool const late = cs ? (cs->GetCastTimeRemaining() > 400) : true;
        SpellInfo const* csi = c->GetSpellInfo();
        bool const heal = HealSpell(csi);
        bool const intControl = ControlCast(csi);
        if (now < s.intAt || !late || !(heal || intControl))
            return false;
        Spell* own = bot->GetCurrentSpell(CURRENT_GENERIC_SPELL);
        if (!own)
            own = bot->GetCurrentSpell(CURRENT_CHANNELED_SPELL);
        if (!own || own->IsTriggered())
            return false;
        uint32 kick = OwnInterruptReady(bot, t);
        SpellInfo const* ksi = kick ? sSpellMgr->GetSpellInfo(kick) : nullptr;
        if (!ksi || DryCast(bot, ksi, t, false) != SPELL_CAST_OK)
            return false;
        uint32 ownId = own->GetSpellInfo()->Id;
        bot->InterruptNonMeleeSpells(false);
        SpellCastResult kr = bot->CastSpell(t, kick, false);
        if (AmdwowBotVerifyActive())
            AmdwowBotVerifyMark(Acore::StringFormat("STOPCAST {}: own spell {} cancelled to interrupt {}'s {} ({}) with {}: {}", bot->GetName(), ownId,
                t->GetName(), csi->Id, heal ? "heal" : "control", kick, kr == SPELL_CAST_OK ? std::string("cast") : "FAILED " + std::to_string(uint32(kr))));
        if (kr != SPELL_CAST_OK)
            return false;
        Hit(bot, R_STOPCAST_INT);
        if (heal)
            Hit(bot, R_INT_HEAL);
        s.nextInt = now + 3000;
        return true;
    }

    // A Spell Reflection comes up while the bot casts at that warrior: it stops the cast if that would end while the reflection lasts
    // (a reflected Cyclone costs its druid 6 s). Our choice: no WotLK guide found that says it in so many words. The reaction time is
    // the one for a cast bar.
    bool StopReflectedCast(Player* bot, St& s)
    {
        Spell* own = bot->GetCurrentSpell(CURRENT_GENERIC_SPELL);
        Unit* at = own && own->getState() == SPELL_STATE_PREPARING && !own->IsTriggered() ? own->m_targets.GetUnitTarget() : nullptr;
        uint32 const left = at && at != bot && Reflectable(own->GetSpellInfo()) ? ReflectionLeftMs(at) : 0;
        if (!left)
        {
            s.reflectSeenAt = 0;
            return false;
        }
        uint64 const now = NowMs();
        if (!s.reflectSeenAt)
            s.reflectSeenAt = now + ReactMs();
        int32 const rest = own->GetCastTimeRemaining();
        if (now < s.reflectSeenAt || rest <= 0 || uint32(rest) >= left)
            return false;
        Note(bot, Acore::StringFormat("STOPCAST {} at {}'s Spell Reflection ({} ms of the cast, {} ms of the reflection left)", own->GetSpellInfo()->SpellName[0],
            at->GetName(), rest, left));
        bot->InterruptNonMeleeSpells(false);
        Hit(bot, R_BAIT_DEFENSE);
        s.reflectSeenAt = 0;
        return true;
    }

    bool LastResort(Player* bot, PlayerbotAI* ai, St& s, Unit* t, uint64 now)
    {
        float const hp = bot->GetHealthPct();
        float const danger = DangerShift(bot, s);
        if (hp > KIT_CRITICAL_HP + danger || bot->HasAura(642) || bot->HasAura(45438) || bot->HasAura(19263) || bot->HasAura(47585))   // already safe
            return false;
        if (DefenseWaits(bot))   // for the defensives and the heals below, or a small heal would go before the big one
            return false;
        if (bot->IsNonMeleeSpellCast(false, false, true))
        {
            // its own attack spell is given up for a full immunity that can go this moment (a Frostbolt was finished at 7 % with Ice Block ready); a heal is not
            uint32 const id = bot->getClass() == CLASS_MAGE ? 45438 : bot->getClass() == CLASS_PALADIN ? 642 : 0;
            SpellInfo const* si = id ? sSpellMgr->GetSpellInfo(id) : nullptr;
            Spell const* cur = bot->GetCurrentSpell(CURRENT_GENERIC_SPELL) ? bot->GetCurrentSpell(CURRENT_GENERIC_SPELL) : bot->GetCurrentSpell(CURRENT_CHANNELED_SPELL);
            if (!si || !cur || now < s.nextLast || cur->GetSpellInfo()->IsPositive() || !bot->HasSpell(id) || hp > (id == 642 ? 35.f : 20.f) + danger || !OffCd(bot, id)
                || bot->GetSpellHistory()->HasGlobalCooldown(si) || (id == 45438 && bot->HasAura(41425))   // Hypothermia
                || (id == 642 && (bot->HasAura(SPELL_FORBEARANCE) || bot->HasAura(SPELL_AW_MARKER))))
                return false;
            bot->InterruptNonMeleeSpells(false);
        }
        // Two lifesavers stay 4 s apart above 20 %, one global cooldown apart below: stacked when dying, spread when not. A heal locks no defensive.
        if (now >= s.nextLast && TryKit(bot, ai, s, t, { K_DEF }, false, "last resort"))
        {
            s.nextLast = now + (hp > 20.f ? 4000 : 1500);
            s.nextDef = now + 4000;
            return true;
        }
        // a Feral druid stays in Cat Form against a player (its panic heal has its own rule)
        bool const tidal = OffCd(bot, 55198);
        if (now < s.nextHeal || (bot->getClass() == CLASS_DRUID && AiFactory::GetPlayerSpecTab(bot) == DRUID_TAB_FERAL)
            || !TryKit(bot, ai, s, t, { K_IHEAL }, false, "last resort"))
            return false;
        // Nature's Swiftness and Tidal Force: no global cooldown and no heal of their own, the heal follows at once
        s.nextHeal = bot->HasAura(16188) || bot->HasAura(17116) || (tidal && !OffCd(bot, 55198)) ? now : now + 1500;
        return true;
    }

    // mage decurse: the
    // kit's cleanse stands behind the mage's own casts, which act on nearly every free global cooldown, so it is hardly reached. A mage takes
    // an impairing curse (Tongues, Exhaustion) off first. SOURCE: Icy Veins Frost PvP (Remove Curse: "only relevant against Warlocks").
    // Throttle as the kit's cleanse for a damage dealer (10 s), taken only when the spell went out.
    bool MageDecurse(Player* bot, PlayerbotAI* ai, St& s, uint64 now)
    {
        if (now < s.nextCleanse || !(HostileDispels(bot) & (1u << DISPEL_CURSE)))
            return false;
        uint32 id = SpellId(ai, "remove curse");
        if (!id || !bot->HasSpell(id) || !CastWhy(bot, bot, id, "curse on self", s))
            return false;
        s.nextCleanse = now + 10000;
        Note(bot, "CLEANSE Remove Curse (mage, before its own casts)");
        return true;
    }

    void Kit(Player* bot, PlayerbotAI* ai, St& s, Unit* t)
    {
        uint64 now = NowMs();
        SampleHp(bot, s);
        StockTrace(bot, ai, s, t, now);
        // the kit's KF_BREAKS hold for an own breakable CC that another path cast (OwnCcLanded); the same
        // window length cap as the kit's longest (Blind 10.5 s), the aura's own duration otherwise
        // a hold started here ends as soon as THIS bot's aura is gone (the hold block below tests any caster's
        // breakable CC, roots included, so an ally's root must not keep it up after the own CC broke early)
        if (cfg.ownCcHold)
        {
            bool on = OwnCcOn(bot, t);
            HoldWolves(bot, t, on);
            if (on)
                if (Pet* pet = bot->GetPet(); pet && pet->IsAlive() && pet->GetVictim() == t)
                {
                    pet->AttackStop();
                    if (pet->GetCharmInfo())
                        pet->GetCharmInfo()->SetIsCommandAttack(false);
                    ++petHolds;
                    Hit(bot, R_OWN_CC_PET);
                }
            uint64 until = 0;
            bool held = false;
            {
                std::lock_guard l(ownCcLock);
                auto it = ownCc.find(bot->GetGUID().GetCounter());
                if (it != ownCc.end() && it->second.target == t->GetGUID())
                {
                    until = it->second.until;
                    held = it->second.held;
                    it->second.held = on && (held || s.holdTarget != t->GetGUID());
                }
            }
            // an Elemental or Restoration shaman goes on casting behind its Hex: the hold on its damage spells (SpellUnsafeInner) lets the first bolt land as it ends
            if (on && s.holdTarget != t->GetGUID() && !(bot->getClass() == CLASS_SHAMAN && !PlayerbotAI::IsMelee(bot)))
            {
                s.holdTarget = t->GetGUID();
                s.holdUntil = std::min<uint64>(until, now + 10500);
                bot->AttackStop();
                Hit(bot, R_OWN_CC_HOLD);
            }
            else if (!on && held && s.holdTarget == t->GetGUID())
                s.holdUntil = 0;   // the hold block hands over on its next pass
        }
        // The last-resort buttons before everything else and on their own timer: a trinket or a small defensive pressed 2 s ago no longer locks Ice Block
        if (LastResort(bot, ai, s, t, now))
            return;
        if (!bot->IsNonMeleeSpellCast(false, false, true) && now >= s.nextDef)
        {
            float hp0 = bot->GetHealthPct();
            Style st0 = StyleOf(bot);
            if (hp0 < st0.defHp)
            {
                bool meleeOnMe = t->GetVictim() == bot && t->IsWithinMeleeRange(bot) && PlayerbotAI::IsMelee(t->ToPlayer() ? t->ToPlayer() : bot);
                if (TryKit(bot, ai, s, t, { K_DEF }, false, "low health", meleeOnMe ? KF_ANTIMELEE : 0)
                    || TryKit(bot, ai, s, t, { K_DEF }, false, "low health") || UseHealthstone(bot) || UseGear(bot, 2))
                {
                    s.nextDef = now + 4000;
                    return;
                }
            }
        }
        if (!bot->IsNonMeleeSpellCast(false, false, true) && Mobility(bot, ai, s, t))
            return;
        if (cfg.hunterKite && bot->getClass() == CLASS_HUNTER && MeleeThreat(t) && HunterRangePlay(bot, ai, s, t, now))
            return;
        if ((bot->duel || bot->getClass() == CLASS_PRIEST || bot->getClass() == CLASS_WARLOCK) && bot->getClass() != CLASS_MAGE && RangedBot(bot))
        {
            static constexpr uint32 gcdRef[] = { 686, 585, 403, 5176 };   // Shadow Bolt, Smite, Lightning Bolt, Wrath (rank 1)
            bool gcd = false;
            for (uint32 id : gcdRef)
                if (SpellInfo const* gi = sSpellMgr->GetSpellInfo(id); gi && bot->HasSpell(id) && bot->GetSpellHistory()->HasGlobalCooldown(gi))
                    gcd = true;
            if (!s.mageBusyAt || gcd || (bot->isMoving() && bot->getClass() != CLASS_WARLOCK) || Controlled(bot) || bot->IsNonMeleeSpellCast(false, false, true))
                s.mageBusyAt = now;
            else if (bot->getClass() == CLASS_PRIEST && (bot->HasAura(SPELL_SHADOWFORM) || bot->GetMostPointsTalentTree() == 2) && t->IsPlayer() && now - s.mageBusyAt >= 1500
                     && !bot->HasUnitFlag(UNIT_FLAG_SILENCED) && !bot->HasUnitFlag(UNIT_FLAG_PACIFIED) && !Controlled(t) && !ImmuneTarget(bot, t) && bot->IsWithinLOSInMap(t) && bot->GetDistance(t) < 30.f)
            {
                float pd = bot->GetDistance(t);
                FaceNow(bot, t);
                char const* done = nullptr;
                if (uint32 id = SpellId(ai, "psychic scream"); !done && id && bot->HasSpell(id) && pd <= 8.f && MeleeThreat(t) && CastWhy(bot, bot, id, "idle filler", s))
                    done = "psychic scream";
                if (uint32 id = SpellId(ai, "shadow word: death"); !done && id && bot->HasSpell(id) && bot->GetHealthPct() > 40.f && (t->GetHealthPct() < 35.f || t->HasUnitFlag(UNIT_FLAG_SILENCED)) && CastWhy(bot, t, id, "idle filler", s))
                    done = "shadow word: death";
                for (char const* n : { "devouring plague", "shadow word: pain" })
                    if (uint32 id = SpellId(ai, n); !done && id && bot->HasSpell(id) && !t->HasAura(id, bot->GetGUID()) && CastWhy(bot, t, id, "idle filler", s))
                        done = n;
                if (uint32 id = SpellId(ai, "mind blast"); !done && id && bot->HasSpell(id) && CastWhy(bot, t, id, "idle filler", s))
                    done = "mind blast";
                if (uint32 id = SpellId(ai, "mind flay"); !done && id && bot->HasSpell(id) && CastWhy(bot, t, id, "idle filler", s))
                    done = "mind flay";
                if (done)
                {
                    s.mageBusyAt = now;
                    Hit(bot, R_MAGE_IDLE_CAST);
                    Note(bot, Acore::StringFormat("IDLE FILL {} (no cast for 1.5 s, {:.0f} yd)", done, pd));
                    return;
                }
            }
            else if (bot->getClass() == CLASS_WARLOCK && t->IsPlayer() && now - s.mageBusyAt >= 1500 && !bot->HasUnitFlag(UNIT_FLAG_SILENCED)
                     && !Controlled(t) && !ImmuneTarget(bot, t) && bot->IsWithinLOSInMap(t) && bot->GetDistance(t) < 30.f)
            {
                // a missing Corruption or Curse of Agony (instants), else Drain Life; nothing onto a target held by the
                // warlock's own fear (Controlled above)
                FaceNow(bot, t);
                char const* done = nullptr;
                bool cursed = false;
                for (char const* n : { "curse of agony", "curse of the elements", "curse of exhaustion", "curse of tongues", "curse of weakness", "curse of doom" })
                    if (uint32 id = SpellId(ai, n); id && t->HasAura(id, bot->GetGUID()))
                        cursed = true;
                // A walking warlock counts as idle too: the step above resets the clock on every move, so Demonology would walk beside its enemy with
                // instants ready. On the move CastWhy lets only instants through. Shadowflame: a melee in front within 8 yd (guide: slow / peel).
                if (uint32 id = SpellId(ai, "shadowflame"); id && (bot->GetMostPointsTalentTree() != 0 || bot->isMoving()) && bot->HasSpell(id) && bot->GetDistance(t) <= 8.f && MeleeThreat(t)
                    && CastWhy(bot, bot, id, "idle filler", s))
                    done = "shadowflame";
                if (uint32 id = SpellId(ai, "corruption"); !done && id && bot->HasSpell(id) && !t->HasAura(id, bot->GetGUID()) && CastWhy(bot, t, id, "idle filler", s))
                    done = "corruption";
                if (uint32 id = SpellId(ai, "curse of agony"); !done && !cursed && id && bot->HasSpell(id) && !(ChosenCurseFirst(bot, t) && CurseCanFire(bot, t))
            && CastWhy(bot, t, id, "idle filler", s))
                    done = "curse of agony";
                if (bot->GetMostPointsTalentTree() == 0)
                {
                    uint32 ua = SpellId(ai, "unstable affliction"), haunt = SpellId(ai, "haunt"), sb = SpellId(ai, "shadow bolt");
                    if (!done && ua && bot->HasSpell(ua) && !t->HasAura(ua, bot->GetGUID()) && CastWhy(bot, t, ua, "idle filler", s))
                        done = "unstable affliction";
                    if (!done && haunt && bot->HasSpell(haunt) && !t->HasAura(haunt, bot->GetGUID()) && CastWhy(bot, t, haunt, "idle filler", s))
                        done = "haunt";
                    if (!done && sb && bot->HasSpell(sb) && CastWhy(bot, t, sb, "idle filler", s))
                        done = "shadow bolt";
                }
                if (bot->GetMostPointsTalentTree() == 1)
                {
                    bool const core = bot->HasAura(47383) || bot->HasAura(71162) || bot->HasAura(71165);
                    if (bot->GetHealthPct() < 60.f && MeleeThreat(t) && bot->GetDistance(t) <= 8.f)
                    {
                        if (uint32 id = SpellId(ai, "death coil"); !done && id && bot->HasSpell(id) && CastWhy(bot, t, id, "idle filler", s))
                            done = "death coil";
                        if (uint32 id = SpellId(ai, "fear"); !done && id && bot->HasSpell(id) && t->GetDiminishing(DIMINISHING_FEAR) < DIMINISHING_LEVEL_3
                            && !t->IsImmunedToSpell(sSpellMgr->GetSpellInfo(id)) && CastWhy(bot, t, id, "idle filler", s))
                            done = "fear";
                    }
                    if (uint32 id = SpellId(ai, "incinerate"); !done && core && id && bot->HasSpell(id) && CastWhy(bot, t, id, "idle filler", s))
                        done = "incinerate";
                    if (uint32 id = SpellId(ai, "immolate"); !done && id && !ImmolateReplacesUA(bot, t) && bot->HasSpell(id) && !t->HasAura(id, bot->GetGUID()) && CastWhy(bot, t, id, "idle filler", s))
                        done = "immolate";
                    if (uint32 id = SpellId(ai, "shadow bolt"); !done && id && bot->HasSpell(id) && CastWhy(bot, t, id, "idle filler", s))
                        done = "shadow bolt";
                }
                // Destruction's filler is Incinerate (WT / IV)
                if (bot->GetMostPointsTalentTree() == 2)
                    if (uint32 id = SpellId(ai, "incinerate"); !done && id && bot->HasSpell(id) && CastWhy(bot, t, id, "idle filler", s))
                        done = "incinerate";
                if (uint32 id = SpellId(ai, "drain life"); !done && id && bot->HasSpell(id) && CastWhy(bot, t, id, "idle filler", s))
                    done = "drain life";
                if (uint32 id = SpellId(ai, "immolate"); !done && id && !ImmolateReplacesUA(bot, t) && bot->HasSpell(id) && !t->HasAura(id, bot->GetGUID()) && CastWhy(bot, t, id, "idle filler", s))
                    done = "immolate";
                for (char const* n : { "incinerate", "searing pain" })
                    if (uint32 id = SpellId(ai, n); !done && id && bot->HasSpell(id) && CastWhy(bot, t, id, "idle filler", s))
                        done = n;
                if (done)
                {
                    s.mageBusyAt = now;
                    Hit(bot, R_MAGE_IDLE_CAST);
                    Note(bot, Acore::StringFormat("IDLE FILL {} (no cast for 1.5 s, {:.0f} yd)", done, bot->GetDistance(t)));
                    return;
                }
            }
            if (bot->duel && now - s.mageBusyAt >= 3000 && now >= s.nextIdleNote)
            {
                s.nextIdleNote = now + 3000;
                Note(bot, Acore::StringFormat("IDLE 3 s, {:.0f} yd, in sight {}, target {}{}{}; silenced {}, pacified {}, mana {:.0f}%, pet {}",
                    bot->GetDistance(t), bot->IsWithinLOSInMap(t) ? "yes" : "no", t->HasAuraType(SPELL_AURA_MOD_ROOT) ? "rooted" : "free",
                    Controlled(t) ? " controlled" : "", ImmuneTarget(bot, t) ? " immune" : "",
                    bot->HasUnitFlag(UNIT_FLAG_SILENCED) ? "yes" : "no", bot->HasUnitFlag(UNIT_FLAG_PACIFIED) ? "yes" : "no",
                    bot->GetPowerPct(POWER_MANA), bot->GetPet() && bot->GetPet()->IsAlive() ? "out" : "none"));
            }
        }
        if (bot->getClass() == CLASS_MAGE && t->IsPlayer() && ((bot->duel && bot->duel->Opponent == t) || (!bot->duel && cfg.scope))
            && (MageDecurse(bot, ai, s, now) || MagePoly(bot, ai, s, t, now) || MageBarrageStanding(bot, ai, t) || MageWindows(bot, ai, s, t, now)
                || MageDuelInstants(bot, ai, s, t, now)))
            return;
        if (now < s.kiteUntil)
            return;   // walking off: no cast that would stop the walk
        // walk-off or Disengage over: a hunter turns back to the target (Auto Shot fails UNIT_NOT_INFRONT while it stands facing away)
        if (bot->getClass() == CLASS_HUNTER && !bot->isMoving() && !bot->HasInArc(float(M_PI), t))
        {
            FaceNow(bot, t);
            ++hunterFaceBacks;
        }
        // the stop-cast check has to come BEFORE this return (in the interrupt step below
        // a casting bot would never reach it)
        if (bot->IsNonMeleeSpellCast(false, false, true) && (StopReflectedCast(bot, s) || StopCastTick(bot, s, t)))
            return;
        if (bot->IsNonMeleeSpellCast(false, false, true) || !bot->IsWithinLOSInMap(t))
            return;
        float hp = bot->GetHealthPct(), thp = t->GetHealthPct(), dist = bot->GetDistance(t);
        bool tControlled = Controlled(t);
        Style st = StyleOf(bot);
        if (bot->getClass() == CLASS_WARLOCK && bot->HasAura(47241) && hp < 60.f && t->IsPlayer() && dist < 30.f && !Controlled(t) && !ImmuneTarget(bot, t)
            && !bot->HasUnitFlag(UNIT_FLAG_SILENCED))
            if (uint32 coil = SpellId(ai, "death coil"); coil && bot->HasSpell(coil) && Ready(bot, coil) && CastWhy(bot, t, coil, "Death Coil in Metamorphosis", s))
            {
                Hit(bot, R_META_COIL);
                Note(bot, Acore::StringFormat("DEATH COIL in Metamorphosis (hp {:.0f}%, {:.0f} yd)", hp, dist));
                return;
            }
        constexpr int32 IMMUNE_MIN_MS = 2000;
        constexpr float IMMUNE_HEAL_HP = 70.f, HUNTER_TRAP_YD = 8.f;
        constexpr float WARLOCK_NEAR_YD = 10.f, WARLOCK_AWAY_YD = 15.f;
        auto hunterMends = [&]()
        {
            Pet* pet = bot->GetPet();
            uint32 const mp = SpellId(ai, "mend pet");
            if (!pet || !pet->IsAlive() || pet->GetHealthPct() >= IMMUNE_HEAL_HP || pet->HasAura(mp) || !CastDry(bot, pet, mp))
                return false;
            Hit(bot, R_IMMUNE_HEAL);
            Note(bot, "IMMUNE target: Mend Pet meanwhile");
            return true;
        };
        auto hunterTraps = [&]()
        {
            if (dist > HUNTER_TRAP_YD || !CastDry(bot, bot, SpellId(ai, "frost trap")))
                return false;
            Hit(bot, R_IMMUNE_TRAP);
            Note(bot, "IMMUNE target: Frost Trap at its feet for when it comes out");
            return true;
        };
        if ((bot->getClass() == CLASS_WARLOCK || (!PlayerbotAI::IsMelee(bot) && !PlayerbotAI::IsHeal(bot))) && t->IsPlayer()
            && ImmuneLeftMs(bot, t) > IMMUNE_PRECAST_MS && t->GetVictim() == bot && dist < WARLOCK_NEAR_YD
            && !bot->HasAuraType(SPELL_AURA_MOD_ROOT) && !bot->IsNonMeleeSpellCast(false, false, true) && now >= s.nextImmuneCast
            // Shadow priest with Mass Dispel ready against a bubble or Ice Block strips it instead of running 15 yd
            // off. Warcraft Tavern Shadow PvP: Mass Dispel "can even remove things like Ice Block or Divine Shield".
            && !(bot->getClass() == CLASS_PRIEST && ShieldImmune(bot, t) && bot->HasSpell(32375) && Ready(bot, 32375) && !bot->HasUnitFlag(UNIT_FLAG_SILENCED)))
        {
            if (bot->getClass() == CLASS_HUNTER && (hunterTraps() || hunterMends()))
                return;   // both instant, and out of reach once the run holds
            s.nextImmuneCast = now + 1500;
            if (bot->getClass() == CLASS_WARLOCK && bot->HasAura(48018) && OffCd(bot, 48020) && CircleTeleportGains(bot, t) && !bot->HasUnitFlag(UNIT_FLAG_SILENCED) && CastSelf(bot, 48020))
            {
                Hit(bot, R_IMMUNE_KITE);
                Note(bot, Acore::StringFormat("IMMUNE target on me ({:.0f} yd): Demonic Circle: Teleport", dist));
                return;
            }
            float a = t->GetAngle(bot);
            float x = bot->GetPositionX() + WARLOCK_AWAY_YD * std::cos(a), y = bot->GetPositionY() + WARLOCK_AWAY_YD * std::sin(a), z = bot->GetPositionZ();
            if (AmdwowMove::Clip(bot, x, y, z) && bot->GetExactDist2d(x, y) > 6.f)
            {
                bot->GetMotionMaster()->Clear();
                AmdwowMove::MovePoint(bot, x, y, z);
                Pause(ai, 1400);
                if (bot->getClass() == CLASS_HUNTER)
                    s.kiteUntil = std::max<uint64>(s.kiteUntil, now + std::min(2000, ImmuneLeftMs(bot, t) - IMMUNE_PRECAST_MS));
                Hit(bot, R_IMMUNE_KITE);
                Note(bot, Acore::StringFormat("IMMUNE target on me ({:.0f} yd): run {:.0f} yd off", dist, bot->GetExactDist2d(x, y)));
                return;
            }
        }
        if (t->IsPlayer() && !PlayerbotAI::IsMelee(bot) && !PlayerbotAI::IsHeal(bot) && ImmunePrecast(bot, ai, s, t->ToPlayer(), ImmuneLeftMs(bot, t)))
            return;
        Aura const* deterrence = PlayerbotAI::IsMelee(bot) ? nullptr : t->GetAura(19263);
        if (t->IsPlayer() && now >= s.nextImmune && std::max(ImmuneLeftMs(bot, t), deterrence ? deterrence->GetDuration() : 0) >= IMMUNE_MIN_MS)
        {
            s.nextImmune = now + 1000;
            if (hp < IMMUNE_HEAL_HP && TryKit(bot, ai, s, t, { K_IHEAL, K_HEAL }, false, "target immune"))
            {
                Hit(bot, R_IMMUNE_HEAL);
                return;
            }
            if (bot->getClass() == CLASS_HUNTER && hunterMends())
                return;
            Unit* add = nullptr;
            for (Unit* a : bot->getAttackers())
                if (a && a != t && a->IsAlive() && !a->IsPlayer() && a->GetCharmerOrOwnerPlayerOrPlayerItself() == t->ToPlayer()
                    && bot->IsValidAttackTarget(a) && bot->GetDistance(a) < 40.f && (!add || bot->GetDistance(a) < bot->GetDistance(add)))
                    add = a;
            if (add)
            {
                s.immuneFrom = t->GetGUID();
                s.immuneAdd = add->GetGUID();
                HandOver(bot, ai, add);
                Hit(bot, R_IMMUNE_SWITCH);
                Note(bot, Acore::StringFormat("IMMUNE target ({} ms left): onto {} that is attacking it", ImmuneLeftMs(bot, t), add->GetName()));
                return;
            }
            if (bot->getClass() == CLASS_HUNTER && hunterTraps())
                return;
        }
        if (!s.walkFromHeld.IsEmpty())
        {
            if (now >= s.walkFromHeldUntil || t->GetGUID() != s.walkFromHeld)
                s.walkFromHeld.Clear();
            else if (!Controlled(t) && !t->HasAuraType(SPELL_AURA_MOD_ROOT) && !t->HasAuraState(AURA_STATE_FROZEN))
            {
                bot->GetMotionMaster()->Clear();
                bot->StopMoving();
                Pause(ai, 0);
                s.kiteUntil = 0;
                s.nextMove = now + 400;
                s.walkFromHeld.Clear();
            }
        }
        constexpr float FEAR_KILL_HP = 35.f;
        constexpr int32 FEAR_END_MS = 2500;
        if (bot->getClass() == CLASS_WARLOCK && t->IsPlayer() && now >= s.nextImmuneCast && dist < 30.f && !ImmuneTarget(bot, t)
            && !bot->IsNonMeleeSpellCast(false, false, true) && !bot->HasUnitFlag(UNIT_FLAG_SILENCED) && bot->IsWithinLOSInMap(t))
        {
            int32 fearLeft = 0;
            for (AuraEffect const* e : t->GetAuraEffectsByType(SPELL_AURA_MOD_FEAR))
                // Death Coil (a 3 s horror, also a fear aura) must not count as "my Fear ending", else a Shadow Bolt goes
                // ahead of the instant DoTs on a healthy target. Only the
                // "lands as it ends" timing skips it; a low target is still finished.
                if (e->GetCasterGUID() == bot->GetGUID()
                    && (thp < FEAR_KILL_HP || !(e->GetSpellInfo()->GetAllEffectsMechanicMask() & (1u << MECHANIC_HORROR))))
                    fearLeft = std::max(fearLeft, e->GetBase()->GetDuration());
            if (Pet* pet = bot->GetPet())
                if (Aura* a = t->GetAura(SPELL_SEDUCTION, pet->GetGUID()))
                    fearLeft = std::max(fearLeft, a->GetDuration());
            bool kill = thp < FEAR_KILL_HP;
            if (fearLeft > 0 && (kill || fearLeft <= FEAR_END_MS))
            {
                s.nextImmuneCast = now + 500;
                for (char const* n : kill ? std::vector<char const*>{ "shadowburn", "conflagrate", "chaos bolt", "shadow bolt", "incinerate", "searing pain" }
                                          : std::vector<char const*>{ "chaos bolt", "shadow bolt", "incinerate", "soul fire" })
                {
                    uint32 id = SpellId(ai, n);
                    if (!id || !bot->HasSpell(id) || !Ready(bot, id))
                        continue;
                    FaceNow(bot, t);
                    if (CastWhy(bot, t, id, kill ? "own Fear: target low" : "own Fear ending", s))
                    {
                        Hit(bot, R_FEAR_RELEASE);
                        Note(bot, Acore::StringFormat("FEAR {} onto my own Fear or Seduction ({}; target hp {:.0f}%, {} ms of it left)", n,
                            kill ? "the kill first" : "lands as it ends", thp, fearLeft));
                        return;
                    }
                }
            }
        }
        // Queued behind the target or into its stun, and the target faces the bot again before the swing: taken back
        if (Spell* queued = bot->GetCurrentSpell(CURRENT_MELEE_SPELL); queued && SwingBetter(bot, queued->m_targets.GetUnitTarget(), queued->GetSpellInfo()))
        {
            bot->InterruptSpell(CURRENT_MELEE_SPELL);
            Hit(bot, R_SWING_BETTER);
        }
        bool holding = s.holdTarget == t->GetGUID() && now < s.holdUntil && BreaksOnHit(t);
        if (holding && bot->getClass() == CLASS_HUNTER && cfg.hunterKite)
        {
            if (dist >= float(cfg.freezeOpenYd))
            {
                holding = false;
                s.holdUntil = 0;
                ++kiteFreezeOpens;
            }
            else if (!bot->isMoving())
            {
                ++kiteFreezeHolds;
                bot->AttackStop();
                float walked = WalkAway(bot, t, float(cfg.freezeOpenYd) - dist + 2.f);
                HunterWalkHold(bot, ai, s, walked, now);
                return;
            }
        }
        if (holding)
        {
            bot->AttackStop();
            Pause(ai, 800);
        }
        else if (s.holdTarget)
        {
            s.holdTarget.Clear();
            HandOver(bot, ai, t);   // window over: back at it
        }
        PetAssist(bot, s, t);
        if (!holding && CatBehind(bot, ai, s, t))
            return;
        constexpr float SIL_KILL_HP = 35.f, SIL_OWN_HP = 50.f;
        if (bot->getClass() == CLASS_HUNTER && !holding && t->IsPlayer() && CasterClass(t) && !Controlled(bot)
            && !t->GetCurrentSpell(CURRENT_GENERIC_SPELL) && !t->GetCurrentSpell(CURRENT_CHANNELED_SPELL)
            && !t->HasAuraType(SPELL_AURA_MOD_SILENCE) && !t->HasAuraType(SPELL_AURA_MOD_PACIFY_SILENCE) && !Controlled(t)
            && !BreaksOnHit(t) && !ImmuneTarget(bot, t))
            if (uint32 sil = SpellId(ai, "silencing shot"); sil && bot->HasSpell(sil) && Ready(bot, sil))
            {
                bool held = false;
                for (AuraType at : { SPELL_AURA_MOD_ROOT, SPELL_AURA_MOD_DECREASE_SPEED })
                    for (AuraEffect const* e : bot->GetAuraEffectsByType(at))
                        if (e->GetCasterGUID() == t->GetGUID())
                            held = true;
                char const* why = held ? "rooted or slowed by the caster" : t->GetHealthPct() < SIL_KILL_HP ? "kill window"
                    : bot->GetHealthPct() < SIL_OWN_HP ? "own health low" : nullptr;
                if (why)
                {
                    FaceNow(bot, t);
                    // Silencing Shot fails with SPELL_FAILED_TOO_CLOSE (128, min range 5 yd) if only Ready is checked:
                    // the same dry check the kit row uses
                    if (DryCast(bot, sSpellMgr->GetSpellInfo(sil), t, false) == SPELL_CAST_OK && bot->CastSpell(t, sil, false) == SPELL_CAST_OK)
                    {
                        Hit(bot, R_SILENCE_PRESSURE);
                        Note(bot, Acore::StringFormat("SILENCE Silencing Shot without a cast bar ({}; hp {:.0f}%, target hp {:.0f}%)", why,
                            bot->GetHealthPct(), t->GetHealthPct()));
                    }
                }
            }
        if (bot->getClass() == CLASS_HUNTER && !holding && t->IsPlayer() && (t->getClass() == CLASS_WARRIOR || t->getClass() == CLASS_ROGUE)
            && !Controlled(bot) && !Controlled(t) && !BreaksOnHit(t) && !ImmuneTarget(bot, t))
            if (uint32 sil = SpellId(ai, "silencing shot"); sil && bot->HasSpell(sil) && Ready(bot, sil))
            {
                FaceNow(bot, t);
                if (DryCast(bot, sSpellMgr->GetSpellInfo(sil), t, false) == SPELL_CAST_OK && bot->CastSpell(t, sil, false) == SPELL_CAST_OK)
                    Note(bot, "SHOT Silencing Shot for damage (nothing to silence)");
            }
        // a) interrupt: the target casts (a heal first), after a human reaction
        Spell* cs = t->GetCurrentSpell(CURRENT_GENERIC_SPELL);
        Spell* ch = t->GetCurrentSpell(CURRENT_CHANNELED_SPELL);
        if (!cs && !ch && s.intCommitted)
        {
            s.intCommitted = false;
            if (now <= s.intAt + 300 && now >= s.nextInt && !Controlled(bot)
                && TryKit(bot, ai, s, t, { K_INT }, false, "interrupt pressed on a cast that was cancelled (baited)"))
            {
                Hit(bot, R_JUKE_BAITED);
                if (AmdwowBotVerifyActive())
                    AmdwowBotVerifyMark(Acore::StringFormat("JUKE baited {}: interrupt committed on {}'s spell {}, the cast was cancelled", bot->GetName(), t->GetName(), s.intSpell));
                s.nextInt = now + 3000;
                return;
            }
        }
        if ((cs || ch) && now >= s.nextInt)
        {
            Spell* c = cs ? cs : ch;
            SeeCast(s, c, now);
            bool late = cs ? (cs->GetCastTimeRemaining() > 400) : true;
            bool heal = HealSpell(c->GetSpellInfo());
            if (bot->getClass() == CLASS_HUNTER && cs && now >= s.intAt && late && !cs->GetSpellInfo()->IsPositive()
                && cs->GetSpellInfo()->CalcCastTime() > 0 && bot->GetDistance(t) <= 15.f && !ImmuneTarget(bot, t))
            {
                uint32 sil = SpellId(ai, "silencing shot"), sc = SpellId(ai, "scatter shot");
                if (!(sil && Ready(bot, sil)) && sc && Ready(bot, sc))
                {
                    FaceNow(bot, t);
                    if (bot->CastSpell(t, sc, false) == SPELL_CAST_OK)
                    {
                        Hit(bot, R_SCATTER_INT);
                        Note(bot, Acore::StringFormat("INTERRUPT Scatter Shot (second interrupt on {}; Silencing Shot not ready)", cs->GetSpellInfo()->SpellName[0]));
                        s.nextInt = now + 3000;
                        return;
                    }
                }
            }
            bool const intSaved = IntSaved(bot, t, c->GetSpellInfo());
            if (cs && late && !intSaved && t->IsPlayer() && now >= s.intCommitAt && now < s.intAt)
                s.intCommitted = true;
            if (intSaved)
                Hit(bot, R_INT_SAVED);
            else
            // a stun goes into a cast only for a heal, a control or the own life; else it stays for the kill or the rescue
            if (now >= s.intAt && late && (TryKit(bot, ai, s, t, { K_INT }, false, heal ? "interrupt a heal" : "interrupt")
                || ((heal || hp < 35.f || ControlCast(c->GetSpellInfo())) && TryKit(bot, ai, s, t, { K_STUN }, false, heal ? "interrupt a heal" : "interrupt"))))
            {
                if (heal)
                    Hit(bot, R_INT_HEAL);
                s.nextInt = now + 3000;
                return;
            }
            if (bot->getClass() == CLASS_ROGUE && bot->GetMostPointsTalentTree() == 1 && cs && now >= s.intAt && late
                && cs->GetSpellInfo()->CalcCastTime() > 0 && !ImmuneTarget(bot, t) && !Stealthed(bot))
            {
                uint32 gg = SpellId(ai, "gouge"), dt = HasThrown(bot) ? KnownRank(bot, 26679) : 0;
                uint32 id = 0;
                Rule rule = R_COMBAT_GOUGE_INT;
                if (gg && Ready(bot, gg) && bot->IsWithinMeleeRange(t) && t->HasInArc(float(M_PI), bot) && !OwnDotOn(bot, t)
                    && bot->GetPower(POWER_ENERGY) >= 45)
                    id = gg;
                else if (dt && Ready(bot, dt) && bot->GetComboPoints(t) >= 1 && bot->GetDistance(t) >= 8.f && bot->GetDistance(t) <= 30.f
                         && bot->GetPower(POWER_ENERGY) >= 35)
                    id = dt, rule = R_DEADLY_THROW_INT;
                else if (uint32 bl = SpellId(ai, "blind"); bl && Ready(bot, bl) && bot->GetDistance(t) <= 10.f && !OwnDotOn(bot, t)
                         && bot->GetPower(POWER_ENERGY) >= 30)
                    id = bl, rule = R_COMBAT_BLIND_INT;
                if (id)
                {
                    FaceNow(bot, t);
                    if (bot->CastSpell(t, id, false) == SPELL_CAST_OK)
                    {
                        Hit(bot, rule);
                        Note(bot, Acore::StringFormat("INTERRUPT {} ({}; Kick not ready or out of reach)", id == gg ? "Gouge" : id == dt ? "Deadly Throw" : "Blind",
                            cs->GetSpellInfo()->SpellName[0]));
                        s.nextInt = now + 3000;
                        return;
                    }
                }
            }
        }
        if ((bot->HasAura(16188) || bot->HasAura(17116)) && TryKit(bot, ai, s, t, { K_HEAL }, false, "Nature's Swiftness"))
        {
            Hit(bot, R_NS_HEAL_FIRST);
            return;
        }
        if (now >= s.nextRestoShield && bot->GetHealthPct() >= 35.f && RestoSolo(bot) && (bot->duel || t->IsPlayer() || bot->GetCombatManager().HasPvPCombat()) && !OwnEarthShieldOn(bot, bot))   // not against creatures
        {
            s.nextRestoShield = now + 1500;
            if (uint32 es = KnownRank(bot, 974); es && Ready(bot, es) && CastWhy(bot, bot, es, "Earth Shield", s))
            {
                Hit(bot, R_RESTO_ES_SELF);
                Note(bot, "SHIELD Earth Shield on itself (solo fight, ran out)");
                return;
            }
        }
        // a2) free itself (Hand of Freedom, Master's Call; a druid shifts out of a root/snare) and cleanse what an enemy put on it
        if (now >= s.nextFree && Snared(bot) && dist > 6.f && !BreakTooFast(bot, false))
        {
            s.nextFree = now + 3000;
            ShapeshiftForm f = bot->GetShapeshiftForm();
            uint32 shift = f == FORM_CAT ? SpellId(ai, "cat form") : (f == FORM_BEAR || f == FORM_DIREBEAR) ? SpellId(ai, "dire bear form") : 0;
            if (shift && f == FORM_BEAR)
                shift = SpellId(ai, "bear form");
            if (shift && Ready(bot, shift))
            {
                DropForm(bot, __LINE__);
                if (bot->CastSpell(bot, shift, false) == SPELL_CAST_OK)
                {
                    ++kitCasts[K_FREE];
                    Note(bot, "FREEDOM shift out of the root/snare");
                    return;
                }
            }
            else if (shift && bot->HasSpell(shift))
                s.nextFree = now + 400;
            // Earthen Power
            // (51523/51524) makes each Earthbind Totem pulse remove every snare from the shaman (50/100 %). Not against a fear class (the earth slot
            // is Tremor's then; a Tremor already standing, e.g. against another arena opponent, is kept) and not while rooted (roots are not snares).
            Creature* earthTot = bot->m_SummonSlot[SUMMON_SLOT_TOTEM_EARTH] ? bot->GetMap()->GetCreature(bot->m_SummonSlot[SUMMON_SLOT_TOTEM_EARTH]) : nullptr;
            if (bot->getClass() == CLASS_SHAMAN && t->IsPlayer() && !FearClass(t) && !(earthTot && earthTot->GetEntry() == 5913) && bot->HasAuraType(SPELL_AURA_MOD_DECREASE_SPEED)
                && !bot->HasAuraType(SPELL_AURA_MOD_ROOT) && !bot->HasAura(2645)
                && (bot->HasTalent(51523, bot->GetActiveSpec()) || bot->HasTalent(51524, bot->GetActiveSpec())))
                if (uint32 eb = SpellId(ai, "earthbind totem"); eb && Ready(bot, eb) && CastWhy(bot, bot, eb, "Earthbind: shed a snare", s))
                {
                    Hit(bot, R_EARTHEN_FREE);
                    Note(bot, "FREEDOM Earthbind Totem (Earthen Power)");
                    return;
                }
            if (TryKit(bot, ai, s, t, { K_FREE }, false, "rooted/slowed"))
                return;
        }
        // Cleansing Totem: WT Resto PvP uses it against poisons and diseases "so you don't have to spend your GCD on
        // Cleanse Spirit". Restoration with an enemy poison or disease on it and no Cleansing Totem out; it takes the Mana Spring slot.
        if (bot->getClass() == CLASS_SHAMAN && t->IsPlayer() && AiFactory::GetPlayerSpecTab(bot) == 2 && ShamanCleansingTotem(bot, s, now))
            return;
        // a damage-over-time alone (not Unstable Affliction / Vampiric Touch): a healer cleanses it when a global cooldown is free, a
        // damage dealer only when hurt; at most once per 12 s, so a Moonfire / Flame Shock the enemy keeps refreshing is no treadmill
        bool dotOnly = !CleanseWorthy(bot) && bot->GetHealthPct() < DOT_DISPEL_HP && HostileDispels(bot, true) != 0;
        auto dotPays = [&]()
        {
            int32 lean = 15 + (PlayerbotAI::IsHeal(bot, true) ? 15 : 0);
            lean += t->getClass() == CLASS_WARLOCK || t->getClass() == CLASS_PRIEST ? 25 : 0;
            lean -= hp < 35.f ? 45 : hp < 50.f ? 15 : 0;
            return Judges(bot, CH_CLEANSE_DOT, lean);
        };
        if (now >= s.nextCleanse && (dotOnly ? dotPays() : CleanseWorthy(bot)))
        {
            // the throttle must not be spent before the try, else a try lost to the global cooldown locks the cleanse out for 4-12 s
            if (TryKit(bot, ai, s, t, { K_CLEANSE }, false, "debuffed"))
            {
                s.nextCleanse = now + (dotOnly ? 12000 : PlayerbotAI::IsHeal(bot, true) ? 4000 : 10000);   // DPS specs every 10 s (as the playerbots path)
                return;
            }
            s.nextCleanse = now + 500;
        }
        // a3) fear protection before the fear (Fear Ward, Tremor Totem) against a warlock / priest / warrior
        if (now >= s.nextAntiFear && FearClass(t) && dist < 30.f)
        {
            s.nextAntiFear = now + 20000;
            ReactedScope planned;   // a precaution, not an answer
            if (TryKit(bot, ai, s, t, { K_DEF }, false, "fear class", KF_ANTIFEAR))
                return;
        }
        // Balance DoTs: the kit's control / defence steps and their engine pauses
        // take almost every global cooldown, so the stock "insect swarm" / "moonfire" triggers do not get one.
        // SOURCE: WT-BAL (Warcraft Tavern PvP Balance rotation) - keep
        // Insect Swarm and Moonfire on the target from the start; both are instants and go while moving. One press per 1.5 s, ahead of
        // the class tactics, on a player target, not into an own breakable control, not below the heal mark (MK_SELFHEAL_HP).
        if (bot->getClass() == CLASS_DRUID && AiFactory::GetPlayerSpecTab(bot) == DRUID_TAB_BALANCE && t->IsPlayer() && bot->IsInCombat()
            && !Stealthed(bot) && bot->GetHealthPct() >= MK_SELFHEAL_HP && now >= s.nextBalDot && !BreaksOnHit(t) && !WrathBeatsTicks(bot, t))
            for (char const* n : { "insect swarm", "moonfire" })
                if (uint32 id = SpellId(ai, n); id && bot->HasSpell(id) && !t->HasAura(id, bot->GetGUID()) && !MagicWastedOn(bot, t, sSpellMgr->GetSpellInfo(id)) && CastDry(bot, t, id))
                {
                    s.nextBalDot = now + 1500;
                    Note(bot, Acore::StringFormat("DOT {} on {}", sSpellMgr->GetSpellInfo(id)->SpellName[0], t->GetName()));
                    return;
                }
        // Tiger's Fury: with King of the
        // Jungle it is 60 energy off the global cooldown: pressed whenever ready and the energy has room for it (not during Berserk).
        if (bot->getClass() == CLASS_DRUID && bot->GetShapeshiftForm() == FORM_CAT && t->IsPlayer() && bot->IsInCombat() && !Stealthed(bot)
            && !bot->HasAura(SPELL_BERSERK_CAT) && bot->GetPower(POWER_ENERGY) <= 40)
            if (uint32 tf = SpellId(ai, "tiger's fury"); tf && bot->HasSpell(tf) && CastSelf(bot, tf))
                Note(bot, "BURST Tiger's Fury (energy low)");
        // a4) class tactics: druid form dance, answers to CC casts, burst defensives, bubble/Lichborne heals
        if (cfg.tactics && Tactics(bot, ai, s, t))
            return;
        // b) defensive cooldowns when it gets dangerous
        if (hp < st.defHp && now >= s.nextDef)
        {
            bool meleeOnMe = t->GetVictim() == bot && t->IsWithinMeleeRange(bot) && PlayerbotAI::IsMelee(t->ToPlayer() ? t->ToPlayer() : bot);
            if (TryKit(bot, ai, s, t, { K_DEF }, false, "low health", meleeOnMe ? KF_ANTIMELEE : 0)
                || TryKit(bot, ai, s, t, { K_DEF }, false, "low health") || UseHealthstone(bot) || UseGear(bot, 2))
            {
                s.nextDef = now + 4000;
                return;
            }
        }
        if (bot->getClass() == CLASS_DRUID && AiFactory::GetPlayerSpecTab(bot) != DRUID_TAB_FERAL && t->IsPlayer() && t->getClass() == CLASS_HUNTER
            && bot->IsInCombat() && !Stealthed(bot) && now >= s.nextCtrl)
            if (Player* hp2 = t->ToPlayer(); hp2)
                if (Pet* hpet = hp2->GetPet(); hpet && hpet->IsAlive() && hpet->GetVictim() == bot && bot->GetDistance(hpet) <= 28.f
                    && !BreaksOnHit(hpet) && bot->IsWithinLOSInMap(hpet))
                    if (uint32 hib = SpellId(ai, "hibernate"); hib && bot->HasSpell(hib) && CastDry(bot, hpet, hib))
                    {
                        s.nextCtrl = now + 8000;
                        Note(bot, Acore::StringFormat("INCAP Hibernate on {}'s pet (it attacks the druid)", t->GetName()));
                        return;
                    }
        if (bot->getClass() == CLASS_DRUID && t->IsPlayer() && bot->IsInCombat() && !Stealthed(bot) && hp >= 40.f && dist <= 28.f
            && now >= s.nextHeal)
        {
            uint8 ftab = AiFactory::GetPlayerSpecTab(bot);
            bool ownFf = false;
            for (auto const& itr : t->GetAppliedAuras())
                if (Aura const* fa = itr.second->GetBase(); fa && fa->GetCasterGUID() == bot->GetGUID() && fa->GetSpellInfo()
                    && fa->GetSpellInfo()->SpellFamilyName == SPELLFAMILY_DRUID && !std::strncmp(fa->GetSpellInfo()->SpellName[0], "Faerie Fire", 11))
                    ownFf = true;
            uint32 ff = 0;
            if (!ownFf && (t->getClass() == CLASS_ROGUE || t->getClass() == CLASS_DRUID))
                ff = SpellId(ai, ftab == DRUID_TAB_FERAL && bot->GetShapeshiftForm() == FORM_CAT ? "faerie fire (feral)" : "faerie fire");
            if (ff && bot->HasSpell(ff) && CastDry(bot, t, ff))
            {
                Note(bot, Acore::StringFormat("DEBUFF Faerie Fire on {} ({}, hp {:.0f}%)", t->GetName(), ftab == DRUID_TAB_FERAL ? "Feral" : ftab == DRUID_TAB_BALANCE ? "Balance" : "Restoration", hp));
                s.nextHeal = now + 1500;
                return;
            }
        }
        bool killFirst = bot->getClass() == CLASS_WARLOCK && thp < 20.f && thp <= hp + 5.f;
        bool hexed = bot->getClass() == CLASS_SHAMAN && t->HasAura(51514, bot->GetGUID());
        bool nsUp = bot->HasAura(16188) || bot->HasAura(17116);
        float healAt = HealHp(bot, st);
        bool const inTree = bot->GetShapeshiftForm() == FORM_TREE;
        if (inTree)
            healAt = std::max(healAt, TREE_HEALED_HP);
        if (bot->getClass() == CLASS_DRUID && (inTree || (bot->GetShapeshiftForm() == FORM_NONE && AiFactory::GetPlayerSpecTab(bot) == DRUID_TAB_RESTORATION))
            && t->IsPlayer() && now >= s.nextHeal)
        {
            constexpr int32 REJUV_RENEW_MS = 2500;   // one global cooldown and a tick of the bot (our choice)
            bool ownRejuv = false;
            for (AuraEffect const* e : bot->GetAuraEffectsByType(SPELL_AURA_PERIODIC_HEAL))
                if (e->GetCasterGUID() == bot->GetGUID() && e->GetSpellInfo()->SpellFamilyName == SPELLFAMILY_DRUID
                    && (e->GetSpellInfo()->SpellFamilyFlags[0] & 0x10))
                    ownRejuv = inTree || e->GetBase()->GetDuration() > REJUV_RENEW_MS;
            if (uint32 rj = ownRejuv ? 0 : SpellId(ai, "rejuvenation"); rj && CastDry(bot, bot, rj))
            {
                Note(bot, Acore::StringFormat("HEAL Rejuvenation kept up {} Tree of Life (hp {:.0f}%)", inTree ? "in" : "out of", bot->GetHealthPct()));
                s.nextHeal = now + 1500;
                return;
            }
            // Lifebloom while it is hurt and a cast heal can't go (on the move, or an interrupt is waited out); a full stack is left to bloom. WT-RESTO keeps
            // Rejuvenation, three Lifeblooms and Regrowth up at all times, but ticks aren't scaled here (our choice; measured own health per press: Swiftmend
            // 35 %, Nourish 23, Regrowth 10, Lifebloom 8, most of it the bloom). Kept up first, they would take the turns of a healthy druid, who would then never leave the
            // form to attack, and of a dying one, who would get a Lifebloom instead of a Nourish. Family flag 0x10 of the second word is Lifebloom.
            bool fullBloom = false;
            for (AuraEffect const* e : bot->GetAuraEffectsByType(SPELL_AURA_PERIODIC_HEAL))
                if (e->GetCasterGUID() == bot->GetGUID() && e->GetSpellInfo()->SpellFamilyName == SPELLFAMILY_DRUID
                    && (e->GetSpellInfo()->SpellFamilyFlags[1] & 0x10))
                    fullBloom = e->GetBase()->GetStackAmount() >= 3;
            if (inTree && !fullBloom && bot->GetHealthPct() < healAt && (bot->isMoving() || InterruptWaiting(bot)))
                if (uint32 lb = SpellId(ai, "lifebloom"); lb && CastDry(bot, bot, lb))
                {
                    Note(bot, Acore::StringFormat("HEAL Lifebloom, no cast heal can go (hp {:.0f}%)", bot->GetHealthPct()));
                    s.nextHeal = now + 1500;
                    return;
                }
        }
        constexpr float HEAL_WINDOW_MAX_HP = 85.f;
        float windowAt = std::max(healAt, std::min(healAt + 20.f, HEAL_WINDOW_MAX_HP));
        if (hexed && !bot->GetGroup() && !EleHexOpens(bot, t))
            windowAt = std::max(windowAt, HexHealedHp(bot));
        if (Hybrid(bot) && !killFirst && now >= s.nextHeal && hp < ((tControlled || hexed) ? windowAt : healAt))
        {
            bool window = tControlled || hexed || t->GetVictim() != bot || dist > 15.f || holding;
            bool pressed = !window && bot->getClass() == CLASS_SHAMAN && hp < healAt - 10.f && !OffCd(bot, 51514);
            window = window || pressed;
            if (hexed)
                Pause(ai, 800);
            // healer specs hard-cast under pressure (else Resto shamans use only instants: Riptide/Earth Shield/NS),
            // and Nature's Swiftness (shaman 16188, druid 17116) / Divine Favor (20216) make the next heal instant or certain
            if (PlayerbotAI::IsHeal(bot, true) || bot->HasAura(16188) || bot->HasAura(17116) || bot->HasAura(20216))
                window = true;
            bool druidCast = bot->getClass() == CLASS_DRUID && Amdwow::TalentVariants::IsHealerSpec(bot) && !bot->isMoving()
                && bot->HasAuraTypeWithFamilyFlags(SPELL_AURA_PERIODIC_HEAL, SPELLFAMILY_DRUID, 0x10);   // 0x10: Rejuvenation
            bool catStays = bot->getClass() == CLASS_DRUID && AiFactory::GetPlayerSpecTab(bot) == DRUID_TAB_FERAL && t->IsPlayer();
            bool const tidal = OffCd(bot, 55198);
            if (catStays)
                Hit(bot, R_CAT_STAYS);
            else if ((nsUp && TryKit(bot, ai, s, t, { K_HEAL }, false, "Nature's Swiftness"))
                || (druidCast && TryKit(bot, ai, s, t, { K_HEAL }, false, "hots running"))
                || TryKit(bot, ai, s, t, { K_IHEAL }, false, "instant heal")
                || (window && TryKit(bot, ai, s, t, { K_HEAL }, false, "heal window")))
            {
                bool nsNow = (!nsUp && (bot->HasAura(16188) || bot->HasAura(17116))) || (tidal && !OffCd(bot, 55198));   // no global cooldown: the heal follows
                s.nextHeal = nsNow ? now : now + 1500;
                if (nsNow)
                    Pause(ai, 500);
                if (hexed)
                    Hit(bot, R_HEX_WINDOW);
                if (pressed)
                    Hit(bot, R_SHAMAN_HEAL_PRESSED);
                if (hp >= st.healHp && !tControlled && !hexed)
                    Hit(bot, R_HEAL_EARLY);
                return;
            }
            // no window: make one (stun, fear, polymorph...) and heal next
            if (!window && hp < healAt - 5.f && now >= s.nextCtrl && TryKit(bot, ai, s, t, { K_STUN, K_INCAP, K_FEAR, K_ROOT }, true, "window to heal"))
            {
                s.nextCtrl = now + 6000;
                return;
            }
        }
        if (bot->getClass() == CLASS_HUNTER && t->GetHealthPct() < 20.f && dist >= 5.f && dist <= 45.f && !ImmuneTarget(bot, t)
            && !BreaksOnHit(t) && !bot->HasAura(19263))
        {
            uint32 ks = SpellId(ai, "kill shot");
            SpellInfo const* ksi = ks ? sSpellMgr->GetSpellInfo(ks) : nullptr;
            if (ksi && Ready(bot, ks))
            {
                FaceNow(bot, t);
                if (DryCast(bot, ksi, t, false) == SPELL_CAST_OK && bot->CastSpell(t, ks, false) == SPELL_CAST_OK)
                {
                    ++coreCasts;
                    Hit(bot, R_KILL_SHOT);
                    Note(bot, "CORE Kill Shot (target below 20 %)");
                    return;
                }
            }
        }
        if (!holding && bot->getClass() == CLASS_HUNTER && dist < 35.f)
        {
            uint32 es = SpellId(ai, "explosive shot");
            SpellInfo const* esi = es ? sSpellMgr->GetSpellInfo(es) : nullptr;
            if (esi && Ready(bot, es) && !t->HasAura(es, bot->GetGUID()))
            {
                FaceNow(bot, t);
                if (DryCast(bot, esi, t, false) == SPELL_CAST_OK && bot->CastSpell(t, es, false) == SPELL_CAST_OK)
                {
                    ++coreCasts;
                    Note(bot, "CORE Explosive Shot (on cooldown, in range)");
                    return;
                }
            }
        }
        auto hunterShots = [&]()
        {
            if (!holding && bot->getClass() == CLASS_HUNTER && t->IsPlayer() && dist < 35.f && !BreaksOnHit(t)
                && !ImmuneTarget(bot, t))
                for (char const* n : { "chimera shot", "aimed shot" })
                {
                    uint32 id = SpellId(ai, n);
                    SpellInfo const* si = id ? sSpellMgr->GetSpellInfo(id) : nullptr;
                    if (!si || !bot->HasSpell(id) || si->CalcCastTime() > 0 || !Ready(bot, id) || (id != KnownRank(bot, 53209) && ChimeraDue(bot, t)))
                        continue;
                    FaceNow(bot, t);
                    if (DryCast(bot, si, t, false) == SPELL_CAST_OK && bot->CastSpell(t, id, false) == SPELL_CAST_OK)
                    {
                        ++coreCasts;
                        Note(bot, Acore::StringFormat("CORE {} (on cooldown, in range)", si->SpellName[0]));
                        return true;
                    }
                }
            return false;
        };
        if (!KnownRank(bot, 53209) && hunterShots())
            return;
        if ((cfg.newOrder & 1) && !holding && bot->getClass() == CLASS_HUNTER && !BreaksOnHit(t) && !ImmuneTarget(bot, t) && SurvivalSteady(bot, ai, t, "before the ticks"))
        {
            ++coreCasts;
            return;
        }
        if (!holding && bot->getClass() == CLASS_HUNTER && t->IsPlayer() && dist < 35.f && !BreaksOnHit(t)
            && !ImmuneTarget(bot, t))
        {
            uint32 ba = SpellId(ai, "black arrow");
            SpellInfo const* bai = ba ? sSpellMgr->GetSpellInfo(ba) : nullptr;
            if (bai && Ready(bot, ba) && !t->HasAura(ba, bot->GetGUID()) && !OwnKitUnsafe(bot, bai, t))
            {
                FaceNow(bot, t);
                if (DryCast(bot, bai, t, false) == SPELL_CAST_OK && bot->CastSpell(t, ba, false) == SPELL_CAST_OK)
                {
                    ++coreCasts;
                    Note(bot, "CORE Black Arrow (on cooldown, in range)");
                    return;
                }
            }
        }
        if (!holding && EleHexDue(bot, t) && TryKit(bot, ai, s, t, { K_INCAP }, true, "opening Hex"))
        {
            s.nextCtrl = now + 6000;
            return;
        }
        // Elemental shaman: a melee on its way in is slowed before anything else (MeleeSlowWanted), most of all after Thunderstorm
        if (!holding && now >= s.eleFsTry && MeleeSlowWanted(bot, t) && !OwnCcOn(bot, t) && !BreaksOnHit(t))
        {
            FaceNow(bot, t);
            if (CastWhy(bot, t, KnownRank(bot, 8056), "Frost Shock: slow the melee coming in", s))
            {
                s.nextSnare = now + 5000;
                Note(bot, Acore::StringFormat("SLOW Frost Shock on {} ({:.0f} yd)", t->GetName(), dist));
                return;
            }
            s.eleFsTry = now + 500;
        }
        // Elemental shaman: Flame Shock first, then Lava Burst (the stock Lava Burst is useful only with our Flame Shock on the target,
        // ShamanActions.cpp:85). The stock rotation reaches Flame Shock (prio 5.3) only after totems, Heroism, Fire Elemental,
        // Hex, Purge, Earthbind and heals. Not on a target in our own breakable crowd control
        // (this cast is direct, the Hex hold of the stock path does not see it). SOURCE: WT-ELE / IV-ELE (Flame Shock, then Lava Burst).
        if (bot->getClass() == CLASS_SHAMAN && bot->GetMostPointsTalentTree() == 0 && !holding && t->IsPlayer() && dist < 20.f
            && !OwnCcOn(bot, t) && !BreaksOnHit(t) && !FlameShockWeak(bot, t))
        {
            bool fsOn = false;
            for (uint32 fs : { 8050u, 8052u, 8053u, 10447u, 10448u, 29228u, 25457u, 49232u, 49233u })
                fsOn = fsOn || t->HasAura(fs, bot->GetGUID());
            uint32 fsId = SpellId(ai, "flame shock");
            if (!fsOn && fsId && bot->HasSpell(fsId) && Ready(bot, fsId) && now >= s.eleFsTry && bot->IsWithinLOSInMap(t))
            {
                s.eleFsTry = now + 1500;   // a refused try (range, cast bar) is not repeated every tick
                FaceNow(bot, t);
                if (CastWhy(bot, t, fsId, "Flame Shock", s))
                {
                    Hit(bot, R_ELE_FS_OPEN);
                    Note(bot, Acore::StringFormat("NUKE Flame Shock (opener, {:.0f} yd)", dist));
                    return;
                }
            }
        }
        bool enhOpening = cfg.enhPurgeDelay && bot->getClass() == CLASS_SHAMAN && AiFactory::GetPlayerSpecTab(bot) == 1 && s.fightStart
            && now - s.fightStart < 6000 && !ShieldImmune(bot, t);
        bool breakable = ShieldImmune(bot, t);
        // warrior: the breaker has its own timer. On a shared one,
        // any dispellable enemy buff would set the 9-13 s purge wait (also for a class with no purge), longer than Ice Block (10 s) and about all of Divine
        // Shield (12 s). Icy Veins WotLK Protection Warrior PvP: Shattering Throw "Removes spells that otherwise can not be removed" (Divine Shield, Ice Block).
        if (!enhOpening && now >= (breakable ? s.nextBreaker : s.nextPurge) && dist < 30.f && (breakable || (PurgeWorthy(t, bot) && (t->HasAura(1044) || (!EleSetupWaits(bot, t, true) && !EleAttacksInstead(bot, t, 370))))))
        {
            // a combat buff only every 9-13 s (else Spellsteal / Dispel Magic every few seconds on a shaman's shields);
            // an immunity at once
            // a refused try (global cooldown, stance, rage, stop not ready) is made again soon
            (breakable ? s.nextBreaker : s.nextPurge) = now + 500;
            // plain Dispel Magic does nothing to Ice Block; on an immunity only the breakers
            if (TryKit(bot, ai, s, t, { K_PURGE }, false, breakable ? "immunity" : "purge", breakable ? KF_IMMUNE : 0))
            {
                if (!breakable)
                    s.nextPurge = now + urand(9000, 13000);
                return;
            }
        }
        uint32 const disarm = bot->getClass() == CLASS_ROGUE ? SPELL_DISMANTLE : bot->getClass() == CLASS_WARRIOR ? SPELL_DISARM : 0;
        if (disarm && t->IsPlayer() && !holding && !Stealthed(bot) && (hp < 85.f || disarm == SPELL_DISARM) && Ready(bot, disarm)
            && bot->IsWithinMeleeRange(t) && t->GetVictim() == bot && DisarmTakesWeapon(t->ToPlayer(), sSpellMgr->GetSpellInfo(disarm))
            && !t->HasAuraType(SPELL_AURA_MOD_DISARM) && !BreaksOnHit(t) && !OwnStunOn(bot, t, 2000) && !ShieldDoubled(bot, t, disarm)
            && (disarm == SPELL_DISARM ? DisarmPays(bot, t->ToPlayer()) : hp < 60.f || t->HasUnitState(UNIT_STATE_STUNNED) || !t->HasInArc(M_PI, bot))
            && !DefenseWaits(bot) && (disarm != SPELL_DISARM || DisarmStance(bot)))
        {
            FaceNow(bot, t);
            if (CastWhy(bot, t, disarm, "Disarm: the weapon first", s))
            {
                Note(bot, Acore::StringFormat("STUN {} (weapon first; hp {:.0f}%, target hp {:.0f}%)", disarm == SPELL_DISARM ? "Disarm" : "Dismantle", hp, thp));
                return;
            }
        }
        auto shoutPays = [&]()
        {
            int32 lean = 45 - int32(hp) + std::clamp(int32(thp - hp) / 2, -20, 20);
            lean += MeleeThreat(t) && t->GetVictim() == bot ? (bot->GetMostPointsTalentTree() == 1 ? 20 : 5) : 0;
            lean += t->IsPlayer() && PowerUp(t->ToPlayer()) ? 15 : 0;
            lean += t->IsNonMeleeSpellCast(false) ? 25 : OffCd(bot, 55694) && hp < 70.f ? 15 : -10;
            lean -= EnemyBreakerReady(t, 1u << MECHANIC_FEAR) ? 10 : 0;
            return Judges(bot, CH_SHOUT, lean);
        };
        if (bot->getClass() == CLASS_WARRIOR && t->IsPlayer() && !holding && dist <= 8.f && !Controlled(t) && !bot->HasAura(46924) && shoutPays()
            && bot->GetPower(POWER_RAGE) >= 250
            && !DefenseWaits(bot) && !OverpowerFirst(bot, t))
            if (uint32 is = SpellId(ai, "intimidating shout"); is && bot->HasSpell(is) && CastWhy(bot, t, is, "Intimidating Shout", s))
            {
                Hit(bot, R_INT_SHOUT_DEF);
                Note(bot, Acore::StringFormat("FEAR Intimidating Shout (hurt; hp {}%, target hp {:.0f}%)", uint32(hp), thp));
                return;
            }
        // rogue reset: Blind/Gouge when low and Vanish is not there
        if (bot->getClass() == CLASS_ROGUE && hp < 35.f && now >= s.nextCtrl && TryKit(bot, ai, s, t, { K_INCAP }, true, "reset"))
        {
            s.nextCtrl = now + 8000;
            return;
        }
        if (holding && bot->getClass() == CLASS_ROGUE && RogueCcWindow(bot, ai, s, t))
            return;
        if (holding)
            return;
        bool rootedAway = !RangedBot(bot) && dist > 8.f && bot->HasAuraType(SPELL_AURA_MOD_ROOT);
        bool stunBurst = bot->getClass() == CLASS_ROGUE && t->IsPlayer() && dist < 8.f && OwnStunOn(bot, t, 2000);
        // developer log only (reads, no behaviour): one MARK per warrior per 2 s while Recklessness is ready and this burst step is reached; no line in a fight
        // means the tick returned before this step.
        if (AmdwowBotVerifyActive() && bot->getClass() == CLASS_WARRIOR && t->IsPlayer())
            if (uint32 reck = SpellId(ai, "recklessness"); reck && Ready(bot, reck))
            {
                thread_local std::unordered_map<uint64, uint64> burstLast;
                uint64& at = burstLast[bot->GetGUID().GetCounter()];
                if (!at || now - at >= 2000)
                {
                    at = now;
                    AmdwowBotVerifyMark(Acore::StringFormat("BURSTSTATE {}: early {} since {}s thp {} hp {} killHp {} defHp {} rooted {} wait {}ms d {:.1f} rage {} form {}",
                        bot->GetName(), st.burstEarly ? 1 : 0, s.fightStart ? (now - s.fightStart) / 1000 : 0, uint32(thp), uint32(hp), uint32(st.killHp),
                        uint32(st.defHp), rootedAway ? 1 : 0, s.nextBurst > now ? s.nextBurst - now : 0, dist, bot->GetPower(POWER_RAGE) / 10,
                        uint32(bot->GetShapeshiftForm())));
                }
            }
        if (bot->getClass() == CLASS_WARRIOR && t->IsPlayer() && (t->getClass() == CLASS_ROGUE || t->getClass() == CLASS_DRUID) && bot->IsWithinMeleeRange(t)
            && !BreaksOnHit(t) && !bot->HasAura(46924) && now >= s.nextRendDance)
            if (uint32 rend = SpellId(ai, "rend"); rend && !t->HasAura(rend, bot->GetGUID()) && Ready(bot, rend) && !ArmsKeepsRage(bot, 772, t))
                if (SpellInfo const* rsi = sSpellMgr->GetSpellInfo(rend))
                {
                    int32 cost = rsi->CalcPowerCost(bot, rsi->GetSchoolMask());
                    int32 kept = (bot->HasSpell(12678) ? 100 : 0) + (bot->HasAura(12677) ? 150 : bot->HasAura(12676) ? 100 : bot->HasAura(12295) ? 50 : 0);
                    if (int32(bot->GetPower(POWER_RAGE)) >= cost)
                    {
                        if (bot->HasAura(2458) && kept >= cost)
                        {
                            s.nextRendDance = now + 5000;
                            CastSelf(bot, 2457);
                        }
                        if (CastDry(bot, t, rend))
                        {
                            s.nextRendDance = now + 5000;
                            Hit(bot, R_ARMS_CORE);
                            Note(bot, "CORE Rend (rogue / druid: no restealth)");
                            return;
                        }
                    }
                }
        // Starfall would wait behind the common burst gate
        // below (a bot that does not burst early holds it 6-12 s or until the target is low). Balance presses it on cooldown.
        // SOURCE: WT-BAL "Starfall on cooldown"; IV-BAL opener burst. Not while the target is in a damage-breakable control effect.
        if (bot->getClass() == CLASS_DRUID && t->IsPlayer() && bot->IsInCombat() && dist < 30.f && bot->GetShapeshiftForm() == FORM_MOONKIN
            && AiFactory::GetPlayerSpecTab(bot) == DRUID_TAB_BALANCE && !BreaksOnHit(t) && !t->HasAura(33786))
            if (uint32 sf = SpellId(ai, "starfall"); sf && Ready(bot, sf) && !OwnKitUnsafe(bot, sSpellMgr->GetSpellInfo(sf), bot)
                && CastSelf(bot, sf))
            {
                Note(bot, Acore::StringFormat("BURST Starfall on cooldown (target hp {:.0f}%)", t->GetHealthPct()));
                return;
            }
        if (bot->getClass() == CLASS_DEATH_KNIGHT && t->IsPlayer() && bot->IsInCombat() && dist < 30.f && !BreaksOnHit(t)
            && !ImmuneTarget(bot, t) && !t->HasAura(33786) && bot->GetPower(POWER_RUNIC_POWER) >= 600)
            if (uint32 garg = SpellId(ai, "summon gargoyle"); garg && !OwnKitUnsafe(bot, sSpellMgr->GetSpellInfo(garg), t)
                && CastDry(bot, t, garg))
            {
                Note(bot, Acore::StringFormat("BURST Summon Gargoyle on cooldown (target hp {:.0f}%)", t->GetHealthPct()));
                return;
            }
        if (!rootedAway && now >= s.nextBurst && dist < 30.f && (stunBurst || (st.burstEarly ? (thp < 95.f || now - s.fightStart > 2000) : (thp < st.killHp + 15.f || hp < st.defHp + 10.f
            || (s.fightStart && now - s.fightStart > 6000 + (st.seed % 7) * 1000)))))
        {
            UseGear(bot, 1);   // on-use burst items: no global cooldown, together with the class burst
            if (bot->getClass() == CLASS_WARRIOR && t->IsPlayer() && bot->IsWithinMeleeRange(t) && bot->GetPower(POWER_RAGE) >= 100)
                if (uint32 reck = SpellId(ai, "recklessness"); reck && !ReckWasted(bot, t) && bot->HasSpell(reck) && !bot->GetSpellHistory()->HasCooldown(reck) && !bot->HasAura(55694))
                    for (auto const& [id, app] : t->GetAppliedAuras())
                        if (app->GetBase()->GetCasterGUID() == bot->GetGUID() && !app->GetBase()->GetSpellInfo()->IsPositive())
                        { ReserveForReck(bot); break; }   // same "own attacks landed" test as the kit's Recklessness rule
            if (TryKit(bot, ai, s, t, { K_BURST }, false, "burst"))
            {
                s.nextBurst = now + (stunBurst ? 1000 : 1500);   // the next burst spell a moment later; their own cooldowns keep them rare
                return;
            }
        }
        if (cfg.tactics && bot->getClass() == CLASS_WARLOCK && t->IsPlayer() && thp < WARLOCK_FINISH_HP && AiFactory::GetPlayerSpecTab(bot) != 0
            && bot->GetDistance(t) <= 20.f && !bot->IsNonMeleeSpellCast(false, false, true) && !ImmuneTarget(bot, t) && bot->IsWithinLOSInMap(t))
            if (uint32 sb = SpellId(ai, "shadowburn"); sb && bot->HasSpell(sb) && !bot->GetSpellHistory()->HasCooldown(sb) && bot->HasItemCount(6265))
            {
                FaceNow(bot, t);
                if (CastWhy(bot, t, sb, "Shadowburn finisher", s))
                    return;
            }
        bool catBite = bot->getClass() == CLASS_DRUID && bot->GetShapeshiftForm() == FORM_CAT && bot->GetComboPoints(t) >= 5 && thp < FB_KILL_HP;
        if (!catBite && now >= s.nextCtrl && (thp < st.killHp || hp < st.defHp || (bot->getClass() == CLASS_ROGUE && bot->GetComboPoints(t) >= 3 + (st.seed % 3))))
        {
            if (TryKit(bot, ai, s, t, { K_STUN, K_FEAR, K_ROOT }, bot->getClass() == CLASS_WARLOCK, thp < st.killHp ? "kill window" : "peel"))
            {
                s.nextCtrl = now + 6000;
                return;
            }
        }
        bool cycloneFirst = bot->getClass() == CLASS_DRUID && AiFactory::GetPlayerSpecTab(bot) != DRUID_TAB_FERAL && t->IsPlayer()
            && !MeleeThreat(t);
        if (s.fightStart && now - s.fightStart > 4000 && now >= s.nextCtrl && now >= s.nextPressure && !tControlled
            && (KitRowReady(bot, ai, t, { K_STUN, K_FEAR, K_ROOT }) || ((bot->getClass() == CLASS_ROGUE || cycloneFirst) && KitRowReady(bot, ai, t, { K_INCAP }))))
        {
            s.nextPressure = now + urand(8000, 18000);
            if (AmdwowBotVerifyActive())
                AmdwowBotVerifyMark(Acore::StringFormat("PRESSURE {}: roll on {}", bot->GetName(), t->GetName()));
            if (bot->getClass() == CLASS_ROGUE && urand(0, 99) < 35 && TryKit(bot, ai, s, t, { K_INCAP }, true, "gouge pool", KF_MELEE))
            {
                ++gougeTries;
                s.nextCtrl = now + 6000;
                return;
            }
            if (urand(0, 99) < 60 && ((cycloneFirst && TryKit(bot, ai, s, t, { K_INCAP }, false, "pressure"))
                || TryKit(bot, ai, s, t, { K_STUN, K_FEAR, K_ROOT }, bot->getClass() == CLASS_WARLOCK, "pressure")))
            {
                s.nextCtrl = now + 6000;
                return;
            }
        }
        // trace only: the facts behind Howl of Terror, Shadowflame, Fear /
        // Death Coil and the opener DoTs, also when no pass offered the spell at all: every 2 s with the developer log on
        if (bot->getClass() == CLASS_WARLOCK && t->IsPlayer() && AmdwowBotVerifyActive() && now >= s.nextWarlockWhy)
        {
            s.nextWarlockWhy = now + 2000;
            Spell* cs = bot->GetCurrentSpell(CURRENT_GENERIC_SPELL);
            std::string line = Acore::StringFormat("WARLOCKWHY {} state: d {:.1f} los {} casting {} moving {} target-controlled {} nextCtrl {} ms nextMove {} ms",
                bot->GetName(), bot->GetDistance(t), bot->IsWithinLOSInMap(t) ? 1 : 0, cs ? cs->GetSpellInfo()->Id : 0, bot->isMoving() ? 1 : 0,
                Controlled(t) ? 1 : 0, s.nextCtrl > now ? s.nextCtrl - now : 0, s.nextMove > now ? s.nextMove - now : 0);
            for (char const* n : { "howl of terror", "death coil", "fear", "shadowflame", "corruption", "immolate", "unstable affliction" })
                if (uint32 id = SpellId(ai, n); id && bot->HasSpell(id))
                    if (SpellInfo const* si = sSpellMgr->GetSpellInfo(id))
                        line += MagicWastedOn(bot, t, si) ? Acore::StringFormat(" | {} check magic-immune cd {}", n, bot->GetSpellHistory()->HasCooldown(id) ? 1 : 0)
                            : Acore::StringFormat(" | {} check {} cd {}", n, uint32(DryCast(bot, si, t, false)),   // no JukeHeld: it keeps state
                                bot->GetSpellHistory()->HasCooldown(id) ? 1 : 0);   // (DryCast would count an immune target in its "magic wasted" counter)
            AmdwowBotVerifyMark(line);
        }
        if (cfg.tactics && bot->getClass() == CLASS_PRIEST && bot->HasAura(15473) && (bot->HasAura(47569) || bot->HasAura(47570)) && Ready(bot, 586))
        {
            bool const rooted = bot->HasAuraType(SPELL_AURA_MOD_ROOT);
            bool const snared = bot->HasAuraType(SPELL_AURA_MOD_DECREASE_SPEED)
                && (bot->isMoving() || (t && t->IsPlayer() && MeleeThreat(t->ToPlayer()) && bot->GetDistance(t) < 10.f));
            if ((rooted || snared) && CastWhy(bot, bot, 586, "Fade", s))
            {
                Note(bot, Acore::StringFormat("FADE Fade to break a {}", rooted ? "root" : "snare"));
                return;
            }
        }
        // priest: Mana Burn once the damage over time is up (the stock fillers wait for it, SpellUnsafeInner)
        if (cfg.tactics && bot->getClass() == CLASS_PRIEST && ManaBurnDue(bot, t))
        {
            FaceNow(bot, t);
            if (CastWhy(bot, t, 8129, "Mana Burn", s))
            {
                Hit(bot, R_MANA_BURN);
                Note(bot, Acore::StringFormat("BURN Mana Burn on {} ({:.0f}% mana)", t->GetName(), t->GetPowerPct(POWER_MANA)));
                return;
            }
        }
        // priest: Shackle Undead on the enemy's Ebon Gargoyle (27829, DK guardian). Engadget
        // 2010-04-04: "Shackle Undead can be used on death knight pets, especially their very powerful Gargoyles"; Icy Veins Discipline PvP names it
        // for DK pets. Not under a damage-over-time (it breaks on damage); the priest puts none on the gargoyle.
        if (cfg.tactics && bot->getClass() == CLASS_PRIEST && t && t->IsPlayer() && t->getClass() == CLASS_DEATH_KNIGHT)
            if (uint32 id = KnownRank(bot, 9484); id && Ready(bot, id))
                for (Unit* u : t->m_Controlled)
                    if (u && u->IsAlive() && u->GetEntry() == 27829 && !u->HasAuraType(SPELL_AURA_MOD_STUN) && bot->GetDistance(u) < 30.f
                        && bot->IsValidAttackTarget(u) && bot->IsWithinLOSInMap(u))
                    {
                        FaceNow(bot, u);
                        if (CastWhy(bot, u, id, "Shackle the gargoyle", s))
                        {
                            Note(bot, "SHACKLE the Ebon Gargoyle");
                            return;
                        }
                    }
        if (cfg.tactics && bot->getClass() == CLASS_PRIEST && bot->GetMostPointsTalentTree() != 2 && t && t->IsPlayer() && t->GetHealthPct() < 35.f
            && bot->GetHealthPct() > 40.f && !BreaksOnHit(t))
            if (uint32 id = KnownRank(bot, 32379); id && Ready(bot, id) && bot->IsWithinLOSInMap(t))
            {
                FaceNow(bot, t);
                if (CastWhy(bot, t, id, "finisher", s))
                {
                    Note(bot, Acore::StringFormat("DEATH finisher on {} ({:.0f}% hp)", t->GetName(), t->GetHealthPct()));
                    return;
                }
            }
        if (cfg.tactics && bot->getClass() == CLASS_WARLOCK && WarlockBanish(bot, ai, s, t, hp))
            return;
        // warlock core priority, after the defensives and crowd control above (inside Tactics it would return before them and
        // cost Fear and Death Coil casts)
        if (cfg.tactics && bot->getClass() == CLASS_WARLOCK && WarlockRotation(bot, ai, s, t))
            return;
        // The stock Earth Shock takes the shared shock while a
        // mage stands casting; the slow step below never presses Frost Shock on a standing caster (shockKept, an Elemental rule). With Frozen Power the
        // shock roots at this range and holds the target until the shaman arrives. SOURCE: WT-ENH "Frost Shock to hold the target in place".
        if (FrozenRootWanted(bot, t))
            if (uint32 fr = SpellId(ai, "frost shock"); fr && Ready(bot, fr) && bot->IsWithinLOSInMap(t))
            {
                FaceNow(bot, t);
                if (CastWhy(bot, t, fr, "Frost Shock: Frozen Power root", s))
                {
                    s.nextSnare = now + 5000;
                    Hit(bot, R_ENH_ROOT_SHOCK);
                    Note(bot, Acore::StringFormat("ROOT Frost Shock on {} ({:.0f} yd)", t->GetName(), bot->GetDistance(t)));
                    return;
                }
            }
        bool keepSnared = t->IsPlayer() && !Snared(t) && !SnareImmune(bot, t)
            && ((bot->getClass() == CLASS_WARRIOR && bot->IsWithinMeleeRange(t))
                || (bot->getClass() == CLASS_MAGE && bot->HasSpell(31589) && PlayerbotAI::IsMelee(t->ToPlayer())));
        bool concWaste = bot->getClass() == CLASS_HUNTER && t->IsPlayer() && !MeleeThreat(t) && !t->isMoving();
        if (concWaste && now >= s.nextSnare && !Snared(t) && dist > 8.f && dist < 30.f)
            Hit(bot, R_CONC_HELD_CASTER);
        constexpr float VIPER_MANA_PCT = 60.f, VIPER_OWN_HP = 60.f;
        if (bot->getClass() == CLASS_HUNTER && now >= s.nextViper && dist >= 8.f && dist < 35.f && bot->GetHealthPct() >= VIPER_OWN_HP)
            if (Player* tp = t->ToPlayer(); tp && tp->getPowerType() == POWER_MANA && tp->GetPower(POWER_MANA) > 0
                && (PlayerbotAI::IsHeal(tp, true) || tp->GetPowerPct(POWER_MANA) < VIPER_MANA_PCT))
            {
                uint32 viper = SpellId(ai, "viper sting"), serpent = SpellId(ai, "serpent sting");
                if (viper && bot->HasSpell(viper) && Ready(bot, viper) && !t->HasAura(viper, bot->GetGUID())
                    && !(serpent && t->HasAura(serpent, bot->GetGUID())) && bot->IsWithinLOSInMap(t)
                    && !t->HasAura(31224) && !Controlled(t)
                    // tries fail UNIT_NOT_INFRONT unless turned first, then dry-checked as the kit does
                    && (FaceNow(bot, t), DryCast(bot, sSpellMgr->GetSpellInfo(viper), t, false) == SPELL_CAST_OK)
                    && bot->CastSpell(t, viper, false) == SPELL_CAST_OK)
                {
                    s.nextViper = now + 3000;
                    Hit(bot, R_VIPER_STING);
                    Note(bot, Acore::StringFormat("STING Viper Sting ({} mana {:.0f}%)", t->GetName(), tp->GetPowerPct(POWER_MANA)));
                    return;
                }
            }
        if (!holding && bot->getClass() == CLASS_HUNTER && t->IsPlayer() && dist < 35.f && !BreaksOnHit(t)
            && !ImmuneTarget(bot, t))
        {
            bool stung = false;
            for (auto const& [aid, app] : t->GetAppliedAuras())
                if (app->GetBase()->GetCasterGUID() == bot->GetGUID())
                    if (uint32 f = app->GetBase()->GetSpellInfo()->GetFirstRankSpell()->Id; f == 1978 || f == 3034 || f == 3043)
                        stung = true;
            uint32 id = stung ? 0 : SpellId(ai, "serpent sting");
            SpellInfo const* si = id ? sSpellMgr->GetSpellInfo(id) : nullptr;
            if (si && Ready(bot, id) && !OwnKitUnsafe(bot, si, t))
            {
                FaceNow(bot, t);
                if (DryCast(bot, si, t, false) == SPELL_CAST_OK && bot->CastSpell(t, id, false) == SPELL_CAST_OK)
                {
                    ++coreCasts;
                    Note(bot, "CORE Serpent Sting (no sting on the target)");
                    return;
                }
            }
        }
        if (hunterShots())
            return;
        bool shockKept = bot->getClass() == CLASS_SHAMAN && t->IsPlayer() && !PlayerbotAI::IsMelee(t->ToPlayer()) && !t->isMoving() && !keepSnared;
        if (shockKept && !concWaste && now >= s.nextSnare && !Snared(t) && dist > 8.f && dist < 30.f)
        {
            Hit(bot, R_SHOCK_KEPT);
            s.nextSnare = now + 5000;
        }
        bool eleFlameFirst = false;
        if (bot->getClass() == CLASS_SHAMAN && bot->GetMostPointsTalentTree() == 0 && t->IsPlayer() && dist > 8.f)
        {
            uint32 fsId = SpellId(ai, "flame shock");
            bool fsOn = false;
            for (uint32 fs : { 8050u, 8052u, 8053u, 10447u, 10448u, 29228u, 25457u, 49232u, 49233u })
                if (t->HasAura(fs, bot->GetGUID()))
                    fsOn = true;
            bool fleeing = t->isMoving() && !t->HasInArc(float(M_PI), bot);
            eleFlameFirst = fsId && bot->HasSpell(fsId) && !fsOn && !fleeing && !FlameShockWeak(bot, t);
            if (!eleFlameFirst || fsOn)
                s.eleFsHold = 0;
            else if (!s.eleFsHold)
                s.eleFsHold = now;
            else if (now >= s.eleFsHold + 4000)
                eleFlameFirst = false;
            if (eleFlameFirst && !shockKept && !concWaste && now >= s.nextSnare && !Snared(t))
                Hit(bot, R_ELE_FS_FIRST);
        }
        else
            s.eleFsHold = 0;   // not holding (other class / tree, in reach, not a player): a stale timer must not shorten the next hold
        // A warlock has one curse on a target: no Curse of Exhaustion as a plain slow over its Curse of Tongues (else the two
        // keep replacing each other)
        uint32 const chosenCurse = ChosenCurseFirst(bot, t);
        bool const curseKept = chosenCurse && ChosenCurseUp(bot, t, chosenCurse);
        if (!shockKept && !eleFlameFirst && !concWaste && !curseKept && now >= s.nextSnare && !Snared(t) && (t->isMoving() || dist > 8.f || keepSnared) && dist < 30.f)
            if (TryKit(bot, ai, s, t, { K_SNARE }, false, "slow"))
            {
                if (keepSnared && !t->isMoving() && dist <= 8.f)
                    Hit(bot, R_MELEE_SNARE);
                s.nextSnare = now + 5000;
                return;
            }
        if (bot->getClass() == CLASS_DEATH_KNIGHT && bot->IsWithinMeleeRange(t) && !holding && bot->GetHealthPct() < DEATH_STRIKE_HP
            && (t->HasAura(55095, bot->GetGUID()) || t->HasAura(55078, bot->GetGUID())))
            if (uint32 ds = SpellId(ai, "death strike"); ds && Ready(bot, ds))
            {
                FaceNow(bot, t);
                // Ready() knows no runes or weapon (NO_POWER, or EQUIPPED_ITEM_CLASS while Disarmed), so the dry check goes first
                if (CastDry(bot, t, ds))
                {
                    ++coreCasts;
                    Hit(bot, R_DEATH_STRIKE);
                    Note(bot, Acore::StringFormat("HEAL Death Strike (hp {}%)", uint32(bot->GetHealthPct())));
                    return;
                }
            }
        if (cfg.bloodBoil && bot->getClass() == CLASS_DEATH_KNIGHT && AiFactory::GetPlayerSpecTab(bot) == 0 && !holding && dist <= 15.f
            && !bot->HasUnitFlag(UNIT_FLAG_SILENCED))
            if (uint32 bb = SpellId(ai, "blood boil"); bb && Ready(bot, bb))
                if (SpellInfo const* bbi = sSpellMgr->GetSpellInfo(bb); bbi && PlayerbotAI::BotHasDkPowerFor(bot, bbi))
                {
                    float radius = bbi->Effects[EFFECT_0].CalcRadius(bot);
                    auto hits = [&](Unit* u)
                    {
                        return u->GetExactDist(bot) <= radius + (u->IsControlledByPlayer() ? 0.0f : u->GetCombatReach());
                    };
                    bool onTarget = hits(t);
                    uint32 nearOne = onTarget ? 1 : 0;
                    uint32 players = onTarget && t->IsPlayer() ? 1 : 0;
                    for (Unit* a : bot->getAttackers())
                        if (a && a != t && a->IsAlive() && hits(a) && bot->IsValidAttackTarget(a))
                        {
                            ++nearOne;
                            players += a->IsPlayer() ? 1 : 0;
                        }
                    bool opener = cfg.bloodBoilOpener && s.fightStart && s.bloodBoilFight != s.fightStart;
                    bool diseased = t->HasAura(55095, bot->GetGUID()) || t->HasAura(55078, bot->GetGUID());
                    // Heart Strike already hits the target and one more enemy, so a pet or a single add beside the target is not a reason
                    // for Blood Boil (
                    // Warcraft Tavern WotLK Blood: Heart Strike "is your main spam ability", "one additional nearby target"). Two
                    // players in reach stays Blood Boil, the filmed case.
                    bool many = nearOne >= 3 || players >= 2 || (nearOne >= 2 && !SpellId(ai, "heart strike"));
                    char const* why = opener && onTarget ? "opener" : many ? "three enemies or two players in reach"
                        : onTarget && diseased && !bot->IsWithinMeleeRange(t) ? "diseased target out of melee" : nullptr;
                    if (why && CastSelf(bot, bb))
                    {
                        if (opener)
                            s.bloodBoilFight = s.fightStart;
                        ++coreCasts;
                        Hit(bot, R_BLOOD_BOIL);
                        Note(bot, Acore::StringFormat("AOE Blood Boil ({}, {} in reach, target centre at {:.1f} yd, radius {:.0f})", why, nearOne, t->GetExactDist(bot), radius));
                        return;
                    }
                }
        if (bot->getClass() == CLASS_DEATH_KNIGHT && bot->GetPower(POWER_RUNIC_POWER) + 300 >= bot->GetMaxPower(POWER_RUNIC_POWER)
            && bot->IsWithinMeleeRange(t) && !holding && !BreaksOnHit(t))
            if (uint32 fs = SpellId(ai, "frost strike"); fs && CastWhy(bot, t, fs, "Frost Strike (runic power)", s))
            {
                ++coreCasts;
                Hit(bot, R_FS_DUMP);
                return;
            }
        if (bot->getClass() == CLASS_DEATH_KNIGHT && bot->IsWithinMeleeRange(t) && !holding && !BreaksOnHit(t))
        {
            if (bot->HasSpell(49028) && thp > 30.f && bot->GetPower(POWER_RUNIC_POWER) >= 600 && CastWhy(bot, t, 49028, "Dancing Rune Weapon", s))
            {
                ++coreCasts;
                Hit(bot, R_RUNE_WEAPON);
                Note(bot, "BURST Dancing Rune Weapon");
                return;
            }
            if (bot->HasSpell(55050) && !bot->HasUnitFlag(UNIT_FLAG_PACIFIED) && (t->HasAura(55095, bot->GetGUID()) || t->HasAura(55078, bot->GetGUID())))
                if (uint32 hs = SpellId(ai, "heart strike"); hs && Ready(bot, hs))
                    if (SpellInfo const* hsi = sSpellMgr->GetSpellInfo(hs); hsi && PlayerbotAI::BotHasDkPowerFor(bot, hsi))
                    {
                        FaceNow(bot, t);
                        if (CastWhy(bot, t, hs, "Heart Strike", s))
                        {
                            ++coreCasts;
                            Hit(bot, R_HEART_STRIKE);
                            return;
                        }
                    }
        }
        if (bot->getClass() == CLASS_DEATH_KNIGHT && bot->GetHealthPct() < HYSTERIA_DROP_HP && bot->HasAura(49016, bot->GetGUID()))
        {
            bot->RemoveAurasDueToSpell(49016, bot->GetGUID());
            Hit(bot, R_HYSTERIA_DROP);
            Note(bot, Acore::StringFormat("DEFENSIVE Hysteria dropped (its drain would kill; hp {:.0f}%)", bot->GetHealthPct()));
        }
        if (bot->getClass() == CLASS_DEATH_KNIGHT && bot->HasAura(59052) && t->IsPlayer() && !holding && !ImmuneTarget(bot, t)
            && !bot->HasUnitFlag(UNIT_FLAG_SILENCED) && bot->GetDistance(t) <= 20.f && bot->IsWithinLOSInMap(t) && !BreaksOnHit(t))
            if (uint32 hb = SpellId(ai, "howling blast"); hb && bot->HasSpell(hb) && CastWhy(bot, t, hb, "Howling Blast (Rime)", s))
            {
                ++coreCasts;
                Hit(bot, R_RIME_BLAST);
                Note(bot, "NUKE Howling Blast on the Rime proc");
                return;
            }
        if (bot->getClass() == CLASS_DRUID && bot->GetShapeshiftForm() == FORM_CAT && t->IsPlayer() && bot->IsWithinMeleeRange(t) && !holding
            && bot->GetComboPoints(t) >= 5 && !BreaksOnHit(t) && bot->GetPower(POWER_ENERGY) >= 35)
        {
            auto left = [&](Unit* u, char const* n, bool own)
            {
                uint32 id = SpellId(ai, n);
                Aura* a = id ? u->GetAura(id, own ? bot->GetGUID() : ObjectGuid::Empty) : nullptr;
                return a ? a->GetDuration() : 0;
            };
            if (thp >= FB_KILL_HP && left(t, "rip", true) == 0 && Judges(bot, CH_RIP, int32(thp) - 85))
                if (uint32 rip = SpellId(ai, "rip"); rip && bot->HasSpell(rip) && !IntoDefense(bot, sSpellMgr->GetSpellInfo(rip), t) && CastWhy(bot, t, rip, "Rip", s))
                {
                    ++coreCasts;
                    Hit(bot, R_RIP_FIRST);
                    Note(bot, Acore::StringFormat("FINISH Rip (5 points, none on the target; target hp {:.0f}%)", thp));
                    return;
                }
            if (thp < FB_KILL_HP || left(bot, "savage roar", false) > 6000)
                if (uint32 fb = SpellId(ai, "ferocious bite"); fb && bot->HasSpell(fb) && !IntoDefense(bot, sSpellMgr->GetSpellInfo(fb), t) && CastWhy(bot, t, fb, "Ferocious Bite", s))
                {
                    ++coreCasts;
                    Hit(bot, R_FEROCIOUS_BITE);
                    Note(bot, Acore::StringFormat("FINISH Ferocious Bite (5 points; target hp {:.0f}%)", thp));
                    return;
                }
        }
        if (bot->getClass() == CLASS_WARRIOR && t->IsPlayer() && dist > 8.f && dist < 30.f && !holding && bot->IsWithinLOSInMap(t)
            && (Snared(bot) || (!Ready(bot, 11578) && !Ready(bot, 20252))))
            if (uint32 ht = SpellId(ai, "heroic throw"); ht && Ready(bot, ht) && !BreaksOnHit(t))
            {
                FaceNow(bot, t);
                if (bot->CastSpell(t, ht, false) == SPELL_CAST_OK)
                {
                    ++coreCasts;
                    Hit(bot, R_HEROIC_THROW);
                    Note(bot, Acore::StringFormat("CORE Heroic Throw ({:.0f} yd, cannot reach)", dist));
                    return;
                }
            }
        if (bot->getClass() == CLASS_DEATH_KNIGHT && bot->IsWithinMeleeRange(t) && !holding && bot->HasAura(56817)
            && bot->HasMainhandWeaponForAttack()
            && bot->GetPower(POWER_RUNIC_POWER) >= 200 && !bot->GetCurrentSpell(CURRENT_MELEE_SPELL)
            && !GargoyleWantsPower(bot))
            if (uint32 rs = SpellId(ai, "rune strike"); rs && bot->HasSpell(rs) && !bot->GetSpellHistory()->HasCooldown(rs)
                && CastDry(bot, t, rs))   // the bare cast would fail with NO_POWER, NOT_INFRONT or INTERRUPTED
            {
                Hit(bot, R_RUNE_STRIKE);
                Note(bot, "CORE Rune Strike (after a dodge or parry)");
            }
        if (bot->getClass() == CLASS_MAGE && dist < 35.f && !bot->HasUnitState(UNIT_STATE_CASTING))
        {
            uint32 comb = SpellId(ai, "combustion");
            if (comb && !bot->HasAura(comb) && !bot->HasAura(28682) && CastDry(bot, bot, comb))
            {
                ++coreCasts;
                Note(bot, "CORE Combustion (on cooldown)");
            }
        }
        if (bot->getClass() == CLASS_MAGE && dist < 30.f && !bot->HasUnitState(UNIT_STATE_CASTING) && !bot->isMoving()
            && (t->HasAuraState(AURA_STATE_FROZEN) || bot->HasAura(74396) || bot->HasAura(44544))
            && !ImmuneTarget(bot, t))
        {
            uint32 df = SpellId(ai, "deep freeze"), il = SpellId(ai, "ice lance");
            uint32 id = Ready(bot, df) && !ShatterWasted(bot, t, df) ? df : Ready(bot, il) && !ShatterWasted(bot, t, il) ? il : 0;
            if (id)
            {
                FaceNow(bot, t);
                if (bot->CastSpell(t, id, false) == SPELL_CAST_OK)
                {
                    ++coreCasts;
                    Note(bot, Acore::StringFormat("CORE {} (shatter)", id == df ? "Deep Freeze" : "Ice Lance"));
                }
            }
        }
        if (uint32 const strike = !holding && !Controlled(bot) && !bot->HasUnitState(UNIT_STATE_CASTING) ? StunStrike(bot, t) : 0)
        {
            FaceNow(bot, t);
            if (CastDry(bot, t, strike))
            {
                ++coreCasts;
                Note(bot, Acore::StringFormat("CORE {} (can't be dodged in the stun)", sSpellMgr->GetSpellInfo(strike)->SpellName[0]));
                return;
            }
        }
        // at 4 points the Kidney Shot goes before every other finisher. Under a stun that still runs the points wait for
        // its end; the pressure and kill-window passes above only came by at every 6 to 18 s, and the finisher rules below were faster.
        uint32 const kidneyDue = KidneyShotDue(bot, t);
        if (kidneyDue && bot->GetComboPoints(t) >= 4 && bot->IsWithinMeleeRange(t) && !holding && !Stealthed(bot) && !Controlled(bot)
            && !Controlled(t) && !bot->HasUnitState(UNIT_STATE_CASTING) && !BreaksOnHit(t))
        {
            if (bot->GetPower(POWER_ENERGY) < 25)
                return;   // pool for the stun
            uint8 cp = bot->GetComboPoints(t);
            FaceNow(bot, t);
            if (CastDry(bot, t, kidneyDue))
            {
                ++coreCasts;
                Note(bot, Acore::StringFormat("CORE Kidney Shot ({} combo points)", cp));
                return;
            }
        }
        if (bot->getClass() == CLASS_ROGUE && bot->IsWithinMeleeRange(t) && !holding && !Stealthed(bot)
            && !bot->HasUnitState(UNIT_STATE_CASTING) && bot->GetComboPoints(t) >= 1 && thp >= 35.f)
        {
            uint32 hemo = SpellId(ai, "hemorrhage"), muti = SpellId(ai, "mutilate"), snd = SpellId(ai, "slice and dice"), kid = SpellId(ai, "kidney shot");
            if (hemo && bot->HasSpell(hemo) && !(muti && bot->HasSpell(muti)) && snd && !bot->HasAura(snd) && Ready(bot, snd)
                && bot->GetPower(POWER_ENERGY) >= 25 && (bot->GetComboPoints(t) < 4 || !kid || !Ready(bot, kid)))
            {
                uint8 cp = bot->GetComboPoints(t);
                FaceNow(bot, t);
                if (CastDry(bot, t, snd))
                {
                    ++coreCasts;
                    Note(bot, Acore::StringFormat("CORE Slice and Dice ({} combo points)", cp));
                    return;
                }
            }
        }
        if (bot->getClass() == CLASS_ROGUE && bot->IsWithinMeleeRange(t) && !holding && !Stealthed(bot)
            && !bot->HasUnitState(UNIT_STATE_CASTING) && !kidneyDue && bot->GetComboPoints(t) >= (thp < 35.f ? 3 : 4)
            && !((cfg.newOrder & 4) && DanceChance(bot, t)))
        {
            uint32 hemo = SpellId(ai, "hemorrhage"), muti = SpellId(ai, "mutilate");
            if (hemo && bot->HasSpell(hemo) && !(muti && bot->HasSpell(muti)))
            {
                uint32 rup = SpellId(ai, "rupture"), evis = SpellId(ai, "eviscerate");
                uint32 id = 0;
                char const* pick = nullptr;
                if (thp >= 35.f && Ready(bot, rup) && !t->HasAura(rup, bot->GetGUID()) && bot->GetPower(POWER_ENERGY) >= 25)
                    id = rup, pick = "Rupture";
                else if (Ready(bot, evis) && bot->GetPower(POWER_ENERGY) >= 35)
                    id = evis, pick = "Eviscerate";
                if (pick)
                {
                    uint8 cp = bot->GetComboPoints(t);   // read before the cast spends them
                    FaceNow(bot, t);
                    if (CastDry(bot, t, id))
                    {
                        ++coreCasts;
                        Note(bot, Acore::StringFormat("CORE {} ({} combo points)", pick, cp));
                    }
                }
                return;   // pool energy for the finisher, no builder once it is due
            }
        }
        if (bot->getClass() == CLASS_ROGUE && bot->HasSpell(51662) && bot->IsWithinMeleeRange(t) && !holding && !Stealthed(bot)
            && !bot->HasUnitState(UNIT_STATE_CASTING) && !BreaksOnHit(t))
        {
            Aura* hfb = bot->GetAura(63848);
            if ((!hfb || hfb->GetDuration() < 5000) && t->HasAuraState(AURA_STATE_BLEEDING) && Ready(bot, 51662)
                && CastDry(bot, t, 51662))
            {
                ++coreCasts;
                Hit(bot, R_ASSA_BLEED);
                Note(bot, "CORE Hunger for Blood (target bleeds)");
                return;
            }
            uint32 rup = SpellId(ai, "rupture");
            if (thp >= 35.f && !kidneyDue && bot->GetComboPoints(t) >= 4 && Ready(bot, rup) && !t->HasAura(rup, bot->GetGUID()) && bot->GetPower(POWER_ENERGY) >= 25)
            {
                uint8 cp = bot->GetComboPoints(t);
                FaceNow(bot, t);
                if (CastDry(bot, t, rup))
                {
                    ++coreCasts;
                    Hit(bot, R_ASSA_BLEED);
                    Note(bot, Acore::StringFormat("CORE Rupture ({} combo points, for Hunger for Blood)", cp));
                    return;
                }
            }
        }
        if (bot->getClass() == CLASS_ROGUE && bot->HasAura(51713) && t->IsPlayer() && bot->IsWithinMeleeRange(t) && !holding
            && !Stealthed(bot) && !Controlled(bot) && (bot->GetComboPoints(t) < 5 || (cfg.newOrder & 4)) && !bot->HasUnitState(UNIT_STATE_CASTING)
            && !BreaksOnHit(t) && !ImmuneTarget(bot, t) && ((cfg.newOrder & 4) || !bot->HasUnitState(UNIT_STATE_ROOT)))
        {
            uint32 cs = SpellId(ai, "cheap shot"), amb = SpellId(ai, "ambush");
            bool stunned = t->HasUnitState(UNIT_STATE_STUNNED);
            bool const behind = amb && HasDagger(bot) && !t->HasInArc(float(M_PI), bot);
            SpellInfo const* cheap = cs ? sSpellMgr->GetSpellInfo(cs) : nullptr;
            bool const stuns = cheap && t->GetDiminishing(GetDiminishingReturnsGroupForSpell(cheap, false)) < DIMINISHING_LEVEL_3;
            if (!stunned && !behind && stuns && Ready(bot, cs))
            {
                FaceNow(bot, t);
                if (CastDry(bot, t, cs))
                {
                    ++coreCasts;
                    Note(bot, "CORE Cheap Shot in Shadow Dance");
                    return;
                }
            }
            if (amb && HasDagger(bot))
            {
                if (behind)
                {
                    FaceNow(bot, t);
                    if (Ready(bot, amb) && CastDry(bot, t, amb))
                    {
                        ++coreCasts;
                        Note(bot, "CORE Ambush in Shadow Dance");
                    }
                    return;   // keep the energy for the next Ambush
                }
                if ((Controlled(t) || (t->GetVictim() && t->GetVictim() != bot)) && now >= s.nextCatMove && !bot->HasUnitState(UNIT_STATE_ROOT))
                {
                    float ang = t->GetOrientation() + float(M_PI);
                    float dd = t->GetCombatReach() + 1.0f;
                    float x = t->GetPositionX() + dd * std::cos(ang), y = t->GetPositionY() + dd * std::sin(ang), z = t->GetPositionZ();
                    if (AmdwowMove::Clip(bot, x, y, z) && t->GetExactDist2d(x, y) >= dd * 0.5f)
                    {
                        bot->GetMotionMaster()->Clear();
                        AmdwowMove::MovePoint(bot, x, y, z, t);
                        Pause(ai, 500);
                        s.nextCatMove = now + 800;
                        Note(bot, Acore::StringFormat("MOVE behind {} for Ambush (Shadow Dance)", t->GetName()));
                        return;
                    }
                }
            }
        }
        if (bot->getClass() == CLASS_ROGUE && bot->IsWithinMeleeRange(t) && !holding && !Stealthed(bot) && bot->GetComboPoints(t) < 5
            && !bot->HasUnitState(UNIT_STATE_CASTING))
        {
            uint32 hemo = SpellId(ai, "hemorrhage"), muti = SpellId(ai, "mutilate");
            if (hemo && bot->HasSpell(hemo) && !(muti && bot->HasSpell(muti)))   // Mutilate specs keep Mutilate
            {
                bool behind = !t->HasInArc(float(M_PI), bot), dagger = HasDagger(bot);
                char const* pick = nullptr;
                uint32 id = 0;
                if (dagger && behind && bot->HasAura(51713) && (id = SpellId(ai, "ambush")) && Ready(bot, id))
                    pick = "Ambush in Shadow Dance";
                else if (dagger && behind && (id = SpellId(ai, "backstab")) && Ready(bot, id))
                    pick = "Backstab from behind";
                else if (Ready(bot, hemo))
                    id = hemo, pick = "Hemorrhage";
                if (pick && bot->GetPower(POWER_ENERGY) >= 35)   // DanceHolds answers in CastDry
                {
                    FaceNow(bot, t);
                    if (CastDry(bot, t, id))
                    {
                        ++coreCasts;
                        Note(bot, Acore::StringFormat("CORE {}", pick));
                    }
                }
            }
        }
        if (bot->getClass() == CLASS_ROGUE && bot->GetMostPointsTalentTree() == 1 && t->IsPlayer() && !holding && !Stealthed(bot) && !Controlled(bot)
            && bot->GetComboPoints(t) >= 1 && bot->GetDistance(t) >= 8.f && bot->GetDistance(t) <= 30.f && t->isMoving() && !t->HasInArc(float(M_PI), bot)
            && !t->HasAuraType(SPELL_AURA_MOD_DECREASE_SPEED) && !SnareImmune(bot, t) && !BreaksOnHit(t)
            && bot->GetPower(POWER_ENERGY) >= 35 && bot->IsWithinLOSInMap(t))
            if (uint32 dt = KnownRank(bot, 26679); dt && HasThrown(bot) && Ready(bot, dt))
            {
                FaceNow(bot, t);
                if (CastDry(bot, t, dt))
                {
                    ++coreCasts;
                    Hit(bot, R_DEADLY_THROW_SNARE);
                    Note(bot, Acore::StringFormat("SNARE Deadly Throw ({} is getting away, {:.0f} yd)", t->GetName(), bot->GetDistance(t)));
                    return;
                }
            }
        if (bot->getClass() == CLASS_ROGUE && bot->GetMostPointsTalentTree() == 1 && t->IsPlayer() && bot->IsWithinMeleeRange(t) && !holding
            && !Stealthed(bot) && !bot->HasUnitState(UNIT_STATE_CASTING) && !BreaksOnHit(t) && !Controlled(bot)
            && !bot->HasSpell(SpellId(ai, "hemorrhage")))
        {
            uint8 cp = bot->GetComboPoints(t);
            uint32 energy = bot->GetPower(POWER_ENERGY);
            uint32 evis = SpellId(ai, "eviscerate"), snd = SpellId(ai, "slice and dice"), ss = SpellId(ai, "sinister strike"), gs = SpellId(ai, "ghostly strike");
            uint32 id = 0;
            char const* pick = nullptr;
            uint32 kid = SpellId(ai, "kidney shot");
            if (cp >= 1 && thp >= 35.f && snd && bot->HasSpell(snd) && !bot->HasAura(snd) && Ready(bot, snd) && energy >= 25
                && (cp < 4 || !kid || !Ready(bot, kid)))
                id = snd, pick = "Slice and Dice";
            else if (!kidneyDue && (cp >= 4 || (cp >= 2 && thp < 35.f)) && Ready(bot, evis))
            {
                if (energy < 35)
                    return;   // pool for the finisher
                id = evis, pick = "Eviscerate";
            }
            // Shiv can't be dodged or parried: the builder while the strikes mostly are (measured in duels: Sinister Strike landed
            // 8 % from the front, 16,000 damage a press; Shiv 88,000 for about the same energy, a sure combo point and the poison)
            else if (uint32 shiv = SpellId(ai, "shiv"); cp < 5 && shiv && Ready(bot, shiv) && MeleeLands(bot, t, true) < StrikeLine(bot))
            {
                if (SpellInfo const* si = sSpellMgr->GetSpellInfo(shiv); int32(energy) < si->CalcPowerCost(bot, si->GetSchoolMask()))
                    return;
                id = shiv, pick = "Shiv";
            }
            // the Combat PvP build's
            // Ghostly Strike (14278, builder, 20 s cooldown) goes on cooldown ahead of Sinister Strike [WTcom, IVsubE "on cooldown"]
            else if (cp < 5 && gs && Ready(bot, gs) && int32(energy) >= int32(sSpellMgr->GetSpellInfo(gs)->CalcPowerCost(bot, sSpellMgr->GetSpellInfo(gs)->GetSchoolMask())))
                id = gs, pick = "Ghostly Strike";
            else if (cp < 5 && Ready(bot, ss))
                if (SpellInfo const* si = sSpellMgr->GetSpellInfo(ss); si && int32(energy) >= si->CalcPowerCost(bot, si->GetSchoolMask()))
                    id = ss, pick = "Sinister Strike";
            if (pick)
            {
                FaceNow(bot, t);
                // a finisher is cast at the combo target, Slice and Dice included
                if (CastDry(bot, t, id))
                {
                    ++coreCasts;
                    Hit(bot, R_COMBAT_CORE);
                    Note(bot, Acore::StringFormat("CORE {} ({} combo points, energy {})", pick, cp, energy));
                    return;
                }
            }
        }
        if (holding || Stealthed(bot) || bot->IsNonMeleeSpellCast(false, false, true) || Controlled(bot))
            return;
        auto Core = [&](char const* name, Unit* at, Rule rule, char const* why)
        {
            uint32 id = SpellId(ai, name);
            SpellInfo const* si = id ? sSpellMgr->GetSpellInfo(id) : nullptr;
            if (!si || !Ready(bot, id) || int32(bot->GetPower(Powers(si->PowerType))) < si->CalcPowerCost(bot, si->GetSchoolMask()))
                return false;
            if (at != bot)
                FaceNow(bot, at);
            if (DryCast(bot, si, at, false) != SPELL_CAST_OK || JukeHeld(bot, si, at) || bot->CastSpell(at, id, false) != SPELL_CAST_OK)
                return false;
            ++coreCasts;
            Hit(bot, rule);
            Note(bot, Acore::StringFormat("CORE {} ({})", si->SpellName[0], why));
            return true;
        };
        uint8 tree46 = bot->GetMostPointsTalentTree();
        bool melee46 = bot->IsWithinMeleeRange(t);
        bool fencing = t->IsPlayer() && PlayerbotAI::IsMelee(bot) && !ImmuneTarget(bot, t), swingsAvoided = fencing && AvoidedMostly(bot, t);
        bool stepBehind = swingsAvoided || (fencing && MeleeLands(bot, t, true, true) < STRIKE_POOR), sureFirst = fencing && MeleeLands(bot, t, true) < StrikeLine(bot);
        if (stepBehind || sureFirst)
        {
            if (stepBehind && bot->getClass() != CLASS_DRUID && bot->getClass() != CLASS_ROGUE && melee46 && t->HasInArc(float(M_PI), bot) && !t->isMoving()
                && now >= s.nextCatMove && (Controlled(t) || (t->GetVictim() && t->GetVictim() != bot) || t->IsNonMeleeSpellCast(false, true, true)))
            {
                float ang = t->GetOrientation() + float(M_PI) + frand(-0.5f, 0.5f);
                float dd = t->GetCombatReach() + 1.0f;
                float x = t->GetPositionX() + dd * std::cos(ang), y = t->GetPositionY() + dd * std::sin(ang), z = t->GetPositionZ();
                if (AmdwowMove::Clip(bot, x, y, z) && t->GetExactDist2d(x, y) >= dd * 0.5f)
                {
                    bot->GetMotionMaster()->Clear();
                    AmdwowMove::MovePoint(bot, x, y, z, t);
                    Pause(ai, 700);
                    s.nextCatMove = now + 1500;
                    Hit(bot, R_AVOID_BEHIND);
                    Note(bot, Acore::StringFormat("MOVE behind {} (it avoids the bot's swings; {})", t->GetName(),
                        Controlled(t) ? "it is controlled" : t->IsNonMeleeSpellCast(false, true, true) ? "it is casting" : "it fights someone else"));
                    return;
                }
            }
            if (stepBehind && cfg.runThrough && (bot->getClass() != CLASS_DRUID || bot->GetShapeshiftForm() == FORM_CAT) && bot->getClass() != CLASS_ROGUE && melee46 && t->HasInArc(float(M_PI), bot)
                && !t->isMoving() && now >= s.nextRunThrough && now >= s.nextCatMove && !Controlled(t) && (!t->GetVictim() || t->GetVictim() == bot)
                && !bot->HasAuraType(SPELL_AURA_MOD_ROOT) && bot->GetSpeedRate(MOVE_RUN) >= 0.7f && !bot->IsNonMeleeSpellCast(false, true, true)
                && !(bot->duel && bot->duel->OutOfBoundsTime))
            {
                float ang = t->GetOrientation() + float(M_PI) + frand(-0.3f, 0.3f);
                float dd = t->GetCombatReach() + 1.5f;
                float x = t->GetPositionX() + dd * std::cos(ang), y = t->GetPositionY() + dd * std::sin(ang), z = t->GetPositionZ();
                GameObject* flag = bot->duel ? bot->GetMap()->GetGameObject(bot->GetGuidValue(PLAYER_DUEL_ARBITER)) : nullptr;
                s.nextRunThrough = now + urand(3500, 4500);
                if ((!flag || flag->GetExactDist2d(x, y) <= 30.f) && AmdwowMove::Clip(bot, x, y, z) && t->GetExactDist2d(x, y) >= dd * 0.5f)
                {
                    bot->GetMotionMaster()->Clear();
                    AmdwowMove::MovePoint(bot, x, y, z, t);
                    Pause(ai, 700);
                    s.nextCatMove = now + 1500;
                    Hit(bot, R_RUN_THROUGH);
                    Note(bot, Acore::StringFormat("MOVE run through {} to its back (it avoids the bot's swings and is free)", t->GetName()));
                    return;
                }
            }
            if (stepBehind && cfg.flank && melee46 && t->HasInArc(float(M_PI), bot) && !t->isMoving() && now >= s.nextFlank && now >= s.nextCatMove
                && !Controlled(t) && !bot->HasAuraType(SPELL_AURA_MOD_ROOT) && bot->GetSpeedRate(MOVE_RUN) >= 0.7f
                && !bot->IsNonMeleeSpellCast(false, true, true) && !(bot->duel && bot->duel->OutOfBoundsTime))
            {
                s.nextFlank = now + cfg.flankGapMs;
                float rel = Position::NormalizeOrientation(t->GetAngle(bot) - t->GetOrientation());
                if (rel > float(M_PI))
                    rel -= 2.f * float(M_PI);
                float side = std::fabs(rel) < 0.1f ? (urand(0, 1) ? 1.f : -1.f) : (rel > 0.f ? 1.f : -1.f);
                float ang = t->GetOrientation() + side * (float(M_PI) / 2 + 0.6f);
                float dd = t->GetCombatReach() + 1.0f;
                float x = t->GetPositionX() + dd * std::cos(ang), y = t->GetPositionY() + dd * std::sin(ang), z = t->GetPositionZ();
                GameObject* flag = bot->duel ? bot->GetMap()->GetGameObject(bot->GetGuidValue(PLAYER_DUEL_ARBITER)) : nullptr;
                if ((!flag || flag->GetExactDist2d(x, y) <= 30.f) && AmdwowMove::Clip(bot, x, y, z) && t->GetExactDist2d(x, y) >= dd * 0.5f)
                {
                    bot->GetMotionMaster()->Clear();
                    Movement::MoveSplineInit init(bot);
                    init.MoveTo(x, y, z, true);
                    init.SetFacing(t);   // looks at the target while it moves
                    init.Launch();
                    Pause(ai, 500);
                    s.nextCatMove = now + 800;
                    Hit(bot, R_FLANK);
                    Note(bot, Acore::StringFormat("MOVE flank {} ({:.0f} degrees off its facing, to its {} side)", t->GetName(),
                        std::fabs(rel) * 180.f / float(M_PI), side > 0.f ? "left" : "right"));
                    return;
                }
            }
            if (sureFirst)
                for (char const* n : SureButtons(bot, ai, t))
                    if (SpellInfo const* si = SureButton(bot, ai, t, n))
                    {
                        if (Ready(bot, si->Id))
                            if (uint32 stance = OverpowerStance(bot, t, si, false); stance && CastSelf(bot, stance))
                                Note(bot, "STANCE battle for overpower");
                        if (Core(n, SureButtonOnSelf(si) ? static_cast<Unit*>(bot) : t, R_AVOID_CAST, "the target avoids its swings: cannot be dodged or parried"))
                            return;
                    }
        }
        switch (bot->getClass())
        {
            case CLASS_WARRIOR:
                if (bot->GetPower(POWER_RAGE) < 200 && bot->GetHealthPct() > 30.f && bot->GetDistance(t) < 30.f
                    && CastDry(bot, bot, 2687))
                {
                    ++coreCasts;
                    Hit(bot, R_BLOODRAGE);
                    Note(bot, Acore::StringFormat("CORE Bloodrage (rage {} in a fight)", bot->GetPower(POWER_RAGE) / 10));
                }
                if (t->IsPlayer() && bot->HasAuraState(AURA_STATE_ENRAGE) && RegenerationPays(bot, s, t)
                    && Core("enraged regeneration", bot, R_ARMS_CORE, "while there is time for it"))
                    return;
                if (tree46 == 0 && EarlyStunPays(bot, t) && Core("concussion blow", t, R_ARMS_CORE, "the enemy held early"))
                    return;
                if (tree46 == 0 && t->IsPlayer() && bot->HasSpell(46924) && !BladestormWaits(bot, t) && Core("bladestorm", bot, R_ARMS_CORE, "worth its 6 s now"))
                    return;
                // Overpower after a dodge (the core opens it for 5 s then) or on Taste for Blood, before Mortal Strike: it can't be dodged or parried. Measured
                // in duels: Arms had the window open most of the time and rarely pressed it, 427,000 damage a press; Execute
                // did 112,000 when it landed. Battle Stance only; while strikes are mostly
                // dodged the sure buttons above dance for it (OverpowerStance), otherwise it goes when the bot stands there.
                if (melee46 && t->IsPlayer() && !BreaksOnHit(t) && !bot->HasAura(46924))
                    if (Core("overpower", t, R_ARMS_CORE, bot->HasAura(60503) ? "Taste for Blood" : "the target dodged"))
                        return;
                if (tree46 == 1 && melee46 && t->IsPlayer() && !BreaksOnHit(t) && !bot->HasAura(46924) && !OwnKitUnsafe(bot, sSpellMgr->GetSpellInfo(1680), t))
                    if (Core("whirlwind", t, R_ARMS_CORE, "Fury, the strongest strike"))
                        return;
                if (melee46 && t->IsPlayer() && !BreaksOnHit(t) && !bot->HasAura(46924))
                {
                    if (Core("mortal strike", t, R_ARMS_CORE, "on cooldown"))
                        return;
                    if (uint32 rend = SpellId(ai, "rend"); tree46 == 0 && rend && thp > 20.f && !t->HasAura(rend, bot->GetGUID()) && Core("rend", t, R_ARMS_CORE, "not on the target"))
                        return;
                }
                // Fury's core strike goes on cooldown, as Arms
                // does with Mortal Strike (kit Hamstring, Death Wish, Retaliation and Intimidating Shout would otherwise take every global cooldown;
                // our own order: no Fury PvP rotation guide; PvE Fury priority puts Bloodthirst first).
                if (tree46 == 1 && melee46 && t->IsPlayer() && !BreaksOnHit(t) && !bot->HasAura(46924))
                    if (Core("bloodthirst", t, R_ARMS_CORE, "Fury on cooldown"))
                        return;
                if (melee46 && t->IsPlayer() && bot->HasAura(46916) && !BreaksOnHit(t) && !bot->HasAura(46924))
                    if (Core("slam", t, R_ARMS_CORE, "Bloodsurge"))
                        return;
                // Whirlwind before Execute, which waits for it (WarExecuteHeld): the stock rotation alone presses it 6 s late or never
                if (melee46 && t->IsPlayer() && WarExecuteRange(bot, t) && !BreaksOnHit(t) && !bot->HasAura(46924)
                    && !OwnKitUnsafe(bot, sSpellMgr->GetSpellInfo(1680), t))
                    if (Core("whirlwind", t, R_ARMS_CORE, "before Execute"))
                        return;
                // Execute in its range, once the stronger strikes are on cooldown (WarExecuteHeld)
                if (melee46 && t->IsPlayer() && WarExecuteRange(bot, t) && !WarExecuteHeld(bot, t) && !BreaksOnHit(t) && !bot->HasAura(46924))
                    if (Core("execute", t, R_ARMS_CORE, "enemy in its range, stronger strikes on cooldown"))
                        return;
                break;
            case CLASS_PALADIN:
                if (bot->GetDistance(t) <= 10.f && bot->IsWithinLOSInMap(t) && !ImmuneTarget(bot, t) && (tree46 != 0 || bot->GetHealthPct() > 60.f))
                    if (!Core(bot->GetPowerPct(POWER_MANA) < 60.f ? "judgement of wisdom" : "judgement of light", t, R_JUDGEMENT, "on cooldown"))
                        Core("judgement of wisdom", t, R_JUDGEMENT, "on cooldown");
                break;
            case CLASS_DEATH_KNIGHT:
                // Out of reach with runic power and nothing pressed for 3 s and more. The stock Frost strategy has no Death
                // Coil at all, the others only at the bottom. 40 power, instant, 30 yd, goes while running. Kept for the Lichborne heal when low; the hold
                // for Summon Gargoyle is in the cast check. (Frost label: "a dump when no better spender"; Frost Strike needs melee.)
                if (!melee46 && t->IsPlayer() && bot->GetDistance(t) <= 30.f && bot->IsWithinLOSInMap(t) && !ImmuneTarget(bot, t) && !BreaksOnHit(t)
                    && !(bot->GetHealthPct() < 40.f && bot->HasSpell(49039) && OffCd(bot, 49039)))
                    if (Core("death coil", t, R_DK_COIL_RANGE, "out of melee reach"))
                        break;
                // Frost: the stock Blood Strike trigger wants both Blood runes ready within 2 s, and they go to
                // Rune Tap, Strangulate and Pestilence one at a time. With a disease on the target, one ready Blood rune
                // (still a Blood rune, not yet a Death rune) is spent: on Blood Boil (BloodBoilFirst), or on Blood Strike where that can't go.
                if (tree46 == 1 && melee46 && !ImmuneTarget(bot, t) && !BreaksOnHit(t) && (t->HasAura(55095, bot->GetGUID()) || t->HasAura(55078, bot->GetGUID())))
                    for (uint8 i = 0; i < 2; ++i)
                        if (bot->GetCurrentRune(i) == RUNE_BLOOD && !bot->GetRuneCooldown(i))
                        {
                            if (BloodBoilFirst(bot, t))
                                Core("blood boil", bot, R_DK_BLOOD_RUNE, "a Blood rune ready, a disease up");
                            else
                                Core("blood strike", t, R_DK_BLOOD_RUNE, "a Blood rune ready, a disease up");
                            break;
                        }
                break;
            case CLASS_SHAMAN:
                // Elemental finisher. The stock "earth shock execute" trigger asks for a target under 25 % AND under 1,500 health (to spare
                // bosses; unchanged upstream), so it never fires on players. An instant on a player that low is the finish while Lava
                // Burst still has a cast time. The 25 % is that trigger's own share. Not into our own breakable control.
                if (tree46 == 0 && t->IsPlayer() && t->GetHealthPct() < 25.f && !ImmuneTarget(bot, t) && !BreaksOnHit(t)
                    && Core("earth shock", t, R_ELE_FINISH, "finisher"))
                    break;
                if (tree46 == 0 && t->IsPlayer() && FireCritCapped(bot) && !bot->isMoving() && !ImmuneTarget(bot, t) && !BreaksOnHit(t)
                    && Core("lava burst", t, R_ELE_LVB_FIRST, "crit past cap, no Flame Shock needed"))
                    break;
                // The stock boost actions lose every global cooldown to the strike step below
                // (Stormstrike, Flame Shock and Lava Lash). WT-ENH opener:
                // "Bloodlust or Heroism, then Feral Spirit", then totems and close the gap. A lone shaman, first 8 s of a fight against a player, in reach
                // or not. A spell that is not castable (Sated, silenced, on cooldown)
                // falls through to the strikes.
                if (tree46 == 1 && t->IsPlayer() && s.fightMet && NowMs() - s.fightStart < 8000 && (!bot->GetGroup() || bot->GetGroup()->GetMembersCount() <= 1)
                    && (Core(SpellId(ai, "heroism") ? "heroism" : "bloodlust", bot, R_ENH_OPENER_BOOST, "opener") || Core("feral spirit", bot, R_ENH_OPENER_BOOST, "opener")))
                    break;
                // Enhancement: Lava Lash and Stormstrike are both at the bottom of the stock list.
                if (tree46 == 1 && melee46 && !ImmuneTarget(bot, t))
                {
                    uint32 fs = SpellId(ai, "flame shock");
                    bool needFs = fs && !t->HasAura(fs, bot->GetGUID()) && !BreaksOnHit(t);
                    if (!Core("stormstrike", t, R_ENH_CORE, "on cooldown"))
                    {
                        if (!(FlameShockWeak(bot, t) && !BreaksOnHit(t) && Core("earth shock", t, R_ENH_CORE, "stronger than Flame Shock"))
                            && !(needFs && !FlameShockWeak(bot, t) && Core("flame shock", t, R_ENH_FS_FIRST, "no Flame Shock of ours on the target")))
                            Core("lava lash", t, R_ENH_CORE, "on cooldown");
                    }
                }
                break;
            case CLASS_DRUID:
                if (tree46 != 0 || !t->IsPlayer() || PlayerbotAI::IsHeal(bot) || ImmuneTarget(bot, t) || BreaksOnHit(t))
                    break;
                if (t->GetHealthPct() <= INSTANT_KILL_HP && Core("moonfire", t, R_DRUID_INSTANT, "finisher"))
                    break;
                if (TyphoonPays(bot, t))
                {
                    FaceNow(bot, t);   // it goes out in front of the druid
                    if (Core("typhoon", bot, R_DRUID_INSTANT, "as an attack"))
                        break;
                }
                if (SpellInfo const* wrath = sSpellMgr->GetSpellInfo(KnownRank(bot, 5176)); CastLikelyCut(bot, t, wrath) || bot->isMoving())
                {
                    uint32 const swarm = SpellId(ai, "insect swarm"), moon = SpellId(ai, "moonfire");
                    if (swarm && !t->HasAura(swarm, bot->GetGUID()) && Core("insect swarm", t, R_DRUID_INSTANT, "a cast would be cut"))
                        break;
                    if (moon && (!t->HasAura(moon, bot->GetGUID()) || JukeWouldHold(bot, wrath, t) || bot->isMoving()))
                        Core("moonfire", t, R_DRUID_INSTANT, "a cast would be cut");
                }
                break;
            default:
                break;
        }
    }

    // a second player on the bot (swinging, shooting or with it selected) gets crowd control (a real player's peel)
    void PeelExtra(Player* bot, PlayerbotAI* ai, St& s, Unit* main)
    {
        uint64 now = NowMs();
        if (now < s.nextPeel || bot->IsNonMeleeSpellCast(false, false, true))
            return;
        for (auto const& [guid, ref] : bot->GetCombatManager().GetPvPCombatRefs())
        {
            Unit* o = ref->GetOther(bot);
            if (!o || o == main || !o->IsPlayer() || !o->IsAlive() || (o->GetVictim() != bot && o->GetTarget() != bot->GetGUID()) || !bot->CanSeeOrDetect(o) || bot->GetDistance(o) > 30.f
                || Controlled(o))
                continue;
            St dummy;
            if (TryKit(bot, ai, dummy, o, { K_INCAP, K_FEAR, K_STUN }, true, "second attacker"))
            {
                s.nextPeel = now + 10000;
                bot->SetSelection(main->GetGUID());
                return;
            }
        }
        s.nextPeel = now + 2000;
    }

    // walk (stealthed) to a spot next to the target; MovePoint with a path, refreshed when the target moves.
    // (MoveChase leaves a stealthed bot standing.)
    void Approach(Player* bot, Unit* t, St& s)
    {
        float x, y, z;
        bool behind = (s.plan == 1 || s.plan == 2) && NowMs() < s.behindUntil;   // circle behind for Garrote/Ambush/Ravage, not forever
        if (bot->getClass() == CLASS_ROGUE && NowMs() < s.behindUntil)
        {
            float d = bot->GetExactDist2d(t);
            float back = t->GetOrientation() + float(M_PI);
            float delta = Position::NormalizeOrientation(t->GetAngle(bot) - back + float(M_PI)) - float(M_PI);   // -pi..pi
            float off = std::min(1.4f, std::max(0.f, (d - 4.f) * 0.14f));
            float a = back + (delta >= 0 ? 1.f : -1.f) * std::min(std::fabs(delta), off);
            float r = std::max(1.5f, std::min(d - 2.f, 7.f));
            x = t->GetPositionX() + r * std::cos(a);
            y = t->GetPositionY() + r * std::sin(a);
            z = t->GetPositionZ();
            if (!AmdwowMove::Clip(bot, x, y, z))
                t->GetNearPoint(bot, x, y, z, bot->GetCombatReach(), 1.5f, t->GetAngle(bot));
        }
        else
        t->GetNearPoint(bot, x, y, z, bot->GetCombatReach(), 1.5f, behind ? t->GetOrientation() + float(M_PI) : t->GetAngle(bot));
        float moved = std::hypot(x - s.ax, y - s.ay);
        if (moved < 1.0f && bot->isMoving())
            return;
        s.ax = x; s.ay = y;
        bot->GetMotionMaster()->Clear();
        AmdwowMove::MovePoint(bot, x, y, z);
    }

    void StartOpening(Player* bot, PlayerbotAI* ai, St& s, Unit* target)
    {
        s.opening = target->GetGUID();
        s.openUntil = NowMs() + 9000;
        s.sapped = false;
        s.plan = PlanOpener(bot, target);
        s.behindUntil = NowMs() + 7000;
        s.behindWait = false;
        s.sapWaitUntil = 0;
        Note(bot, Acore::StringFormat("opener plan: {}", s.plan == 3 ? "sap, wait, then open" : OPENER_NAMES[bot->getClass() == CLASS_ROGUE ? 0 : 1][s.plan]));
        s.ax = s.ay = 0;
        Pause(ai, 700);
        Approach(bot, target, s);
    }

    // returns true while the opener is still being driven
    bool DriveOpening(Player* bot, PlayerbotAI* ai, St& s)
    {
        if (!s.opening)
            return false;
        Unit* t = ObjectAccessor::GetUnit(*bot, s.opening);
        uint64 now = NowMs();
        if (!t || !t->IsAlive() || !bot->IsInMap(t) || !bot->CanSeeOrDetect(t) || now > s.openUntil || !Stealthed(bot)
            || bot->GetDistance(t) > 45.f)
        {
            if (t && t->IsAlive() && bot->IsInMap(t) && bot->CanSeeOrDetect(t))
                HandOver(bot, ai, t);
            uint8 why = !Stealthed(bot) ? 0 : now > s.openUntil ? 1 : 2;
            Note(bot, Acore::StringFormat("opener given up ({})", why == 0 ? "stealth broken" : why == 1 ? "timeout" : "target lost"));
            ++openerGiveUps;
            ++giveUpWhy[why];
            s.opening.Clear();
            return false;
        }
        // where it last saw him: a target that slips out of sight during the opener is searched for there ("target vanished: hunt")
        s.lastTarget = s.opening;
        s.lx = t->GetPositionX(); s.ly = t->GetPositionY(); s.lz = t->GetPositionZ();
        s.lastSeen = now;
        Pause(ai, 700);
        // a stealthed rogue saps a second enemy player standing near (out of combat) before it opens on its target
        if (cfg.sap && bot->getClass() == CLASS_ROGUE && !s.sapped && bot->GetDistance(t) < 25.f)
        {
            uint32 sap = SpellId(ai, "sap");
            if (Ready(bot, sap))
                for (auto const& ref : bot->GetMap()->GetPlayers())
                {
                    Player* o = ref.GetSource();
                    if (!o || o == t || !o->IsAlive() || o->IsInCombat() || o->IsGameMaster() || bot->GetDistance(o) > 10.f
                        || !bot->IsValidAttackTarget(o) || !bot->CanSeeOrDetect(o) || Controlled(o) || !PvpAllowed(bot, o))
                        continue;
                    FaceNow(bot, o);
                    if (bot->CastSpell(o, sap, false) == SPELL_CAST_OK)
                    {
                        s.sapped = true;
                        ++kitCasts[K_INCAP];
                        Note(bot, Acore::StringFormat("SAP {} (second enemy near {})", o->GetName(), t->GetName()));
                        return true;
                    }
                }
        }
        if (s.plan == 3 && !s.sapWaitUntil && bot->GetDistance(t) <= 10.f && !t->IsInCombat())
        {
            uint32 sap = SpellId(ai, "sap");
            FaceNow(bot, t);
            SpellCastResult sr = Ready(bot, sap) ? bot->CastSpell(t, sap, false) : SPELL_FAILED_NOT_READY;
            if (sr != SPELL_CAST_OK)
                Note(bot, Acore::StringFormat("SAP not cast (result {}, {:.1f} yd, energy {}): opening without it", uint32(sr), bot->GetDistance(t),
                    bot->GetPower(POWER_ENERGY)));
            if (sr == SPELL_CAST_OK)
            {
                ++kitCasts[K_INCAP];
                s.sapWaitUntil = NowMs() + urand(1500, 4000);   // let energy fill, pick the spot
                s.plan = urand(0, 1) ? 0 : (HasDagger(bot) ? 2 : 1);
                s.behindUntil = NowMs() + 6000;
                s.openUntil = std::max(s.openUntil, s.sapWaitUntil + 5000);
                Note(bot, Acore::StringFormat("SAP {} (patient opener), then {}", t->GetName(), OPENER_NAMES[0][s.plan]));
                return true;
            }
            s.plan = 0;
        }
        if (s.sapWaitUntil && NowMs() < s.sapWaitUntil)
        {
            Approach(bot, t, s);
            return true;
        }
        if (bot->getClass() == CLASS_ROGUE && !bot->IsWithinMeleeRange(t) && bot->GetExactDist(t) >= 8.f && bot->GetExactDist(t) <= 24.f
            && bot->IsWithinLOSInMap(t) && !bot->HasUnitState(UNIT_STATE_CONTROLLED))
            if (uint32 ss = SpellId(ai, "shadowstep"); ss && CastDry(bot, t, ss))
            {
                ++gapClosers;
                Note(bot, Acore::StringFormat("OPENER Shadowstep ({:.0f} yd to {}, stealth kept)", bot->GetExactDist(t), t->GetName()));
                s.ax = s.ay = 0;
                return true;
            }
        if (bot->IsWithinMeleeRange(t))
        {
            bool druidPounce = bot->getClass() == CLASS_DRUID && SpellId(ai, "pounce") && Ready(bot, SpellId(ai, "pounce"));
            bool rogueCheap = bot->getClass() == CLASS_ROGUE && !Controlled(t) && SpellId(ai, "cheap shot") && Ready(bot, SpellId(ai, "cheap shot"))
                && !t->IsImmunedToSpell(sSpellMgr->GetSpellInfo(SpellId(ai, "cheap shot")));
            if ((s.plan == 1 || s.plan == 2) && !druidPounce && !rogueCheap && t->HasInArc(float(M_PI), bot) && NowMs() < s.behindUntil)
            {
                if (!s.behindWait)
                {
                    s.behindWait = true;
                    Hit(bot, R_OPEN_BEHIND);
                    Note(bot, "opener waits to get behind the target");
                }
                Approach(bot, t, s);
                return true;
            }
            if (uint32 id = OpenerId(bot, ai, t, s.plan))
            {
                if (IntoDefense(bot, sSpellMgr->GetSpellInfo(id), t))
                    return true;
                FaceNow(bot, t);
                bot->SetSelection(t->GetGUID());
                // Subtlety opens with Premeditation (+2 combo points, off the GCD, needs stealth) before the opener
                if (bot->getClass() == CLASS_ROGUE)
                    if (uint32 pm = SpellId(ai, "premeditation"); pm && CastDry(bot, t, pm))
                        Note(bot, "OPENER Premeditation");
                SpellCastResult r = bot->CastSpell(t, id, false);
                if (r == SPELL_CAST_OK)
                {
                    SpellInfo const* si = sSpellMgr->GetSpellInfo(id);
                    Note(bot, Acore::StringFormat("OPENER {}", si ? si->SpellName[0] : "?"));
                    ++openers;
                    // Sap stays on the target under Cheap Shot; playerbots would skip the "crowd-controlled"
                    // target and the rogue would run off. The opener breaks our own Sap, as an attack does in the game.
                    if (uint32 sap = SpellId(ai, "sap"))
                        t->RemoveAurasDueToSpell(sap, bot->GetGUID());
                    s.opening.Clear();
                    HandOver(bot, ai, t);
                    return false;
                }
            }
            return true;   // energy/GCD: next tick
        }
        Approach(bot, t, s);
        return true;
    }

    // ------------------------------------------------------------------ 2) breaking crowd control
    bool LocAura(Aura const* a, bool& fearLike)
    {
        fearLike = false;
        bool any = false;
        for (uint8 i = 0; i < MAX_SPELL_EFFECTS; ++i)
            if (AuraEffect const* e = a->GetEffect(i))
                switch (e->GetAuraType())
                {
                    case SPELL_AURA_MOD_STUN: any = true; break;
                    case SPELL_AURA_MOD_CONFUSE: any = true; break;
                    case SPELL_AURA_MOD_FEAR:
                    case SPELL_AURA_MOD_CHARM:
                    case SPELL_AURA_AOE_CHARM: any = true; fearLike = true; break;
                    default: break;
                }
        if (a->GetSpellInfo()->Mechanic == MECHANIC_SLEEP)
            any = fearLike = true;
        return any;
    }

    // A free break pressed faster than a hand can: true while the oldest aura it would answer is younger than this press's reaction time (REACT_MIN_MS to
    // REACT_MAX_MS, drawn from bot, aura and second). Nothing to answer: no hold (a use ahead of time).
    // A renewal (poison, Hamstring) sets the duration back to full but leaves the apply time (whole seconds), so a snare on for 2 s or more is never too new.
    bool BreakTooFast(Player* bot, bool loc)
    {
        int32 oldest = -1;
        uint32 seed = 0;
        for (auto const& [id, app] : bot->GetAppliedAuras())
        {
            Aura const* a = app->GetBase();
            if (app->IsPositive() || a->IsPassive() || a->GetCasterGUID() == bot->GetGUID() || a->GetMaxDuration() <= 0)
                continue;
            bool fearLike = false;
            if (!(loc ? LocAura(a, fearLike) : a->GetSpellInfo()->HasAura(SPELL_AURA_MOD_ROOT) || a->GetSpellInfo()->HasAura(SPELL_AURA_MOD_DECREASE_SPEED)))
                continue;
            if (GameTime::GetGameTime().count() - a->GetApplyTime() >= 2)
                return false;
            if (int32 const age = a->GetMaxDuration() - a->GetDuration(); age > oldest)
            {
                oldest = age;
                seed = id ^ uint32(a->GetApplyTime());
            }
        }
        return oldest >= 0 && oldest < int32(REACT_MIN_MS + Hash(bot->GetGUID().GetCounter() ^ seed, 77) % (REACT_MAX_MS - REACT_MIN_MS));
    }

    Item* PvpTrinket(Player* bot, uint32& spell)
    {
        for (uint8 slot : { EQUIPMENT_SLOT_TRINKET1, EQUIPMENT_SLOT_TRINKET2 })
            if (Item* it = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, slot))
                for (auto const& sp : it->GetTemplate()->Spells)
                    if ((sp.SpellId == int32(SPELL_PVP_TRINKET) || sp.SpellId == int32(SPELL_EMFH)) && sp.SpellTrigger == ITEM_SPELLTRIGGER_ON_USE)
                    {
                        spell = uint32(sp.SpellId);
                        return it;
                    }
        return nullptr;
    }

    bool UseItem(Player* bot, Item* it, uint32 spell)
    {
        if (bot->CanUseItem(it) != EQUIP_ERR_OK || bot->GetSpellHistory()->HasCooldown(spell))
            return false;
        WorldPacket p(CMSG_USE_ITEM, 1 + 1 + 1 + 4 + 8 + 4 + 1 + 4);
        p << uint8(it->GetBagSlot()) << uint8(it->GetSlot()) << uint8(1) << uint32(spell) << it->GetGUID() << uint32(0) << uint8(0);
        p << uint32(TARGET_FLAG_NONE);
        bot->GetSession()->HandleUseItemOpcode(p);
        return bot->GetSpellHistory()->HasCooldown(spell);
    }

    uint8 GearUseKind(SpellInfo const* si)
    {
        if (!si || si->Id == SPELL_PVP_TRINKET || si->Id == SPELL_EMFH || si->IsPassive())
            return 0;
        if (si->Id == 12975)
            return 2;
        uint8 kind = 0;
        for (uint8 i = EFFECT_0; i <= EFFECT_2; ++i)
        {
            if (si->Effects[i].Effect == SPELL_EFFECT_HEAL || si->Effects[i].Effect == SPELL_EFFECT_HEAL_PCT)
                return 2;
            switch (si->Effects[i].ApplyAuraName)
            {
                case SPELL_AURA_MOD_INCREASE_HEALTH: case SPELL_AURA_MOD_INCREASE_HEALTH_2: case SPELL_AURA_MOD_INCREASE_HEALTH_PERCENT:
                case SPELL_AURA_SCHOOL_ABSORB: case SPELL_AURA_MOD_DAMAGE_PERCENT_TAKEN:
                    return 2;
                case SPELL_AURA_MOD_DAMAGE_DONE: case SPELL_AURA_MOD_DAMAGE_PERCENT_DONE: case SPELL_AURA_MOD_RATING:
                case SPELL_AURA_MOD_MELEE_HASTE: case SPELL_AURA_MOD_RANGED_HASTE: case SPELL_AURA_MOD_MELEE_RANGED_HASTE:
                case SPELL_AURA_MOD_CASTING_SPEED_NOT_STACK: case SPELL_AURA_MOD_ATTACK_POWER: case SPELL_AURA_MOD_RANGED_ATTACK_POWER:
                case SPELL_AURA_MOD_STAT: case SPELL_AURA_MOD_TOTAL_STAT_PERCENTAGE: case SPELL_AURA_MOD_HEALING_DONE:
                case SPELL_AURA_MOD_SPELL_CRIT_CHANCE: case SPELL_AURA_MOD_WEAPON_CRIT_PERCENT:
                    kind = 1;
                    break;
                default: break;
            }
        }
        return kind;
    }

    uint64 gearUses[3] = { 0, 0, 0 };

    // use the first ready equipped on-use item of this kind (any slot, trinkets included)
    bool UseGear(Player* bot, uint8 want)
    {
        if (want == 2 && DefenseWaits(bot))
            return false;
        for (uint8 slot = EQUIPMENT_SLOT_START; slot < EQUIPMENT_SLOT_END; ++slot)
        {
            Item* it = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, slot);
            if (!it)
                continue;
            for (auto const& sp : it->GetTemplate()->Spells)
            {
                if (sp.SpellId <= 0 || sp.SpellTrigger != ITEM_SPELLTRIGGER_ON_USE)
                    continue;
                SpellInfo const* si = sSpellMgr->GetSpellInfo(uint32(sp.SpellId));
                if (GearUseKind(si) != want || bot->HasAura(si->Id))
                    continue;
                std::string itemName = it->GetTemplate()->Name1;   // an item with charges can be gone after the use (see UseHealthstone)
                if (UseItem(bot, it, si->Id))
                {
                    ++gearUses[want];
                    Note(bot, Acore::StringFormat("ITEM {} {} ({})", want == 2 ? "defensive" : "burst", si->SpellName[0], itemName));
                    Cov(bot, "item", Acore::StringFormat("{} {}", want == 2 ? "defensive" : "burst", si->SpellName[0]));
                    return true;
                }
            }
        }
        return false;
    }

    uint64 healthstoneUses = 0;

    // a bot standing still inside a wall or pillar (off the walkable mesh with stone between it
    // and the nearest walkable point) is put on that point, so it can neither sit down to eat in there nor walk out through it.
    // Cost: at most UNSTICK_PER_TICK bots per 500 ms tick, round robin (500 bots: each one about every 6 s); per bot one short
    // navmesh query, plus one VMAP line-of-sight ray only when it stands 1 yd or more off the mesh. World thread, between map updates.
    uint64 unstuckCount = 0;
    size_t unstickCursor = 0;
    constexpr size_t UNSTICK_PER_TICK = 40;
    void UnstickPass()
    {
        std::vector<Player*> all;
        {
            std::shared_lock lock(*HashMapHolder<Player>::GetLock());
            for (auto const& [guid, p] : ObjectAccessor::GetPlayers())
                if (p && p->IsInWorld() && !p->IsBeingTeleported() && IsRandomBot(p))
                    all.push_back(p);
        }
        if (all.empty())
            return;
        if (unstickCursor >= all.size())
            unstickCursor = 0;
        std::vector<Player*> bots;
        for (size_t i = 0; i < UNSTICK_PER_TICK && i < all.size(); ++i)
            bots.push_back(all[(unstickCursor + i) % all.size()]);
        unstickCursor += bots.size();
        for (Player* bot : bots)
        {
            if (DuelLab::Used(bot->GetGUID().GetRawValue()))
                continue;
            if (bot->HasAuraType(SPELL_AURA_FLY) || bot->HasAuraType(SPELL_AURA_MOD_INCREASE_MOUNTED_FLIGHT_SPEED) || bot->IsMounted())
                continue;   // mounted or able to fly: not standing on the mesh

            float x = bot->GetPositionX(), y = bot->GetPositionY(), z = bot->GetPositionZ();
            if (float off = AmdwowMove::Unstick(bot))
            {
                ++unstuckCount;
                LOG_INFO("module", "AMDWoW unstuck: {} was inside geometry at map {} ({:.1f}, {:.1f}, {:.1f}), {:.1f} yd from walkable ground; moved out",
                    bot->GetName(), bot->GetMapId(), x, y, z, off);
                Note(bot, Acore::StringFormat("UNSTUCK out of geometry ({:.1f} yd)", off));
            }
        }
    }
    bool UseHealthstone(Player* bot)
    {
        static uint32 const STONES[] = { 36894, 36893, 36892, 36891, 36890, 36889, 22105, 22104, 22103, 19013, 19012, 9421,
                                         19011, 19010, 5510, 19009, 19008, 5509, 19007, 19006, 5511, 19005, 19004, 5512 };
        for (uint32 entry : STONES)
        {
            Item* it = bot->GetItemByEntry(entry);
            if (!it)
                continue;
            uint32 spell = 0;
            for (auto const& sp : it->GetTemplate()->Spells)
                if (sp.SpellId > 0 && sp.SpellTrigger == ITEM_SPELLTRIGGER_ON_USE) { spell = uint32(sp.SpellId); break; }
            if (!spell)
                continue;
            std::string stoneName = it->GetTemplate()->Name1;
            if (!UseItem(bot, it, spell))
                return false;   // they share one cooldown: if the best one is not ready, none is
            it = nullptr;
            ++healthstoneUses;
            Note(bot, Acore::StringFormat("ITEM defensive {} at {:.0f} % health", stoneName, bot->GetHealthPct()));
            Cov(bot, "item", "defensive Healthstone");
            return true;
        }
        return false;
    }

    struct Control
    {
        Aura const* aura = nullptr;
        Player* by = nullptr;
        bool fearLike = false, stun = false, root = false;
        float left = 0.f;       // seconds
        float cost = 0.f;       // % of health it will still take, as it looks now
        float lives = 0.f;      // seconds the bot still has at this rate
        bool deadly = false;
    };

    // The caster has a harder control ready behind this one: Kidney Shot, Deep Freeze, Concussion Blow, Shockwave, Maim, Hammer of Justice
    bool WorseControlBehind(Control const& c)
    {
        constexpr int32 HARD_STUN_MS = 5000;
        if (c.aura->GetMaxDuration() >= HARD_STUN_MS && c.stun)
            return false;
        for (uint32 id : { 408u, 44572u, 12809u, 46968u, 22570u, 853u })
            if (sSpellMgr->GetFirstSpellInChain(c.aura->GetId()) != id && PlayerKnowsReady(c.by, id))
                return true;
        return false;
    }

    // What an unhurt player expects from a control in % of health a second, before it can be seen (measured): 5.7 for Kidney Shot and Cheap Shot, 3.3 to 4 for
    // Hammer of Justice and Deep Freeze, 2.4 for Fear, 1 for a root with a shooter out of reach (237 roots, a quarter of them 4 and more), 0 for Polymorph,
    // Cyclone and Blind, which damage ends or can't reach.
    float ExpectedLoss(Player* bot, Control const& c)
    {
        if (c.stun)
            return c.by->IsWithinMeleeRange(bot) ? 5.f : 3.5f;
        return c.fearLike ? 2.5f : c.root ? 1.f : 0.f;
    }

    bool Lifts(uint32 breaker, Aura const* control)
    {
        uint64 const mask = control->GetSpellInfo()->GetAllEffectsMechanicMask();
        for (SpellEffectInfo const& e : sSpellMgr->GetSpellInfo(breaker)->Effects)
            if (e.ApplyAuraName == SPELL_AURA_MECHANIC_IMMUNITY && (mask & (1ull << e.MiscValue)))
                return true;
        return false;
    }

    Aura const* RootedOff(Player* bot, St const& s)
    {
        constexpr float SHOTS_YD = 40.f;
        Unit* t = bot->HasAuraType(SPELL_AURA_MOD_ROOT) && !RangedBot(bot) && s.lastTarget ? ObjectAccessor::GetUnit(*bot, s.lastTarget) : nullptr;
        if (!t || !t->IsAlive() || !t->IsPlayer() || PlayerbotAI::IsMelee(t->ToPlayer()) || Controlled(t) || bot->IsWithinMeleeRange(t)
            || !bot->IsWithinDistInMap(t, SHOTS_YD) || !bot->IsWithinLOSInMap(t) || Stealthed(bot))
            return nullptr;
        Aura const* longest = nullptr;
        for (AuraEffect const* e : bot->GetAuraEffectsByType(SPELL_AURA_MOD_ROOT))
            if (Aura const* a = e->GetBase(); !a->IsPassive() && a->GetDuration() > 0 && (!longest || a->GetDuration() > longest->GetDuration()))
                longest = a;
        return longest;
    }

    // A damage spell on its way to the bot, cast or channelled
    bool HitCastAt(Player* by, Player* bot)
    {
        for (CurrentSpellTypes type : { CURRENT_GENERIC_SPELL, CURRENT_CHANNELED_SPELL })
            if (Spell* sp = by->GetCurrentSpell(type); sp && sp->m_targets.GetUnitTarget() == bot && !sp->GetSpellInfo()->IsPositive())
                return true;
        return false;
    }

    void SeeControl(Player* bot, St const& s, Control& c, uint64 now)
    {
        constexpr float SEEN_S = 1.2f;   // from here on what it lost counts too
        float const elapsed = float(now - s.ccApplied) / 1000.f;
        float const measured = std::max(0.f, s.ccStartHp - bot->GetHealthPct()) / std::max(elapsed, 0.1f);
        float const before = std::max(ExpectedLoss(bot, c), c.stun || c.fearLike || c.root ? HpDrop(bot, s) / 3.f : 0.f);
        c.left = std::max(0.f, float(c.aura->GetDuration()) / 1000.f);
        float const expected = ExpectedLoss(bot, c);
        float const share = expected > 0.f ? std::clamp(0.25f + (elapsed - SEEN_S) * 0.2f, 0.25f, 0.75f) : 1.f;   // hit in a Hex: nothing was expected, so what it sees counts
        float seen = share * measured + (1.f - share) * expected;
        if (HitCastAt(c.by, bot))
            seen = std::max(seen, expected);
        float const rate = std::max(elapsed >= SEEN_S ? seen : before, 0.01f);
        c.cost = c.left * rate;
        if (c.fearLike && cfg.ccBreakPct)   // damage ends it there, see CcBreakAllowance (a Fear took 6 % on average, a Psychic Scream 5)
            c.cost = std::min(c.cost, float(cfg.ccBreakPct));
        c.lives = bot->GetHealthPct() / rate;
        c.deadly = c.cost >= bot->GetHealthPct();
    }

    int32 GetOutLean(Player* bot, Control const& c)
    {
        float const hp = bot->GetHealthPct(), after = hp - c.cost;
        int32 lean = -10 + int32(std::min(48.f, c.cost * 0.8f));
        // what it is left with counts, not only what it loses: at 95 % a Hammer of Justice is no reason yet, at 45 % it is
        lean += c.cost < 3.f || after >= 50.f ? -15 : after >= 30.f ? 10 : 30;
        if (c.deadly)
            lean += 40;
        else
        {
            if (c.left < 2.f)   // nearly over
                lean -= 40;
            if (WorseControlBehind(c))
                lean -= 12;
            if (c.cost < 3.f)   // nobody touches it
                lean -= 15;
        }
        if (c.root && c.left >= 3.f)   // the own attacks stop as well, the enemy's don't
            lean += 15;
        if (PowerUp(c.by))
            lean += 15;
        if (c.by->GetHealthPct() < 35.f && c.by->GetHealthPct() < hp)   // out now it can be killed, in the control it recovers
            lean += 30;
        for (Unit* a : bot->getAttackers())
            if (a != c.by && a->IsPlayer())
            {
                lean += 15;
                break;
            }
        for (uint32 id : { 1953u, 122u, 8122u, 5484u, 781u })   // Blink, Frost Nova, Psychic Scream, Howl of Terror, Disengage: once out it also gets away
            if (OffCd(bot, KnownRank(bot, id)))
            {
                lean += 10;
                break;
            }
        return lean;
    }

    // One button of a way out; true = pressed
    bool PressOut(Player* bot, uint32 first, char const* what)
    {
        uint32 const id = KnownRank(bot, first);
        if (!id || !OffCd(bot, id) || !CastDry(bot, bot, id))
            return false;
        Note(bot, Acore::StringFormat("OUT {} ({})", sSpellMgr->GetSpellInfo(id)->SpellName[0], what));
        return true;
    }

    // Ice Block or Divine Shield; `anyHealth` = also above the health line that LastResort has for it
    bool ImmunityOut(Player* bot, St const& s, bool anyHealth, char const* what)
    {
        uint32 const id = bot->getClass() == CLASS_MAGE ? 45438 : bot->getClass() == CLASS_PALADIN ? 642 : 0;
        if (!id || (!anyHealth && bot->GetHealthPct() > (id == 642 ? 35.f : 20.f) + DangerShift(bot, s)) || !PressOut(bot, id, what))
            return false;
        Hit(bot, R_STUN_IMMUNITY);
        return true;
    }

    bool PressTrinket(Player* bot)
    {
        if (Ready(bot, SPELL_EMFH) && bot->CastSpell(bot, SPELL_EMFH, false) == SPELL_CAST_OK)
        {
            Note(bot, "BREAK Every Man for Himself");
            return true;
        }
        uint32 spell = 0;
        Item* trinket = PvpTrinket(bot, spell);
        std::string const name = trinket ? trinket->GetTemplate()->Name1 : "";
        if (!trinket || !UseItem(bot, trinket, spell))
            return false;
        Note(bot, Acore::StringFormat("BREAK trinket {}", name));
        return true;
    }

    // The buttons from cheap to dear. Each has its own price on the judgement: a break that costs little goes sooner, the immunities last. A dying bot has no
    // time for that order: nothing that only softens the hits, and an immunity that would go a second later anyway goes before the trinket.
    bool TakeWayOut(Player* bot, St const& s, Control const& c, int32 lean)
    {
        constexpr int32 CHEAP = 25, SAVER = 15, LAST = -10;
        constexpr float DYING_S = 3.f;
        bool const dying = c.deadly && c.lives < DYING_S;
        float const hp = bot->GetHealthPct();
        auto wants = [&](int32 price) { return Judges(bot, CH_GET_OUT, lean + price); };
        if (c.root)
        {
            if (!(wants(CHEAP) && (PressOut(bot, 1044, "root") || PressOut(bot, 20589, "root"))) && !(wants(0) && PressTrinket(bot)))
                return false;
            Hit(bot, R_ROOT_OUT);
            return true;
        }
        if (wants(CHEAP))
        {
            if (bot->getClass() == CLASS_WARRIOR && Lifts(18499, c.aura) && PressOut(bot, 18499, "break"))
            {
                Hit(bot, R_BERSERKER_BREAK);
                return true;
            }
            if (Lifts(49039, c.aura) && bot->getClass() == CLASS_DEATH_KNIGHT && PressOut(bot, 49039, "break"))
            {
                Hit(bot, R_LICHBORNE);
                return true;
            }
            if (Lifts(SPELL_WOTF, c.aura) && PressOut(bot, SPELL_WOTF, "break"))
                return true;
            if (c.stun && Ready(bot, 1953))
            {
                TurnNow(bot, c.by->GetAbsoluteAngle(bot));
                if (PressOut(bot, 1953, "break"))
                {
                    ++blinks;
                    return true;
                }
            }
            if ((c.aura->GetSpellInfo()->GetAllEffectsMechanicMask() & (1ull << MECHANIC_STUN)) && bot->GetAuraOfRankedSpell(31871) && PressOut(bot, 1044, "break"))   // Hand of Freedom with Divine Purpose; not Psychic Horror, a horror
                return true;
            // a break that waits for the global cooldown only: the dearer ones wait with it, unless the bot is dying
            if (!c.deadly)
                for (uint32 id : { 18499u, 49039u })
                    if (Lifts(id, c.aura) && OffCd(bot, id) && !Ready(bot, id))
                        return false;
        }
        // not out, but through it: less damage, or the attacker thrown off
        if (c.stun && c.cost >= 15.f && wants(SAVER))
        {
            for (uint32 id : { 47585u, 22812u, 30823u, 33206u })   // Dispersion, Barkskin, Shamanistic Rage, Pain Suppression
                if ((id == 47585u || !dying) && PressOut(bot, id, "through the stun"))
                {
                    Hit(bot, R_STUN_SAVER);
                    return true;
                }
            if (!dying && bot->IsWithinMeleeRange(c.by) && PressOut(bot, 51490, "through the stun"))   // Thunderstorm
            {
                Hit(bot, R_STUN_SAVER);
                return true;
            }
        }
        if (wants(0))
        {
            if (c.deadly && ImmunityOut(bot, s, false, "instead of the trinket"))
                return true;
            // Bestial Wrath frees the hunter with The Beast Within: a break and a burst in one, so it goes before the trinket when the enemy is there to be hit
            if (bot->HasSpell(34692) && bot->GetPet() && bot->GetPet()->IsAlive() && bot->IsWithinLOSInMap(c.by) && PressOut(bot, 19574, "break"))
                return true;
            if (PressTrinket(bot))
                return true;
        }
        // the immunities, when no break was there and it goes to the end
        return (c.deadly || hp - c.cost < 20.f) && wants(LAST) && ImmunityOut(bot, s, true, "last way out");
    }

    void LeaveIceBlock(Player* bot, St const& s)
    {
        constexpr int32 STAY_MS = 2500, NEARLY_OVER_MS = 1500;
        constexpr float AWAY_YD = 15.f, NEAR_YD = 8.f, OUT_OF_SHOT_YD = 36.f;
        Aura const* block = bot->getClass() == CLASS_MAGE ? bot->GetAura(45438) : nullptr;
        Unit* t = block && s.lastTarget ? ObjectAccessor::GetUnit(*bot, s.lastTarget) : nullptr;
        if (!t || !t->IsAlive() || !t->IsPlayer() || block->GetDuration() < NEARLY_OVER_MS || block->GetMaxDuration() - block->GetDuration() < STAY_MS)
            return;
        float const dist = bot->GetDistance(t);
        bool const melee = PlayerbotAI::IsMelee(t->ToPlayer());
        bool const busy = dist >= NEAR_YD && t->GetVictim() && t->GetVictim() != bot;
        int32 lean = -20;
        if (Controlled(t) || busy || (melee ? dist >= AWAY_YD : dist > OUT_OF_SHOT_YD || !bot->IsWithinLOSInMap(t)))
            lean += 25;
        if (melee)
            for (uint32 id : { 100u, 20252u, 49576u, 36554u, 16979u, 49376u })   // Charge, Intercept, Death Grip, Shadowstep, Feral Charge (bear, cat): 15 yd are nothing
                if (PlayerKnowsReady(t->ToPlayer(), id))
                {
                    lean -= 15;
                    break;
                }
        int32 escapes = 0;
        for (uint32 id : { 1953u, 122u, 11426u })   // Blink, Frost Nova, Ice Barrier
            if (OffCd(bot, KnownRank(bot, id)))
                escapes += 10;
        lean += std::min(escapes, 20);
        if (PowerUp(bot))
            lean += 10;
        if (PowerUp(t->ToPlayer()))
            lean -= 25;
        if (bot->GetHealthPct() < 20.f)
            lean -= melee && dist < NEAR_YD ? 20 : 10;
        for (Unit* a : bot->getAttackers())
            if (a != t && a->IsPlayer() && bot->GetDistance(a) < AWAY_YD)
            {
                lean -= 20;
                break;
            }
        if (!Judges(bot, CH_LEAVE_BLOCK, lean))
            return;
        Note(bot, Acore::StringFormat("ICE BLOCK left with {:.1f} s to go ({} at {:.0f} yd, lean {})", block->GetDuration() / 1000.f, t->GetName(), dist, lean));
        bot->RemoveAurasDueToSpell(45438);
        Hit(bot, R_BLOCK_LEFT);
    }

    void BreakCc(Player* bot, St& s)
    {
        SampleHp(bot, s);
        Control c;
        for (auto const& [id, app] : bot->GetAppliedAuras())
        {
            Aura const* a = app->GetBase();
            bool fl;
            if (a->IsPassive() || !LocAura(a, fl))
                continue;
            Unit* u = a->GetCaster();
            Player* by = u ? u->GetCharmerOrOwnerPlayerOrPlayerItself() : nullptr;
            if (!by || by == bot)
                continue;
            if (!c.aura || a->GetDuration() > c.aura->GetDuration())
            {
                c.aura = a;
                c.by = by;
                c.fearLike = fl;
                c.stun = !fl && a->GetSpellInfo()->HasAura(SPELL_AURA_MOD_STUN);
            }
        }
        if (Aura const* root = c.aura ? nullptr : RootedOff(bot, s))
        {
            c.aura = root;
            c.by = ObjectAccessor::GetPlayer(*bot, s.lastTarget);   // whoever set it, this is the one that shoots
            c.root = true;
        }
        if (!c.aura)
        {
            s.ccSpell = 0;
            return;
        }
        uint64 const now = NowMs();
        uint64 const applied = now - uint64(std::max<int32>(0, c.aura->GetMaxDuration() - c.aura->GetDuration()));
        if (s.ccSpell != c.aura->GetId() || std::llabs(int64(applied) - int64(s.ccApplied)) > 400)
        {
            ++ccSeen;
            s.ccSpell = c.aura->GetId();
            s.ccApplied = applied;
            s.ccReact = ReactMs();
            s.ccStartHp = bot->GetHealthPct();
            s.ccLean = INT32_MIN;
        }
        if (now < s.ccApplied + s.ccReact || now < s.ccNextOut)
            return;
        SeeControl(bot, s, c, now);
        int32 const lean = GetOutLean(bot, c);
        if (s.ccLean == INT32_MIN || std::abs(lean - s.ccLean) >= 25)   // the first look, and whenever it looks different
        {
            s.ccLean = lean;
            Note(bot, Acore::StringFormat("CC {} {:.1f} s left, costs {:.0f}% of {:.0f}%{}, lean to get out {}", c.aura->GetSpellInfo()->SpellName[0], c.left, c.cost,
                bot->GetHealthPct(), c.deadly ? " (deadly)" : "", lean));
        }
        struct BreakScope { BreakScope() { moduleBreakCast = true; } ~BreakScope() { moduleBreakCast = false; } } breakScope;   // s.ccReact was the reaction time
        if (!TakeWayOut(bot, s, c, lean))
            return;
        ++breaks;
        s.ccNextOut = now + 1500;                                       // see what it did before a second button goes
        s.nextMove = std::max(s.nextMove, now + ReactMs());             // else Blinks would go in the same 0.1 s as the trinket
    }

    // ------------------------------------------------------------------ 1) stealth hunt
    struct HuntSpell { char const* name; float radius; bool ground; float range; };
    std::vector<HuntSpell> HuntKit(Player* bot)
    {
        switch (bot->getClass())
        {
            case CLASS_HUNTER:       return { { "flare", 10, true, 30 }, { "frost trap", 6, false, 0 }, { "volley", 8, true, 35 } };   // trap at the feet
            case CLASS_MAGE:         return { { "blizzard", 8, true, 30 }, { "arcane explosion", 10, false, 0 }, { "flamestrike", 8, true, 30 }, { "frost nova", 10, false, 0 } };
            case CLASS_WARLOCK:      return { { "howl of terror", 10, false, 0 }, { "rain of fire", 8, true, 30 }, { "hellfire", 10, false, 0 } };
            // Holy Nova finds a hidden enemy ("great for revealing invisible targets", "consistently in arenas to reveal any Rogue or Feral Druid",
            // Warcraft Tavern Discipline PvP) and has no cooldown; Psychic Scream stood first and went into the air. In Shadowform, which
            // cannot cast Holy Nova, the scream is still what is left.
            case CLASS_PRIEST:       return { { "holy nova", 10, false, 0 }, { "psychic scream", 8, false, 0 } };
            case CLASS_PALADIN:      return { { "consecration", 8, false, 0 } };
            case CLASS_DRUID:
                if (bot->GetShapeshiftForm() == FORM_CAT)
                    return { { "swipe (cat)", 8, false, 0 } };
                if (bot->GetShapeshiftForm() == FORM_BEAR || bot->GetShapeshiftForm() == FORM_DIREBEAR)
                    return { { "swipe (bear)", 8, false, 0 } };
                return { { "hurricane", 10, true, 30 } };
            case CLASS_SHAMAN:       return { { "thunderstorm", 10, false, 0 }, { "fire nova", 10, false, 0 }, { "magma totem", 8, false, 0 } };
            case CLASS_WARRIOR:      return { { "thunder clap", 8, false, 0 }, { "demoralizing shout", 10, false, 0 }, { "whirlwind", 8, false, 0 } };
            case CLASS_DEATH_KNIGHT: return { { "death and decay", 10, true, 30 } };
            case CLASS_ROGUE:        return { { "fan of knives", 8, false, 0 } };
            default:                 return {};
        }
    }

    void HoldReady(Player* bot, PlayerbotAI* ai, St& s)
    {
        uint64 now = NowMs();
        char const* shields[3] = {};
        switch (bot->getClass())
        {
            case CLASS_MAGE:         shields[0] = "ice barrier"; shields[1] = "mana shield"; break;
            case CLASS_PRIEST:       shields[0] = "power word: shield"; break;
            case CLASS_DEATH_KNIGHT: shields[0] = "bone shield"; break;
            case CLASS_PALADIN:      shields[0] = "sacred shield"; break;
            case CLASS_SHAMAN:       shields[0] = "earth shield"; shields[1] = "water shield"; break;
            default: break;
        }
        for (char const* n : shields)
            if (n)
                if (uint32 id = SpellId(ai, n); id && !bot->HasAura(id) && CastDry(bot, bot, id))
                {
                    ++holdShields;
                    s.nextHunt = now + 1500;
                    Note(bot, Acore::StringFormat("HOLD {} up, waiting for the opener", n));
                    return;
                }
        if (bot->getClass() == CLASS_HUNTER && !s.trapsSet)
        {
            for (char const* n : { "frost trap", "snake trap" })
                if (uint32 id = SpellId(ai, n); id && CastDry(bot, bot, id))
                {
                    Note(bot, Acore::StringFormat("HOLD {} at the feet", n));
                    s.nextHunt = now + 1500;
                    if (std::string(n) == "snake trap")
                        s.trapsSet = true;
                    return;
                }
            s.trapsSet = true;
        }
        if (bot->getClass() == CLASS_WARLOCK)
        {
            WarlockCircle(bot, ai, s, false);
            if (Pet* pet = bot->GetPet(); pet && pet->IsAlive() && pet->GetDistance(bot) > 6.f)
                pet->GetMotionMaster()->MoveFollow(bot, PET_FOLLOW_DIST, pet->GetFollowAngle());
        }
        if (!s.huntTries)
        {
            s.huntTries = 1;   // one line per hold
            Note(bot, "HOLD side-steps near the start, waiting for the opener");
        }
        float a = frand(0.f, 2.f * float(M_PI)), r = frand(2.f, 5.f);
        bot->GetMotionMaster()->Clear();
        AmdwowMove::MovePoint(bot, s.rx + std::cos(a) * r, s.ry + std::sin(a) * r, s.rz);
        s.nextHunt = now + urand(1200, 2200);
        Pause(ai, uint32(s.nextHunt - now) + 300);   // the engine (no duel target now) does not walk the bot off meanwhile
    }

    void EndHunt(Player* bot, St& s, char const* why)
    {
        Note(bot, Acore::StringFormat("hunt over ({})", why));
        s.huntUntil = 0;
        s.hunted.Clear();
    }

    // outside a duel other things matter more than one hidden enemy: another enemy in sight, a flag to carry, a group to heal
    bool HuntYields(Player* bot, PlayerbotAI* ai, Unit* t)
    {
        if (bot->duel)
            return false;
        if (bot->HasAura(23333) || bot->HasAura(23335) || bot->HasAura(34976) || (bot->GetGroup() && PlayerbotAI::IsHeal(bot)))   // Warsong flags, Eye of the Storm flag
            return true;
        if (Player* m = RealMaster(bot); m && (!m->IsInMap(bot) || bot->GetDistance(m) > 20.f))   // the leader walks on: follow him (20 yd is our choice)
            return true;
        auto inSight = [bot, t](Unit* u) { return u && u != t && u->IsAlive() && u->IsInMap(bot) && bot->IsValidAttackTarget(u); };
        if (inSight(ai->GetAiObjectContext()->GetValue<Unit*>("current target")->Get()))
            return true;
        for (Unit* a : bot->getAttackers())
            if (inSight(a))
                return true;
        return false;
    }

    // the opponent is out of sight: a bot that can heal itself does that first, like a player given the time (85 % is our choice, the cap of
    // the kit's heal window). A Feral druid stays in its form. Damage classes with a drain need a target and search instead.
    bool HuntHeal(Player* bot, PlayerbotAI* ai, St& s, Unit* t, uint64 now)
    {
        uint8 const cls = bot->getClass();
        int const tab = AiFactory::GetPlayerSpecTab(bot);
        if (now < s.nextHeal || bot->GetHealthPct() >= 85.f
            || !(cls == CLASS_PALADIN || cls == CLASS_PRIEST || cls == CLASS_SHAMAN || (cls == CLASS_DRUID && tab != DRUID_TAB_FERAL)))
            return false;
        s.nextHeal = now + 1500;
        if (cls == CLASS_PRIEST && tab == PRIEST_TAB_SHADOW)
            return ShadowSelfHeal(bot, ai, s, t, bot->GetHealthPct());
        bot->StopMoving();   // most of these heals have a cast time
        return TryKit(bot, ai, s, t, { K_IHEAL, K_HEAL }, false, "opponent out of sight");
    }

    void Hunt(Player* bot, PlayerbotAI* ai, St& s)
    {
        uint64 now = NowMs();
        Unit* t = ObjectAccessor::GetUnit(*bot, s.hunted);
        // "May I attack him?" is no for everyone the bot cannot see, and a hunted target is never seen: asked plainly, it would end every
        // hunt in the pass that started it. Asked for an area spell
        // (Arcane Explosion) the core leaves out stealth and invisibility and still refuses a former duel opponent or a friend.
        if (!t || !t->IsAlive() || !bot->IsInMap(t) || !bot->IsValidAttackTarget(t, sSpellMgr->GetSpellInfo(1449)))
            return EndHunt(bot, s, "no target any more");
        if (now > s.huntUntil || (s.huntTries >= cfg.huntTries && now >= s.nextHunt))
            return EndHunt(bot, s, "not found");
        if (HuntYields(bot, ai, t))
            return EndHunt(bot, s, "something else to do");
        if (!bot->CanSeeOrDetect(t))
            LostSight(bot, t);
        else if (Surprised(bot, t))
            return;
        else   // revealed (our AoE, or he came out)
        {
            ++huntReveals;
            Note(bot, Acore::StringFormat("target visible again at {:.1f} yd: attack", bot->GetDistance(t)));
            s.huntUntil = 0;
            s.hunted.Clear();
            if (cfg.stealth && Stealthed(bot))   // still hidden itself: its opener, as at the duel's start
                StartOpening(bot, ai, s, t);
            else
                HandOver(bot, ai, t);
            return;
        }
        if (bot->IsNonMeleeSpellCast(false) || bot->HasUnitState(UNIT_STATE_CONTROLLED))
            return;
        bool const hidden = Stealthed(bot) || bot->HasInvisibilityAura();
        if (!hidden && HuntHeal(bot, ai, s, t, now))
        {
            s.nextHunt = std::max(s.nextHunt, now + 500);
            Pause(ai, 600);
            return;
        }
        if (now < s.nextHunt)
            return;
        Pause(ai, 600);
        // Two stealthed duellists both look for each other ("both rogues will enter Stealth, and they'll sneak around mashing Sap",
        // Engadget, The 4 unspoken laws of rogue duels, 4 Jul 2012): a hidden bot never holds, or two holders wait for ever.
        if (s.holdReady && !hidden)
        {
            HoldReady(bot, ai, s);
            return;
        }
        float dist = bot->GetExactDist2d(s.hx, s.hy);
        // a hunter keeps Track Hidden on while it searches
        if (bot->getClass() == CLASS_HUNTER)
            if (uint32 th = SpellId(ai, "track hidden"); th && !bot->HasAura(th) && CastDry(bot, bot, th))
                Note(bot, "HUNT track hidden on");
        // the pet searches the last-seen spot instead of waiting at heel
        if (Pet* pet = bot->GetPet(); pet && pet->IsAlive() && (!pet->GetVictim() || !pet->CanSeeOrDetect(pet->GetVictim())))
        {
            pet->AttackStop();
            pet->GetMotionMaster()->Clear();
            pet->GetMotionMaster()->MovePoint(0, s.hx + frand(-4.f, 4.f), s.hy + frand(-4.f, 4.f), s.hz);
        }
        // as in duels: no area spell that would reach a bystander (a hostile player that is not the opponent)
        auto bystander = [bot, &s](HuntSpell const& h)
        {
            if (!bot->duel)
                return false;
            Player* opp = bot->duel->Opponent;
            float cx = h.ground ? s.hx : bot->GetPositionX(), cy = h.ground ? s.hy : bot->GetPositionY();
            for (auto const& ref : bot->GetMap()->GetPlayers())
                if (Player* x = ref.GetSource(); x && x != bot && x != opp && x->IsAlive() && x->IsInWorld()
                    && x->GetExactDist2d(cx, cy) <= h.radius + 5.f && bot->IsValidAttackTarget(x))
                    return true;
            return false;
        };
        if (hidden && !s.huntTries)
        {
            s.huntTries = 1;   // one line per hunt
            Note(bot, "HUNT hidden itself: sneaks to the last place seen, no area spell");
        }
        for (HuntSpell const& h : hidden ? std::vector<HuntSpell>{} : HuntKit(bot))   // an area spell would give it away
        {
            uint32 id = SpellId(ai, h.name);
            if (!Ready(bot, id) || bystander(h))
                continue;
            // Arcane Explosion stood first and never has a cooldown, so Blizzard would never be cast
            // and Improved Blizzard would do nothing. SOURCE: Icy Veins Frost PvP (Blizzard destealths rogues and druids). Within Arcane
            // Explosion's reach the instant stays the answer.
            if (bot->getClass() == CLASS_MAGE && h.ground && dist <= 8.f && std::string(h.name) == "blizzard")
                continue;
            float reach = h.ground ? h.range - 2.f : h.radius - 2.f;
            if (dist > reach)
            {
                bot->GetMotionMaster()->Clear();
                AmdwowMove::MovePoint(bot, s.hx, s.hy, s.hz);
                return;
            }
            bot->StopMoving();
            bot->GetMotionMaster()->Clear();
            SpellCastResult r = h.ground ? bot->CastSpell(s.hx + frand(-3.f, 3.f), s.hy + frand(-3.f, 3.f), s.hz, id, false)   // a guess around the spot
                                          : bot->CastSpell(bot, id, false);
            if (r == SPELL_CAST_OK)
            {
                ++huntCasts;
                ++s.huntTries;
                s.nextHunt = now + 2500;
                Note(bot, Acore::StringFormat("HUNT {} at {:.1f} yd from the target", h.name, t->GetExactDist2d(s.hx, s.hy)));
                return;
            }
        }
        // nothing castable: walk to the spot (a melee without area spells still looks there); once there, search around it
        // (a few yards each way, turning) instead of standing still
        bot->GetMotionMaster()->Clear();
        if (dist > 3.f)
            AmdwowMove::MovePoint(bot, s.hx, s.hy, s.hz);
        else
        {
            float a = frand(0.f, 2.f * float(M_PI)), r = frand(3.f, 7.f);
            AmdwowMove::MovePoint(bot, s.hx + std::cos(a) * r, s.hy + std::sin(a) * r, s.hz);
        }
        s.nextHunt = now + 1000;
        Pause(ai, 1300);
    }

    // ------------------------------------------------------------------ main pass
    void Snapshot(Player* bot, PlayerbotAI* ai)
    {
        {
            std::lock_guard l(watchLock);
            if (!watchBot || bot->GetGUID() != watchBot || NowMs() > watchUntil)
                return;
        }
        Unit* ct = ai->GetAiObjectContext()->GetValue<Unit*>("current target")->Get();
        Unit* v = bot->GetVictim();
        Spell* sp = bot->GetCurrentSpell(CURRENT_GENERIC_SPELL);
        if (!sp) sp = bot->GetCurrentSpell(CURRENT_CHANNELED_SPELL);
        std::string s = Acore::StringFormat("hp {}% {} {}{}{} target {} victim {} {}{}", uint32(bot->GetHealthPct()),
            ai->GetState() == BOT_STATE_COMBAT ? "COMBAT-AI" : "nc-ai", bot->IsInCombat() ? "inCombat " : "",
            Stealthed(bot) ? "STEALTHED " : "", bot->isMoving() ? "moving " : "",
            ct ? ct->GetName() : "-", v ? v->GetName() : "-",
            sp ? Acore::StringFormat("casting {} ", sp->GetSpellInfo()->SpellName[0]) : "",
            bot->duel ? Acore::StringFormat("duel state {} ", uint32(bot->duel->State)) : "");
        if (ct && ct->IsInMap(bot))
            s += Acore::StringFormat("dist {:.0f} {}{}hp {}%", bot->GetDistance(ct), ct->HasStealthAura() ? "target-stealthed " : "",
                                     bot->CanSeeOrDetect(ct) ? "" : "UNSEEN ", uint32(ct->GetHealthPct()));
        if (Pet* pet = bot->GetPet())
        {
            Unit* pv = pet->GetVictim();
            char const* react = pet->HasReactState(REACT_PASSIVE) ? "passive" : pet->HasReactState(REACT_DEFENSIVE) ? "defensive" : "aggressive";
            s += Acore::StringFormat(" | pet {}% {} victim {}{}", uint32(pet->GetHealthPct()), react, pv ? pv->GetName() : "-",
                                     pv ? Acore::StringFormat(" dist {:.0f}", pet->GetDistance(pv)) : "");
        }
        else if (bot->getClass() == CLASS_HUNTER || bot->getClass() == CLASS_WARLOCK)
            s += " | no pet";
        if (s != lastSnap)
        {
            lastSnap = s;
            Note(bot, s);
        }
    }

    std::unordered_map<uint32, uint64> petFamilyTry;   // bot low guid -> next try (Pass thread only)
    uint32 hunterPetSwaps = 0;
    std::vector<uint32> PvpPetFamilies(Player* bot)
    {
        if (bot->CanTameExoticPets())
            return { CREATURE_FAMILY_CHIMAERA, CREATURE_FAMILY_CORE_HOUND, CREATURE_FAMILY_WORM };
        return { CREATURE_FAMILY_SPIDER };
    }
    bool HunterPetFamily(Player* bot, PlayerbotAI* ai, uint64 now)
    {
        if (!cfg.hunterPetFamily || bot->getClass() != CLASS_HUNTER || bot->GetLevel() < 70 || RealMaster(bot))
            return false;
        Pet* pet = bot->GetPet();
        PetStable* stable = bot->GetPetStable();
        if (pet ? !pet->IsAlive() || !pet->IsInWorld() || pet->getPetType() != HUNTER_PET : !stable)
            return false;
        // Not out: the one Call Pet would bring. A Beast Master who takes another build can't call its exotic pet any more (Pet::LoadPetFromDB) and
        // would stay without one.
        uint32 entry = 0;
        if (pet)
            entry = pet->GetEntry();
        else if (stable->CurrentPet)
            entry = stable->CurrentPet->CreatureId;
        else if (!stable->UnslottedPets.empty())
            entry = stable->UnslottedPets.front().CreatureId;
        CreatureTemplate const* ct = sObjectMgr->GetCreatureTemplate(entry);
        uint32 const before = ct ? ct->family : 0;
        std::vector<uint32> ok = PvpPetFamilies(bot);
        if (std::find(ok.begin(), ok.end(), before) != ok.end())
            return false;
        uint32 low = bot->GetGUID().GetCounter();
        if (auto it = petFamilyTry.find(low); it != petFamilyTry.end() && now < it->second)
            return false;
        if (bot->IsInCombat() || bot->duel || bot->InBattleground() || bot->InArena() || bot->IsMounted() || bot->isMoving()
            || DuelLab::Used(bot->GetGUID().GetRawValue()))
            return false;
        petFamilyTry[low] = now + 600000;   // a refused / failed swap is tried again in 10 minutes, not every tick
        std::vector<uint32> saved = sPlayerbotAIConfig.ExcludedHunterPetFamilies, others;
        for (uint32 i = 0; i < sCreatureFamilyStore.GetNumRows(); ++i)
            if (sCreatureFamilyStore.LookupEntry(i) && std::find(ok.begin(), ok.end(), i) == ok.end())
                others.push_back(i);
        if (pet)
            bot->RemovePet(pet, PET_SAVE_NOT_IN_SLOT);
        // InitPet returns at once while the stable still names a current pet (PlayerbotFactory.cpp:1547); the stock loop clears the same two places
        // before it creates the next one (its own comments show .reset() unused): the old pet's row stays in character_pet as stock leaves it
        if (stable)
        {
            stable->CurrentPet.reset();
            stable->UnslottedPets.clear();
        }
        PlayerbotFactory factory(bot, bot->GetLevel());
        sPlayerbotAIConfig.ExcludedHunterPetFamilies = others;
        factory.InitPet();
        sPlayerbotAIConfig.ExcludedHunterPetFamilies = saved;
        if (!bot->GetPet())
            factory.InitPet();   // none of the PvP families has a spawnable creature: stock random
        factory.InitPetTalents();
        ++hunterPetSwaps;
        Hit(bot, R_HUNTER_PET_FAMILY);
        Pet* np = bot->GetPet();
        // a result outside the PvP set (no spawnable creature of those families) must not be swapped again every 10 minutes
        // (each swap leaves an orphan character_pet row): back off for 12 hours (until the next restart in practice)
        if (!np || !np->GetCreatureTemplate()
            || std::find(ok.begin(), ok.end(), uint32(np->GetCreatureTemplate()->family)) == ok.end())
            petFamilyTry[low] = now + 12ull * 3600000ull;
        Note(bot, Acore::StringFormat("PET family swapped {} -> {}", before, np && np->GetCreatureTemplate() ? uint32(np->GetCreatureTemplate()->family) : 0u));
        return true;
    }

    void Pass(bool fastOnly = false)
    {
        std::vector<Player*> bots, mages;
        {
            std::shared_lock lock(*HashMapHolder<Player>::GetLock());
            for (auto const& [guid, p] : ObjectAccessor::GetPlayers())
            {
                if (!p || !p->IsInWorld() || p->IsBeingTeleported() || !p->IsAlive())
                    continue;
                // party bots too. A bot counting a duel down is looked at every 100 ms: its pre-fight casts have 3 s
                auto const known = fastOnly ? states.find(p->GetGUID().GetCounter()) : states.end();
                bool const opens = known != states.end() && known->second.opening;   // an opener from stealth has no PvP combat yet
                if (TacticBot(p) && (!fastOnly || FastFight(p) || opens || (p->duel && p->duel->State == DUEL_STATE_COUNTDOWN)))
                    bots.push_back(p);
                if (!fastOnly && p->getClass() == CLASS_MAGE && p->GetPetGUID())
                    mages.push_back(p);
            }
        }
        uint64 now = NowMs();
        uint32 petSwapBudget = 1;
        for (Player* m : mages)
            MagePermElementalFill(m, now);
        for (Player* bot : bots)
        {
            PlayerbotAI* ai = GET_PLAYERBOT_AI(bot);
            if (!ai || bot->GetVehicle() || bot->IsInFlight())
                continue;
            if (AmdwowDuelLabForcedSpells(bot))
                continue;
            if (WarlockDuelAccept(bot, ai, now))
                continue;
            RoguePoisons(bot, now);
            ShamanImbues(bot, now);
            WarlockStone(bot, now);
            SelfBuffs(bot, ai, now);
            if (bot->getClass() == CLASS_WARLOCK && !bot->IsInCombat())
                WarlockDemonStrategy(bot, ai);
            WarlockDemon(bot, ai, now);
            MageElementalWatch(bot, now);
            OwnCcPetWatch(bot, now);
            AreaChannelStop(bot);
            if (!fastOnly && petSwapBudget && HunterPetFamily(bot, ai, now))
                --petSwapBudget;   // one pet swap per pass: DB writes and a spawn, no hitch
            ArenaInviteAccept(bot, now);
            // A rogue or cat leaves the arena's start room in stealth, as it begins a duel (the countdown rule below): in the last 15 s, after the buffs.
            if (cfg.stealth && !fastOnly && bot->InArena() && !bot->duel && OpensStealthed(bot) && !Stealthed(bot) && !RealMaster(bot)
                && !bot->IsNonMeleeSpellCast(false) && !bot->HasUnitState(UNIT_STATE_CONTROLLED))
                if (Battleground const* bg = bot->GetBattleground(); bg && bg->GetStatus() == STATUS_WAIT_JOIN && bg->GetStartDelayTime() > 0 && bg->GetStartDelayTime() <= BG_START_DELAY_15S
                    && GoStealth(bot, ai))
                    Note(bot, "ARENA stealth before the gates");
            if (bot->getClass() == CLASS_DEATH_KNIGHT && bot->GetMostPointsTalentTree() == 0 && bot->IsInCombat())
                if (Unit* v = bot->GetVictim(); v && v->IsCreature() && v->IsAlive() && bot->IsWithinMeleeRange(v)
                    && bot->HasAura(56817) && bot->HasMainhandWeaponForAttack()   // developer log: proc aura + weapon (see the PvP rule)
                    && bot->GetPower(POWER_RUNIC_POWER) >= 200
                    && !bot->GetCurrentSpell(CURRENT_MELEE_SPELL))
                    if (uint32 rs = SpellId(ai, "rune strike"); rs && bot->HasSpell(rs) && !bot->GetSpellHistory()->HasCooldown(rs)
                        && CastDry(bot, v, rs))
                        Hit(bot, R_RUNE_STRIKE);
            uint32 low = bot->GetGUID().GetCounter();
            auto sit = states.find(low);
            bool pvpCombat = bot->GetCombatManager().HasPvPCombat();
            Unit* ct = nullptr;
            if (bot->duel || pvpCombat || sit != states.end() || bot->IsInCombat())
                ct = ai->GetAiObjectContext()->GetValue<Unit*>("current target")->Get();
            else
            {
                // cheap check for "picked a player but not fighting yet"
                ct = ai->GetAiObjectContext()->GetValue<Unit*>("current target")->Get();
                if (!ct || !ct->IsPlayer())
                    continue;
            }
            bool interesting = bot->duel || pvpCombat || (ct && ct->IsPlayer()) || sit != states.end();
            if (!interesting)
                continue;
            St& s = sit != states.end() ? sit->second : states[low];
            if (!s.born)
                s.born = now;
            if (s.deterAt && !bot->IsInCombat())
                s.deterAt = 0;
            if (bot->duel || pvpCombat || (ct && ct->IsPlayer()))
                s.touched = now;
            // a new duel starts with an empty memory: in its countdown, or at go when no pass fell into that. Before everything else, because an old
            // hunt or opener ends the pass early.
            if (bot->duel && (bot->duel->State == DUEL_STATE_COUNTDOWN || bot->duel->State == DUEL_STATE_IN_PROGRESS))
                if (ObjectGuid const flag = bot->GetGuidValue(PLAYER_DUEL_ARBITER); s.duelFlag != flag)
                {
                    ForgetFight(bot, s, now);
                    s.duelFlag = flag;
                }
            if ((bot->getClass() == CLASS_HUNTER || bot->getClass() == CLASS_WARLOCK) && !fastOnly)
                if (Pet* hpet = bot->GetPet(); hpet && hpet->IsAlive() && hpet->IsInWorld() && hpet->GetCharmInfo())
                {
                    PetAutocastPvp(bot, s, hpet);
                    if (bot->getClass() == CLASS_HUNTER)
                        HunterPetBleedHold(bot, ai, s, bot->duel && bot->duel->Opponent ? bot->duel->Opponent : (ct ? ct->ToPlayer() : nullptr), hpet);
                }
            JukeFakeTick(bot);
            JukeDodgeTick(bot);
            Snapshot(bot, ai);

            // the City Battle flag claimer walks and casts; nothing else steers it (amdwow_citybattle.cpp BotClaims)
            if (Amdwow::CityBattle::IsClaimer(bot))
                continue;

            // a bot led by a person obeys him first (see RealMaster)
            Player* master = RealMaster(bot);
            if (master)
            {
                char const* why = YieldReason(bot, ai);
                if (why != s.yielded)
                {
                    if (why)
                    {
                        ++yields;
                        Note(bot, Acore::StringFormat("YIELD to master: {}", why));
                    }
                    s.yielded = why;
                }
                if (why)
                {
                    if (s.huntUntil)   // the order ends a search for a hidden enemy at once: no step finished, no pause left
                    {
                        EndHunt(bot, s, "order from the group leader");
                        bot->StopMoving();
                        Pause(ai, 0);
                    }
                    continue;
                }
            }

            if (bot->duel && bot->duel->Opponent)
            {
                Player* opp = bot->duel->Opponent;
                auto foreign = [opp](Unit* u)
                {
                    Player* o = u ? u->GetCharmerOrOwnerPlayerOrPlayerItself() : nullptr;
                    return o && o != opp;
                };
                bool badTarget = foreign(ct), badVictim = foreign(bot->GetVictim());
                Pet* pet = bot->GetPet();
                if (pet && foreign(pet->GetVictim()))
                {
                    pet->AttackStop();
                    pet->GetMotionMaster()->MoveFollow(bot, PET_FOLLOW_DIST, pet->GetFollowAngle());
                }
                if (badTarget || badVictim)
                {
                    ++duelLocks;
                    Note(bot, Acore::StringFormat("duel lock: dropped {} (not the duel opponent)", badTarget ? ct->GetName() : bot->GetVictim()->GetName()));
                    bot->AttackStop();
                    if (bot->duel->State == DUEL_STATE_IN_PROGRESS && opp->IsInMap(bot) && opp->IsAlive() && bot->CanSeeOrDetect(opp))
                    {
                        HandOver(bot, ai, opp);
                        ct = opp;
                    }
                    else
                    {
                        ai->GetAiObjectContext()->GetValue<Unit*>("current target")->Set(nullptr);
                        ct = nullptr;
                    }
                }
            }

            // 2) crowd control first
            if (cfg.breakCc && (pvpCombat || bot->duel))
            {
                BreakCc(bot, s);
                LeaveIceBlock(bot, s);
            }
            if (cfg.kit && (bot->getClass() == CLASS_WARLOCK || bot->getClass() == CLASS_DEATH_KNIGHT
                || bot->getClass() == CLASS_MAGE) && (pvpCombat || bot->duel) && s.lastTarget)
                if (Unit* lt = ObjectAccessor::GetUnit(*bot, s.lastTarget); lt && lt->IsAlive() && lt->IsInMap(bot))
                {
                    FelhunterLock(bot, s, lt, now);
                    WarlockSeduce(bot, s, lt, now);
                    GhoulGnaw(bot, s, lt, now);
                    WaterElementalFreeze(bot, ai, s, lt, now);
                }
            if (bot->HasUnitState(UNIT_STATE_CONTROLLED) || bot->HasAuraType(SPELL_AURA_MOD_STUN))
            {
                // the few ways out that work while stunned or feared: Blink (mage), Berserker Rage (warrior)
                if (cfg.kit && (pvpCombat || bot->duel) && s.lastTarget)
                    if (Unit* lt = ObjectAccessor::GetUnit(*bot, s.lastTarget); lt && lt->IsAlive() && lt->IsInMap(bot))
                        Mobility(bot, ai, s, lt);
                continue;
            }

            bool const duelOn = bot->duel && bot->duel->State == DUEL_STATE_IN_PROGRESS;
            if (bot->IsSitState() && (duelOn || (!bot->duel && cfg.scope)))
                if (Player* opp = duelOn ? bot->duel->Opponent : s.lastTarget ? ObjectAccessor::GetPlayer(*bot, s.lastTarget) : nullptr;
                    opp && opp->IsAlive() && opp->IsInMap(bot) && bot->GetDistance(opp) < 40.f && bot->CanSeeOrDetect(opp)
                    && (duelOn || ((opp->GetVictim() == bot || opp->GetTarget() == bot->GetGUID()) && bot->IsValidAttackTarget(opp) && PvpAllowed(bot, opp)
                        && (!master || GroupEngaged(bot, master, opp)))))
                {
                    bot->RemoveAurasWithInterruptFlags(AURA_INTERRUPT_FLAG_NOT_SEATED);
                    bot->SetStandState(UNIT_STAND_STATE_STAND);
                    if (duelOn)
                    {
                        bot->SetInCombatWith(opp);
                        opp->SetInCombatWith(bot);
                    }
                    HandOver(bot, ai, opp);
                    Hit(bot, R_NO_EATING);
                    Note(bot, duelOn ? "duel: stops eating, opponent in sight" : "stops eating, the enemy is back and has it as his target");
                }
            // 4) duels: wait still in the countdown, go at once
            if (bot->duel && cfg.duelPrep)
            {
                Player* opp = bot->duel->Opponent;
                if (bot->duel->State == DUEL_STATE_COUNTDOWN && bot->IsMounted())   // not while only challenged (else a bot that never accepted remounts and is dismounted every few seconds)
                {
                    bot->RemoveAurasByType(SPELL_AURA_MOUNTED);   // bots mounted up at the request
                    Note(bot, "duel: dismount");
                }
                if (bot->duel->State == DUEL_STATE_COUNTDOWN && opp && opp->IsInMap(bot))
                {
                    if (s.duelPhase == 0)
                    {
                        s.duelPhase = 1;
                        bot->StopMoving();
                        bot->GetMotionMaster()->Clear();
                        FaceNow(bot, opp);
                        Note(bot, "duel countdown: stop and face");
                        constexpr float DUEL_BACKOFF_YD = 18.f, DUEL_STEALTH_YD = 15.f;
                        s.duelBackoff = false;
                        s.duelBackSpot.reset();
                        float const d = bot->GetExactDist2d(opp);
                        bool const meleeFoe = PlayerbotAI::IsMelee(opp, true), sneaks = cfg.stealth && OpensStealthed(bot) && meleeFoe;
                        float const farOff = sneaks ? DUEL_STEALTH_YD : DUEL_BACKOFF_YD;
                        if ((sneaks || !PlayerbotAI::IsMelee(bot, true)) && d < farOff - 1.f && !bot->HasUnitState(UNIT_STATE_ROOT))
                        {
                            float const dx = bot->GetPositionX() - opp->GetPositionX(), dy = bot->GetPositionY() - opp->GetPositionY();
                            float const len = std::max(0.1f, std::sqrt(dx * dx + dy * dy));
                            bool const bothMove = sneaks ? GET_PLAYERBOT_AI(opp) && OpensStealthed(opp) : !meleeFoe;
                            float const want = bothMove ? (farOff + d) / 2.f : farOff;
                            float x = opp->GetPositionX() + dx / len * want, y = opp->GetPositionY() + dy / len * want;
                            float const gz = bot->GetMap()->GetHeight(bot->GetPhaseMask(), x, y, bot->GetPositionZ() + 5.f, true, 50.f);
                            if (gz > INVALID_HEIGHT && std::fabs(gz - bot->GetPositionZ()) < 6.f
                                && bot->IsWithinLOS(x, y, gz + 2.f))
                            {
                                s.duelBackSpot.emplace(x, y, gz + 0.1f);
                                Note(bot, Acore::StringFormat("duel countdown: {}, steps back from {:.1f} to {:.1f} yd of the opponent's spot (opponent {})", sneaks ? "stealth" : "ranged", d, want, bothMove ? "does too: half the gap" : "stays"));
                            }
                        }
                    }
                    // remember where the opponent was while the bot could see it (a rogue that stealths in the countdown is
                    // hunted from there at "go", not targeted through stealth)
                    if (bot->CanSeeOrDetect(opp))
                        SeesEnemy(bot, s, opp, now);
                    if (cfg.stealth && !Stealthed(bot))
                        GoStealth(bot, ai);
                    // a warlock puts its Demonic Circle down and its pet back in the countdown
                    if (cfg.kit && bot->getClass() == CLASS_WARLOCK && !WarlockCircle(bot, ai, s, false, true))
                        WarlockPetBack(bot, ai, s, false);
                    if (cfg.kit && bot->getClass() == CLASS_HUNTER)   // the hunter pet too
                        HunterPetBack(bot, ai, s, false);
                    if (s.duelBackSpot && !bot->IsNonMeleeSpellCast(false, false, true) && !bot->isMoving())
                    {
                        if (bot->GetExactDist2d(s.duelBackSpot->GetPositionX(), s.duelBackSpot->GetPositionY()) < 0.5f)
                            s.duelBackSpot.reset();
                        else
                        {
                            bot->GetMotionMaster()->MovePoint(0, *s.duelBackSpot);
                            if (!s.duelBackoff)
                                Hit(bot, R_DUEL_BACKOFF);
                            s.duelBackoff = true;
                        }
                    }
                    Pause(ai, uint32(std::clamp<int64>(DuelMsLeft(bot) + 100, 300, 3500)));
                    continue;
                }
                if (bot->duel->State == DUEL_STATE_IN_PROGRESS && s.duelPhase < 2 && opp && opp->IsInMap(bot))
                {
                    s.duelPhase = 2;
                    ++duelStarts;
                    s.duelBackSpot.reset();
                    if (s.duelBackoff)
                    {
                        s.duelBackoff = false;
                        bot->StopMoving();
                        bot->GetMotionMaster()->Clear();
                        FaceNow(bot, opp);
                        Note(bot, Acore::StringFormat("duel: GO at {:.1f} yd after the countdown back-off", bot->GetExactDist2d(opp)));
                    }
                    s.hx = s.hy = s.hz = 0;   // no search spot left over from an earlier hunt
                    s.rx = s.ry = s.rz = 0;
                    Note(bot, "duel: GO");
                    s.mageBusyAt = now;
                    {
                        std::string known, glyphs;
                        for (auto const& [spell, tal] : bot->GetTalentMap())
                            if (tal && tal->State != PLAYERSPELL_REMOVED && tal->IsInSpec(bot->GetActiveSpec()))
                                if (SpellInfo const* tsi = sSpellMgr->GetSpellInfo(spell); tsi && !tsi->IsPassive() && bot->HasSpell(spell)
                                    && sSpellMgr->GetFirstSpellInChain(spell) == spell)
                                    known += Acore::StringFormat("{}{}:{}", known.empty() ? "" : ", ", spell, tsi->SpellName[0]);
                        for (uint8 g = 0; g < MAX_GLYPH_SLOT_INDEX; ++g)
                            if (uint32 gid = bot->GetGlyph(g))
                                if (GlyphPropertiesEntry const* ge = sGlyphPropertiesStore.LookupEntry(gid))
                                {
                                    SpellInfo const* gsi = sSpellMgr->GetSpellInfo(ge->SpellId);
                                    glyphs += Acore::StringFormat("{}{}:{}", glyphs.empty() ? "" : ", ", ge->SpellId, gsi ? gsi->SpellName[0] : "?");
                                }
                        std::string lab = AmdwowDuelLabBuild(bot);
                        if (lab.empty())
                        {
                            int32 saved = Amdwow::TalentVariants::SavedIndex(bot);
                            lab = Acore::StringFormat("own idx {} '{}'", saved, Amdwow::TalentVariants::BuildName(bot->getClass(), saved));
                        }
                        Note(bot, Acore::StringFormat("BUILD {}, talents: {}, glyphs: {}", lab, known.empty() ? "none" : known, glyphs.empty() ? "none" : glyphs));
                    }
                    if (cfg.stealth && Stealthed(bot) && bot->CanSeeOrDetect(opp))
                        StartOpening(bot, ai, s, opp);
                    else if (bot->CanSeeOrDetect(opp))
                        HandOver(bot, ai, opp);
                    else if (cfg.hunt && (opp->HasStealthAura() || opp->HasInvisibilityAura()))
                    {
                        bot->AttackStop();
                        ai->GetAiObjectContext()->GetValue<Unit*>("current target")->Set(nullptr);
                        s.hunted = opp->GetGUID();
                        s.huntUntil = now + cfg.huntSec * 1000;
                        s.huntTries = 0;
                        s.nextHunt = now + urand(300, 800);
                        if (s.lastTarget == opp->GetGUID())
                        { s.hx = s.lx; s.hy = s.ly; s.hz = s.lz; }
                        else if (GameObject* flag = bot->GetMap()->GetGameObject(bot->GetGuidValue(PLAYER_DUEL_ARBITER)))
                        { s.hx = flag->GetPositionX(); s.hy = flag->GetPositionY(); s.hz = flag->GetPositionZ(); }
                        else
                        { s.hx = bot->GetPositionX(); s.hy = bot->GetPositionY(); s.hz = bot->GetPositionZ(); }
                        s.lastTarget.Clear();
                        s.holdReady = ((AmdwowDuelLabNeutral(bot) ? urand(0, 1) : bot->GetGUID().GetCounter()) % 2) == 0;
                        s.rx = bot->GetPositionX(); s.ry = bot->GetPositionY(); s.rz = bot->GetPositionZ();
                        s.trapsSet = false;
                        ++(s.holdReady ? holdReadies : searchHunts);
                        ++hunts;
                        ++duelGoHunts;
                        Note(bot, s.holdReady ? "duel: GO, opponent unseen (stealthed): hold ready near the start" : "duel: GO, opponent unseen (stealthed): hunt from the last place seen");
                    }
                }
            }
            else
            {
                if (s.duelPhase && s.huntUntil)   // the duel is over: its hunt too, also against an enemy who stays attackable
                    EndHunt(bot, s, "duel over");
                s.duelPhase = 0;
            }

            constexpr float DUEL_LEASH_YD = 35.f;
            if (bot->duel && bot->duel->State == DUEL_STATE_IN_PROGRESS && now >= s.nextFlagLeash)
                if (GameObject* flag = bot->GetMap()->GetGameObject(bot->GetGuidValue(PLAYER_DUEL_ARBITER)); flag && (!bot->IsWithinDistInMap(flag, DUEL_LEASH_YD) || bot->duel->OutOfBoundsTime))
                {
                    if (bot->duel->OutOfBoundsTime && bot->HasAura(45438))
                    {
                        bot->RemoveAurasDueToSpell(45438);
                        Note(bot, "duel leash: Ice Block dropped, the out-of-bounds timer is running");
                    }
                    s.nextFlagLeash = now + 2500;
                    s.leashUntil = now + 2500;
                    PublishLeash(bot, s.leashUntil);
                    s.kiteUntil = 0;
                    s.nextMove = std::max<uint64>(s.nextMove, now + 2500);
                    ++leashes;
                    Note(bot, Acore::StringFormat("duel leash: {:.0f} yd from the duel flag, back inside", bot->GetDistance(flag)));
                    if (bot->HasAuraType(SPELL_AURA_MOD_SHAPESHIFT) && bot->GetShapeshiftForm() == FORM_TRAVEL)
                        DropForm(bot, __LINE__);
                    float x, y, z;
                    flag->GetNearPoint(bot, x, y, z, 0.f, 15.f, flag->GetAngle(bot));
                    Unit* lo = bot->duel->Opponent;
                    if (lo && RangedBot(bot) && !bot->duel->OutOfBoundsTime && bot->GetDistance(lo) < 20.f)
                    {
                        float best = -1.f;
                        for (float off : { 0.87f, -0.87f })
                        {
                            float a = flag->GetAngle(bot) + off;
                            float cx = flag->GetPositionX() + 30.f * std::cos(a), cy = flag->GetPositionY() + 30.f * std::sin(a), cz = bot->GetPositionZ();
                            if (!AmdwowMove::Clip(bot, cx, cy, cz))
                                continue;
                            float dOpp = lo->GetExactDist2d(cx, cy);
                            if (dOpp > best && flag->GetExactDist2d(cx, cy) < 33.f)
                            {
                                best = dOpp;
                                x = cx; y = cy; z = cz;
                            }
                        }
                    }
                    AmdwowMove::MovePoint(bot, x, y, z);
                    continue;
                }
            if (bot->duel && bot->duel->State == DUEL_STATE_IN_PROGRESS && bot->duel->OutOfBoundsTime && now < s.leashUntil)
            {
                if (!bot->isMoving() && !bot->HasUnitState(UNIT_STATE_CONTROLLED) && !bot->IsNonMeleeSpellCast(false, true, true))
                    if (GameObject* flag = bot->GetMap()->GetGameObject(bot->GetGuidValue(PLAYER_DUEL_ARBITER)))
                    {
                        float x, y, z;
                        flag->GetNearPoint(bot, x, y, z, 0.f, 15.f, flag->GetAngle(bot));
                        AmdwowMove::MovePoint(bot, x, y, z);
                    }
                continue;
            }
            if (bot->duel && bot->duel->State == DUEL_STATE_IN_PROGRESS && s.duelPhase == 2 && !s.huntUntil && !s.opening
                && now >= s.holdUntil && now >= s.nextLeash)
                if (Player* opp = bot->duel->Opponent; opp && opp->IsAlive() && opp->IsInMap(bot) && bot->GetDistance(opp) > 30.f
                    && bot->CanSeeOrDetect(opp))
                {
                    s.nextLeash = now + 4000;
                    ++leashes;
                    Note(bot, Acore::StringFormat("duel leash: {:.0f} yd from {}, back to it", bot->GetDistance(opp), opp->GetName()));
                    HandOver(bot, ai, opp);
                    bot->GetMotionMaster()->MoveChase(opp);
                }

            // A rogue that vanishes with an enemy damage-over-time effect on it
            // loses Stealth at the next tick (Flame Shock, Shadow Word: Pain): right after a Vanish, a rogue carrying a magic (or poison)
            // periodic damage effect takes it off with Cloak of Shadows. Engadget, "Introductory guide to fighting rogues, part 2",
            // 5 Mar 2010: Cloak removes the DoTs that would stop the rogue re-entering stealth; rogues pair it with Vanish. Bleeds
            // and ground effects (Consecration) are not removed by it.
            if (bot->getClass() == CLASS_ROGUE && s.fightMet && bot->HasAura(26888) && HasMagicDotOn(bot))
                if (uint32 cloak = SpellId(ai, "cloak of shadows"); cloak && Ready(bot, cloak))
                {
                    ReactedScope planned;   // the second half of the Vanish
                    if (CastDry(bot, bot, cloak))
                        Note(bot, "DEFENSIVE Cloak of Shadows (damage over time would break Vanish)");
                }

            if (cfg.stealth && bot->getClass() == CLASS_ROGUE && !s.opening && s.fightMet && now >= s.nextReopenOpen && ct && Stealthed(bot)
                && !Controlled(bot) && ct->IsPlayer() && ct->IsAlive() && ct->IsInMap(bot) && bot->CanSeeOrDetect(ct) && bot->IsValidAttackTarget(ct)
                && bot->GetDistance(ct) < 40.f
                && bot->GetHealthPct() >= 50.f && !bot->IsNonMeleeSpellCast(false, false, true))
            {
                s.nextReopenOpen = now + 4000;
                Note(bot, Acore::StringFormat("re-stealthed in the fight: opener on {}", ct->GetName()));
                StartOpening(bot, ai, s, ct);   // no `continue`: the DriveOpening call below drives it this tick, exactly as at the duel go
            }
            // 3) stealth opener in progress
            if (DriveOpening(bot, ai, s))
                continue;
            if (bot->getClass() == CLASS_PALADIN && ct && (PaladinPlay(bot, ai, s, ct, now) || (cfg.paladinPlay && PaladinVsUnholy(bot, ai, s, ct, now))))
                continue;

            if (s.immuneFrom)
            {
                Player* ip = ObjectAccessor::GetPlayer(*bot, s.immuneFrom);
                bool lost = !ip || !ip->IsAlive() || !ip->IsInMap(bot) || !bot->IsValidAttackTarget(ip);
                Unit* add = !lost && s.immuneAdd ? ObjectAccessor::GetUnit(*bot, s.immuneAdd) : nullptr;
                if (add && add->IsAlive() && add->IsInMap(bot) && bot->IsValidAttackTarget(add) && ImmuneLeftMs(bot, ip) > 0)
                {
                    if (ct != add)
                    {
                        HandOver(bot, ai, add);
                        ct = add;
                        Hit(bot, R_IMMUNE_PIN);
                    }
                    if (ImmuneAddFight(bot, ai, s, add, ip, now))
                    {
                        s.immuneFrom.Clear();
                        s.immuneAdd.Clear();
                        ct = ip;
                    }
                }
                else if (lost || !ImmuneLeftMs(bot, ip) || !ct || !ct->IsAlive() || ct == ip)
                {
                    s.immuneAdd.Clear();
                    s.immuneFrom.Clear();
                    if (!lost && ct != ip)
                    {
                        HandOver(bot, ai, ip);
                        ct = ip;
                        Hit(bot, R_IMMUNE_BACK);
                        Note(bot, Acore::StringFormat("IMMUNE over: back on {}", ip->GetName()));
                    }
                }
            }
            // hunter opener: the imp of the opponent warlock first (HunterOpener); back on the warlock when the imp is dead,
            // gone, out of reach or after IMP_PIN_MS
            if (s.impAdd)
            {
                Player* wl = ObjectAccessor::GetPlayer(*bot, s.impFrom);
                Unit* imp = ObjectAccessor::GetUnit(*bot, s.impAdd);
                bool impOk = imp && wl && imp->IsAlive() && imp->IsInMap(bot) && bot->IsValidAttackTarget(imp) && bot->GetDistance(imp) <= 40.f
                    && now < s.impUntil;
                if (impOk)
                {
                    if (ct != imp)
                    {
                        HandOver(bot, ai, imp);
                        ct = imp;
                    }
                }
                else
                {
                    s.impAdd.Clear();
                    if (wl && wl->IsAlive() && wl->IsInMap(bot) && bot->IsValidAttackTarget(wl) && ct != wl)
                    {
                        HandOver(bot, ai, wl);
                        ct = wl;
                    }
                    s.impFrom.Clear();
                }
            }
            PinSync(bot, s);
            if (ct && IsDecoy(ct) && !s.immuneFrom && (pvpCombat || bot->duel) && now >= s.nextDecoy)
            {
                s.nextDecoy = now + 1000;
                if (Player* mage = DecoyOwner(bot, ct))
                {
                    HandOver(bot, ai, mage);
                    ct = mage;
                    Hit(bot, R_DECOY_TARGET);
                    Note(bot, Acore::StringFormat("TARGET off the Mirror Image, onto {}", mage->GetName()));
                }
            }
            // remember the player we fight while we can see him; a vanish starts the hunt
            Unit* fight = bot->GetVictim();
            if (!fight || !fight->IsPlayer())
                fight = ct && ct->IsPlayer() ? ct : nullptr;
            if (fight && fight->IsPlayer() && fight->IsAlive() && fight->IsInMap(bot) && bot->IsValidAttackTarget(fight))
            {
                if (bot->CanSeeOrDetect(fight))
                {
                    SeesEnemy(bot, s, fight, now);
                    Surprised(bot, fight);   // it stays known, or its reaction time begins
                }
            }
            if (cfg.hunt && !s.huntUntil && s.lastTarget && now - s.lastSeen < 3000)
                if (Unit* lt = ObjectAccessor::GetUnit(*bot, s.lastTarget); lt && lt->IsAlive() && lt->IsInMap(bot)
                    && !bot->CanSeeOrDetect(lt) && (lt->HasStealthAura() || lt->HasInvisibilityAura()) && bot->GetDistance(lt) < 40.f)
                {
                    s.hunted = s.lastTarget;
                    s.huntUntil = now + cfg.huntSec * 1000;
                    s.huntTries = 0;
                    s.nextHunt = now + urand(300, 800);   // a moment to react
                    s.hx = s.lx; s.hy = s.ly; s.hz = s.lz;
                    s.lastTarget.Clear();
                    s.holdReady = false;   // seen a moment ago: search there
                    ++searchHunts;
                    ++hunts;
                    Note(bot, "target vanished: hunt");
                }
            // in a running duel an opponent that is unseen and stealthed/invisible is searched for as long as it stays hidden
            // (a hunt ends after botpvp_hunt_sec; playerbots' duel target no longer hands the bot an opponent it cannot see)
            if (cfg.hunt && !s.huntUntil && bot->duel && bot->duel->State == DUEL_STATE_IN_PROGRESS && s.duelPhase == 2 && !s.opening)
                if (Player* opp = bot->duel->Opponent; opp && opp->IsAlive() && opp->IsInMap(bot) && !bot->CanSeeOrDetect(opp)
                    && (opp->HasStealthAura() || opp->HasInvisibilityAura()) && now >= s.nextDuelHunt)
                {
                    bot->AttackStop();
                    ai->GetAiObjectContext()->GetValue<Unit*>("current target")->Set(nullptr);
                    s.hunted = opp->GetGUID();
                    s.huntUntil = now + cfg.huntSec * 1000;
                    s.huntTries = 0;
                    s.nextHunt = now + urand(300, 800);
                    s.nextDuelHunt = now + 1500;
                    if (GameObject* flag = bot->GetMap()->GetGameObject(bot->GetGuidValue(PLAYER_DUEL_ARBITER)); flag && !s.hx && !s.hy)
                    { s.hx = flag->GetPositionX(); s.hy = flag->GetPositionY(); s.hz = flag->GetPositionZ(); }
                    else if (!s.hx && !s.hy)
                    { s.hx = bot->GetPositionX(); s.hy = bot->GetPositionY(); s.hz = bot->GetPositionZ(); }
                    if (!s.rx && !s.ry)
                    { s.rx = bot->GetPositionX(); s.ry = bot->GetPositionY(); s.rz = bot->GetPositionZ(); }
                    s.holdReady = ((AmdwowDuelLabNeutral(bot) ? urand(0, 1) : bot->GetGUID().GetCounter()) % 2) == 0;
                    ++(s.holdReady ? holdReadies : searchHunts);
                    ++hunts;
                    ++duelHuntsRenewed;
                    Note(bot, "duel: opponent still unseen: hunt again around the last search spot");
                }
            if (s.huntUntil)
            {
                Hunt(bot, ai, s);
                continue;
            }

            if (MageInvisWalk(bot, ai, s, now))
                continue;

            // 5) class kit in a real fight (duel under way or PvP combat) against a player it can see
            if (cfg.kit && fight && fight->IsPlayer() && fight->IsAlive() && fight->IsInMap(bot) && bot->CanSeeOrDetect(fight)
                && (pvpCombat || (bot->duel && bot->duel->State == DUEL_STATE_IN_PROGRESS) || (bot->GetVictim() == fight && OpensOnPlayer(bot)))
                && (!Stealthed(bot) || (bot->getClass() == CLASS_ROGUE && s.holdTarget == fight->GetGUID()))   // vanished in a Blind window
                && (!bot->duel || bot->duel->Opponent == fight || !fight->ToPlayer()->duel))
            {
                // The clock starts with the fight itself: a duel from go, else the first PvP combat. While the bot is still on its way in (OpensOnPlayer) it
                // stands at now, so a chase doesn't use up the first seconds. Met once, a gap in the combat doesn't start it anew.
                if (!s.fightMet)
                {
                    s.fightStart = now;
                    s.fightMet = pvpCombat || bot->duel;
                    PublishFightStart(bot, now);
                }
                if (master && MasterCc(fight, master))
                {
                    // never break the master's CC: stop hitting it (the pet too) until it ends or he breaks it himself
                    if (bot->GetVictim() == fight)
                        bot->AttackStop();
                    if (Pet* pet = bot->GetPet(); pet && pet->GetVictim() == fight)
                        pet->AttackStop();
                    if (s.holdTarget != fight->GetGUID())
                    {
                        ++partyHolds;
                        Note(bot, Acore::StringFormat("HOLD master's CC on {}", fight->GetName()));
                    }
                    s.holdTarget = fight->GetGUID();
                    s.holdUntil = now + 1000;
                    Pause(ai, 800);
                    continue;
                }
                if (bot->getClass() == CLASS_MAGE && InvisFadeHold(bot, ai, s))   // let the fade finish
                    continue;
                if (!(cfg.focus && !master && Focus(bot, ai, s, fight)))   // a party bot's target is its master's call
                    Kit(bot, ai, s, fight);
                PeelExtra(bot, ai, s, fight);
            }

            // 3) stealth before engaging: a player picked from range while out of combat
            if (cfg.stealth && ct && ct->IsPlayer() && !bot->IsInCombat() && !bot->duel && ct->IsAlive() && ct->IsInMap(bot)
                && bot->CanSeeOrDetect(ct) && bot->IsValidAttackTarget(ct) && PvpAllowed(bot, ct)
                && (!master || GroupEngaged(bot, master, ct)))   // a party bot opens no fight its master has not started
            {
                float d = bot->GetDistance(ct);
                uint32 sid, fid;
                // one that is hidden already opens from nearer too (an enemy who comes round a pillar)
                if ((d >= 8.f || Stealthed(bot)) && d <= 35.f && StealthClass(bot, ai, sid, fid) && GoStealth(bot, ai) && Stealthed(bot))
                {
                    Note(bot, Acore::StringFormat("stalking {} from {:.0f} yd", ct->GetName(), d));
                    StartOpening(bot, ai, s, ct);
                    continue;
                }
            }

            // 4) no dawdling outside duels
            if (cfg.engage && ct && ct->IsPlayer() && !bot->duel && ai->GetState() == BOT_STATE_COMBAT && ct->IsAlive() && ct->IsInMap(bot)
                && (!master || GroupEngaged(bot, master, ct))   // no pulls for a party bot
                && bot->GetDistance(ct) <= 30.f && bot->CanSeeOrDetect(ct) && bot->IsValidAttackTarget(ct) && PvpAllowed(bot, ct)
                && !bot->GetVictim() && !bot->IsNonMeleeSpellCast(false) && !Stealthed(bot) && !PlayerbotAI::IsHeal(bot)
                && bot->IsWithinLOSInMap(ct))
            {
                if (s.engageTarget != ct->GetGUID())
                {
                    s.engageTarget = ct->GetGUID();
                    s.engageSince = now;
                }
                else if (now >= s.engageBlock && now - s.engageSince >= cfg.engageMs)
                {
                    ++engages;
                    Note(bot, Acore::StringFormat("idle {} ms with a player target: attack now", now - s.engageSince));
                    s.engageBlock = now + 60000;   // once a minute per bot at most (an
                                                   // unsigned wrap would re-fire it every tick)
                    HandOver(bot, ai, ct);
                }
            }
            else
                s.engageTarget.Clear();
        }
        // forget bots that left PvP a while ago
        for (auto it = states.begin(); it != states.end();)
        {
            if (now - it->second.touched > 30000 && !it->second.huntUntil && !it->second.opening)
            {
                if (it->second.pinned)   // the pin goes with the state, or AttackAction refuses that player until restart
                {
                    std::lock_guard l(pinLock);
                    pins.erase(it->first);
                }
                it = states.erase(it);
            }
            else
                ++it;
        }
    }
}

namespace
{
    std::unordered_set<uint32> const PURGE_ALWAYS = {
        974, 32593, 32594, 49283, 49284,                                  // Earth Shield r1-5
        29166,                                                            // Innervate
        17, 592, 600, 3747, 6065, 6066, 10898, 10899, 10900, 10901, 25217, 25218, 48065, 48066,   // Power Word: Shield r1-14
        11426, 13031, 13032, 13033, 27134, 33405, 43038, 43039,           // Ice Barrier r1-8
        1044,                                                             // Hand of Freedom
        1022, 5599, 10278,                                                // Hand of Protection r1-3
        54428,                                                            // Divine Plea
        6346,                                                             // Fear Ward
        12042,                                                            // Arcane Power
        12472,                                                            // Icy Veins
        12043,                                                            // Presence of Mind
        16188, 17116,                                                     // Nature's Swiftness (shaman, druid)
        2825, 32182,                                                      // Bloodlust, Heroism
        31884,                                                            // Avenging Wrath
    };
    constexpr int32 PURGE_CAP_MS = 2 * MINUTE * IN_MILLISECONDS;
    constexpr uint64 CLEANSE_CD_MS = 8000;
    constexpr uint64 CLEANSE_CD_DPS_MS = 10000;     // damage/tank specs (else Shadow priests spend much of their time on Dispel Magic)
    constexpr uint64 PURGE_OTHER_CD_MS = 12000;
    constexpr uint64 PURGE_NAMED_CD_MS = 6000;

    std::mutex dispelLock;
    std::unordered_map<uint64, uint64> lastCleanse;     // bot guid -> ms of its last friendly cleanse cast
    std::unordered_map<uint64, uint64> lastHeldCount;   // bot guid -> cleanse window already counted as held
    std::unordered_map<uint64, uint64> lastPurge;       // bot guid -> ms of its last enemy purge cast
    std::map<std::pair<uint64, uint32>, uint64> lastPurgeCount;   // (bot, aura spell) -> ms counted
    uint64 cleansesCc = 0, cleansesHeld = 0, cleansesDone = 0, purgesCapped = 0, purgesNamed = 0, purgesHeld = 0, purgesDone = 0;

    bool IsCleanseCc(SpellInfo const* si)
    {
        uint64 const ccMech = (1ULL << MECHANIC_CHARM) | (1ULL << MECHANIC_DISORIENTED) | (1ULL << MECHANIC_FEAR) | (1ULL << MECHANIC_ROOT)
            | (1ULL << MECHANIC_SILENCE) | (1ULL << MECHANIC_SLEEP) | (1ULL << MECHANIC_STUN) | (1ULL << MECHANIC_FREEZE) | (1ULL << MECHANIC_KNOCKOUT)
            | (1ULL << MECHANIC_POLYMORPH) | (1ULL << MECHANIC_BANISH) | (1ULL << MECHANIC_SHACKLE) | (1ULL << MECHANIC_HORROR) | (1ULL << MECHANIC_SAPPED)
            | (1ULL << MECHANIC_TURN);
        if (si->GetAllEffectsMechanicMask() & ccMech)
            return true;
        for (uint8 i = EFFECT_0; i <= EFFECT_2; ++i)
            switch (si->Effects[i].ApplyAuraName)
            {
                case SPELL_AURA_MOD_STUN: case SPELL_AURA_MOD_ROOT: case SPELL_AURA_MOD_FEAR: case SPELL_AURA_MOD_CONFUSE:
                case SPELL_AURA_MOD_SILENCE: case SPELL_AURA_MOD_PACIFY_SILENCE: case SPELL_AURA_MOD_CHARM: case SPELL_AURA_MOD_POSSESS:
                    return true;
                default: break;
            }
        return false;
    }

    bool IsFriendlyCleanseSpell(SpellInfo const* si)
    {
        if (si->HasEffect(SPELL_EFFECT_DISPEL) || si->HasEffect(SPELL_EFFECT_STEAL_BENEFICIAL_BUFF))
            return true;
        char const* n = si->SpellName[0];
        return n && (!strcmp(n, "Abolish Poison") || !strcmp(n, "Abolish Disease"));
    }

    bool KitPurgeOk(Player* bot, Aura const* a)
    {
        if (!(cfg.on && cfg.dispel))
            return true;
        bool named = PURGE_ALWAYS.count(a->GetId()) != 0;
        if (!named && bot->getClass() == CLASS_MAGE)
            return false;
        std::lock_guard l(dispelLock);
        auto it = lastPurge.find(bot->GetGUID().GetRawValue());
        if (named)   // named once per 6 s per bot (the dispel takes a random buff)
            return it == lastPurge.end() || NowMs() - it->second >= PURGE_NAMED_CD_MS;
        return it == lastPurge.end() || NowMs() - it->second >= PURGE_OTHER_CD_MS;
    }
}

namespace Amdwow::BotPvp
{
    // false: use playerbots' stock rules (switch off)
    bool DispelRulesOn() { return cfg.on && cfg.dispel; }

    // friendly: true when this negative aura is crowd control (cleanse at once)
    bool CleanseAtOnce(Player* bot, SpellInfo const* si)
    {
        if (!IsCleanseCc(si))
            return false;
        std::lock_guard l(dispelLock);
        ++cleansesCc;   // evaluations, not casts
        (void)bot;
        return true;
    }

    // friendly, no CC among the dispellable auras: may the bot cleanse the rest (DoTs, slows, curses) now?
    bool CleanseDotAllowed(Player* bot, Unit* target)
    {
        if (bot->getClass() == CLASS_PALADIN && bot->GetMostPointsTalentTree() == 2 && target == bot && bot->GetHealthPct() > 50.f
            && !bot->HasAuraType(SPELL_AURA_MOD_ROOT))
            if (Unit* v = bot->GetVictim(); v && v->IsPlayer() && bot->IsWithinMeleeRange(v))
            {
                Hit(bot, R_RET_ATTACK_FIRST);
                return false;
            }
        uint64 now = NowMs(), key = bot->GetGUID().GetRawValue();
        std::lock_guard l(dispelLock);
        uint64 last = lastCleanse.count(key) ? lastCleanse[key] : 0;
        // under 50 % the DoTs may go at once, but not back to back: Holy paladins would spend their casts on Cleanse
        // instead of Flash of Light because a low target lets every cleanse through. At least 2.5 s between cleanses.
        if (target && target->GetHealthPct() < 50.f && PlayerbotAI::IsHeal(bot))   // healers only
            return !last || now - last >= 4000;   // 4 s
        if (!last || now - last >= (PlayerbotAI::IsHeal(bot) ? CLEANSE_CD_MS : CLEANSE_CD_DPS_MS))
            return true;
        if (lastHeldCount[key] != last)   // count each held 5 s window once, not every check
        {
            lastHeldCount[key] = last;
            ++cleansesHeld;
            Cov(bot, "dispel", "cleanse held (8 s DoT cooldown)");
        }
        return false;
    }

    // enemy: may the bot purge this beneficial aura?
    bool PurgeAllowed(Player* bot, Aura const* aura)
    {
        SpellInfo const* si = aura->GetSpellInfo();
        uint64 now = NowMs(), key = bot->GetGUID().GetRawValue();
        bool named = PURGE_ALWAYS.count(si->Id) != 0;
        bool ok = named || (aura->GetMaxDuration() > 0 && aura->GetMaxDuration() <= PURGE_CAP_MS && !FixedItemBuff(si));
        std::lock_guard l(dispelLock);
        // GCD share: mages Spellsteal only buffs on the named list; everybody
        // else purges an unnamed short buff at most once per 12 s
        char const* why = nullptr;
        if (ok && !named && bot->getClass() == CLASS_MAGE)
            ok = false, why = "spellsteal skipped (not on the list)";
        else if (ok && !named && lastPurge.count(key) && now - lastPurge[key] < PURGE_OTHER_CD_MS)
            ok = false, why = "purge held (12 s, not on the list)";
        // Spellsteal / Dispel Magic / Purge take a RANDOM buff in 3.3.5, so a named buff among raid buffs keeps the trigger on and
        // mages spend many casts on it. Named: once per 6 s per bot.
        else if (ok && named && lastPurge.count(key) && now - lastPurge[key] < PURGE_NAMED_CD_MS)
            ok = false, why = "purge held (6 s, named)";
        if (why)
        {
            uint64& c = lastPurgeCount[{ key, si->Id ^ 0x80000000u }];
            if (now - c >= 10000)
            {
                c = now;
                ++purgesHeld;
                Cov(bot, "dispel", why);
            }
            return false;
        }
        uint64& counted = lastPurgeCount[{ key, si->Id }];
        if (now - counted >= 10000)   // count once per bot and aura every 10 s, not every check
        {
            counted = now;
            if (!ok)
            {
                ++purgesCapped;
                Cov(bot, "dispel", Acore::StringFormat("purge skipped (over 2 min): {}", si->SpellName[0]));
            }
            else if (named && (aura->GetMaxDuration() <= 0 || aura->GetMaxDuration() > PURGE_CAP_MS))
            {
                ++purgesNamed;
                Cov(bot, "dispel", Acore::StringFormat("purge allowed by name: {}", si->SpellName[0]));
            }
        }
        if (lastPurgeCount.size() > 20000)
            lastPurgeCount.clear();
        return ok;
    }

    void NoteCleanseCast(Player* bot, Spell* spell)
    {
        SpellInfo const* si = spell->GetSpellInfo();
        if (!IsFriendlyCleanseSpell(si))
            return;
        Unit* t = spell->m_targets.GetUnitTarget();
        if (t && t != bot && !bot->IsFriendlyTo(t))
        {
            // Dispel Magic / Purge / Spellsteal on an enemy is a purge (starts the 12 s window for unnamed buffs)
            std::lock_guard l(dispelLock);
            lastPurge[bot->GetGUID().GetRawValue()] = NowMs();
            ++purgesDone;
            if (lastPurge.size() > 5000)
                lastPurge.clear();
            return;
        }
        std::lock_guard l(dispelLock);
        lastCleanse[bot->GetGUID().GetRawValue()] = NowMs();
        ++cleansesDone;
        if (lastCleanse.size() > 5000)
            lastCleanse.clear(), lastHeldCount.clear();
    }

    // for the playerbots patch (UseTrinketAction): 0 none, 1 burst, 2 defensive
    uint8 GearUseKindOf(uint32 spellId) { return GearUseKind(sSpellMgr->GetSpellInfo(spellId)); }

    std::atomic<uint32> concussiveSkips{ 0 };
    bool ConcussiveAllowed(Player* bot, Unit* target)
    {
        if (bot && (bot->duel || bot->GetCombatManager().HasPvPCombat()) && target && target->IsPlayer()
            && (Snared(target) || SnareImmune(bot, target) || target->HasAura(48707)))
        {
            ++concussiveSkips;
            return false;
        }
        return true;
    }
    uint32 ConcussiveSkips() { return concussiveSkips.load(); }

    std::atomic<uint32> wingClipSkips{ 0 }, hunterMeleeSkips{ 0 };
    bool HunterSnareImmune(Player const* bot, Unit* t) { return SnareImmune(bot, t); }
    bool WingClipAllowed(Player* bot, Unit* target)
    {
        if (!bot || !target || !target->IsPlayer())
            return true;
        if (Snared(target) || Controlled(target) || HunterSnareImmune(bot, target))
        {
            ++wingClipSkips;
            return false;
        }
        if (cfg.hunterKite && ClipLocked(bot))
            return false;
        return true;
    }
    bool HunterMeleeAllowed(Player* bot, Unit* target)
    {
        if (!bot || !target || !target->IsPlayer())
            return true;
        bool stuck = bot->HasAuraType(SPELL_AURA_MOD_ROOT)                          // rooted: cannot walk off
            || (!Controlled(target) && target->GetSpeed(MOVE_RUN) >= bot->GetSpeed(MOVE_RUN) * 0.95f   // it keeps up (hunter slowed, Sprint,
                && (Snared(target) || HunterSnareImmune(bot, target)))                       // Dash ...) although its slow is on / cannot stick
            || (Snared(bot) && !Snared(target) && !Controlled(target));                // slowed while it is not (Wing Clip goes first)
        if (!stuck && cfg.hunterKite && bot->IsWithinMeleeRange(target) && !HunterCanOutrun(bot, target))
            stuck = true;
        if (!stuck)
            ++hunterMeleeSkips;
        return stuck;
    }
    std::string HunterMeleeStats()
    {
        return Acore::StringFormat("Wing Clip skipped on a slowed/held player {}, melee strikes skipped (could get away) {}\n"
            "Wing Clip on players: cast by dead zone {}, kit {}, other/stock {}; target already slowed {}; slow landed {} (rest = dodge/parry/miss/immune); "
            "slow ran its full time {}, ended early: default {}, cancel {}, dispel {}, death {}, other {}\n"
            "kiting: Wing Clip held by the shared lock {}, Master's Call {}, freezes after Scatter {} (walked to range {}, opened from range {}; Scatter first {}, scattered but DoT on it {}, Frost Trap saved {}; waited for the global cooldown {}, DoT casts held {}, cast time shots held {}; stopped to shoot at range {}, instants by the kiting code {}, Auto Shot switched on {}, no walk-off (cannot outrun) {}, stood its ground {}, escapes held (not arrived / too soon) {}, stock escapes held {}, stock flee held {}; Disengage held (would leave the duel area) {}, rogue poisons put on out of combat {}, poison casts held in PvP {}, Polymorph/Fear held (own DoT on the target) {}, Hot Streak Pyroblasts {}, Fire Blasts {}, Ice Lances and Deep Freezes on the move {}, crowd control allowance raised {} (setting {} %), warlock demons summoned out of combat {}), "
            "Concussive on a closing melee {}, no walk-off from an unslowed melee {}",
            wingClipSkips.load(), hunterMeleeSkips.load(), clipCast[0].load(), clipCast[1].load(), clipCast[2].load(), clipOnSlowed.load(),
            clipLanded.load(), clipExpired.load(), clipEarly[AURA_REMOVE_BY_DEFAULT].load(), clipEarly[AURA_REMOVE_BY_CANCEL].load(),
            clipEarly[AURA_REMOVE_BY_ENEMY_SPELL].load(), clipEarly[AURA_REMOVE_BY_DEATH].load(), clipEarly[7].load(),
            clipLockSkips.load(), kiteMastersCall.load(), kiteFreezes.load(), kiteFreezeHolds.load(), kiteFreezeOpens.load(), kiteScatterFirst.load(), kiteFreezeDot.load(), kiteTrapSaved.load(), kiteFreezeWait.load(), kiteDotHeld.load(), kiteCastHeld.load(), kiteStopAtRange.load(), kiteStutter.load(), kiteAutoShot.load(), kiteNoOutrun.load(), kiteStandFight.load(), kiteEscapeHeld.load(), kiteStockEscapeHeld.load(), kiteFleeHeld.load(), kiteDisengageArea.load(), poisonsApplied.load(), poisonsHeld.load(), ccOwnDotHeld.load(), mageHotStreak.load(), mageFireBlast.load(), mageShatterMoving.load(), ccAllowanceSet.load(), cfg.ccBreakPct, demonsSummoned.load(), kiteConcussive.load(),
            kiteNoWalkUnslowed.load());
    }
    void NoteWingClipCast(Player* bot, Spell* spell)
    {
        Unit* t = spell->m_targets.GetUnitTarget();
        if (!t || !t->IsPlayer())
            return;
        uint8 path = clipPath > 2 ? 2 : clipPath;
        ++clipCast[path];
        if (cfg.hunterKite)
        {
            std::lock_guard l(clipLockMx);
            clipLockUntil[bot->GetGUID().GetRawValue()] = NowMsK() + cfg.clipLockMs;
        }
        bool slowed = Snared(t);
        if (slowed)
            ++clipOnSlowed;
        if (clipLogged.fetch_add(1) < 300)
        {
            Aura const* old = t->GetAura(SPELL_WING_CLIP);
            LOG_INFO("module", "AMDWoW wingclip: {} -> {} (class {}) path {} target slowed {} (own old clip {} ms left) speed {:.2f}/{:.2f}",
                     bot->GetName(), t->GetName(), uint32(t->getClass()), path == 0 ? "deadzone" : path == 1 ? "kit" : "other",
                     slowed ? "YES" : "no", old ? old->GetDuration() : -1, t->GetSpeed(MOVE_RUN), bot->GetSpeed(MOVE_RUN));
        }
    }
    void NoteWingClipAura(Unit* u, bool applied, AuraRemoveMode mode, int32 left)
    {
        if (!u || !u->IsPlayer())
            return;
        if (applied) { ++clipLanded; return; }
        if (mode == AURA_REMOVE_BY_EXPIRE || left <= 0) { ++clipExpired; return; }
        uint8 m = (mode == AURA_REMOVE_BY_DEFAULT || mode == AURA_REMOVE_BY_CANCEL || mode == AURA_REMOVE_BY_ENEMY_SPELL || mode == AURA_REMOVE_BY_DEATH) ? uint8(mode) : 7;
        ++clipEarly[m];
        if (clipLogged.fetch_add(1) < 300)
            LOG_INFO("module", "AMDWoW wingclip: slow on {} (class {}, form {}) ended early, mode {}, {} ms left", u->GetName(), uint32(u->getClass()),
                     uint32(u->ToPlayer()->GetShapeshiftForm()), uint32(mode), left);
    }

    std::string ScopeStats()
    {
        std::string out = Acore::StringFormat("scope {} (botpvp_scope; 0 duel-only rules stay in duels, 1 against players everywhere); "
            "walk-offs kept near the duel flag {}; rule: duel / arena / battleground / world", cfg.scope, kiteWalkNearFlag.load());
        for (uint16 r = 0; r < R_N; ++r)
            out += Acore::StringFormat("\n  {}: {} / {} / {} / {}", RULE_NAMES[r], ruleHits[r][CX_DUEL].load(), ruleHits[r][CX_ARENA].load(),
                                       ruleHits[r][CX_BG].load(), ruleHits[r][CX_WORLD].load());
        char const* const FL[4] = { "PvP deaths (killed by a player, any length)", "  of those: fight under 3 s", "  of those: fight under 10 s",
                                    "  of those: the victim made no cast between the first hit and dying" };
        out += "\n6z45 fight length, deaths by a player; arena / battleground / world";
        for (int i = 0; i < 4; ++i)
            out += Acore::StringFormat("\n  {}: {} / {} / {}", FL[i], fightDeaths[CX_ARENA][i].load(), fightDeaths[CX_BG][i].load(), fightDeaths[CX_WORLD][i].load());
        return out;
    }

    std::string DispelStats()
    {
        std::lock_guard l(dispelLock);
        return Acore::StringFormat("dispel rules {}: friendly cleanse casts {}, CC cleanse checks {}, DoT cleanses held by the 5/10 s cooldown {}, "
            "enemy purge casts {}, purges skipped by the 2 min cap {}, long buffs purged by name {}, purges held (mage list / 12 s) {}",
            DispelRulesOn() ? "on" : "off", cleansesDone, cleansesCc, cleansesHeld, purgesDone, purgesCapped, purgesNamed, purgesHeld);
    }
}

// coverage counters: proc uses and DoT refreshes of the caster specs (Fire, Affliction, Balance, Shadow), `.botpvp cov proc` / `.botpvp cov dot`
namespace
{
    constexpr uint32 AURA_HOT_STREAK = 48108, AURA_SHADOW_TRANCE = 17941, AURA_ECLIPSE_SOLAR = 48517, AURA_ECLIPSE_LUNAR = 48518;

    void NoteCasterUse(Player* bot, Spell* spell)
    {
        SpellInfo const* si = spell->GetSpellInfo();
        char const* n = si->SpellName[0];
        if (!n)
            return;
        std::string name = n;
        if (name == "Pyroblast")
            Cov(bot, "proc", bot->HasAura(AURA_HOT_STREAK) ? "Pyroblast with Hot Streak" : "Pyroblast hard cast");
        else if (name == "Shadow Bolt" && bot->getClass() == CLASS_WARLOCK)
            Cov(bot, "proc", bot->HasAura(AURA_SHADOW_TRANCE) ? "Shadow Bolt with Shadow Trance" : "Shadow Bolt");
        else if (name == "Wrath")
            Cov(bot, "proc", bot->HasAura(AURA_ECLIPSE_SOLAR) ? "Wrath in Eclipse (Solar)" : bot->HasAura(AURA_ECLIPSE_LUNAR) ? "Wrath in Eclipse (Lunar, wrong)" : "Wrath outside Eclipse");
        else if (name == "Starfire")
            Cov(bot, "proc", bot->HasAura(AURA_ECLIPSE_LUNAR) ? "Starfire in Eclipse (Lunar)" : bot->HasAura(AURA_ECLIPSE_SOLAR) ? "Starfire in Eclipse (Solar, wrong)" : "Starfire outside Eclipse");
        // DoT refresh: a periodic damage spell cast on a target that still has it from this bot
        bool dot = false;
        for (uint8 i = EFFECT_0; i <= EFFECT_2; ++i)
            if (si->Effects[i].ApplyAuraName == SPELL_AURA_PERIODIC_DAMAGE || si->Effects[i].ApplyAuraName == SPELL_AURA_PERIODIC_LEECH)
                dot = true;
        Unit* t = spell->m_targets.GetUnitTarget();
        if (!dot || !t || t == bot)
            return;
        Aura const* a = t->GetAura(si->Id, bot->GetGUID());
        if (!a)
            for (auto const& [id, app] : t->GetAppliedAuras())
                if (app->GetBase()->GetCasterGUID() == bot->GetGUID() && app->GetBase()->GetSpellInfo()->IsRankOf(si))
                {
                    a = app->GetBase();
                    break;
                }
        if (!a)
            Cov(bot, "dot", name + ": applied");
        else
            Cov(bot, "dot", name + (a->GetDuration() > 3000 ? ": refreshed early (>3 s left)" : ": refreshed in time (<=3 s left)"));
    }
}

class amdwow_botpvp_player : public PlayerScript
{
public:
    amdwow_botpvp_player() : PlayerScript("amdwow_botpvp_player", { PLAYERHOOK_ON_SPELL_CAST, PLAYERHOOK_CAN_PLAYER_USE_PRIVATE_CHAT,
        PLAYERHOOK_CAN_PLAYER_USE_GROUP_CHAT }) { }

    // a master's whisper or party line to his bots is an order: botpvp leaves those bots alone for a moment (RecordCommand)
    bool OnPlayerCanUseChat(Player* player, uint32 /*type*/, uint32 /*lang*/, std::string& msg, Player* receiver) override
    {
        if (player && receiver && !msg.empty())
            RecordCommand(player, receiver, msg);
        return true;
    }

    bool OnPlayerCanUseChat(Player* player, uint32 /*type*/, uint32 /*lang*/, std::string& msg, Group* group) override
    {
        if (!player || !group || msg.empty())
            return true;
        for (GroupReference* r = group->GetFirstMember(); r; r = r->next())
            if (Player* m = r->GetSource(); m && m != player)
                RecordCommand(player, m, msg);
        return true;
    }

    void OnPlayerSpellCast(Player* player, Spell* spell, bool /*skipCheck*/) override
    {
        if (!player || !spell || spell->IsTriggered())
            return;
        FightLenCast(player);
        uint32 const first = spell->GetSpellInfo()->GetFirstRankSpell()->Id;
        if (IsLeap(first))
            Leapt(player);
        if (first == 116)
            NoteFrostbolt(player);
        if (spell->GetSpellInfo()->Id == SPELL_WING_CLIP && player->getClass() == CLASS_HUNTER)
            Amdwow::BotPvp::NoteWingClipCast(player, spell);
        if (TacticBot(player))   // party bots too
        {
            Amdwow::BotPvp::NoteCleanseCast(player, spell);
            OwnCcLeaves(player, spell);
            if (player->duel || !player->GetCombatManager().GetPvPCombatRefs().empty())
            {
                NoteCasterUse(player, spell);
                SpellInfo const* si = spell->GetSpellInfo();
                if (si->SpellFamilyName == SPELLFAMILY_MAGE && si->HasAura(SPELL_AURA_MANA_SHIELD))
                    player->GetSpellHistory()->AddCooldown(si->Id, 0, std::chrono::milliseconds(10 * IN_MILLISECONDS));
            }
        }
        // coverage: every spell a bot chooses in a duel or in PvP combat, per class and spec
        if (TacticBot(player) && (player->duel || !player->GetCombatManager().GetPvPCombatRefs().empty())
            && player->HasSpell(spell->GetSpellInfo()->Id))
            Cov(player, player->duel ? "cast-duel" : "cast-pvp", spell->GetSpellInfo()->SpellName[0]);
        if (!watchBot || player->GetGUID() != watchBot)
            return;   // procs (Fury of the Five Flights, poisons...) are triggered: not the bot's choices
        // procs would flood the log (alternating Fury of the Five Flights, Combat Potency, poisons...). Only spells
        // the bot knows (its spellbook) or an item it used on purpose (on-use spell of the item) count as its choices.
        uint32 id = spell->GetSpellInfo()->Id;
        bool chosen = player->HasSpell(id);
        if (!chosen && spell->m_CastItem)
            for (auto const& is : spell->m_CastItem->GetTemplate()->Spells)
                if (uint32(is.SpellId) == id && is.SpellTrigger == ITEM_SPELLTRIGGER_ON_USE)
                    chosen = true;
        if (!chosen)
            return;
        static uint32 lastId = 0;
        static uint64 lastAt = 0;
        uint64 now = NowMs();
        if (spell->GetSpellInfo()->Id == lastId && now - lastAt < 2000)
            return;   // procs/trinkets repeating every tick
        lastId = spell->GetSpellInfo()->Id;
        lastAt = now;
        Unit* t = spell->m_targets.GetUnitTarget();
        Note(player, Acore::StringFormat("cast {}{}", spell->GetSpellInfo()->SpellName[0], t ? Acore::StringFormat(" on {}", t->GetName()) : ""));
    }
};

// a bot dying in a duel should not happen (duels stop at 1 hp): the last hits it took are logged
namespace
{
    struct LastHit { std::string who; uint32 spell = 0; uint32 dmg = 0; uint64 at = 0; bool duel = false; bool blocked = false; std::string src; };
    std::mutex hitLock;
    std::unordered_map<uint64, std::deque<LastHit>> lastHits;

    // the spell that is dealing the hit right now (set by the damage-calculation hooks on the same thread, read by OnDamage in the
    // same call). The attacker's current generic spell alone misses delayed projectiles (Auto Shot, bolts in flight) and
    // triggered spells, which would show as "spell 0".
    struct HitSrc { uint64 attacker = 0, victim = 0, at = 0; uint32 spell = 0; char const* kind = ""; };
    thread_local HitSrc hitSrc;
    void SetHitSrc(Unit* attacker, Unit* victim, uint32 spell, char const* kind)
    {
        hitSrc.attacker = attacker ? attacker->GetGUID().GetRawValue() : 0;
        hitSrc.victim = victim ? victim->GetGUID().GetRawValue() : 0;
        hitSrc.spell = spell;
        hitSrc.kind = kind;
        hitSrc.at = NowMs();
    }

    // post-duel guard (a hunter's Kill Shot can end the duel at 1 hp, then a delayed hit with no current spell
    // kills the loser a moment later). For 2 s after a duel ends, damage from the former opponent (or its pets/totems) to the other duelist
    // is dropped. Switch: botpvp_duel_guard.
    struct DuelGuard { uint64 opp = 0, until = 0; };
    std::unordered_map<uint64, DuelGuard> duelGuards;   // under hitLock
    uint64 blockedPostDuel = 0;
    uint64 BlockedPostDuel() { std::lock_guard l(hitLock); return blockedPostDuel; }
}

static std::mutex stingLock;
static std::unordered_map<uint32, std::unordered_map<uint64, uint64>> stingDispelled;   // bot guid low -> target -> end of the dispelled sting

// An enemy took the hunter's Serpent Sting off early: not put back before the time it would have run anyway.
static void StingDispelled(Unit* unit, Aura* aura, AuraRemoveMode mode)
{
    if (mode != AURA_REMOVE_BY_ENEMY_SPELL || !unit || !aura || aura->GetSpellInfo()->GetFirstRankSpell()->Id != 1978 || aura->GetDuration() <= 0)
        return;
    std::lock_guard l(stingLock);
    stingDispelled[aura->GetCasterGUID().GetCounter()][unit->GetGUID().GetRawValue()] = uint64(GameTime::GetGameTimeMS().count()) + uint64(aura->GetDuration());
}

// Marksmanship: Chimera Shot comes off its cooldown within one global cooldown and can be used on this target.
static bool ChimeraDue(Player* bot, Unit* t)
{
    uint32 const id = KnownRank(bot, 53209);
    if (!id || !t || bot->GetDistance(t) > 35.f || !bot->IsWithinLOSInMap(t))
        return false;
    uint32 const left = CdLeft(bot, id);
    return left > 0 && left <= 500;
}

// Steady Shot could be cast now (a probe without the side effects of the interrupt hold): standing, in range, no melee near, no interrupt ready.
static bool SteadyOpen(Player* bot, Unit* t)
{
    uint32 const steady = KnownRank(bot, 56641);
    if (!steady || !t || bot->isMoving())
        return false;
    float const d = bot->GetDistance(t);
    if (d < 5.f || d > 35.f || !bot->IsWithinLOSInMap(t))
        return false;
    uint32 meleeOnMe = 0;
    if (Player* m = HunterMeleeFoe(bot, &meleeOnMe); m && bot->GetDistance(m) < 20.f)
        return false;
    SpellInfo const* si = sSpellMgr->GetSpellInfo(steady);
    return !JukeWouldHold(bot, si, t) && !IntoDefense(bot, si, t);   // under Hand of Protection the sting and Arcane Shot still work
}

// The hold of a hunter's shot that is worth less than another button now. true: held.
static bool HunterButtonHeld(Player* bot, uint32 first, Unit* t)
{
    if (!t || !t->IsPlayer() || (first != 1978 && first != 3044 && first != 19434 && first != 56641 && first != 1130 && first != 3674))
        return false;
    if (uint32 const aimed = KnownRank(bot, 19434); (first == 1978 || first == 1130 || first == 3674) && aimed && !KnownRank(bot, 53209) && CdLeft(bot, aimed) == 0
        && !bot->IsNonMeleeSpellCast(false, false, true) && bot->GetDistance(t) >= 5.f && bot->GetDistance(t) <= 35.f && bot->IsWithinLOSInMap(t)
        && (first == 3674 || (t->getClass() != CLASS_ROGUE && t->getClass() != CLASS_DRUID)))
    {
        Hit(bot, R_HUNT_STING_HELD);
        return true;
    }
    if (first == 3674)
        return false;
    if (ChimeraDue(bot, t))
    {
        Hit(bot, R_HUNT_CHIM_WAIT);
        return true;
    }
    if (first == 3044 && SteadyOpen(bot, t))   // measured: Arcane 0.35 (BM) and 0.55 (MM) of the same hunter's Steady Shot
    {
        Hit(bot, R_HUNT_ARCANE_STAND);
        return true;
    }
    if (first != 1978)
        return false;
    bool dispelled = t->HasAura(2893);   // Abolish Poison: takes the sting off within 3 s
    {
        std::lock_guard l(stingLock);
        auto it = stingDispelled.find(bot->GetGUID().GetCounter());
        if (it != stingDispelled.end())
            if (auto at = it->second.find(t->GetGUID().GetRawValue()); at != it->second.end())
                dispelled = dispelled || uint64(GameTime::GetGameTimeMS().count()) < at->second;
    }
    // worth more than a Steady Shot: against rogues and druids (no stealth), and with Chimera Shot (refresh and bonus damage)
    uint8 const cls = t->ToPlayer()->getClass();
    bool const steady = SteadyOpen(bot, t);
    // a sting into a dispel is held only while there is something else to press (Steady Shot, or Arcane Shot off cooldown)
    uint32 const arcane = KnownRank(bot, 53301) ? 0 : KnownRank(bot, 3044);
    bool const other = steady || (arcane && CdLeft(bot, arcane) == 0);
    bool steadyFirst = steady && cls != CLASS_ROGUE && cls != CLASS_DRUID && !KnownRank(bot, 53209);
    if (steadyFirst && KnownRank(bot, 53301))
        steadyFirst = Judges(bot, CH_STING, 55 - int32(t->GetHealthPct()));   // -45 at full health, +35 at 20 %
    if ((dispelled && other) || steadyFirst)
    {
        Hit(bot, R_HUNT_STING_HELD);
        return true;
    }
    return false;
}

class amdwow_botpvp_unit : public UnitScript
{
public:
    amdwow_botpvp_unit() : UnitScript("amdwow_botpvp_unit", true, { UNITHOOK_ON_DAMAGE, UNITHOOK_MODIFY_SPELL_DAMAGE_TAKEN,
        UNITHOOK_MODIFY_PERIODIC_DAMAGE_AURAS_TICK, UNITHOOK_MODIFY_MELEE_DAMAGE, UNITHOOK_ON_AURA_APPLY, UNITHOOK_ON_AURA_REMOVE,
        UNITHOOK_ON_BEFORE_ROLL_MELEE_OUTCOME_AGAINST }) { }

    void OnBeforeRollMeleeOutcomeAgainst(Unit const* attacker, Unit const* victim, WeaponAttackType /*attType*/, int32& /*attackerMaxSkill*/,
        int32& /*victimMaxSkill*/, int32& /*attackerWeaponSkill*/, int32& /*victimDefenseSkill*/, int32& /*crit*/, int32& /*miss*/,
        int32& /*dodge*/, int32& /*parry*/, int32& /*block*/) override
    {
        AvoidRoll(attacker, victim);
    }

    void OnAuraApply(Unit* unit, Aura* aura) override
    {
        if (aura && aura->GetId() == SPELL_WING_CLIP)
            Amdwow::BotPvp::NoteWingClipAura(unit, true, AURA_REMOVE_NONE, 0);
        CcBreakAllowance(unit, aura);
        OwnCcLanded(unit, aura);
    }
    void OnAuraRemove(Unit* unit, AuraApplication* aurApp, AuraRemoveMode mode) override
    {
        // the bot's own CC aura gone (broken, ended, dispelled, duel over): the pet comes back at once (Pass watch is the safety net)
        if (aurApp)
            OwnCcPetOff(unit, aurApp->GetBase());
        if (aurApp)
            StingDispelled(unit, aurApp->GetBase(), mode);
        if (aurApp && unit->IsPlayer() && !Cloaked(unit)
            && (aurApp->GetBase()->GetSpellInfo()->HasAura(SPELL_AURA_MOD_STEALTH) || aurApp->GetBase()->GetSpellInfo()->HasAura(SPELL_AURA_MOD_INVISIBILITY)))
            Unhidden(unit);
        if (aurApp && aurApp->GetBase()->GetId() == SPELL_WING_CLIP)
            Amdwow::BotPvp::NoteWingClipAura(unit, false, mode, aurApp->GetBase()->GetDuration());
    }

    void ModifySpellDamageTaken(Unit* target, Unit* attacker, int32& /*damage*/, SpellInfo const* spellInfo) override
    {
        if (target && target->IsPlayer())
            SetHitSrc(attacker, target, spellInfo ? spellInfo->Id : 0, "spell");
    }

    void ModifyPeriodicDamageAurasTick(Unit* target, Unit* attacker, uint32& /*damage*/, SpellInfo const* spellInfo) override
    {
        if (Amdwow::IsHealTickSpell(spellInfo))   // the core runs this hook for heal ticks too; a HoT is not a hit
            return;
        if (target && target->IsPlayer())
            SetHitSrc(attacker, target, spellInfo ? spellInfo->Id : 0, "dot");
    }

    void ModifyMeleeDamage(Unit* target, Unit* attacker, uint32& /*damage*/) override
    {
        if (target && target->IsPlayer())
            SetHitSrc(attacker, target, 0, "melee");
        if (target && target->IsPlayer() && attacker && attacker->IsPlayer() && target != attacker)
        {
            std::lock_guard l(meleeHitLock);
            lastMeleeHitAt[target->GetGUID().GetRawValue()] = NowMs();
            if (lastMeleeHitAt.size() > 4000)
                lastMeleeHitAt.clear();
        }
    }

    void OnDamage(Unit* attacker, Unit* victim, uint32& damage) override
    {
        Player* v = victim ? victim->ToPlayer() : nullptr;
        if (!v || !damage)
            return;
        FightLenHit(v, attacker);
        MageFightDamage(attacker, v, damage);
        AvoidLanded(attacker, v);
        std::string src;
        uint32 srcSpell = 0;
        if (hitSrc.victim == v->GetGUID().GetRawValue() && attacker && hitSrc.attacker == attacker->GetGUID().GetRawValue()
            && NowMs() - hitSrc.at <= 1)
        {
            srcSpell = hitSrc.spell;
            src = srcSpell ? Acore::StringFormat("{} {}", hitSrc.kind, srcSpell) : hitSrc.kind;
        }
        if (!src.empty())
            AmdwowBotVerifyDmgSrc(attacker, v, src.c_str());   // developer logger: the spell id behind the damage line
        hitSrc = HitSrc();
        // post-duel guard: any player (bots and real players alike)
        if (cfg.duelGuard && attacker && attacker != v && !v->duel)
        {
            uint64 const vk = v->GetGUID().GetRawValue();
            bool block = false;
            {
                std::lock_guard l(hitLock);
                auto g = duelGuards.find(vk);
                if (g != duelGuards.end())
                {
                    if (NowMs() > g->second.until)
                        duelGuards.erase(g);
                    else if (attacker->GetGUID().GetRawValue() == g->second.opp || attacker->GetCharmerOrOwnerGUID().GetRawValue() == g->second.opp)
                        block = true;
                }
            }
            if (block)
            {
                LastHit h;
                h.who = Acore::StringFormat("{} (former opponent{})", attacker->GetName(), attacker->IsPlayer() ? "" : "'s pet/totem");
                h.dmg = damage;
                h.at = NowMs();
                h.blocked = true;
                h.src = src.empty() ? "no spell (Auto Shot/melee path)" : src;
                LOG_INFO("module", "AMDWoW botpvp: blocked post-duel hit {} -> {}: {} ({})", attacker->GetName(), v->GetName(), damage, h.src);
                if (IsRandomBotPlayer(v))
                    Cov(v, "issue", "blocked post-duel hit");
                damage = 0;
                std::lock_guard l(hitLock);
                ++blockedPostDuel;
                auto& d = lastHits[vk];
                d.push_back(h);
                while (d.size() > 5)
                    d.pop_front();
                return;
            }
        }
        if (!IsRandomBotPlayer(v))
            return;
        if (!v->duel)
        {
            // many "duel deaths" come some seconds after the duel ended; keep recording a while after it (40 s)
            std::lock_guard l(hitLock);
            auto it = lastHits.find(v->GetGUID().GetRawValue());
            if (it == lastHits.end() || it->second.empty() || NowMs() - it->second.back().at > 40000)
                return;
        }
        LastHit h;
        Unit* opp = v->duel ? v->duel->Opponent : nullptr;
        h.who = attacker ? Acore::StringFormat("{}{}", attacker->GetName(), attacker == v ? " (self/environment)" : opp && attacker == opp ? " (opponent)"
            : attacker->IsPlayer() ? " (other player)" : " (npc/pet/other)") : "none";
        h.dmg = damage;
        h.at = NowMs();
        h.duel = v->duel != nullptr;
        h.src = src;
        if (Spell* sp = attacker ? attacker->GetCurrentSpell(CURRENT_GENERIC_SPELL) : nullptr)
            h.spell = sp->GetSpellInfo()->Id;
        h.who += Acore::StringFormat(" [map {} area {}{}]", v->GetMapId(), v->GetAreaId(),
            attacker && attacker != v && attacker->IsPlayer() && attacker->ToPlayer()->GetTeamId() == v->GetTeamId() ? ", same faction" : "");
        std::lock_guard l(hitLock);
        auto& d = lastHits[v->GetGUID().GetRawValue()];
        d.push_back(h);
        while (d.size() > 5)
            d.pop_front();
        if (lastHits.size() > 2000)
            lastHits.clear();
    }
};

class amdwow_botpvp_countdown : public PlayerScript
{
public:
    amdwow_botpvp_countdown() : PlayerScript("amdwow_botpvp_countdown", { PLAYERHOOK_ON_BEFORE_UPDATE, PLAYERHOOK_ON_DUEL_START,
        PLAYERHOOK_ON_DUEL_END }) { }

    void OnPlayerBeforeUpdate(Player* p, uint32 /*diff*/) override
    {
        if (!p->duel || p->duel->State != DUEL_STATE_COUNTDOWN || !cfg.duelExactCountdown)
            return;
        Player* o = p->duel->Opponent;
        if (!o || !o->duel || o->duel->State != DUEL_STATE_COUNTDOWN)
            return;
        uint64 now = NowMs();
        std::lock_guard l(countdownLock);
        auto [it, fresh] = countdownGoAt.try_emplace(CountdownKey(p, o), now + 3000);
        if (!fresh && now > it->second + 5000)   // left over from a countdown that ended with no hook
            it->second = now + 3000;
        time_t sec = GameTime::GetGameTime().count();
        time_t start = now >= it->second ? sec : sec + 5;   // +5: out of UpdateDuelFlag's reach until the 3000 ms are over
        p->duel->StartTime = start;
        o->duel->StartTime = start;
    }

    void OnPlayerDuelStart(Player* a, Player* b) override { Forget(a, b); }
    void OnPlayerDuelEnd(Player* winner, Player* loser, DuelCompleteType /*type*/) override { Forget(winner, loser); }

private:
    static void Forget(Player* a, Player* b)
    {
        if (!a || !b)
            return;
        std::lock_guard l(countdownLock);
        countdownGoAt.erase(CountdownKey(a, b));
    }
};

class amdwow_botpvp_death : public PlayerScript
{
public:
    amdwow_botpvp_death() : PlayerScript("amdwow_botpvp_death", { PLAYERHOOK_ON_PLAYER_JUST_DIED, PLAYERHOOK_ON_DUEL_END }) { }

    void OnPlayerDuelEnd(Player* winner, Player* loser, DuelCompleteType type) override
    {
        if (!winner || !loser)
            return;
        if (type == DUEL_WON)
            if (PlayerbotAI* ai = GET_PLAYERBOT_AI(loser))
                for (KitSpell const& k : KIT)
                    if (k.cls == loser->getClass() && k.role == K_DEF && !(k.flags & (KF_ANTIFEAR | KF_MAGICDMG)))
                        if (uint32 id = SpellId(ai, k.name); Ready(loser, id) && !loser->HasAura(id))
                            Cov(loser, "issue", Acore::StringFormat("lost a duel with {} ready", k.name));
        if (!cfg.duelGuard)
            return;
        uint64 until = NowMs() + 2000;
        std::lock_guard l(hitLock);
        duelGuards[winner->GetGUID().GetRawValue()] = { loser->GetGUID().GetRawValue(), until };
        duelGuards[loser->GetGUID().GetRawValue()] = { winner->GetGUID().GetRawValue(), until };
        if (duelGuards.size() > 4000)
            duelGuards.clear();
    }

    void OnPlayerJustDied(Player* p) override
    {
        if (!p)
            return;
        FightLenDeath(p);
        std::deque<LastHit> d;
        {
            std::lock_guard l(hitLock);
            auto it = lastHits.find(p->GetGUID().GetRawValue());
            if (it == lastHits.end())
                return;
            d.swap(it->second);
            lastHits.erase(it);
        }
        if (d.empty() || NowMs() - d.back().at > 45000)
            return;
        std::string s;
        for (LastHit const& h : d)
            s += h.blocked ? Acore::StringFormat(" | blocked post-duel hit: {} {} ({}, {} ms ago)", h.who, h.dmg, h.src, NowMs() - h.at)
                : Acore::StringFormat(" | {} hit {} (spell {}{}, {} ms ago{})", h.who, h.dmg, h.spell, h.src.empty() ? "" : ", by " + h.src,
                    NowMs() - h.at, h.duel ? "" : ", after the duel");
        LOG_WARN("module", "AMDWoW botpvp: {} died in or right after a duel (duel {}), last hits{}", p->GetName(), p->duel ? "on" : "over", s);
        Cov(p, "issue", "died in a duel");
    }
};

class amdwow_botpvp_world : public WorldScript
{
public:
    amdwow_botpvp_world() : WorldScript("amdwow_botpvp_world", { WORLDHOOK_ON_STARTUP, WORLDHOOK_ON_UPDATE }) { }

    void OnStartup() override { LoadAll(); }

    void OnUpdate(uint32 diff) override
    {
        unstickTimer += diff;
        if (unstickTimer >= 500)
        {
            unstickTimer = 0;
            UnstickPass();
        }
        timer += diff;
        fastTimer += diff;
        if (timer < 250)
        {
            if (cfg.on && cfg.gcdPacing && fastTimer >= 100)
            {
                fastTimer = 0;
                Pass(true);
            }
            return;
        }
        timer = 0;
        fastTimer = 0;
        if (!cfg.on)
            return;
        Pass();
    }

private:
    uint32 timer = 0;
    uint32 fastTimer = 0;
    uint32 unstickTimer = 0;
};

class amdwow_botpvp_commandscript : public CommandScript
{
public:
    amdwow_botpvp_commandscript() : CommandScript("amdwow_botpvp_commandscript") { }

    ChatCommandTable GetCommands() const override
    {
        static ChatCommandTable sub = {
            { "reload", HandleReload, SEC_GAMEMASTER, Console::Yes },
            { "watch",  HandleWatch,  SEC_ADMINISTRATOR, Console::Yes },
            { "table",  HandleTable,  SEC_ADMINISTRATOR, Console::Yes },
            { "tables", HandleTables, SEC_ADMINISTRATOR, Console::Yes },
            { "log",    HandleLog,    SEC_ADMINISTRATOR, Console::Yes },
            { "cov",    HandleCov,    SEC_ADMINISTRATOR, Console::Yes },
            { "ctx",    HandleCtx,    SEC_ADMINISTRATOR, Console::Yes },
            { "pets",   HandlePets,   SEC_ADMINISTRATOR, Console::Yes },
            { "party",  HandleParty,  SEC_ADMINISTRATOR, Console::Yes },
            { "duel",   HandleDuel,   SEC_ADMINISTRATOR, Console::Yes },
            { "cast",   HandleCast,   SEC_ADMINISTRATOR, Console::Yes },
            { "stuck",  HandleStuck,  SEC_ADMINISTRATOR, Console::Yes },
            { "who",    HandleWho,    SEC_ADMINISTRATOR, Console::Yes },
            { "say",    HandleSay,    SEC_ADMINISTRATOR, Console::Yes },
            { "whisper", HandleWhisper, SEC_ADMINISTRATOR, Console::Yes },
            { "",       HandleStats,  SEC_GAMEMASTER, Console::Yes },
        };
        static ChatCommandTable root = { { "botpvp", sub } };
        return root;
    }

    static bool HandleStats(ChatHandler* handler)
    {
        handler->PSendSysMessage("Bot PvP {}: {} bots tracked. Hunts {} ({} casts, {} reveals); control effects {}: a way out pressed {}; "
            "stealths {}, openers {} ({} given up: {} stealth broken, {} timeout, {} target lost); engage kicks {}; duel starts {}; duel leashes {}; mobility: blinks/disengages {}, walk-offs {}, gap closers {}, melee escapes {}; tactics: bear soaks {}, form kites {}, swiftness heals {}, anti-CC {}, bubble heals {}, Lichborne heals {}, burst defensives {}, Shadowform-drop heals {}, Moonkin-drop heals {}, Demonic Circles placed {}, warlock pets resummoned {}, hunter pets called/revived {}, duel locks {}, duel area spells held {}; focus: switches {} ({} to healers, {} peels), healer CCs {}, teammate saves {}; party bots (6w): yields to the master {}, master's CC held {}.", cfg.on ? "on" : "off", states.size(), hunts, huntCasts,
            huntReveals, ccSeen, breaks, stealths, openers, openerGiveUps, giveUpWhy[0], giveUpWhy[1], giveUpWhy[2], engages, duelStarts, leashes, blinks, kites, gapClosers, meleeEscapes, bearShifts, formKites, swiftHeals, antiCc, bubbleHeals, lichHeals, burstDefs, shadowHeals, moonkinHeals, circlesPlaced, petResummons, hunterPetCalls, duelLocks, duelAoeHeld, focusSwitches, focusHealer, focusPeel, healerCcs, allySaves, yields, partyHolds);
        // how many level-80 random bots can break a stun at all
        uint32 n80 = 0, racial = 0, trinket = 0;
        {
            std::shared_lock lock(*HashMapHolder<Player>::GetLock());
            for (auto const& [guid, p] : ObjectAccessor::GetPlayers())
                if (p && p->IsInWorld() && p->GetLevel() >= 80 && IsRandomBot(p))
                {
                    ++n80;
                    uint32 sp;
                    if (p->HasSpell(SPELL_EMFH) || p->HasSpell(SPELL_WOTF))
                        ++racial;
                    else if (PvpTrinket(p, sp))
                        ++trinket;
                }
        }
        handler->PSendSysMessage("Level-80 bots online {}: {} with a racial break (human/undead), {} with a PvP trinket, {} with neither.",
            n80, racial, trinket, n80 - racial - trinket);
        handler->SendSysMessage(Amdwow::BotPvp::DispelStats());
        handler->PSendSysMessage("on-use items in PvP: burst {}, defensive {}, Healthstones {}", gearUses[1], gearUses[2], healthstoneUses);
        handler->PSendSysMessage("bots moved out of walls/pillars: {}", unstuckCount);
        handler->PSendSysMessage("hunter dead zone: Disengage {}, Wing Clip {}, walk-offs {}, Frost Trap {}, Scatter/Intimidation {}, Deterrence {}; pets sent at the target {}, held off a CC'd target {}; pets given PvP autocast (6y) {}, unspent pet talents spent {}; cat steps behind {}, Shreds {}; hunter turned back to the target (6z) {}, concussive skipped on a slowed duel target (6z) {}",
            hunterDeadZone[0], hunterDeadZone[1], hunterDeadZone[2], hunterDeadZone[3], hunterDeadZone[4], hunterDeadZone[5], petSends, petHolds,
            petAutocastFixed, petTalentsFixed, catBehindMoves, catShreds, hunterFaceBacks, Amdwow::BotPvp::ConcussiveSkips());
        handler->SendSysMessage(Amdwow::BotPvp::HunterMeleeStats());
        handler->SendSysMessage(Amdwow::BotPvp::ScopeStats());
        {
            std::string dry;
            for (auto const& [r, n] : kitDryRejects)
                dry += Acore::StringFormat("{}{}:{}", dry.empty() ? "" : ", ", r, n);
            handler->PSendSysMessage("kit casts skipped by the dry CheckCast (SpellCastResult:count; 67 not ready/GCD, 94 stance, 22/111 Forbearance-like): {}", dry.empty() ? "none" : dry);
            // top 15 (spell, reason) pairs; 67 (cooldown/GCD) is normal and left out
            std::vector<std::pair<uint32, std::pair<uint32, uint32>>> top;
            for (auto const& [key, n] : kitDrySpells)
                if (key.second != SPELL_FAILED_NOT_READY)
                    top.push_back({ n, key });
            std::sort(top.begin(), top.end(), [](auto const& a, auto const& b) { return a.first > b.first; });
            std::string list;
            for (size_t i = 0; i < top.size() && i < 15; ++i)
            {
                SpellInfo const* si = sSpellMgr->GetSpellInfo(top[i].second.first);
                list += Acore::StringFormat("{}{} {} ({}):{}", list.empty() ? "" : ", ", top[i].second.first, si ? si->SpellName[0] : "?", top[i].second.second, top[i].first);
            }
            {
                std::vector<std::pair<uint32, std::string>> bt;
                std::lock_guard<std::mutex> lk(kitBadTargetWhyLock);
                for (auto const& [k, n] : kitBadTargetWhy)
                    bt.push_back({ n, k });
                std::sort(bt.begin(), bt.end(), [](auto const& a, auto const& b) { return a.first > b.first; });
                std::string bl;
                for (size_t i = 0; i < bt.size() && i < 12; ++i)
                    bl += Acore::StringFormat("{}[{}] x{}", bl.empty() ? "" : "; ", bt[i].second, bt[i].first);
                handler->PSendSysMessage("kit BAD_TARGETS by stage (spell: CheckExplicitTarget / CheckTarget results, IsValidAttackTarget, CanSee, target mask): {}", bl.empty() ? "none" : bl);
            }
            handler->PSendSysMessage("top skipped kit spells (id name (reason):count, not-ready left out): {}", list.empty() ? "none" : list);
            handler->PSendSysMessage("kit offensive spells skipped, target not attackable (6p): {}", kitBadTarget);
            {
                std::string pre;
                {
                    std::lock_guard l(kitPreMx);
                    for (auto const& [why, n] : kitPre) pre += Acore::StringFormat("{}{} {}", pre.empty() ? "" : ", ", why, n);
                }
                handler->PSendSysMessage("kit pre-checks (6r): {}; dismounted to fight {}", pre.empty() ? "none" : pre, kitDismounts);
                handler->PSendSysMessage("mounts refused: {}", labMountsBlocked.load());
                handler->PSendSysMessage("stealth sight (6r): bot casts at an unseen enemy blocked {}; stealth hunts {} / reveals {} (search {}, hold-ready {}; area casts {}, hold shields {}); duels started unseen at go {}, duel hunts renewed {}",
                    unseenCastsBlocked.load(), hunts, huntReveals, searchHunts, holdReadies, huntCasts, holdShields, duelGoHunts, duelHuntsRenewed);
            }
        }
        handler->PSendSysMessage("rogue CC windows: gouge casts (pressure) {}, gouge {} (behind+pool), blind vanish {}, pool {}; reopens {}", gougeTries, gougeWindows, blindVanish, blindPool, ccReopens);
        handler->PSendSysMessage("warlock walk-offs held back (checks: not losing, no melee hit in 2 s) {}, DoT put back first {}; ranged walk-offs held for a cast about to finish (6r) {}", warlockWalkOffsSkipped, warlockDotsFirst, castFinishHolds);
        handler->PSendSysMessage("post-duel guard {}: {} hits from a former duel opponent blocked within 2 s of the duel's end",
            cfg.duelGuard ? "on" : "off", BlockedPostDuel());
        return true;
    }

    static bool HandleWho(ChatHandler* handler, std::string name)
    {
        Player* p = ObjectAccessor::FindPlayerByName(name, false);
        if (!p || !p->IsInWorld())
        {
            handler->SendSysMessage("No such player in the world.");
            return true;
        }
        PlayerbotAI* ai = GET_PLAYERBOT_AI(p);
        Unit* v = p->GetVictim();
        Unit* sel = p->GetSelectedUnit();
        Player* m = ai ? ai->GetMaster() : nullptr;
        handler->PSendSysMessage("{} map {} ({:.2f}, {:.2f}, {:.2f}) o{:.2f}, hp {:.0f}%, {}{}{}{}", p->GetName(), p->GetMapId(), p->GetPositionX(),
                                 p->GetPositionY(), p->GetPositionZ(), p->GetOrientation(), p->GetHealthPct(), p->IsAlive() ? "alive" : "dead",
                                 p->IsInCombat() ? ", in combat" : "", p->duel ? ", in a duel" : "", p->IsMounted() ? ", mounted" : "");
        handler->PSendSysMessage("  movement: generator type {}, spline {}, isMoving {}, move flags 0x{:X}, unit state 0x{:X}, run speed {:.1f}{}{}",
                                 uint32(p->GetMotionMaster()->GetCurrentMovementGeneratorType()), p->movespline->Finalized() ? "none" : "running",
                                 p->isMoving() ? "yes" : "no", p->GetUnitMovementFlags(), p->GetUnitState(), p->GetSpeed(MOVE_RUN),
                                 p->HasAuraType(SPELL_AURA_MOD_ROOT) ? ", rooted" : "", p->IsNonMeleeSpellCast(false) ? ", casting" : "");
        if (!p->movespline->Finalized())
        {
            G3D::Vector3 d = p->movespline->FinalDestination();
            handler->PSendSysMessage("  spline ends at ({:.2f}, {:.2f}, {:.2f}), {:.1f} yd away, {} ms left", d.x, d.y, d.z, p->GetExactDist(d.x, d.y, d.z),
                                     p->movespline->timeElapsed());   // despite its name: the time left
        }
        handler->PSendSysMessage("  victim {}, selection {}, master {}{}", v ? v->GetName() : "none", sel ? sel->GetName() : "none",
                                 m ? m->GetName() : "none", m ? Acore::StringFormat(" ({:.1f} yd)", p->GetDistance(m)) : "");
        if (ai)
        {
            std::string c, n;
            for (std::string const& x : ai->GetStrategies(BOT_STATE_COMBAT)) c += x + " ";
            for (std::string const& x : ai->GetStrategies(BOT_STATE_NON_COMBAT)) n += x + " ";
            handler->PSendSysMessage("  state {}, combat strategies: {}", uint32(ai->GetState()), c);
            handler->PSendSysMessage("  non-combat strategies: {}", n);
        }
        return true;
    }

    static bool HandleReload(ChatHandler* handler)
    {
        LoadAll();
        handler->SendSysMessage("Bot PvP settings reloaded.");
        return true;
    }

    static std::string TableLine(Player* a, Player* v, uint32 spellId)
    {
        SpellInfo const* si = sSpellMgr->GetSpellInfo(spellId);
        if (!si)
            return "no such spell";
        WeaponAttackType att = BASE_ATTACK;
        int32 skillDiff = int32(a->GetWeaponSkillValue(att, v)) - int32(v->GetMaxSkillValueForLevel());
        float miss = a->MeleeSpellMissChance(v, att, skillDiff, spellId);
        float resist = float(v->GetMechanicResistChance(si));
        float exp = a->GetExpertiseDodgeOrParryReduction(att);
        float dodge = si->HasAttribute(SPELL_ATTR7_NO_ATTACK_DODGE) ? 0.f
            : std::max(0.f, (v->GetUnitDodgeChance() - skillDiff * 0.04f + a->GetTotalAuraModifierByMiscValue(SPELL_AURA_MOD_COMBAT_RESULT_CHANCE, VICTIMSTATE_DODGE))
                             * a->GetTotalAuraMultiplier(SPELL_AURA_MOD_ENEMY_DODGE) - exp);
        float parry = si->HasAttribute(SPELL_ATTR7_NO_ATTACK_PARRY) ? 0.f : std::max(0.f, v->GetUnitParryChance() - skillDiff * 0.04f - exp);
        float total = std::min(100.f, miss + resist + dodge + parry);
        return Acore::StringFormat("{} ({} {}, VIP{}) -> {} ({} {}, VIP{}) spell {}: skill diff {}, hit rating {} (melee hit {:.1f} %), expertise -{:.1f} %; "
            "miss {:.1f} + resist {:.1f} + dodge {:.1f} (raw {:.1f}) + parry {:.1f} (raw {:.1f}) = AVOIDED {:.1f} % from the front "
            "(from behind vs a player: miss + resist only {:.1f} %)",
            a->GetName(), uint32(a->getClass()), uint32(AiFactory::GetPlayerSpecTab(a)), uint32(Amdwow::Bots::TalentVipLevel(a)),
            v->GetName(), uint32(v->getClass()), uint32(AiFactory::GetPlayerSpecTab(v)), uint32(Amdwow::Bots::TalentVipLevel(v)), spellId,
            skillDiff, a->GetUInt32Value(PLAYER_FIELD_COMBAT_RATING_1 + CR_HIT_MELEE), a->GetRatingBonusValue(CR_HIT_MELEE) + a->GetTotalAuraModifier(SPELL_AURA_MOD_HIT_CHANCE),
            exp, miss, resist, dodge, v->GetUnitDodgeChance(), parry, v->GetUnitParryChance(), total, std::min(100.f, miss + resist));
    }
    static bool HandleTable(ChatHandler* handler, std::string attacker, std::string victim, Optional<uint32> spell)
    {
        Player* a = ObjectAccessor::FindPlayerByName(attacker, false);
        Player* v = ObjectAccessor::FindPlayerByName(victim, false);
        if (!a || !v) { handler->SendSysMessage("both players must be online"); return true; }
        handler->SendSysMessage(TableLine(a, v, spell.value_or(2974)));
        return true;
    }
    // every online level-80 bot hunter tier vs one bot of each melee spec of the same VIP tier: Wing Clip; plus melee vs melee
    // (Mortal Strike 47486 / Sinister Strike 48638 / Crusader Strike 35395 / Obliterate 51425 / Shred 48572) on the same targets
    static bool HandleTables(ChatHandler* handler)
    {
        std::map<std::pair<uint32, uint32>, Player*> byTierSpec;   // (vip, class*10+tab) -> a bot
        {
            std::shared_lock lock(*HashMapHolder<Player>::GetLock());
            for (auto const& [g, p] : ObjectAccessor::GetPlayers())
                if (p && p->IsInWorld() && p->GetLevel() == 80 && Amdwow::Bots::IsBot(p))
                    byTierSpec.emplace(std::make_pair(uint32(Amdwow::Bots::TalentVipLevel(p)), uint32(p->getClass()) * 10 + AiFactory::GetPlayerSpecTab(p)), p);
        }
        // targets: prot warrior 12, arms 10, fury 11, prot paladin 21, ret 22, rogue 40-42, DK 60-62, feral 111
        uint32 const targets[] = { 12, 21, 10, 11, 22, 40, 41, 42, 60, 61, 62, 111 };
        struct Att { uint32 cs; uint32 spell; };
        Att const atts[] = { { 31, 2974 }, { 32, 2974 }, { 30, 2974 }, { 10, 47486 }, { 41, 48638 }, { 22, 35395 }, { 61, 51425 }, { 111, 48572 } };
        uint32 lines = 0;
        for (uint32 vip = 0; vip <= 7; ++vip)
            for (Att const& at : atts)
            {
                auto ai = byTierSpec.find({ vip, at.cs });
                if (ai == byTierSpec.end())
                    continue;
                for (uint32 tcs : targets)
                {
                    auto vi = byTierSpec.find({ vip, tcs });
                    if (vi == byTierSpec.end() || vi->second == ai->second)
                        continue;
                    handler->SendSysMessage(TableLine(ai->second, vi->second, at.spell));
                    ++lines;
                }
            }
        handler->PSendSysMessage("{} pairs (same VIP tier; bots with no pair of that tier online are left out)", lines);
        return true;
    }

    static bool HandleWatch(ChatHandler* handler, std::string name, Optional<uint32> sec)
    {
        Player* p = ObjectAccessor::FindPlayerByName(name, false);
        std::lock_guard l(watchLock);
        if (!p)
        {
            watchBot.Clear();
            handler->SendSysMessage("Watch off (no such player online).");
            return true;
        }
        watchBot = p->GetGUID();
        watchStart = NowMs();
        watchUntil = watchStart + uint64(sec.value_or(120)) * 1000;
        watchLog.clear();
        lastSnap.clear();
        handler->PSendSysMessage("Watching {} for {} s (.botpvp log).", p->GetName(), sec.value_or(120));
        return true;
    }

    // coverage matrix: "<class>/<spec tab>\t<kind>\t<label>\t<count>"; a filter matches any part; "reset" clears it
    // .botpvp ctx [filter|reset]: the coverage labels per context (duel / arena / bg / world-pvp / world), all classes together
    static bool HandleCtx(ChatHandler* handler, Optional<std::string> filter)
    {
        std::lock_guard l(covLock);
        if (filter && *filter == "reset")
        {
            ctxCov.clear();
            handler->SendSysMessage("context coverage cleared");
            return true;
        }
        uint32 n = 0;
        for (auto const& [k, v] : ctxCov)
            if (!filter || k.find(*filter) != std::string::npos)
            {
                handler->PSendSysMessage("{}\t{}", k, v);
                if (++n >= 400)
                    break;
            }
        handler->PSendSysMessage("{} of {} context lines", n, ctxCov.size());
        return true;
    }

    // .botpvp pets: hunter and warlock random bots per context, with their pet alive / dead / none, mounted, in combat (read-only)
    static bool HandlePets(ChatHandler* handler)
    {
        struct Row { uint32 n = 0, alive = 0, dead = 0, none = 0, mounted = 0, combat = 0, noneCombat = 0; };
        std::map<std::string, Row> rows;
        {
            std::shared_lock lock(*HashMapHolder<Player>::GetLock());
            for (auto const& [guid, p] : ObjectAccessor::GetPlayers())
            {
                if (!p || !p->IsInWorld() || !p->IsAlive() || !TacticBot(p) || (p->getClass() != CLASS_HUNTER && p->getClass() != CLASS_WARLOCK))
                    continue;
                Row& r = rows[std::string(p->getClass() == CLASS_HUNTER ? "Hunter " : "Warlock ") + Context(p)];
                ++r.n;
                Pet* pet = p->GetPet();
                if (pet && pet->IsAlive()) ++r.alive; else if (pet) ++r.dead; else ++r.none;
                if (p->IsMounted()) ++r.mounted;
                if (p->IsInCombat()) { ++r.combat; if (!pet || !pet->IsAlive()) ++r.noneCombat; }
            }
        }
        for (auto const& [k, r] : rows)
            handler->PSendSysMessage("{}: {} bots, pet alive {}, pet dead {}, no pet {} (mounted {}); in combat {}, of them without a live pet {}",
                k, r.n, r.alive, r.dead, r.none, r.mounted, r.combat, r.noneCombat);
        return true;
    }

    static bool HandleParty(ChatHandler* handler, std::string a, std::string b)
    {
        if (a == "release")
        {
            Player* bot = ObjectAccessor::FindPlayerByName(b, false);
            PlayerbotAI* ai = bot ? GET_PLAYERBOT_AI(bot) : nullptr;
            if (!ai) { handler->SendSysMessage("No such bot online."); return true; }
            if (bot->GetGroup()) bot->RemoveFromGroup();
            ai->SetMaster(nullptr);
            ai->ResetStrategies(false);
            handler->PSendSysMessage("{} released.", bot->GetName());
            return true;
        }
        Player* m = ObjectAccessor::FindPlayerByName(a, false);
        Player* bot = ObjectAccessor::FindPlayerByName(b, false);
        PlayerbotAI* ai = bot ? GET_PLAYERBOT_AI(bot) : nullptr;
        if (!m || !ai || m == bot || bot->InBattleground() || bot->InArena() || bot->duel)
        {
            handler->SendSysMessage("Usage: .botpvp party <master> <bot> (both online; the bot not in a BG, arena or duel)");
            return true;
        }
        if (bot->GetGroup() && bot->GetGroup() != m->GetGroup())
            bot->RemoveFromGroup();
        Group* g = m->GetGroup();
        if (!g)
        {
            g = new Group();
            if (!g->Create(m)) { delete g; handler->SendSysMessage("Group create failed."); return true; }
            sGroupMgr->AddGroup(g);
        }
        if (!bot->GetGroup() && !g->AddMember(bot)) { handler->SendSysMessage("Group full."); return true; }
        ai->SetMaster(m);
        ai->ResetStrategies(false);
        bot->CombatStop(true);
        bot->TeleportTo(m->GetMapId(), m->GetPositionX() + 2.f, m->GetPositionY() + 2.f, m->GetPositionZ() + 0.5f, m->GetOrientation());
        handler->PSendSysMessage("{} joined {}'s group, master {}.", bot->GetName(), m->GetName(), m->GetName());
        return true;
    }

    static bool HandleCov(ChatHandler* handler, Optional<std::string> filter)
    {
        std::lock_guard l(covLock);
        if (filter && *filter == "reset")
        {
            cov.clear();
            handler->SendSysMessage("coverage cleared");
            return true;
        }
        uint32 n = 0;
        for (auto const& [k, v] : cov)
            if (!filter || k.find(*filter) != std::string::npos)
            {
                handler->PSendSysMessage("{}\t{}", k, v);
                ++n;
            }
        handler->PSendSysMessage("({} lines of {})", n, cov.size());
        return true;
    }

    static bool HandleLog(ChatHandler* handler, Optional<uint32> n)
    {
        std::lock_guard l(watchLock);
        size_t k = std::min<size_t>(n.value_or(80), watchLog.size());
        for (size_t i = watchLog.size() - k; i < watchLog.size(); ++i)
            handler->SendSysMessage(watchLog[i]);
        handler->PSendSysMessage("({} of {} lines)", k, watchLog.size());
        return true;
    }

    // test helpers: the actor (test character) challenges a bot / casts a spell, through the normal spell code
    static bool HandleDuel(ChatHandler* handler, std::string actor, std::string botName)
    {
        Player* a = ObjectAccessor::FindPlayerByName(actor, false);
        Player* b = ObjectAccessor::FindPlayerByName(botName, false);
        if (!a || !b || !a->IsInMap(b))
        {
            handler->SendSysMessage("Both must be online and on the same map.");
            return true;
        }
        // both get off their mounts first, or the challenge fails with NOT_MOUNTED
        for (Player* p : { a, b })
            if (p->IsMounted())
                p->RemoveAurasByType(SPELL_AURA_MOUNTED);
        a->SetSelection(b->GetGUID());
        SpellCastResult r = a->CastSpell(b, 7266, false);   // Duel
        handler->PSendSysMessage("Duel request {} -> {}: {}", a->GetName(), b->GetName(), r == SPELL_CAST_OK ? "sent" : Acore::StringFormat("failed ({})", uint32(r)));
        return true;
    }

    // test helpers: the actor speaks through the client's chat opcode, so every chat hook runs as for a real player
    static void Chat(Player* a, uint32 type, std::string const& to, std::string const& text)
    {
        WorldPacket p(CMSG_MESSAGECHAT, 8 + to.size() + text.size() + 2);
        p << uint32(type) << uint32(a->GetTeamId() == TEAM_HORDE ? LANG_ORCISH : LANG_COMMON);
        if (type == CHAT_MSG_WHISPER)
            p << to;
        p << text;
        a->GetSession()->HandleMessagechatOpcode(p);
    }

    static bool HandleSay(ChatHandler* handler, std::string actor, Tail text)
    {
        Player* a = ObjectAccessor::FindPlayerByName(actor, false);
        if (!a || std::string(text).empty())
        {
            handler->SendSysMessage("Usage: .botpvp say <actor> <text>");
            return true;
        }
        Chat(a, CHAT_MSG_SAY, "", std::string(text));
        handler->PSendSysMessage("{} says: {} (bot answers: .botlife lines)", a->GetName(), std::string(text));
        return true;
    }

    static bool HandleWhisper(ChatHandler* handler, std::string actor, std::string to, Tail text)
    {
        Player* a = ObjectAccessor::FindPlayerByName(actor, false);
        if (!a || std::string(text).empty())
        {
            handler->SendSysMessage("Usage: .botpvp whisper <actor> <to> <text>");
            return true;
        }
        Chat(a, CHAT_MSG_WHISPER, to, std::string(text));
        handler->PSendSysMessage("{} whispers to {}: {} (answers: .botlife lines)", a->GetName(), to, std::string(text));
        return true;
    }

    // .botpvp stuck <player> [radius]: is that player standing inside a wall/pillar (the unstuck check, nothing is moved)?
    // With a radius, also lists grid points (1 yd apart, at the player's height) around it that would count as inside.
    static bool HandleStuck(ChatHandler* handler, std::string name, Optional<uint32> radius)
    {
        Player* p = ObjectAccessor::FindPlayerByName(name, false);
        if (!p || !p->IsInWorld())
        {
            handler->SendSysMessage("No such player in the world.");
            return true;
        }
        G3D::Vector3 to;
        float off = AmdwowMove::InsideGeometry(p, to);
        handler->PSendSysMessage("{} at map {} ({:.2f}, {:.2f}, {:.2f}): {}", p->GetName(), p->GetMapId(), p->GetPositionX(), p->GetPositionY(),
            p->GetPositionZ(), off > 0.f ? Acore::StringFormat("INSIDE geometry, walkable ground {:.1f} yd away at ({:.2f}, {:.2f}, {:.2f})", off, to.x, to.y, to.z)
                                         : std::string("not inside geometry"));
        int r = int(std::min<uint32>(radius.value_or(0), 15));
        uint32 shown = 0, inside = 0;
        for (int dx = -r; dx <= r; ++dx)
            for (int dy = -r; dy <= r; ++dy)
            {
                float x = p->GetPositionX() + dx, y = p->GetPositionY() + dy;
                if (AmdwowMove::InsideGeometryAt(p, x, y, p->GetPositionZ(), to) <= 0.f)
                    continue;
                ++inside;
                if (shown++ < 15)
                    handler->PSendSysMessage("  inside: ({:.2f}, {:.2f}, {:.2f}) -> ({:.2f}, {:.2f}, {:.2f})", x, y, p->GetPositionZ(), to.x, to.y, to.z);
            }
        if (r)
            handler->PSendSysMessage("{} of {} grid points inside geometry", inside, (2 * r + 1) * (2 * r + 1));
        return true;
    }

    static bool HandleCast(ChatHandler* handler, std::string actor, uint32 spell, Optional<std::string> target)
    {
        Player* a = ObjectAccessor::FindPlayerByName(actor, false);
        if (!a || !sSpellMgr->GetSpellInfo(spell))
        {
            handler->SendSysMessage("No such actor or spell.");
            return true;
        }
        Unit* t = a;
        if (target && *target != "self")
        {
            Player* tp = ObjectAccessor::FindPlayerByName(*target, false);
            if (!tp || !tp->IsInMap(a))
            {
                handler->SendSysMessage("Target not found near the actor.");
                return true;
            }
            t = tp;
        }
        a->SetSelection(t->GetGUID());
        SpellCastResult r = a->CastSpell(t, spell, true);   // triggered: the test character need not know the spell
        handler->PSendSysMessage("{} cast {} on {}: {}", a->GetName(), spell, t->GetName(), r == SPELL_CAST_OK ? "ok" : Acore::StringFormat("failed ({})", uint32(r)));
        return true;
    }
};

static void AmdwowPolyHeldNote(Player* bot, Unit* target, char const* why)
{
    static std::mutex lock;
    static std::unordered_map<ObjectGuid, uint64> last;
    if (bot->getClass() != CLASS_MAGE)
        return;
    uint64 now = NowMs();
    {
        std::lock_guard l(lock);
        if (last.size() > 4096)
            last.clear();
        uint64& at = last[bot->GetGUID()];
        if (now < at + 5000)
            return;
        at = now;
    }
    Note(bot, Acore::StringFormat("POLY held: {} (own hp {:.0f}%, target hp {:.0f}%)", why, bot->GetHealthPct(), target ? target->GetHealthPct() : 0.f));
}

static bool SpellUnsafeInner(Player* bot, SpellInfo const* si, Unit* target);
bool AmdwowBotKeepsTreeForm(Player* bot)
{
    if (!bot || !bot->IsInWorld() || gAmdwowOwnKitCheck)
        return false;
    if (!bot->duel && (!cfg.scope || !bot->GetCombatManager().HasPvPCombat()))
        return false;
    Hit(bot, R_TREE_KEPT);
    return true;
}

// A Retribution paladin holds Devotion Aura against players (SelfBuffs puts it up); asked by the stock Retribution Aura action. Wider than the 35 yd at
// which it goes up, so an enemy at the edge doesn't make the two swap the aura back and forth.
bool AmdwowRetHoldsDevotion(Player* bot)
{
    return bot->duel || bot->InBattleground() || bot->InArena()
        || (cfg.scope && !RealMaster(bot) && (bot->GetCombatManager().HasPvPCombat() || EnemyPlayerNear(bot, 60.f)));
}

// A demon can hold another demon's spells: Pet::LoadPetFromDB fills the pet later, and when that one is gone its answer lands on the next pet if it sits
// at the same address (Pet.cpp:421; Firebolt and Blood Pact can end up on a Felhunter or a Felguard). They come off, and what such a spell
// once put on it: a lasting aura is saved by itself and comes back when the spell is long gone (Blood Pact, Phase Shift).
void AmdwowDropForeignDemonSpells(Pet* pet)
{
    auto of = [](uint32 family, uint32 spell)
    {
        PetLevelupSpellSet const* list = sSpellMgr->GetPetLevelupSpellList(family);
        return list && std::any_of(list->begin(), list->end(), [spell](auto const& l) { return l.second == spell; });
    };
    uint32 const family = pet->GetCreatureTemplate()->family;
    auto foreign = [&of, family](uint32 spell)
    {
        return !of(family, spell) && std::ranges::any_of(std::initializer_list<uint32>{ CREATURE_FAMILY_IMP, CREATURE_FAMILY_VOIDWALKER, CREATURE_FAMILY_SUCCUBUS,
            CREATURE_FAMILY_FELHUNTER, CREATURE_FAMILY_FELGUARD }, [&of, spell](uint32 other) { return of(other, spell); });
    };
    std::vector<uint32> spells;
    for (auto const& [id, sp] : pet->m_spells)
        if (sp.state != PETSPELL_REMOVED && foreign(id))
            spells.push_back(id);
    for (uint32 id : spells)
        pet->removeSpell(id, false);
    pet->RemoveOwnedAuras([&foreign](Aura const* a) { return foreign(a->GetId()); });
}

bool AmdwowBotPvpUnholyPresence() { return cfg.unholyPresence != 0; }

bool AmdwowBreakerWorth(Player* bot, Unit* t) { return bot && t && t->IsPlayer() && BreakerWorth(bot, t); }

// Protection Shield Slam against a player: its block value part is capped by the
// stock core at level x 34.5 (SpellEffects.cpp, ArcEmu had the same cap), so it hits for ~13k while Devastate does ~400k.
// It keeps its other half (Icy Veins WotLK Protection PvP: "dispels a magical buff"): pressed only when the target has one of
// the named buffs worth taking (PURGE_ALWAYS). Switch botpvp off: stock behaviour.
bool AmdwowShieldSlamWorth(Player* bot, Unit* t)
{
    if (!cfg.on || !bot || !t || !t->GetCharmerOrOwnerPlayerOrPlayerItself() || !bot->HasSpell(47498))   // 47498: Devastate
        return true;
    for (auto const& [id, app] : t->GetAppliedAuras())
        if (app->IsPositive() && PURGE_ALWAYS.count(app->GetBase()->GetId()))
            return true;
    return false;
}

bool AmdwowStopToCast(Player* bot, SpellInfo const* si)
{
    constexpr uint64 STOP_GAP_MS = 2000;
    if (!cfg.stopToCast || !bot || !si || !bot->IsInWorld() || bot->getClass() == CLASS_HUNTER || gAmdwowOwnKitCheck)
        return false;
    if (!bot->duel && (!cfg.scope || !bot->GetCombatManager().HasPvPCombat()))
        return false;
    if (bot->duel && bot->duel->OutOfBoundsTime)
        return false;
    if (bot->duel && OnLeashWalk(bot, NowMs()))     // nor on the early (35 yd) leash walk, before the core's 50 yd timer
        return false;
    if (!(si->InterruptFlags & SPELL_INTERRUPT_FLAG_MOVEMENT) || Stealthed(bot)
        || bot->HasUnitState(UNIT_STATE_FLEEING | UNIT_STATE_CONFUSED | UNIT_STATE_STUNNED))
        return false;
    static std::mutex lock;
    static std::unordered_map<uint32, uint64> last;
    uint64 now = uint64(GameTime::GetGameTimeMS().count());
    {
        std::lock_guard l(lock);
        if (last.size() > 4096)
            last.clear();
        uint64& at = last[bot->GetGUID().GetCounter()];
        if (at && now - at < STOP_GAP_MS)
            return false;
        at = now;
    }
    bot->StopMoving();
    Hit(bot, R_STOP_TO_CAST);
    return true;
}

bool AmdwowDuelAreaSpellUnsafe(Player* bot, SpellInfo const* si, Unit* target)
{
    lastHitBot = 0;   // the WHYNOT line names the rule that held THIS spell, not one that held another spell a few ms earlier
    bool held = SpellUnsafeInner(bot, si, target);
    if (!held)
        lastHitBot = 0;
    if (bot && si && !gAmdwowOwnKitCheck && bot->getClass() == CLASS_HUNTER && bot->duel && bot->duel->State == DUEL_STATE_IN_PROGRESS
        && bot->GetMostPointsTalentTree() == 0)
    {
        static std::mutex lock;
        static std::unordered_map<uint64, uint64> last;
        uint64 now = uint64(GameTime::GetGameTimeMS().count());
        uint64 key = (uint64(bot->GetGUID().GetCounter()) << 32) | si->Id;
        bool write = false;
        {
            std::lock_guard l(lock);
            uint64& at = last[key];
            if (now - at >= 1000)
            {
                at = now;
                write = true;
            }
            if (last.size() > 4096)
                last.clear();
        }
        if (write)
        {
            uint64 lc = LastOwnCast(bot);
            Note(bot, Acore::StringFormat("SHOT stock tried {} ({}): {}; {:.1f} s since the last cast, moving {}, {:.0f} yd, auto shot {}",
                si->SpellName[0], si->Id, held ? "held by a rule" : "let through", lc && now >= lc ? (now - lc) / 1000.f : -1.f,
                bot->isMoving() ? "yes" : "no", target ? bot->GetDistance(target) : -1.f,
                bot->GetCurrentSpell(CURRENT_AUTOREPEAT_SPELL) ? "on" : "off"));
        }
    }
    return held;
}

static std::mutex esHoldLock;
static std::unordered_map<uint32, uint64> esHoldSince;   // lone Resto shaman: when the current Earth Shield hold episode began
static constexpr uint64 ES_HOLD_MAX_MS = 1800;
// what SpellUnsafeInner remembers of a fight; ForgetFight clears it
static std::mutex rareDispelLock, treeLock, markLock;
static std::unordered_map<uint64, uint64> rareDispelAt;   // bot guid low -> last dispel of a kind the enemy has only a little of
struct TreeSt { uint64 leftAt = 0, outUntil = 0, backAt = 0; };
static std::unordered_map<uint32, TreeSt> tree;
static std::mutex shamanFirstLock;
static std::unordered_map<uint32, uint64> shamanFirst;   // bot guid low -> since when the shaman button that is due holds the others, ms
static std::unordered_map<uint32, std::pair<uint64, uint64>> markHeld;   // first held try, last held try

namespace
{
    void ForgetFight(Player* bot, St& s, uint64 now)
    {
        uint32 const low = bot->GetGUID().GetCounter();
        uint64 const raw = bot->GetGUID().GetRawValue();
        if (s.huntUntil)
            EndHunt(bot, s, "a new fight begins");
        s.immuneFrom.Clear();
        PinSync(bot, s);
        St fresh;
        fresh.petChecked = s.petChecked;
        fresh.petBleedPet = s.petBleedPet;
        fresh.petBleedOff = std::move(s.petBleedOff);
        fresh.touched = fresh.born = now;
        s = std::move(fresh);

        auto drop = [](std::mutex& m, auto& list, auto key) { std::lock_guard l(m); list.erase(key); };
        drop(gcdWantLock, reckWantAt, raw);
        drop(palKiteLock, palKiteUntil, uint64(low));
        drop(leashLock, leashUntilBy, low);
        drop(fightBeganLock, fightBeganBy, low);
        drop(clipLockMx, clipLockUntil, raw);
        drop(jukeLock, jukeStates, low);
        drop(dodgeLock, dodgeStates, low);
        drop(dotHoldLock, dotHolds, low);
        drop(mageFightLock, mageFight, low);
        drop(avoidLock, avoid, low);
        drop(dispelLock, lastCleanse, raw);
        drop(dispelLock, lastHeldCount, raw);
        drop(dispelLock, lastPurge, raw);
        drop(esHoldLock, esHoldSince, low);
        drop(rareDispelLock, rareDispelAt, uint64(low));
        drop(baitLock, baitSince, low);
        drop(shamanFirstLock, shamanFirst, low);
        drop(treeLock, tree, low);
        drop(markLock, markHeld, low);
        drop(stingLock, stingDispelled, low);
    }
}

std::string AmdwowOldFightMemory(Player* bot)
{
    auto it = states.find(bot->GetGUID().GetCounter());
    if (it == states.end() || it->second.duelFlag != bot->GetGuidValue(PLAYER_DUEL_ARBITER))
        return "not begun anew for this duel";
    St const& s = it->second;
    for (auto const& [what, at] : { std::pair<char const*, uint64>{ "fight clock", s.fightStart }, { "last seen", s.lastSeen }, { "last defence", s.lastDefAt },
            { "Deterrence", s.deterAt }, { "opener", s.openerSeen } })
        if (at && at < s.born)
            return Acore::StringFormat("{} is {} ms older than the duel", what, s.born - at);
    return "";
}

static bool SpellUnsafeInner(Player* bot, SpellInfo const* si, Unit* target)
{
    constexpr float DUEL_AOE_MARGIN_YD = 5.f;
    if (!bot || !si || !bot->IsInWorld())
        return false;
    if (AmdwowDuelLabForcedSpells(bot))
        return true;
    // no harmful spell of the paladin's own at a player under its Repentance (area damage beside him: AreaBreaksControl)
    if (bot->getClass() == CLASS_PALADIN && target && target != bot && !si->IsPositive())
        if (Aura const* a = target->GetAura(20066, bot->GetGUID()); a && a->GetDuration() > 0)
            return true;
    // Deterrence stops the hunter's own attacks ("this ability prevents you from attacking", Warcraft
    // Tavern PvP Marksmanship), so it waits while Bestial Wrath or Rapid Fire runs, unless health is critical; and Rapid Fire / Readiness
    // wait while Deterrence (19263) is up. Every stock, kit and module cast passes here.
    if (bot->getClass() == CLASS_HUNTER && (bot->duel || bot->GetCombatManager().HasPvPCombat()))
    {
        uint32 const id = si->GetFirstRankSpell()->Id;
        if (id == 19263 && bot->GetHealthPct() >= KIT_CRITICAL_HP && HunterBurstRunning(bot))
        {
            Hit(bot, R_HUNT_BURST_KEPT);
            return true;
        }
        if (Unit* foe = bot->duel ? bot->duel->Opponent : bot->GetVictim(); id == 34026 && foe && OwnCcOn(bot, foe))   // Kill Command is the pet's hit
            return true;
        if ((id == 3045 || id == 23989) && bot->HasAura(19263))
        {
            Hit(bot, R_HUNT_PACIFIED_HELD);
            return true;
        }
    }
    if (bot->getClass() == CLASS_ROGUE)
        if (uint32 const id = si->GetFirstRankSpell()->Id; (id == 13750 || id == 5171) && (DismantleSaves(bot, bot->GetVictim()) || StunStrike(bot, bot->GetVictim(), id == 5171) || DanceStrikeFirst(bot, bot->GetVictim(), id)))   // Adrenaline Rush, Slice and Dice
            return true;
    if (target && !si->IsPositive() && SeducedByOwnPet(bot, target, si))   // breaks on damage: our own CC is left alone
    {
        Hit(bot, R_SEDUCE_HOLD);
        return true;
    }
    if (bot->getClass() == CLASS_SHAMAN && si->GetFirstRankSpell()->Id == 36936 && EnemyPlayerNear(bot, 40.f))
    {
        Hit(bot, R_RECALL_HELD);
        return true;
    }
    if (bot->getClass() == CLASS_SHAMAN && esHoldSince.size() && OwnEarthShieldOn(bot, bot))
    {
        std::lock_guard<std::mutex> lk(esHoldLock);
        esHoldSince.erase(bot->GetGUID().GetCounter());   // shield up: the next drop starts a new episode
    }
    if (bot->getClass() == CLASS_SHAMAN && si->GetFirstRankSpell()->Id != 974 && RestoSolo(bot) && bot->GetHealthPct() >= 35.f
        && (bot->duel || (target && target->IsPlayer()) || bot->GetCombatManager().HasPvPCombat()) && !OwnEarthShieldOn(bot, bot))
    {
        uint32 es = KnownRank(bot, 974);
        SpellInfo const* esi = es ? sSpellMgr->GetSpellInfo(es) : nullptr;
        if (esi && (si->StartRecoveryTime > 0 || si->StartRecoveryCategory > 0) && !bot->HasAura(16188) && !bot->HasAura(17116) && Ready(bot, es)
            && int32(bot->GetPower(POWER_MANA)) >= esi->CalcPowerCost(bot, esi->GetSchoolMask()) && !bot->HasUnitState(UNIT_STATE_CASTING))
        {
            uint64 nowMs = NowMs();
            bool hold = true;
            {
                std::lock_guard<std::mutex> lk(esHoldLock);
                uint64& since = esHoldSince[bot->GetGUID().GetCounter()];
                if (!since || nowMs > since + ES_HOLD_MAX_MS + 3000)
                    since = nowMs;   // a new episode (the last one ended 3 s or more ago)
                hold = nowMs <= since + ES_HOLD_MAX_MS;
            }
            if (hold)
            {
                Hit(bot, R_ES_HELD);
                return true;
            }
        }
    }
    if (!bot->GetGroup() && !bot->InBattleground() && !bot->InArena() && (bot->duel || LabDuellist(bot)))
    {
        switch (si->GetFirstRankSpell()->Id)
        {
            case 1243: case 21562: case 14752: case 27681: case 976: case 27683:
            case 1459: case 23028: case 1126: case 21849:
            case 20217: case 25898: case 19740: case 25782: case 19742: case 25894: case 20911: case 25899:
                return true;
            case 55428:
            case 5502:
                if (LabDuellist(bot))
                    return true;
                break;
            default:
                break;
        }
    }
    if (IsSoulstoneCast(si) && ((bot->duel && bot->duel->State == DUEL_STATE_COUNTDOWN) || LabDuellist(bot)))
        return true;
    if (bot->getClass() == CLASS_WARLOCK && !std::strcmp(si->SpellName[0], "Create Soulstone") && LabDuellist(bot))
        return true;
    // extra guard next to the module press: no Enhancement Earth Shock (stock or kit) may take the shared shock while the Frozen
    // Power root is wanted and Frost Shock is ready; an Elemental's neither while a melee on its way in has no slow
    if (bot->getClass() == CLASS_SHAMAN && target && si->GetFirstRankSpell()->Id == 8042 && (FrozenRootWanted(bot, target) || MeleeSlowWanted(bot, target)))
        if (uint32 fr = KnownRank(bot, 8056); fr && Ready(bot, fr) && bot->IsWithinLOSInMap(target))
        {
            Hit(bot, R_ENH_SHOCK_HELD);
            return true;
        }
    // the stock Flame Shock trigger is held the same way (module and stock play one order)
    if (bot->getClass() == CLASS_SHAMAN && target && si->GetFirstRankSpell()->Id == 8050 && FlameShockWeak(bot, target))
    {
        Hit(bot, R_FS_WEAK);
        return true;
    }
    // Stock Elemental ranks
    // "chain lightning no cd" (5.6) above the Lava Burst default action (5.2), so whenever both are ready Chain Lightning goes first. Order per the
    // Elemental guides (IV-ELE, WT-ELE): Flame Shock, then Lava Burst, Chain Lightning after. Held only while Lava Burst can be cast (ready, standing,
    // in range and sight, our Flame Shock on the target); the next stock action is Lightning Bolt, so a failing Lava Burst never leaves it idle.
    if (bot->getClass() == CLASS_SHAMAN && target && target->IsPlayer() && si->GetFirstRankSpell()->Id == 421 && AiFactory::GetPlayerSpecTab(bot) == 0 && !bot->isMoving()
        && bot->GetDistance(target) <= 30.f && bot->IsWithinLOSInMap(target))
        if (uint32 lvb = KnownRank(bot, 51505); lvb && Ready(bot, lvb))
        {
            if (FireCritCapped(bot))
            {
                Hit(bot, R_ELE_LVB_FIRST);
                return true;
            }
            for (uint32 fs : { 8050u, 8052u, 8053u, 10447u, 10448u, 29228u, 25457u, 49232u, 49233u })
                if (target->HasAura(fs, bot->GetGUID()))
                {
                    Hit(bot, R_ELE_LVB_FIRST);
                    return true;
                }
        }
    // Stock "fire nova" on "enemy within melee" takes the
    // global cooldown the strike step needs for Flame Shock. The Enhancement priority puts Flame Shock well above Fire Nova (Icy Veins WotLK
    // Enhancement priority list), so Fire Nova waits while Flame Shock can go on the player in melee.
    if (bot->getClass() == CLASS_SHAMAN && si->GetFirstRankSpell()->Id == 1535 && AiFactory::GetPlayerSpecTab(bot) == 1)
        if (Unit* foe = bot->GetVictim(); foe && foe->IsPlayer() && bot->IsWithinMeleeRange(foe) && bot->IsWithinLOSInMap(foe) && !ImmuneTarget(bot, foe)
            && !BreaksOnHit(foe))
            if (uint32 fr = KnownRank(bot, 8050); fr && Ready(bot, fr) && sSpellMgr->GetSpellInfo(fr)
                && int32(bot->GetPower(POWER_MANA)) >= sSpellMgr->GetSpellInfo(fr)->CalcPowerCost(bot, sSpellMgr->GetSpellInfo(fr)->GetSchoolMask()))
            {
                bool on = false;
                for (uint32 fs : { 8050u, 8052u, 8053u, 10447u, 10448u, 29228u, 25457u, 49232u, 49233u })
                    on = on || foe->HasAura(fs, bot->GetGUID());
                if (!on)
                {
                    Hit(bot, R_ENH_FS_FIRST);
                    return true;
                }
            }
    // the stock rotation does not start Auto Shot / Shoot again on a unit in the bot's own breakable CC
    if (target && si->IsAutoRepeatRangedSpell() && OwnCcOn(bot, target))
    {
        Hit(bot, R_OWN_CC_AUTO);
        return true;
    }
    // the stock "arcane power" action (see ArcanePowerEarly)
    if (bot->getClass() == CLASS_MAGE && si->Id == 12042 && ArcanePowerEarly(bot, bot->duel ? bot->duel->Opponent : bot->GetVictim()))
        return true;
    // a magic spell into Anti-Magic Shell, Deterrence's deflect, Cloak of Shadows or a school immunity is held (stock rotation path)
    if (target && target != bot && !gAmdwowOwnKitCheck && MagicWastedOn(bot, target, si))
    {
        Hit(bot, R_MAGIC_WASTED);
        return true;
    }
    if (target == bot && !gAmdwowOwnKitCheck && si->HasEffect(SPELL_EFFECT_DISPEL)
        && (bot->duel || (cfg.scope && bot->GetCombatManager().HasPvPCombat())))
    {
        std::string nm = si->SpellName[0];
        std::transform(nm.begin(), nm.end(), nm.begin(), [](unsigned char c) { return char(std::tolower(c)); });
        if (uint32 cm = CleanseMask(nm.c_str()))
        {
            bool ok = (cm & HostileDispels(bot)) != 0;
            if (!ok && bot->GetHealthPct() < DOT_DISPEL_HP && (cm & HostileDispels(bot, true)) != 0)
            {
                std::lock_guard l(rareDispelLock);
                uint64& at = rareDispelAt[bot->GetGUID().GetCounter()];
                uint64 now = NowMs();
                if (now >= at + 12000)
                {
                    at = now;
                    ok = true;
                }
            }
            if (!ok)
            {
                Hit(bot, R_CLEANSE_HELD);
                return true;
            }
        }
    }
    if (bool const pvp = bot->duel || (cfg.scope && bot->GetCombatManager().HasPvPCombat()); pvp)
    {
        uint32 const rank1 = si->GetFirstRankSpell()->Id;
        // Sprint is for closing or getting away: the stock trigger presses it even next to the opponent. Rooted or slowed it is a break
        // (Improved Sprint) and stays.
        if (rank1 == 2983)
            if (Unit* v = bot->GetVictim(); v && v->IsPlayer() && bot->IsWithinMeleeRange(v) && !HeldByEnemy(bot))
            {
                Hit(bot, R_SPRINT_HELD);
                return true;
            }
        if (rank1 == 5730 && bot->getClass() == CLASS_SHAMAN)
        {
            Hit(bot, R_STONECLAW_HELD);
            return true;
        }
        if ((rank1 == 3738 || rank1 == 8512 || rank1 == 10595) && bot->getClass() == CLASS_SHAMAN && bot->GetHealthPct() < 40.f && !gAmdwowOwnKitCheck)
        {
            Hit(bot, R_TOTEM_LOWHP_HELD);
            return true;
        }
        // Warcraft Tavern Survival PvP: Arcane Shot "shares the same cooldown as Explosive Shot, meaning that you will never want to use it".
        if (rank1 == 3044 && KnownRank(bot, 53301))
        {
            Hit(bot, R_SV_ARCANE_HELD);
            return true;
        }
        if (bot->getClass() == CLASS_HUNTER && HunterButtonHeld(bot, rank1, target))
            return true;
        if ((rank1 == 589 || rank1 == 34914) && target && target->IsPlayer() && bot->getClass() == CLASS_PRIEST && MindBlastFirst(bot, target, rank1))
            return true;
        // The stock rotation starts its next filler before the module gets a free tick, so the fillers wait while a Mana Burn is due.
        if (!gAmdwowOwnKitCheck && bot->getClass() == CLASS_PRIEST && (rank1 == 585 || rank1 == 14914 || rank1 == 8092 || rank1 == 15407)
            && target && target->IsPlayer() && ManaBurnDue(bot, target))
        {
            Hit(bot, R_MANA_BURN_FIRST);
            return true;
        }
    }
    if (si->GetFirstRankSpell()->Id == 32379 && target && target != bot && target->IsPlayer() && target->GetHealthPct() >= 35.f
        && (bot->duel || (cfg.scope && bot->GetCombatManager().HasPvPCombat())) && !bot->HasBreakableByDamageCrowdControlAura()
        && !Controlled(target) && !target->HasUnitFlag(UNIT_FLAG_SILENCED))
    {
        Hit(bot, R_SWD_HELD);
        return true;
    }
    if (si->GetFirstRankSpell()->Id == 34861 && !bot->GetGroup() && bot->GetHealthPct() >= 90.f
        && (bot->duel || (cfg.scope && bot->GetCombatManager().HasPvPCombat())))
    {
        Hit(bot, R_COH_HELD);
        return true;
    }
    if (AmdwowDuelLabBuffsKit(bot) && si->IsPositive() && !si->IsPassive() && si->Id != 48263 && si->Id != 48265 && si->Id != 48266
        && (si->GetMaxDuration() < 0 || si->GetMaxDuration() > 30000) && !si->HasAura(SPELL_AURA_MOD_SHAPESHIFT) && !si->HasAura(SPELL_AURA_MOD_STEALTH))
    {
        SpellSpecificType sp = si->GetSpellSpecific();
        bool own = sp == SPELL_SPECIFIC_SEAL || sp == SPELL_SPECIFIC_ASPECT || sp == SPELL_SPECIFIC_MAGE_ARMOR || sp == SPELL_SPECIFIC_WARLOCK_ARMOR;
        bool aura = false;
        for (SpellEffectInfo const& e : si->Effects)
            aura = aura || e.Effect == SPELL_EFFECT_APPLY_AURA || e.Effect == SPELL_EFFECT_APPLY_AREA_AURA_PARTY || e.Effect == SPELL_EFFECT_APPLY_AREA_AURA_RAID;
        if (aura && !own)
        {
            AmdwowDuelLabBuffHeld(bot, si->Id);
            return true;
        }
    }
    if (si->Id == 48263 || si->Id == 48265 || si->Id == 48266)
        if (uint32 lab = AmdwowDuelLabPresence(bot); lab && lab != si->Id)
        {
            AmdwowDuelLabPresenceHeld(bot, si->Id);
            return true;
        }
    uint32 lustId = si->GetFirstRankSpell()->Id;
    if ((lustId == 2825 || lustId == 32182) && bot->InArena())
    {
        constexpr float LUST_HP = 60.f;
        bool go = false;
        for (auto const& ref : bot->GetMap()->GetPlayers())
            if (Player* x = ref.GetSource(); x && x->IsAlive() && x->GetHealthPct() < LUST_HP)
                go = true;
        if (!go)
        {
            Hit(bot, R_LUST_HELD);
            return true;
        }
    }
    bool duel = bot->duel != nullptr;
    if ((duel || bot->InBattleground() || bot->GetCombatManager().HasPvPCombat()) && bot->getClass() == CLASS_ROGUE && !gAmdwowOwnKitCheck && bot->HasStealthAura() && (si->IsBreakingStealth() || si->Id == 51690)
        && !(si->Attributes & SPELL_ATTR0_ONLY_STEALTHED))
        return true;
    if (DanceHolds(bot, target, si))
        return true;
    // during Shadow Dance, behind a target or with it stunned, the stock builders do not spend the Ambush energy
    if (!gAmdwowOwnKitCheck && target && target != bot && bot->getClass() == CLASS_ROGUE && bot->HasAura(51713) && HasDagger(bot)
        && (sSpellMgr->GetFirstSpellInChain(si->Id) == 16511 || sSpellMgr->GetFirstSpellInChain(si->Id) == 1752)
        && (target->HasUnitState(UNIT_STATE_STUNNED) || !target->HasInArc(float(M_PI), bot)))
        return true;
    if (si->Id == 51690 && bot->HasUnitState(UNIT_STATE_ROOT))
        return true;
    bool pvpNow = duel || (cfg.scope && bot->GetCombatManager().HasPvPCombat()) || OpensOnPlayer(bot);   // together with the kit's own start in Pass
    bool treeOpener = !pvpNow && cfg.scope && bot->getClass() == CLASS_DRUID && bot->GetShapeshiftForm() == FORM_TREE
        && target && target != bot && target->GetCharmerOrOwnerPlayerOrPlayerItself();
    // The first move on a player comes before PvP combat, and the reaction tests for interrupts further down are never asked there (most interrupts
    // that hit a cast younger than 0.25 s are first contacts). Never true in a duel (pvpNow).
    if (!pvpNow && cfg.scope && !gAmdwowOwnKitCheck && target && target != bot && target->IsPlayer() && IsCastAnswer(si->GetFirstRankSpell()->Id))
        if (Spell* c = CurrentCast(target); c && !CastNoticed(bot, target, c))
        {
            Hit(bot, R_ANSWER_REACT);
            return true;
        }
    if (!pvpNow && !treeOpener)
        return false;
    if (pvpNow && !gAmdwowOwnKitCheck && bot->getClass() == CLASS_ROGUE)
    {
        uint32 r1 = si->GetFirstRankSpell()->Id;
        // Subtlety has no playerbots strategy and runs Assassination's, whose fallback builder is Sinister Strike (upstream
        // SubtletyRogueStrategy.cpp: "to be implemented"). A rogue with Hemorrhage and no Mutilate builds with Hemorrhage
        // (WTsub / WHsub); the module's own builder step presses it.
        if (r1 == 1752 && KnownRank(bot, 16511) && !KnownRank(bot, 1329))
            return true;
        if (r1 == 408 && target && bot->GetComboPoints(target) < 3 && !target->IsNonMeleeSpellCast(false, false, true))
            return true;
        // Assassination's Envenom and every stock Eviscerate and Rupture come through here
        if ((r1 == 2098 || r1 == 32645 || r1 == 1943) && KidneyShotDue(bot, target))
        {
            Hit(bot, R_KIDNEY_FIRST);
            return true;
        }
    }
    Player* opp = duel ? bot->duel->Opponent : nullptr;
    if (!gAmdwowOwnKitCheck && bot->getClass() == CLASS_ROGUE)
        if (Unit* foe = opp ? static_cast<Unit*>(opp) : bot->GetVictim())
            // against a player, a pet's swings are no reason for a 3 min Evasion (e.g. a warlock's Felguard);
            // WHsub / WHas: Evasion against melee burst.
            if (((si->Id == 5277 || si->Id == 26669) && (EvasionIdle(bot, foe) || !MeleeHittingBot(bot, foe, foe->IsPlayer() && foe->getClass() != CLASS_HUNTER))) || (si->Id == SPELL_CLOAK && (NoSpellsFoe(foe) || ShieldDoubled(bot, foe, si->Id))))
                return true;
    float radius = 0.f;
    uint32 first = si->GetFirstRankSpell()->Id;
    if (IntoDefense(bot, si, target) || ((!target || target == bot) && AreaControlWasted(bot, si)))
    {
        Hit(bot, R_INTO_DEFENSE);
        return true;
    }
    if (BaitHeld(bot, si, target))
    {
        Hit(bot, R_BAIT_DEFENSE);
        return true;
    }
    if (bot->getClass() == CLASS_MAGE && !gAmdwowOwnKitCheck && target && target != bot && target->IsPlayer() && bot->IsHostileTo(target)
        && ((duel && opp == target) || (!duel && cfg.scope)) && !BreaksOnHit(target))
    {
        // the proc this stock cast would sit on: Arcane Blast/Barrage under Missile Barrage, Fireball/Scorch/Frostfire Bolt under Hot Streak
        uint32 proc = ((first == 30451 || first == 44425) && bot->HasAura(44401)) ? 44401 : ((first == 133 || first == 2948 || first == 44614) && bot->HasAura(48108)) ? 48108 : 0;
        static std::mutex procLock;
        static std::unordered_map<uint64, std::pair<uint64, uint64>> procSince;   // (bot guid, proc) -> first and last ask ms of this hold run
        uint64 key = (bot->GetGUID().GetCounter() << 16) ^ proc, nowMs = uint64(GameTime::GetGameTimeMS().count());
        bool hold = false, castable = proc && MageProcInstant(bot, GET_PLAYERBOT_AI(bot), target);
        {
            std::lock_guard l(procLock);
            for (uint32 a : { 44401u, 48108u })   // an episode ends with its aura
                if (!bot->HasAura(a))
                    procSince.erase((bot->GetGUID().GetCounter() << 16) ^ a);
            if (castable)
            {
                constexpr uint64 PROC_HOLD_MS = 1000;
                auto it = procSince.try_emplace(key, nowMs, nowMs).first;
                if (nowMs > it->second.second + PROC_HOLD_MS)
                    it->second.first = nowMs;
                it->second.second = nowMs;
                hold = nowMs < it->second.first + PROC_HOLD_MS;
            }
        }
        if (hold)
        {
            Hit(bot, R_PROC_FIRST);
            return true;
        }
    }
    if (first == 1719 && ReckWasted(bot, opp ? static_cast<Unit*>(opp) : bot->GetVictim()))   // asked for the kit's press and Fury's stock one
    {
        Hit(bot, R_RECK_HELD);
        return true;
    }
    if (bot->getClass() == CLASS_WARRIOR && (first == 12294 || first == 772 || first == 1715 || first == 7384 || first == 1680 || first == 23881
            || first == 1464 || first == 5308 || first == 7386 || first == 20243 || first == 6343 || first == 12323 || first == 57755)
        && ReckReserved(bot))
    {
        Hit(bot, R_RECK_RESERVE);
        return true;
    }
    if (first == 633 && ((target ? target : bot)->HasAura(25771) || bot->HasAura(61987)))
    {
        Hit(bot, R_LOH_FORBEARANCE);
        return true;
    }
    if (first == 42650)
    {
        Hit(bot, R_ARMY_HELD);
        return true;
    }
    if (cfg.unholyPresence && first == 48266 && bot->HasAura(48265) && AiFactory::GetPlayerSpecTab(bot) != 0)
        return true;
    // the panic Frost Presence (above) stays until health is back: the same stock prerequisite would swap it out at once
    if ((first == 48266 || first == 48265) && bot->HasAura(48263) && bot->GetHealthPct() < 60.f
        && (AiFactory::GetPlayerSpecTab(bot) != 0 || IsBloodDpsSpec(bot)))   // reached only against players, in a duel or not
        return true;
    uint32 closeOnMe = 0;
    Player* closeFoe = bot->getClass() == CLASS_HUNTER && (first == 13813 || first == 1130) ? (opp ? opp : HunterMeleeFoe(bot, &closeOnMe)) : nullptr;
    if (closeFoe && closeOnMe < 2 && bot->GetDistance(closeFoe) < 5.f
        && !Snared(closeFoe) && !Controlled(closeFoe) && !SnareImmune(bot, closeFoe) && Ready(bot, KnownRank(bot, 13809)))
    {
        Hit(bot, R_HUNT_MELEE_FILLER);
        return true;
    }
    if (GargoyleWantsPower(bot) && (first == 56815 || (first == 47541 && target != bot)))
    {
        Hit(bot, R_GARG_RP);
        return true;
    }
    if (first == 45529 && bot->getClass() == CLASS_DEATH_KNIGHT)
    {
        bool spentBlood = false, frostReady = false;
        for (uint8 i = 0; i < MAX_RUNES; ++i)
        {
            if (i < 2 && bot->GetBaseRune(i) == RUNE_BLOOD && bot->GetRuneCooldown(i))
                spentBlood = true;
            if ((bot->GetCurrentRune(i) == RUNE_FROST || bot->GetCurrentRune(i) == RUNE_DEATH) && !bot->GetRuneCooldown(i))
                frostReady = true;
        }
        bool forArmor = !frostReady && AiFactory::GetPlayerSpecTab(bot) != 0;
        if ((!spentBlood && !forArmor) || bot->GetHealthPct() < 50.f)
        {
            Hit(bot, R_BLOOD_TAP_HELD);
            return true;
        }
    }
    if (first == 47568 && bot->getClass() == CLASS_DEATH_KNIGHT)
    {
        uint8 spent = 0;
        for (uint8 i = 0; i < MAX_RUNES; ++i)
            if (bot->GetRuneCooldown(i))
                ++spent;
        if (spent < 4)
        {
            Hit(bot, R_ERW_HELD);
            return true;
        }
    }
    if (duel && si->HasAura(SPELL_AURA_MOUNTED))
    {
        Hit(bot, R_MOUNT_HELD);
        return true;
    }
    if (bot->getClass() == CLASS_DRUID)
    {
        auto TreeAge = [](Player* p) -> uint64   // ms since the Tree of Life form aura went on (whole seconds)
        {
            Aura const* a = p->GetAura(33891);
            return a ? uint64(std::max<time_t>(0, GameTime::GetGameTime().count() - a->GetApplyTime())) * 1000 : ~uint64(0);
        };
        constexpr uint64 TREE_STAY_MS = 8000, TREE_OUT_MS = 2500;
        uint64 now = uint64(GameTime::GetGameTimeMS().count());
        bool form = bot->GetShapeshiftForm() == FORM_TREE;
        bool const nuke = first == 5176 || first == 2912;
        bool const atPlayerSide = target && target != bot && target->GetCharmerOrOwnerPlayerOrPlayerItself() && bot->IsValidAttackTarget(target);
        if (AiFactory::GetPlayerSpecTab(bot) == DRUID_TAB_RESTORATION && atPlayerSide && (first == 16914 || (nuke && !RestoDruidHealthy(bot))))
        {
            Hit(bot, R_TREE_SPELL_HELD);
            return true;
        }
        if (form && si->SpellFamilyName == SPELLFAMILY_DRUID && target && target != bot && bot->IsValidAttackTarget(target)
            && si->CheckShapeshift(FORM_TREE) != SPELL_CAST_OK)
        {
            // Moonfire does little (~33k a press; a Nourish heals 937k) and Faerie Fire's armor cut is past the limit, so only a class that
            // stealths is worth leaving the form for them
            bool const hides = target->getClass() == CLASS_ROGUE || target->getClass() == CLASS_DRUID;
            bool listed = (nuke && atPlayerSide) || first == 33786 || first == 339 || (hides && (first == 8921 || first == 770)) || first == 5570 || first == 2637 || first == 18657 || first == 18658;   // + Hibernate (hunter pet, WT-RESTO)
            bool leave = false, dropForm = false;
            // Without this check the form is taken off before anything asks whether the spell can go, and Tree of Life comes back with
            // nothing cast in between ("moonfire ~ gcd"), a global cooldown and the stay time gone. Not ready, on the move, too far: no leave.
            bool const canGo = Ready(bot, si->Id) && !KitNeedsStand(bot, si) && bot->IsWithinLOSInMap(target) && !target->HasAura(si->Id, bot->GetGUID())
                && bot->GetDistance(target) <= std::max(5.f, si->GetMaxRange(false, bot));
            if (listed && canGo && RestoDruidHealthy(bot))
            {
                std::lock_guard l(treeLock);
                if (tree.size() > 4096)
                    tree.clear();
                TreeSt& t = tree[bot->GetGUID().GetCounter()];
                // the check runs more than once for one cast (can-cast, then the cast): the same second is the same leave
                if (t.leftAt && now - t.leftAt < 1000)
                    leave = true;
                else if ((nuke && bot->GetHealthPct() >= TREE_HEALED_HP) || (now - t.backAt >= TREE_STAY_MS && (first == 33786 || first == 339 || !t.leftAt || now - t.leftAt > 30000
                    || TreeAge(bot) >= TREE_STAY_MS)))
                {
                    t.leftAt = now;
                    t.outUntil = now + TREE_OUT_MS;
                    Hit(bot, R_TREE_CYCLONE);
                    leave = true;
                    dropForm = true;
                }
            }
            if (dropForm)
                DropForm(bot, __LINE__);
            if (!leave)
            {
                Hit(bot, R_TREE_SPELL_HELD);
                return true;
            }
        }
        else if (!form && first == 33891)
        {
            if (pvpNow && RestoDruidAttacks(bot, duel ? opp : ObjectAccessor::GetUnit(*bot, bot->GetTarget())))
                return true;
            bool hold = false, back = false;
            {
                std::lock_guard l(treeLock);
                auto it = tree.find(bot->GetGUID().GetCounter());
                if (it != tree.end() && it->second.outUntil)
                {
                    if (pvpNow && now < it->second.outUntil && RestoDruidHealthy(bot))
                        hold = true;
                    else
                    {
                        it->second.outUntil = 0;
                        it->second.backAt = now;
                        back = true;
                    }
                }
            }
            if (hold)
                return true;
            if (back)
                Hit(bot, R_TREE_BACK);
        }
    }
    if (!pvpNow)
        return false;
    if (!gAmdwowOwnKitCheck && target && target != bot && target->IsPlayer()
        && (first == 47528 || first == 1766 || first == 6552 || first == 72 || first == 57994 || first == 2139))
    {
        constexpr int32 INT_MIN_LEFT_MS = 400;
        Spell* g = target->GetCurrentSpell(CURRENT_GENERIC_SPELL);
        Spell* const chan = target->GetCurrentSpell(CURRENT_CHANNELED_SPELL);
        if (!chan && !(g && g->GetCastTimeRemaining() > INT_MIN_LEFT_MS))
        {
            Hit(bot, R_INT_NO_CAST);
            return true;
        }
        if (!CastNoticed(bot, target, chan ? chan : g))
        {
            Hit(bot, R_ANSWER_REACT);
            return true;
        }
        if (InterruptImmune(target, sSpellMgr->GetSpellInfo(first)))   // the stock press too (Aura Mastery, see InterruptImmune)
        {
            Hit(bot, R_INTO_DEFENSE);
            return true;
        }
        if (Spell* c = CurrentCast(target); c && IntSaved(bot, target, c->GetSpellInfo()))
        {
            Hit(bot, R_INT_STOCK_SAVED);
            return true;
        }
    }
    if (!gAmdwowOwnKitCheck && target && target != bot && target->IsPlayer() && !AmdwowDuelLabBusy(bot)
        && (first == 15487 || first == 34490 || first == 47476 || first == 853 || first == 20066 || first == 5211))
        if (Spell* c = CurrentCast(target); c && !CastNoticed(bot, target, c))
        {
            Hit(bot, R_ANSWER_REACT);
            return true;
        }
    if (first == 1715 && WarHamstringHeld(bot, target))
        return true;
    // Heroic Strike in Execute's range only with the rage Execute can't use: Execute takes 15 and up to 30 more, Heroic Strike 15 (Icy Veins,
    // WotLK Arms PvP: Heroic Strike "when your Rage is nearly full")
    if (first == 78 && target && target->IsPlayer() && bot->GetMostPointsTalentTree() != 2 && bot->GetPower(POWER_RAGE) < 600 && WarExecuteRange(bot, target))
        return true;
    if (SwingBetter(bot, target, si))
    {
        Hit(bot, R_SWING_BETTER);
        return true;
    }
    if (StrikeDodged(bot, target, si))
    {
        Hit(bot, R_STRIKE_DODGED);
        return true;
    }
    // Shield of Righteousness: its damage is block value, capped by the core at level x 34.5 like Shield Slam's (AmdwowShieldSlamWorth). Measured in
    // duels: 5,000 to 8,000 a press, 16,000 to 20,000 when it landed; Consecration 37,000 to 65,000, Exorcism 221,000.
    if ((first == 5308 && WarExecuteHeld(bot, target)) || (first == 53600 && target && target->IsPlayer()))
    {
        Hit(bot, R_WEAK_STRIKE);
        return true;
    }
    if (bot->getClass() == CLASS_HUNTER && target && target != bot && target->GetCharmerOrOwnerPlayerOrPlayerItself())
    {
        if (first == 19801 && !PurgeWorthy(target, bot))
        {
            Hit(bot, R_HUNT_TRANQ_HELD);
            return true;
        }
        constexpr uint32 MARKED_FOR_DEATH[] = { 53241, 53243, 53244, 53245, 53246 };
        if (first == 1130 && target->IsPlayer() && target->getClass() != CLASS_ROGUE && target->getClass() != CLASS_DRUID
            && std::none_of(std::begin(MARKED_FOR_DEATH), std::end(MARKED_FOR_DEATH), [&](uint32 id) { return bot->HasSpell(id) || bot->HasAura(id); }))
        {
            Hit(bot, R_HUNT_MARK_HELD);
            return true;
        }
        static constexpr uint64 MARK_HOLD_MS = 4000, MARK_FIGHT_GAP_MS = 20000;
        bool markTimedOut = false;
        if (first == 1130)
        {
            uint64 nowMs = uint64(GameTime::GetGameTimeMS().count());
            std::lock_guard l(markLock);
            if (markHeld.size() > 2000)
                markHeld.clear();
            auto& mh = markHeld[bot->GetGUID().GetCounter()];
            if (!mh.first || nowMs - mh.second > MARK_FIGHT_GAP_MS)
                mh.first = nowMs;
            mh.second = nowMs;
            markTimedOut = nowMs - mh.first >= MARK_HOLD_MS;
        }
        if (first == 1130 && !markTimedOut && target->GetHealthPct() >= 95.f)
        {
            bool own = false;
            for (auto const& [id, app] : target->GetAppliedAuras())
                if (id != si->Id && app->GetBase()->GetCasterGUID() == bot->GetGUID() && !app->GetBase()->GetSpellInfo()->IsPositive())
                    { own = true; break; }
            if (!own)
            {
                Hit(bot, R_HUNT_MARK_HELD);
                return true;
            }
        }
    }
    if (bot->getClass() == CLASS_HUNTER && first == 136)
    {
        Pet* pet = bot->GetPet();
        bool wanted = pet && pet->IsAlive();
        if (wanted && (bot->duel || bot->GetCombatManager().HasPvPCombat()))
        {
            wanted = false;
            if (bot->HasAura(19572) || bot->HasAura(19573))
                for (auto const& [aid, app] : pet->GetAppliedAuras())
                {
                    uint32 const d = app->GetBase()->GetSpellInfo()->Dispel;
                    if (!app->IsPositive() && (d == DISPEL_MAGIC || d == DISPEL_CURSE || d == DISPEL_DISEASE || d == DISPEL_POISON))
                        { wanted = true; break; }
                }
        }
        else if (wanted)
            wanted = pet->GetHealthPct() < 70.f;
        if (!wanted)
        {
            Hit(bot, R_HUNT_MEND_HELD);
            return true;
        }
    }
    if (first == 50842)
    {
        bool second = false;
        for (Unit* a : bot->getAttackers())
            if (a && a != target && a->IsAlive() && target && a->GetDistance(target) <= 10.f)
                second = true;
        // Glyph of Disease (63334): Pestilence also refreshes both diseases on a lone target for one rune instead of two, which is
        // why the PvP builds take the glyph (Wowhead WotLK Blood PvP and Arena; Warcraft Tavern Blood "Pestilence ... refresh with
        // Glyph of Disease"). The stock "pestilence glyph" trigger asks for it with 3 s or less left.
        bool refresh = false;
        if (target && bot->HasAura(63334))
        {
            Aura* ff = target->GetAura(55095, bot->GetGUID());
            Aura* bp = target->GetAura(55078, bot->GetGUID());
            refresh = ff && bp && std::min(ff->GetDuration(), bp->GetDuration()) <= 3000;
        }
        if (!second && !refresh)
        {
            Hit(bot, R_PESTILENCE_HELD);
            return true;
        }
    }
    if (first == 49016 && (!target || target == bot) && bot->GetHealthPct() < 50.f)
    {
        Hit(bot, R_HYSTERIA_HELD);
        return true;
    }
    Player* foe = duel ? opp : (target && target->IsPlayer() && bot->IsValidAttackTarget(target) ? target->ToPlayer() : nullptr);
    {
        Unit* catFoe = foe ? foe : bot->GetVictim();   // Savage Roar is cast on the cat itself: outside a duel the victim counts
        if (bot->getClass() == CLASS_DRUID && bot->GetShapeshiftForm() == FORM_CAT && catFoe && catFoe->IsPlayer() && catFoe->GetHealthPct() < FB_KILL_HP
            && bot->GetComboPoints(catFoe) >= 5 && si->SpellFamilyName == SPELLFAMILY_DRUID
            && (!std::strcmp(si->SpellName[0], "Maim") || !std::strcmp(si->SpellName[0], "Savage Roar") || !std::strcmp(si->SpellName[0], "Rip")))
        {
            Hit(bot, R_BITE_KEPT);
            return true;
        }
        if (bot->getClass() == CLASS_DRUID && si->SpellFamilyName == SPELLFAMILY_DRUID && !std::strcmp(si->SpellName[0], "Nature's Grasp")
            && !RealMaster(bot) && (AiFeralGraspHeld(bot) || DruidGraspUseless(bot, foe)))
            return true;
        // a lasting buff (60 s or more, e.g. Thorns) that breaks stealth is not cast while stealthed in a fight with a player:
        // it would lose the Pounce opener.
        if (foe && target != foe && si->IsPositive() && si->GetDuration() >= 60000 && bot->HasAuraType(SPELL_AURA_MOD_STEALTH)
            && !si->HasAttribute(SPELL_ATTR1_ALLOW_WHILE_STEALTHED) && !RealMaster(bot))
            return true;
        // The stock rotation does not look at Cyclone:
        // nothing harmful goes on a Cycloned target; every class, mechanics only.
        if (foe && target == foe && !si->IsPositive() && foe->HasAura(33786))
            return true;
        if (bot->getClass() == CLASS_DRUID && foe && (!target || target == bot) && si->SpellFamilyName == SPELLFAMILY_DRUID
            && !std::strcmp(si->SpellName[0], "Healing Touch") && !bot->HasAura(17116) && !bot->HasAura(69369) && !RealMaster(bot))
            return true;
        constexpr float HEX_HEAL_HP = 80.f;
        bool dmg = si->HasEffect(SPELL_EFFECT_SCHOOL_DAMAGE) || si->HasAura(SPELL_AURA_PERIODIC_DAMAGE);
        bool const strike = si->HasEffect(SPELL_EFFECT_WEAPON_PERCENT_DAMAGE) || si->HasEffect(SPELL_EFFECT_NORMALIZED_WEAPON_DMG) || si->HasEffect(SPELL_EFFECT_WEAPON_DAMAGE);
        if ((dmg || strike) && foe && target == foe && bot->getClass() == CLASS_SHAMAN && foe->HasAura(51514, bot->GetGUID()))
        {
            Aura const* hex = foe->GetAura(51514, bot->GetGUID());
            int32 left = hex ? hex->GetDuration() : 0;
            int32 castMs = int32(si->CalcCastTime(bot));
            bool const opening = hex && EleHexOpens(bot, foe);
            if (opening || (hex && !bot->GetGroup() && bot->GetHealthPct() >= HexHealedHp(bot)))
                left -= hex->GetMaxDuration() - ELE_HEX_MS;
            if (bot->GetHealthPct() < (opening ? ELE_HEX_HEAL_HP : HEX_HEAL_HP) || left > castMs + 400)
            {
                Hit(bot, R_HEX_DMG_HELD);
                return true;
            }
        }
        if (bot->getClass() == CLASS_SHAMAN && si->SpellFamilyName == SPELLFAMILY_SHAMAN && si->StartRecoveryTime)
        {
            Unit* on = foe ? foe : bot->GetVictim();
            uint32 const first = si->GetFirstRankSpell()->Id;
            bool const purge = first == 370 && !(on && on->HasAura(1044));   // Purge only for Hand of Freedom, that stops the slows
            // Fire Elemental, Bloodlust, Heroism, Wrath of Air
            if ((first == 2894 || first == 2825 || first == 32182 || first == 3738 || purge) && EleSetupWaits(bot, on, first == 370))
                return true;
            if ((first == 2894 || first == 2825 || first == 32182 || purge) && EleAttacksInstead(bot, on, first))
                return true;
            uint32 const due = EarthRootDue(bot, on) ? 2484 : on && JustThundered(bot) && MeleeSlowWanted(bot, on) ? 8056 : EleHexDue(bot, on) ? 51514 : 0;
            constexpr uint64 FIRST_MAX_MS = 3000;
            uint32 const low = bot->GetGUID().GetCounter();
            uint64 const at = uint64(GameTime::GetGameTimeMS().count());
            if (!bot->GetSpellHistory()->HasGlobalCooldown(si))   // during it the buttons above count as not ready, but the reason stays: the 3 s run on
            {
                std::lock_guard l(shamanFirstLock);
                if (!due)
                    shamanFirst.erase(low);
                else if (first != due && at < shamanFirst.try_emplace(low, at).first->second + FIRST_MAX_MS)
                    return true;
            }
        }
        if (bot->getClass() == CLASS_SHAMAN && si->SpellFamilyName == SPELLFAMILY_SHAMAN && si->GetFirstRankSpell()->Id == 51490)
        {
            Unit* tsFoe = foe ? foe : bot->GetVictim();
            // nor on an enemy that is rooted already or that would leap straight back
            if (tsFoe && tsFoe->IsPlayer() && (bot->GetDistance(tsFoe) > 10.f || tsFoe->HasAuraType(SPELL_AURA_MOD_ROOT) || FarLeapWithin(tsFoe)))
            {
                Hit(bot, R_TSTORM_HELD);
                return true;
            }
        }
        if (!si->IsPositive() && target && target != bot && (bot->HasAura(16188) || bot->HasAura(17116)))
        {
            Hit(bot, R_NS_KEPT);
            return true;
        }
        if (si->GetFirstRankSpell()->Id == 52127)
        {
            bool hold = RestoSolo(bot) && (bot->duel || bot->GetCombatManager().HasPvPCombat());
            for (uint32 es : { 974u, 32593u, 32594u, 49283u, 49284u })
                if (bot->HasAura(es, bot->GetGUID()))
                    hold = true;
            if (hold)
            {
                Hit(bot, R_WATER_SHIELD_HELD);
                return true;
            }
        }
        bool healCanGo = !bot->HasUnitFlag(UNIT_FLAG_SILENCED);
        if (healCanGo)
        {
            healCanGo = false;
            for (uint32 first : { 331u, 8004u, 8936u, 50464u, 5185u, 2061u, 2060u, 19750u, 635u })
                if (uint32 id = KnownRank(bot, first); id && !bot->GetSpellHistory()->HasCooldown(id))
                    healCanGo = true;
        }
        bool harmful = dmg || (cfg.healStartPct && !si->IsPositive());
        if (harmful && healCanGo && (cfg.healStartPct || !bot->GetMap()->IsBattlegroundOrArena()) && target && target != bot && bot->IsValidAttackTarget(target)
            && si->GetAllEffectsMechanicMask() == 0 && !si->HasEffect(SPELL_EFFECT_INTERRUPT_CAST)
            && Amdwow::TalentVariants::IsHealerSpec(bot) && bot->GetHealthPct() < HealHp(bot, StyleOf(bot)))
        {
            Hit(bot, R_HEALER_DMG_HELD);
            return true;
        }
    }
    if (target && IsDecoy(target) && !si->IsPositive() && DecoyOwner(bot, target))
    {
        Hit(bot, R_DECOY_CAST);
        return true;
    }
    if (bot->GetMap()->IsBattlegroundOrArena() && !si->IsPositive())
    {
        constexpr uint32 SEED_MIN = 3;
        if (first == 27243 && target)
        {
            uint32 n = 0;
            for (auto const& ref : bot->GetMap()->GetPlayers())
                if (Player* x = ref.GetSource(); x && x->IsAlive() && bot->IsValidAttackTarget(x) && x->IsWithinDistInMap(target, 15.f))
                    ++n;
            if (n < SEED_MIN)
            {
                Hit(bot, R_SEED_HELD);
                return true;
            }
        }
        constexpr float HEALER_DMG_HP = 80.f;
        if (target && target != bot && bot->IsValidAttackTarget(target) && si->GetAllEffectsMechanicMask() == 0
            && (si->HasEffect(SPELL_EFFECT_SCHOOL_DAMAGE) || si->HasAura(SPELL_AURA_PERIODIC_DAMAGE)) && Amdwow::TalentVariants::IsHealerSpec(bot))
        {
            bool hurt = bot->GetHealthPct() < HEALER_DMG_HP;
            if (Group* g = bot->GetGroup(); g && !hurt)
                for (GroupReference* r = g->GetFirstMember(); r && !hurt; r = r->next())
                    if (Player* m = r->GetSource(); m && m->IsAlive() && m->IsInMap(bot) && m->GetHealthPct() < HEALER_DMG_HP && bot->GetDistance(m) < 40.f)
                        hurt = true;
            if (hurt)
            {
                Hit(bot, R_HEALER_DMG_HELD);
                return true;
            }
        }
    }
    if (first == 1499 || first == 60192)
    {
        Unit* ft = foe ? foe : bot->GetVictim();
        if (ft && ft->IsPlayer() && ft->HasAuraType(SPELL_AURA_PERIODIC_DAMAGE))
        {
            Hit(bot, R_FREEZE_HELD_DOT);
            return true;
        }
    }
    if (!gAmdwowOwnKitCheck && foe && target == foe && foe->IsAlive() && !si->IsPositive())
    {
        auto top = [&](uint32 firstRank)
        {
            uint32 best = 0;
            for (uint32 id = firstRank; id; id = sSpellMgr->GetNextSpellInChain(id))
                if (bot->HasSpell(id))
                    best = id;
            return best;
        };
        if (bot->getClass() == CLASS_MAGE && si->CalcCastTime(bot) > 0 && PlayerbotAI::IsMelee(foe) && !bot->HasUnitFlag(UNIT_FLAG_SILENCED)
            && bot->GetPowerPct(POWER_MANA) > 15.f && bot->IsWithinLOSInMap(foe) && !foe->HasAuraType(SPELL_AURA_MOD_ROOT)
            && !Controlled(foe) && !SnareImmune(bot, foe) && !ReflectionLeftMs(foe))
        {
            float d = bot->GetDistance(foe);
            uint32 nova = top(122), bw = top(11113);
            if (bw && !bot->GetSpellHistory()->HasCooldown(bw) && d <= 8.f && (!nova || bot->GetSpellHistory()->HasCooldown(nova)))
            {
                Hit(bot, R_TALENT_HOLD);
                return true;
            }
            if (bot->HasSpell(31589) && !bot->GetSpellHistory()->HasCooldown(31589) && d < 30.f && !foe->HasAura(31589) && !foe->HasAura(31224))
            {
                Hit(bot, R_TALENT_HOLD);
                return true;
            }
        }
        bool const metaFights = bot->HasAura(47241) && bot->GetHealthPct() >= 60.f;
        if (bot->getClass() == CLASS_WARLOCK && si->CalcCastTime(bot) > 0 && PlayerbotAI::IsMelee(foe) && bot->GetDistance(foe) <= 8.f
            && !si->HasAura(SPELL_AURA_MOD_FEAR) && !metaFights
            && first != 48181
            && !bot->HasUnitFlag(UNIT_FLAG_SILENCED) && bot->IsWithinLOSInMap(foe) && !foe->HasAuraType(SPELL_AURA_MOD_ROOT)
            && !Controlled(foe) && !ImmuneTarget(bot, foe) && !foe->HasAura(46924) && !foe->HasAura(18499) && !foe->HasAura(6346))
        {
            // off cooldown, and the melee isn't immune to it (Lichborne, Will of the Forsaken: Death Coil still works)
            auto canGo = [&](uint32 firstRank)
            {
                uint32 id = top(firstRank);
                return id && !bot->GetSpellHistory()->HasCooldown(id) && !foe->IsImmunedToSpell(sSpellMgr->GetSpellInfo(id));
            };
            bool const fears = foe->GetDiminishing(DIMINISHING_FEAR) < DIMINISHING_LEVEL_IMMUNE && !FearWaitsForKick(bot);
            if (canGo(6789) || (fears && (canGo(5484) || canGo(5782))))
            {
                Hit(bot, R_LOCK_MELEE_HOLD);
                return true;
            }
        }
        // Blood Strike and Heart Strike cost the same Blood rune: a death knight with the Heart Strike talent leaves the
        // stock Blood Strike once its disease is on the target
        if (first == 45902 && bot->getClass() == CLASS_DEATH_KNIGHT && bot->HasSpell(55050)
            && (foe->HasAura(55095, bot->GetGUID()) || foe->HasAura(55078, bot->GetGUID())))
            if (uint32 hs = top(55050); hs && !bot->GetSpellHistory()->HasCooldown(hs))
            {
                Hit(bot, R_TALENT_HOLD);
                return true;
            }
    }
    if (first == 1978)
    {
        Unit* st = foe ? foe : bot->GetVictim();
        if (st)
            for (auto const& [aid, app] : st->GetAppliedAuras())
                if (app->GetBase()->GetCasterGUID() == bot->GetGUID() && app->GetBase()->GetSpellInfo()->GetFirstRankSpell()->Id == 3034)
                {
                    Hit(bot, R_SERPENT_HELD_VIPER);
                    return true;
                }
    }
    if (first == 59752)
    {
        Hit(bot, R_STOCK_EMFH);
        return true;
    }
    if (first == 7294 && bot->getClass() == CLASS_PALADIN && bot->GetMostPointsTalentTree() == 0)
        for (uint32 a : { KnownRank(bot, 19746), KnownRank(bot, 465) })
            if (a && bot->HasAura(a, bot->GetGUID()))
            {
                Hit(bot, R_HOLY_AURA_KEPT);
                return true;
            }
    if (first == 465 && bot->getClass() == CLASS_PALADIN && bot->GetMostPointsTalentTree() == 0)
        if (uint32 a = KnownRank(bot, 19746); a && bot->HasAura(a, bot->GetGUID()))
        {
            Hit(bot, R_HOLY_AURA_KEPT);
            return true;
        }
    if (!gAmdwowOwnKitCheck && first == 31884)
        if (Unit* at = foe ? foe : bot->GetVictim(); RetAwWaits(bot, at))
        {
            Hit(bot, R_RET_AW_HELD);
            return true;
        }
    if (!gAmdwowOwnKitCheck && first == 31884)
        if (Unit* at = foe ? foe : bot->GetVictim(); HolyAwWaits(bot, at))
            return true;
    if (!gAmdwowOwnKitCheck && BurstWaits(bot, first, foe ? foe : bot->GetVictim()))
    {
        Hit(bot, R_BURST_WAITS);
        return true;
    }
    if (!gAmdwowOwnKitCheck && first == 46924)
        if (Unit* at = foe ? foe : bot->GetVictim(); BladestormWaits(bot, at))
        {
            Hit(bot, R_BLADESTORM_HELD);
            return true;
        }
    if (!gAmdwowOwnKitCheck && first == 498 && !bot->HasAura(25771) && (OffCd(bot, 642) || LayOnHandsReady(bot)))
    {
        Hit(bot, R_DP_HELD);
        return true;
    }
    if (!gAmdwowOwnKitCheck && bot->getClass() == CLASS_MAGE && first != 118 && target && target != bot && !si->IsPositive()
        && MagePolyOpenerDue(bot, target))
    {
        Hit(bot, R_POLY_OPEN_HELD);
        return true;
    }
    if (first == 118 && target && target->IsPlayer() && target->GetHealthPct() >= 95.f && bot->GetHealthPct() >= 70.f)
    {
        Hit(bot, R_SHEEP_HELD_FULL);
        AmdwowPolyHeldNote(bot, target, "target at 95 % or more and the mage at 70 % or more");
        return true;
    }
    if ((first == 2139 || first == 19244) && target && target->IsPlayer() && bot->IsValidAttackTarget(target) && InterruptSavedForHeal(target))
    {
        Hit(bot, R_INT_SAVED);
        return true;
    }
    // A queued next-swing spell (Shadow Cleave 50581, ON_NEXT_SWING) is
    // cancelled when a cast-time spell starts, so the stock rotation never lets the swing land. While a Shadow Cleave is the pending
    // melee spell and the target is in melee range, stock cast-time spells wait for the swing (about one weapon speed, bounded
    // by the range test); instants go through. Our own design: the cancel-by-cast-time cause is inferred from logs,
    // not read from the core.
    if (bot->getClass() == CLASS_WARLOCK && target && si->CalcCastTime() > 0)
        if (Spell* pend = bot->GetCurrentSpell(CURRENT_MELEE_SPELL); pend && pend->GetSpellInfo()->Id == 50581)
        {
            bool inRange = bot->IsWithinMeleeRange(target), swinging = bot->GetVictim() == target;
            int32 timer = int32(bot->getAttackTimer(BASE_ATTACK));   // can be negative for one update
            if (inRange && swinging && timer <= 1500)
            {
                Hit(bot, R_CLEAVE_HELD);
                return true;
            }
            // logging: a stock cast-time spell starts over a pending cleave and the hold does not apply (it cancels the cleave)
            if (AmdwowBotVerifyActive())
                AmdwowBotVerifyMark(Acore::StringFormat("CLEAVE not held {} for {}: inMeleeRange {} victim==target {} meleeState {} attackTimer {} ms speed {} ms",
                    bot->GetName(), si->SpellName[0], inRange ? 1 : 0, swinging ? 1 : 0, bot->HasUnitState(UNIT_STATE_MELEE_ATTACKING) ? 1 : 0, timer,
                    bot->GetAttackTime(BASE_ATTACK)));
        }
    // interrupt counterplay (see JukeHeld): the stock rotation's cast-time spells wait while an enemy interrupt is ready and in reach
    if (!gAmdwowOwnKitCheck && JukeHeld(bot, si, target))
        return true;
    // the stock Agony (980) / Elements (1490) nodes wait for the curse chosen for this target (ChosenCurseFirst)
    if ((first == 980 || first == 1490) && target && bot->getClass() == CLASS_WARLOCK && PlayerbotAI::IsPlayerSide(target))
        if (uint32 pick = ChosenCurseFirst(bot, target); pick && pick != first && (CurseCanFire(bot, target) || ChosenCurseUp(bot, target, pick)))
        {
            Hit(bot, R_CURSE_HELD);
            return true;
        }
    if (first == 348 && target && bot->getClass() == CLASS_WARLOCK && ImmolateReplacesUA(bot, target))
        return true;
    // our Curse of Exhaustion (the snare on a melee) is not overwritten by the stock Agony / Elements (one curse per warlock)
    if ((first == 980 || first == 1490) && target && bot->getClass() == CLASS_WARLOCK && PlayerbotAI::IsPlayerSide(target) && ChosenCurseUp(bot, target, 18223))
    {
        Hit(bot, R_CURSE_HELD);
        return true;
    }
    // against a player the Felhunter's Spell Lock is FelhunterLock's
    // alone (human reaction 250-700 ms, heals first); player-side summons too (else pet locks go on Water
    // Elementals / Mirror Images). The stock "spell lock" action has no delay and, once the Felhunter casts
    // it, would win the shared 24 s cooldown first. FelhunterLock casts through Pet::CastSpell and never passes here.
    if (first == 19244 && target && PlayerbotAI::IsPlayerSide(target) && bot->IsValidAttackTarget(target))
    {
        Hit(bot, R_STOCK_LOCK_HELD);
        return true;
    }
    if (bot->getClass() == CLASS_MAGE)
    {
        if (first == 31687)
        {
            Creature* elem = ObjectAccessor::GetCreature(*bot, bot->GetPetGUID());
            if (elem && elem->IsAlive())
            {
                Hit(bot, R_ELEMENTAL_HELD);
                return true;
            }
        }
        if (first == 11958)
        {
            auto OnCd = [&](uint32 id) { return bot->HasSpell(id) && bot->GetSpellHistory()->HasCooldown(id); };
            auto Known = [&](uint32 firstRank) -> uint32
            {
                for (uint32 id = sSpellMgr->GetLastSpellInChain(firstRank); id; id = sSpellMgr->GetPrevSpellInChain(id))
                    if (bot->HasSpell(id))
                        return id;
                return 0;
            };
            uint32 block = Known(45438), barrier = Known(11426), nova = Known(122);
            bool need = (block && OnCd(block)) || ((!barrier || OnCd(barrier)) && nova && OnCd(nova));
            if (!need)
            {
                Hit(bot, R_COLD_SNAP_HELD);
                return true;
            }
        }
    }
    uint32 ccMask = si->GetAllEffectsMechanicMask() & ((1 << MECHANIC_POLYMORPH) | (1 << MECHANIC_FEAR));
    if ((bot->getClass() == CLASS_MAGE || bot->getClass() == CLASS_WARLOCK) && foe && foe->IsInWorld() && foe->IsInMap(bot) && !si->IsPositive()
        && ccMask && (!duel || !target || target == opp || target == bot))
    {
        if (target && target == foe)
        {
            DiminishingGroup dg = GetDiminishingReturnsGroupForSpell(si, false);
            bool spellImmune = foe->IsImmunedToSpell(si);
            if (spellImmune || (dg != DIMINISHING_NONE && foe->GetDiminishing(dg) >= DIMINISHING_LEVEL_IMMUNE))
            {
                ++ccImmuneHeld;
                Hit(bot, spellImmune ? R_CC_IMMUNE_SPELL : R_CC_IMMUNE_DR);
                return true;
            }
        }
        // with the break allowance on, Fear holds through ticks: only Polymorph minds the caster's own DoTs
        if (ccMask & ((1 << MECHANIC_POLYMORPH) | (cfg.ccBreakPct ? 0 : (1 << MECHANIC_FEAR))))
            for (auto const& [id, app] : foe->GetAppliedAuras())
            {
                Aura const* a = app->GetBase();
                if (a->GetCasterGUID() == bot->GetGUID() && a->GetDuration() > 1000 && a->HasEffectType(SPELL_AURA_PERIODIC_DAMAGE))
                {
                    ++ccOwnDotHeld;
                    Hit(bot, R_CC_OWN_DOT);
                    AmdwowPolyHeldNote(bot, foe, "own damage over time on the target would break it");
                    return true;
                }
            }
        constexpr float POLY_MIN_HP = 90.f, POLY_WORSE = 15.f, POLY_LAST_HP = 35.f;
        if (bot->getClass() == CLASS_MAGE && (ccMask & (1 << MECHANIC_POLYMORPH)) && (duel || bot->GetVictim() == foe || bot->GetTarget() == foe->GetGUID())
            && foe->GetHealthPct() < POLY_MIN_HP)
        {
            (void)POLY_WORSE; (void)POLY_LAST_HP;
            ++polyHealthHeld;
            Hit(bot, R_POLY_HEALTH);
            AmdwowPolyHeldNote(bot, foe, "fight target below 90 %");
            return true;
        }
    }
    if (cfg.hunterKite && bot->getClass() == CLASS_HUNTER && !gAmdwowOwnKitCheck && (first == 13813 || first == 13795))
        if (PlayerbotAI* hai = GET_PLAYERBOT_AI(bot))
        {
            uint32 on = 0;
            bool const melee = HunterMeleeFoe(bot, &on) != nullptr;
            Player* nearOne = bot->duel ? bot->duel->Opponent : (bot->GetVictim() ? bot->GetVictim()->ToPlayer() : nullptr);
            bool const hugged = nearOne && nearOne->IsInMap(bot) && nearOne->IsWithinMeleeRange(bot);
            if (((melee && on < 2) || (!melee && hugged)) && bot->HasSpell(SpellId(hai, "black arrow")))
            {
                Hit(bot, R_BA_TRAP_HELD);
                return true;
            }
        }
    if (!gAmdwowOwnKitCheck && first == 781 && cfg.hunterKite && bot->getClass() == CLASS_HUNTER)
    {
        uint32 on = 0;
        if (HunterMeleeFoe(bot, &on) && on < 2)
        {
            ++kiteStockEscapeHeld;
            Hit(bot, R_STOCK_ESCAPE);
            return true;
        }
    }
    uint32 meleeOnMe = 0;
    Player* hfoe = cfg.hunterKite && bot->getClass() == CLASS_HUNTER && !si->IsPositive() ? HunterMeleeFoe(bot, &meleeOnMe) : nullptr;
    if (hfoe)
    {
        Player* opp = hfoe;
        if (PlayerbotAI* hai = GET_PLAYERBOT_AI(bot))
        {
            bool dot = first == 13813 || first == 13795;   // Explosive Trap, Immolation Trap
            for (SpellEffectInfo const& e : si->GetEffects())
                if (e.IsEffect() && e.ApplyAuraName == SPELL_AURA_PERIODIC_DAMAGE)
                    dot = true;
            if (dot && first != 53301   // Explosive Shot stays (Survival's main shot, 2 s)
                && CdLeft(bot, SpellId(hai, "scatter shot")) <= HUNTER_CHAIN_IMMINENT_MS && FreezeCdLeft(bot, hai) <= HUNTER_CHAIN_IMMINENT_MS
                && HunterDotHoldLeft(bot, bot->GetDistance(opp) <= HUNTER_HOLD_NEAR_YD, first))
            {
                ++kiteDotHeld;
                Hit(bot, R_DOT_HOLD);
                return true;
            }
            if (uint32 ct = si->CalcCastTime(); ct > 0 && !si->IsChanneled() && !Controlled(opp) && !opp->HasAuraType(SPELL_AURA_MOD_ROOT)
                && !(opp->IsNonMeleeSpellCast(false, false, true) && !opp->isMoving()))
            {
                float gap = bot->GetDistance(opp) - 5.f;
                float ms = gap <= 0.f ? 0.f : gap / std::max(0.5f, opp->GetSpeed(MOVE_RUN)) * 1000.f;
                if (ms < float(ct) + 300.f)
                {
                    ++kiteCastHeld;
                    Hit(bot, R_CAST_SHOT);
                    return true;
                }
            }
            if (!gAmdwowOwnKitCheck && meleeOnMe < 2 && (first == 781 || first == 19503 || first == 5116 || first == 2974 || first == 13809 || first == 1499
                                        || first == 60192))
            {
                ++kiteStockEscapeHeld;
                Hit(bot, R_STOCK_ESCAPE);
                return true;
            }
        }
    }
    if (!duel)
        return false;   // the bystander rule below is about duel pairs standing next to each other
    bool cleaveBuff = first == 12328 || first == 13877 || first == 51690 || first == 46924;
    if (si->IsPositive() && !cleaveBuff)
        return false;   // party buffs and heals with a radius (shouts, auras) hit no enemy
    for (SpellEffectInfo const& e : si->GetEffects())
    {
        if (!e.IsEffect())
            continue;
        if (e.HasRadius())
            radius = std::max(radius, e.CalcRadius(bot));
        if (e.ChainTarget > 1)
            radius = std::max(radius, 10.f);   // chain jumps (Cleave, Multi-Shot, Chain Lightning/Heal): about 10 yd
    }
    switch (first)
    {
        case 12328: case 13877: case 51690: case 46924:   // Sweeping Strikes, Blade Flurry, Killing Spree, Bladestorm
            radius = std::max(radius, 8.f);
            break;
        case 27243: case 1949:                             // Seed of Corruption (15 yd explosion), Hellfire (10 yd)
            radius = std::max(radius, 15.f);
            break;
        default:
            break;
    }
    if (radius <= 0.f)
        return false;
    float reach = radius + DUEL_AOE_MARGIN_YD;
    for (auto const& ref : bot->GetMap()->GetPlayers())
    {
        Player* x = ref.GetSource();
        if (!x || x == bot || x == opp || !x->IsAlive() || !x->IsInWorld())
            continue;
        if (!bot->IsWithinDistInMap(x, reach) && !(target && target->IsInMap(bot) && target->IsWithinDistInMap(x, reach)))
            continue;
        if (bot->IsValidAttackTarget(x))
            return true;
    }
    return false;
}

bool AmdwowBotHoldsFlee(Player* bot)
{
    if (!bot || !bot->IsInWorld() || !cfg.hunterKite || bot->getClass() != CLASS_HUNTER)
        return false;
    if (!bot->duel && (!cfg.scope || !bot->GetCombatManager().HasPvPCombat()))
        return false;
    uint32 onMe = 0;
    if (!HunterMeleeFoe(bot, &onMe) || onMe >= 2)
        return false;
    ++kiteFleeHeld;
    Hit(bot, R_STOCK_FLEE);
    return true;
}

bool AmdwowBotKeepsShadowform(Player* bot)
{
    constexpr float SHADOWFORM_KEEP_HP = 30.f;
    if (!bot || !bot->IsInWorld() || !cfg.on || bot->GetHealthPct() < SHADOWFORM_KEEP_HP)
        return false;
    if (!(bot->duel && bot->duel->State == DUEL_STATE_IN_PROGRESS) && !(cfg.scope && bot->GetCombatManager().HasPvPCombat()))
        return false;
    Hit(bot, R_SHADOWFORM_KEPT);
    return true;
}

// Called from mod-playerbots AttackersValue: the enemy players on the bot or its group in the open world. Creatures get there by their threat list, players
// have none, so nothing that asks for a second enemy (area buttons, damage over time on others) ever saw one outside battlegrounds.
void AmdwowAddWorldAttackers(Player* bot, std::unordered_set<Unit*>& out)
{
    if (!cfg.on || !cfg.scope || bot->duel)
        return;
    AnyOfUs(bot, [&](Player* m)
    {
        for (auto const& [guid, ref] : m->GetCombatManager().GetPvPCombatRefs())
            if (Player* x = ref->GetOther(m)->ToPlayer(); x && x->IsInMap(bot) && bot->IsWithinDist(x, 40.f) && !x->IsPolymorphed() && FightsUs(bot, x))
                out.insert(x);
        return false;
    });
}

bool AmdwowBotHoldsPoison(Player* bot)
{
    if (!bot || !bot->IsInWorld())
        return false;
    if (LabDuellist(bot) && !(bot->duel && bot->duel->State == DUEL_STATE_IN_PROGRESS))
        return true;
    if ((bot->duel && bot->duel->State == DUEL_STATE_IN_PROGRESS) || bot->GetCombatManager().HasPvPCombat())
    {
        ++poisonsHeld;
        Hit(bot, R_POISON_HELD);
        return true;
    }
    return false;
}

class amdwow_botpvp_sight : public AllSpellScript
{
public:
    amdwow_botpvp_sight() : AllSpellScript("amdwow_botpvp_sight", { ALLSPELLHOOK_ON_SPELL_CHECK_CAST }) { }

    void OnSpellCheckCast(Spell* spell, bool strict, SpellCastResult& res) override
    {
        // developer log: the refusing result, one MARK per bot and
        // result per 4 s. Reads only.
        if (res != SPELL_CAST_OK && spell && AmdwowBotVerifyActive() && sSpellMgr->GetFirstSpellInChain(spell->GetSpellInfo()->Id) == 879)
            if (Player* p = spell->GetCaster() ? spell->GetCaster()->ToPlayer() : nullptr; p && GET_PLAYERBOT_AI(p))
            {
                thread_local std::unordered_map<uint64, uint64> last;
                uint64& at = last[(uint64(p->GetGUID().GetCounter()) << 16) ^ uint64(res)];
                if (!at || NowMs() - at >= 4000)
                {
                    at = NowMs();
                    AmdwowBotVerifyMark(Acore::StringFormat("EXOREJECT {}: result {} (aow {}, moving {}, gcd {})", p->GetName(), uint32(res),
                        p->HasAura(59578) ? 1 : 0, p->isMoving() ? 1 : 0, p->GetSpellHistory()->HasGlobalCooldown(spell->GetSpellInfo()) ? 1 : 0));
                }
            }
        if (res != SPELL_CAST_OK || !spell || spell->IsTriggered())
            return;
        Player* bot = spell->GetCaster() ? spell->GetCaster()->ToPlayer() : nullptr;
        if (!bot || !GET_PLAYERBOT_AI(bot))
            return;
        if (spell->GetSpellInfo()->HasAura(SPELL_AURA_MOUNTED) && DuelLab::Used(bot->GetGUID().GetRawValue()))
        {
            res = SPELL_FAILED_NOT_HERE;
            ++labMountsBlocked;
            return;
        }
        if (bot->getClass() == CLASS_PALADIN && spell->GetSpellInfo()->Id == 4987)
            if (Unit* c = spell->m_targets.GetUnitTarget())
                for (auto const& [aid, app] : c->GetAppliedAuras())
                    if (!app->IsPositive() && sSpellMgr->GetFirstSpellInChain(aid) == 30108)
                    {
                        res = SPELL_FAILED_NOTHING_TO_DISPEL;
                        return;
                    }
        Unit* t = spell->m_targets.GetUnitTarget();
        // while its target is kiting, the shared judgement cooldown is Justice's (see PaladinPlay)
        uint32 sid = spell->GetSpellInfo()->Id;
        if (cfg.paladinPlay && (sid == 20271 || sid == 53408) && bot->getClass() == CLASS_PALADIN && t && t->IsPlayer() && PalKiting(bot, t))
        {
            res = SPELL_FAILED_NOT_READY;
            return;
        }
        if (!t && !spell->GetSpellInfo()->IsPositive())   // an area spell around the bot is a button at the player it has selected
            if (Unit* sel = bot->GetSelectedUnit(); sel && bot->CanSeeOrDetect(sel))
                t = sel;
        if (!t || t == bot || !t->IsInWorld() || bot->IsFriendlyTo(t))
            return;
        if (bot->CanSeeOrDetect(t))
        {
            if (strict && !IsRealPlayer(bot) && Surprised(bot, t) && !RecentMasterOrder(bot))
            {
                res = SPELL_FAILED_DONT_REPORT;
                Hit(bot, R_SURPRISED);
            }
            return;
        }
        LostSight(bot, t);
        res = SPELL_FAILED_BAD_TARGETS;
        ++unseenCastsBlocked;
        Note(bot, Acore::StringFormat("cast {} at {} blocked: target not seen (stealth/invisible)", spell->GetSpellInfo()->SpellName[0], t->GetName()));
    }
};

class amdwow_botpvp_spell : public AllSpellScript
{
public:
    amdwow_botpvp_spell() : AllSpellScript("amdwow_botpvp_spell", { ALLSPELLHOOK_ON_SPELL_CHECK_CAST }) { }

    void OnSpellCheckCast(Spell* spell, bool strict, SpellCastResult& res) override
    {
        if (res != SPELL_CAST_OK || !cfg.on)
            return;
        if (PetHeld(spell) || (strict && AnswerHeld(spell)) || AreaHeld(spell, strict) || IceLanceHeld(spell) || (strict && WeakButtonHeld(spell)))   // strict: when a cast starts, not again when its bar is full
        {
            res = SPELL_FAILED_DONT_REPORT;
            return;
        }
        if (moduleBreakCast || !cfg.breakCc)
            return;
        uint32 id = spell->GetSpellInfo()->Id;
        if (id != SPELL_EMFH && id != SPELL_WOTF)
            return;
        Player* bot = spell->GetCaster() ? spell->GetCaster()->ToPlayer() : nullptr;
        if (!bot || !GET_PLAYERBOT_AI(bot) || IsRealPlayer(bot))
            return;
        if (!bot->duel && (!cfg.scope || !bot->GetCombatManager().HasPvPCombat()))
            return;
        if (RecentMasterOrder(bot))   // the master told it (e.g. "cast every man for himself"): his order wins
            return;
        Hit(bot, R_STOCK_EMFH);
        res = SPELL_FAILED_DONT_REPORT;
    }

private:
    // The answers a bot gives to what an enemy did to it: emergency buttons, freeing itself, dispels. The stock triggers and the kit press them in the tick
    // their condition comes true: in duels often within 0.2 s of an enemy's effect (Master's Call, Icebound
    // Fortitude, Evasion, Anti-Magic Shell, Shield Wall), far more often than by chance.
    // This hook runs before the core's own checks, so the wish also begins while the global cooldown runs.
    static bool AnswerHeld(Spell* spell)
    {
        Player* bot = spell->GetCaster() ? spell->GetCaster()->ToPlayer() : nullptr;
        if (!bot || alreadyReacted || moduleBreakCast || spell->IsTriggered() || !GET_PLAYERBOT_AI(bot) || IsRealPlayer(bot))
            return false;
        if (!AnswersPlayers(bot))
            return false;
        SpellInfo const* si = spell->GetSpellInfo();
        if (!bot->GetSpellHistory()->IsReady(si, spell->m_CastItem ? spell->m_CastItem->GetEntry() : 0))
            return false;
        bool held = false;
        Rule rule = R_ANSWER_REACT;
        switch (uint32 const r1 = si->GetFirstRankSpell()->Id)
        {
            // Heroic Fury, Hand of Freedom, Escape Artist, Berserker Rage, Master's Call, Blink, Travel Form, Dash: from the age of what they answer
            case 60970: case 1044: case 20589: case 18499: case 53271: case 1953: case 783: case 1850:
                held = BreakTooFast(bot, r1 == 18499) || (r1 == 1953 && LeapTooFast(bot, bot->GetVictim()));
                rule = R_BREAK_REACT;
                break;
            case 122: case 11113: case 31661: case 120:                              // Frost Nova, Blast Wave, Dragon's Breath, Cone of Cold
            case 8122: case 5484: case 30283: case 5246: case 20549:                 // Psychic Scream, Howl of Terror, Shadowfury, Intimidating Shout, War Stomp
            case 51490: case 2484: case 50516:                                       // Thunderstorm, Earthbind Totem, Typhoon
            case 781: case 2974: case 19503: case 13809: case 1499: case 34600:      // Disengage, Wing Clip, Scatter Shot, Frost, Freezing and Snake Trap
            case 100: case 20252: case 16979: case 49376: case 36554: case 49576:    // after an enemy that got away: Charge, Intercept, Feral Charge, Shadowstep, Death Grip
            {
                Unit* foe = spell->m_targets.GetUnitTarget();
                held = LeapTooFast(bot, foe && foe != bot ? foe : bot->GetVictim());
                break;
            }
            case 871: case 12975: case 55694: case 23920: case 20230:                // Shield Wall, Last Stand, Enraged Regeneration, Spell Reflection, Retaliation
            case 642: case 498: case 1022: case 6940: case 633: case 31821:          // Divine Shield, Divine Protection, Hand of Protection, Hand of Sacrifice, Lay on Hands, Aura Mastery
            case 19263: case 5384:                                                   // Deterrence, Feign Death
            case 1856: case 31224: case 5277:                                        // Vanish, Cloak of Shadows, Evasion
            case 33206: case 47585: case 47788: case 19236:                          // Pain Suppression, Dispersion, Guardian Spirit, Desperate Prayer
            case 30823: case 8177:                                                   // Shamanistic Rage, Grounding Totem
            case 45438: case 66: case 11958:                                         // Ice Block, Invisibility, Cold Snap
            case 48020: case 6229:                                                   // Demonic Circle: Teleport, Shadow Ward
            case 22812: case 61336: case 22842: case 16689:                          // Barkskin, Survival Instincts, Frenzied Regeneration, Nature's Grasp
            case 48792: case 48707: case 51052: case 49039: case 55233: case 48982: case 48743:   // Icebound Fortitude, Anti-Magic Shell and Zone, Lichborne, Vampiric Blood, Rune Tap, Death Pact
            case 20594: case 58984:                                                  // Stoneform, Shadowmeld
                held = AnswerTooFast(bot, ANSWER_DEFENSE);
                break;
            default:
                if (si->IsPositive() && spell->m_CastItem && si->HasEffect(SPELL_EFFECT_HEAL))   // healthstone, potion
                    held = AnswerTooFast(bot, ANSWER_DEFENSE);
                else if (Unit* t = spell->m_targets.GetUnitTarget(); si->HasEffect(SPELL_EFFECT_DISPEL) && t && bot->IsFriendlyTo(t))
                    held = AnswerTooFast(bot, ANSWER_DISPEL);
                break;
        }
        if (!held || RecentMasterOrder(bot))
            return false;
        Hit(bot, rule);
        return true;
    }
    // Area damage beside a friend's sheep (AreaBreaksControl), for the bot and its pet. Not for ticks and pulses that are already running: a real totem goes on
    // too, and a channel is stopped by AreaChannelStop. An order of a real master goes first.
    static bool AreaHeld(Spell* spell, bool strict)
    {
        Unit* caster = spell->GetCaster() ? spell->GetCaster()->ToUnit() : nullptr;
        if (!caster || spell->IsTriggered() || caster->IsTotem())
            return false;
        Player* bot = caster->GetCharmerOrOwnerPlayerOrPlayerItself();
        if (!bot || !GET_PLAYERBOT_AI(bot) || IsRealPlayer(bot))
            return false;
        SpellInfo const* si = spell->GetSpellInfo();
        Position const* dst = spell->m_targets.HasDst() ? spell->m_targets.GetDstPos() : nullptr;
        if (!AreaBreaksControl(caster, si, spell->m_targets.GetUnitTarget(), dst, strict ? int32(si->CalcCastTime(caster)) : 0) || RecentMasterOrder(bot))
            return false;
        Hit(bot, R_AREA_CONTROL);
        return true;
    }
    // A pet's taunt and the Felguard's Intercept at a player. AmdwowPetAutocast has them off against players, but the switch is only set when its owner's turn
    // comes: a pet sent at a player out of peace goes first. Asked at the cast itself.
    static bool PetHeld(Spell* spell)
    {
        Unit* caster = spell->GetCaster() ? spell->GetCaster()->ToUnit() : nullptr;
        if (!caster || !caster->IsPet() || spell->IsTriggered())
            return false;
        Unit* target = spell->m_targets.GetUnitTarget();
        Player* bot = caster->GetOwner() ? caster->GetOwner()->ToPlayer() : nullptr;
        if (!target || !target->IsPlayer() || !bot || !GET_PLAYERBOT_AI(bot) || IsRealPlayer(bot) || RealMaster(bot))
            return false;
        std::string_view const n = spell->GetSpellInfo()->SpellName[LOCALE_enUS];
        return AmdwowPetThreat(n) || n == "Intercept";
    }
    // Buttons that lose to another under our damage rules, whoever asks for them (stock rotation, kit or one of the module's own rules). They were asked in
    // SpellUnsafeInner, which the module's own casts don't pass.
    static bool WeakButtonHeld(Spell* spell)
    {
        Player* bot = spell->GetCaster() ? spell->GetCaster()->ToPlayer() : nullptr;
        if (!bot || (bot->getClass() != CLASS_DRUID && bot->getClass() != CLASS_WARLOCK && bot->getClass() != CLASS_PRIEST && bot->getClass() != CLASS_WARRIOR))
            return false;
        PlayerbotAI* ai = GET_PLAYERBOT_AI(bot);
        if (!ai || IsRealPlayer(bot) || (!bot->duel && (!cfg.scope || !bot->GetCombatManager().HasPvPCombat())) || RecentMasterOrder(bot))
            return false;
        uint32 r1 = sSpellMgr->GetFirstSpellInChain(spell->GetSpellInfo()->Id);
        Unit* target = spell->m_targets.GetUnitTarget();
        if (bot->getClass() == CLASS_WARRIOR)
        {
            if (!ArmsKeepsRage(bot, r1, target && target != bot ? target : bot->GetVictim()))
                return false;
            Hit(bot, R_ARMS_RAGE_KEPT);
            return true;
        }
        if (bot->getClass() == CLASS_WARLOCK)
            return WarlockWeakCast(bot, r1, target);
        // Vampiric Touch: with ticks at x1, alone against a player Mind Flay does about twice the damage in the same time; from x2 on Vampiric Touch
        // leads. The stock rotation has two triggers for it, and only one was off. In a group it stays, for the mana it gives.
        if (bot->getClass() == CLASS_PRIEST)
            return r1 == 34914 && target && target->IsPlayer() && !bot->GetGroup() && TicksUnder(bot, 34914, VT_TICKS_PCT);
        uint8 tab = AiFactory::GetPlayerSpecTab(bot);
        if (tab != DRUID_TAB_FERAL && target && target->IsPlayer())
        {
            bool natureLocked = bot->GetSpellHistory()->IsSchoolLocked(SPELL_SCHOOL_MASK_NATURE);
            if ((r1 == 5570 || r1 == 8921) && WrathBeatsTicks(bot, target))
            {
                Hit(bot, R_DRUID_WEAK_CAST);
                return true;
            }
            if (r1 == 2912 && tab == DRUID_TAB_BALANCE && !natureLocked && !StarfirePays(bot, target))
            {
                Hit(bot, R_DRUID_WEAK_CAST);
                return true;
            }
        }
        // Force of Nature: 393k per press against 727k for the Wrath it replaces. Kept for moments
        // the druid can't cast Wrath (moving, ready interrupt). Pushback the treants put on a caster is not counted in that figure.
        // With the melee on it they are a body in between; Starfall, 38 % of a bar against 5, goes first.
        if (tab == DRUID_TAB_BALANCE && r1 == 33831 && OffCd(bot, KnownRank(bot, 48505)))
        {
            Hit(bot, R_DRUID_WEAK_CAST);
            return true;
        }
        if (tab == DRUID_TAB_BALANCE && r1 == 33831 && !bot->isMoving() && !CastLikelyCut(bot, target ? target : bot->GetVictim(), sSpellMgr->GetSpellInfo(KnownRank(bot, 5176))))
        {
            Hit(bot, R_DRUID_WEAK_CAST);
            return true;
        }
        // Wild Growth on itself alone: 74k healed per press against 937k for Nourish (heal-over-time ticks
        // are not scaled here). In a group it is left as it was.
        if (tab == DRUID_TAB_RESTORATION && r1 == 48438 && !bot->GetGroup())
        {
            Hit(bot, R_DRUID_WEAK_CAST);
            return true;
        }
        return false;
    }

    static bool IceLanceHeld(Spell* spell)
    {
        constexpr uint64 IN_THE_AIR_MS = 1000;
        constexpr uint32 LANCE_HELD_PCT = 250;
        if (sSpellMgr->GetFirstSpellInChain(spell->GetSpellInfo()->Id) != 30455)   // Ice Lance
            return false;
        Player* bot = spell->GetCaster() ? spell->GetCaster()->ToPlayer() : nullptr;
        if (!bot || bot->getClass() != CLASS_MAGE || bot->GetMostPointsTalentTree() != 2 || bot->isMoving())
            return false;
        PlayerbotAI* ai = GET_PLAYERBOT_AI(bot);
        if (!ai || IsRealPlayer(bot) || (!bot->duel && !bot->GetCombatManager().HasPvPCombat()) || RecentMasterOrder(bot))
            return false;
        Unit* t = spell->m_targets.GetUnitTarget();
        uint32 const frostbolt = SpellId(ai, "frostbolt"), deepFreeze = SpellId(ai, "deep freeze");
        if (!t || !frostbolt || bot->GetSpellHistory()->HasCooldown(frostbolt) || JukeWouldHold(bot, sSpellMgr->GetSpellInfo(frostbolt), t))
            return false;
        if (AmdwowSpellHitPct(bot, spell->GetSpellInfo()) >= LANCE_HELD_PCT)
            return true;
        if (!bot->HasAura(44544) && !bot->HasAura(74396) && !t->HasAuraState(AURA_STATE_FROZEN))   // Fingers of Frost, its two charges
            return t->GetHealthPct() > INSTANT_KILL_HP;
        int32 lean = -5;
        lean += FrostboltAgo(bot) < IN_THE_AIR_MS ? 30 : 0;
        lean += t->GetHealthPct() < 35.f ? 30 : 0;
        lean += CastLikelyCut(bot, t, sSpellMgr->GetSpellInfo(frostbolt)) ? 20 : 0;
        lean += PowerUp(bot) ? 10 : 0;
        lean -= deepFreeze && bot->HasSpell(deepFreeze) && bot->GetSpellHistory()->GetRemainingCooldown(deepFreeze) <= 3000 ? 20 : 0;   // the charge is for it
        return !Judges(bot, CH_ICE_LANCE, lean);
    }
};

void AddAmdwowBotPvpScripts()
{
    new amdwow_botpvp_sight();
    new amdwow_botpvp_player();
    new amdwow_botpvp_unit();
    new amdwow_botpvp_death();
    new amdwow_botpvp_countdown();
    new amdwow_botpvp_world();
    new amdwow_botpvp_commandscript();
    new amdwow_botpvp_spell();
}

// called by the patched AttackAction::Attack. A stealthed rogue picks and follows its player target but
// swings no auto attack: the swing takes it out of Stealth before the opener (e.g. "attack duel opponent" while
// the opener walks behind the target). The opener spell starts the auto attack itself. Nobody swings at
// a player under his own Hex, Blind, Polymorph ... either (OwnCcLanded stops the swing only once).
bool AmdwowBotHoldsStealthMelee(Player* bot, Unit* target)
{
    return bot && target && target->IsPlayer() && ((bot->getClass() == CLASS_ROGUE && bot->HasStealthAura()) || OwnCcOn(bot, target));
}

bool AmdwowBotTargetPinned(Player* bot, Unit* target)
{
    if (!bot || !target || !target->IsPlayer())
        return false;
    std::lock_guard l(pinLock);
    auto it = pins.find(bot->GetGUID().GetCounter());
    return it != pins.end() && it->second == target->GetGUID().GetCounter();
}

std::string AmdwowBotPvpWhyNot(Player* bot, std::string const& spell)
{
    PlayerbotAI* ai = bot ? GET_PLAYERBOT_AI(bot) : nullptr;
    uint32 id = ai ? SpellId(ai, spell) : 0;
    SpellInfo const* si = id ? sSpellMgr->GetSpellInfo(id) : nullptr;
    if (!si)
        return Acore::StringFormat("'{}' no spell id", spell);
    char const* rule = lastHitBot == bot->GetGUID().GetCounter() && lastHitRule < R_N && getMSTimeDiff(lastHitAt, getMSTime()) <= 5
        ? RULE_NAMES[lastHitRule] : "-";
    Unit* t = bot->GetVictim() ? bot->GetVictim() : bot->GetSelectedUnit();
    if (!t)
        return Acore::StringFormat("{} '{}' rule [{}] no target", id, spell, rule);
    return Acore::StringFormat("{} '{}' -> {} rule [{}] check {} d {:.1f} front {} los {} cd {}", id, spell, t->GetName(), rule,
        uint32(DryCast(bot, si, t, false)), bot->GetDistance(t), bot->HasInArc(float(M_PI), t) ? 1 : 0, bot->IsWithinLOSInMap(t) ? 1 : 0,
        bot->GetSpellHistory()->HasCooldown(id) ? 1 : 0);
}

bool AmdwowKitYieldOn() { return cfg.kitYieldGcd != 0; }

// the engine's rotation spell spellId is blocked by the global cooldown only: mark the bot when that spell is castable apart from the GCD against its victim
void AmdwowEngineGcdWanted(Player* bot, uint32 spellId)
{
    if (!cfg.kitYieldGcd || !bot || !spellId || !bot->IsInCombat())
        return;
    Unit* v = bot->GetVictim();
    SpellInfo const* si = sSpellMgr->GetSpellInfo(spellId);
    if (!v || !si || !bot->IsValidAttackTarget(v) || !v->IsPlayer())
        return;
    if (DryCast(bot, si, v, false, true) != SPELL_CAST_OK)
        return;
    std::lock_guard l(gcdWantLock);
    gcdWantAt[bot->GetGUID().GetCounter()] = NowMs();
}

bool AmdwowBotGcdPacing(Player* bot)
{
    if (!bot || !cfg.gcdPacing)
        return false;
    if (cfg.gcdPacing == 2 || (bot->duel && bot->duel->State == DUEL_STATE_IN_PROGRESS) || bot->GetCombatManager().HasPvPCombat()
        || (cfg.scope && bot->GetVictim() && bot->GetVictim()->IsPlayer())   // from the attack on, not only from the first hit
        || (cfg.scope && bot->IsAlive() && AmdwowInCityBattle(bot) && EnemyPlayerNear(bot, 40.f)))   // between two enemies there too, as in a battleground (else 1 to 3 s)
        return true;
    if (cfg.gcdPacing != 3 || !bot->IsInCombat())
        return false;
    Unit* v = bot->GetVictim();
    if (!v)
        v = bot->GetSelectedUnit();
    Creature* c = v ? v->ToCreature() : nullptr;
    if (!c || c->IsPet() || !c->IsAlive())
        return false;
    return c->isWorldBoss() || c->IsDungeonBoss() || c->GetCreatureTemplate()->rank == CREATURE_ELITE_WORLDBOSS
        || (c->IsSummon() && c->ToTempSummon()->GetSummonerGUID() == bot->GetGUID());
}

char const* AmdwowWarlockDemonStrategy(Player* bot) { return WarlockWantDemon(bot); }
bool AmdwowWarlockDuelSwap(Player* bot, ObjectGuid flag) { return WarlockDuelSwapStart(bot, flag); }
void AmdwowWarlockPinFoe(Player* bot, Player* foe)   // foe null = forget
{
    {
        std::lock_guard l(warlockFoeLock);
        if (foe)
            warlockFoePin[bot->GetGUID().GetCounter()] = WarlockFoeKindOf(foe);
        else
            warlockFoePin.erase(bot->GetGUID().GetCounter());
    }
    if (PlayerbotAI* ai = GET_PLAYERBOT_AI(bot))
        WarlockDemonStrategy(bot, ai, true);
}
static bool AgainstPlayer(Player* bot)
{
    auto onPlayer = [](Unit const* u) { return u && u->GetVictim() && u->GetVictim()->IsPlayer(); };
    return bot->duel || AmdwowDuelLabBusy(bot) || bot->GetCombatManager().HasPvPCombat() || onPlayer(bot) || onPlayer(bot->GetPet());
}
// The pet of this bot has to hold the enemy: alone and not against a player it is the only tank (stock mod-playerbots, PetsAction.cpp ShouldAutocast).
bool AmdwowPetTanks(Player* bot) { return !bot->GetGroup() && !AgainstPlayer(bot); }
bool AmdwowPetAutocast(Pet* pet, SpellInfo const* si, bool tanks)
{
    static std::set<std::string_view> const USED = { "Cleave", "Shadow Bite", "Firebolt", "Lash of Pain", "Fel Intelligence", "Blood Pact", "Claw", "Gnaw",
        "Waterbolt", "Shadowcrawl" };
    static std::set<std::string_view> const ORDERED = { "Spell Lock", "Devour Magic", "Seduction", "Soothing Kiss", "Lesser Invisibility" };
    std::string_view const n = si->SpellName[LOCALE_enUS];
    if (AmdwowPetThreat(n))
        return tanks;
    if (Player* owner = pet->GetOwner(); owner && owner->getClass() == CLASS_WARLOCK && !AgainstPlayer(owner))
        return !ORDERED.contains(n);
    return pet->getPetType() == HUNTER_PET ? n != "Cower" && n != "Prowl" : USED.contains(n);
}
uint32 AmdwowWarlockDemonEntry(Player* bot) { return WarlockDemonEntryOf(WarlockWantDemon(bot)); }
