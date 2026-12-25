#include "amdwow_botlife.h"
#include "amdwow_botplay.h"
#include "amdwow_botsocial.h"
#include "amdwow_bots.h"
#include "AuctionHouseMgr.h"
#include "Chat.h"
#include "ChatCommand.h"
#include "CommandScript.h"
#include "DatabaseEnv.h"
#include "GameTime.h"
#include "Group.h"
#include "GroupMgr.h"
#include "Item.h"
#include "Log.h"
#include "CharacterCache.h"
#include "Mail.h"
#include "MailMgr.h"
#include "MotionMaster.h"
#include "ObjectAccessor.h"
#include "ObjectMgr.h"
#include "Opcodes.h"
#include "Player.h"
#include "Random.h"
#include "ScriptMgr.h"
#include "StringFormat.h"
#include "World.h"
#include "WorldPacket.h"
#include "WorldSession.h"
#include "WorldState.h"
#include "Playerbots.h"
#include "PlayerbotAI.h"
#include "RandomPlayerbotMgr.h"
#include <algorithm>
#include <atomic>
#include <set>
#include <cmath>
#include <deque>
#include <map>
#include <mutex>
#include <shared_mutex>
#include <unordered_map>
#include <unordered_set>
#include <vector>

using namespace Acore::ChatCommands;
using namespace Amdwow::BotLife;

bool AmdwowDuelLabBusy(Player* p);

namespace
{
    struct Cfg
    {
        bool on = true, trade = true, ah = true, grudge = true, inspect = true, died = true, clumsy = true, wander = true, cbInvite = true;
        uint32 wtsSec = 240, ahPerPass = 3, ahMax = 40, cbInvitePct = 35, supplyMax = 30, supplyPerPass = 3, reserveMin = 30, stockPct = 20;
        bool supplyOn = true;
    } cfg;
    // price per item: gold, or a currency item and count (filmed: "WTS> 8$ Gold Bow 40 sbs"); cur_item 0 = gold
    struct Price { uint32 gold = 0, curItem = 0, curCount = 0; };
    std::unordered_map<uint32, Price> priceTable;
    struct Supply { uint32 entry, weight, maxCount; };
    std::vector<Supply> supply;   // our server's items bots come to own (and sell)
    std::unordered_set<uint32> supplyEntries;

    uint32 Now() { return uint32(GameTime::GetGameTime().count()); }

    uint32 Hash(uint32 a, uint32 salt)
    {
        uint32 h = a * 2654435761u ^ (salt * 0x9E3779B9u + 0x5bd1e995u);
        h ^= h >> 15; h *= 0x85EBCA6Bu; h ^= h >> 13; h *= 0xC2B2AE35u; h ^= h >> 16;
        return h;
    }

    struct Hub { uint32 map; float x, y, z; };
    std::vector<Hub> hubs;

    void LoadAll()
    {
        cfg = Cfg();
        if (QueryResult r = WorldDatabase.Query("SELECT name, value FROM amdwow_setting WHERE name LIKE 'botsocial%'"))
            do
            {
                std::string n = r->Fetch()[0].Get<std::string>();
                uint32 v = uint32(std::max<int32>(0, r->Fetch()[1].Get<int32>()));
                if (n == "botsocial") cfg.on = v;
                else if (n == "botsocial_trade") cfg.trade = v;
                else if (n == "botsocial_ah") cfg.ah = v;
                else if (n == "botsocial_grudge") cfg.grudge = v;
                else if (n == "botsocial_inspect") cfg.inspect = v;
                else if (n == "botsocial_died") cfg.died = v;
                else if (n == "botsocial_clumsy") cfg.clumsy = v;
                else if (n == "botsocial_wander") cfg.wander = v;
                else if (n == "botsocial_cb_invite") cfg.cbInvite = v;
                else if (n == "botsocial_cb_invite_pct") cfg.cbInvitePct = std::min<uint32>(v, 100);
                else if (n == "botsocial_wts_sec") cfg.wtsSec = std::max<uint32>(v, 30);
                else if (n == "botsocial_stock_pct") cfg.stockPct = std::min<uint32>(v, 100);
                else if (n == "botsocial_ah_per_pass") cfg.ahPerPass = std::min<uint32>(v, 20);
                else if (n == "botsocial_ah_max") cfg.ahMax = std::min<uint32>(v, 500);
                else if (n == "botsocial_supply") cfg.supplyOn = v;
                else if (n == "botsocial_supply_max") cfg.supplyMax = std::min<uint32>(v, 500);
                else if (n == "botsocial_supply_per_pass") cfg.supplyPerPass = std::min<uint32>(v, 20);
                else if (n == "botsocial_reserve_min") cfg.reserveMin = std::clamp<uint32>(v, 5, 120);
            } while (r->NextRow());
        priceTable.clear();
        if (QueryResult r = WorldDatabase.Query("SELECT entry, gold, cur_item, cur_count FROM amdwow_bot_trade_price"))
            do
            {
                Price pr{ r->Fetch()[1].Get<uint32>(), r->Fetch()[2].Get<uint32>(), r->Fetch()[3].Get<uint32>() };
                if (pr.curItem && (!sObjectMgr->GetItemTemplate(pr.curItem) || !pr.curCount))
                    pr.curItem = 0;
                priceTable[r->Fetch()[0].Get<uint32>()] = pr;
            } while (r->NextRow());
        supply.clear();
        supplyEntries.clear();
        if (QueryResult r = WorldDatabase.Query("SELECT entry, weight, max_count FROM amdwow_bot_trade_supply WHERE weight > 0"))
            do
            {
                Supply sp{ r->Fetch()[0].Get<uint32>(), r->Fetch()[1].Get<uint32>(), std::max<uint32>(1, r->Fetch()[2].Get<uint32>()) };
                ItemTemplate const* t = sObjectMgr->GetItemTemplate(sp.entry);
                if (!t || t->Bonding == BIND_WHEN_PICKED_UP || t->Bonding == BIND_QUEST_ITEM || (t->Flags & ITEM_FLAG_IS_BOUND_TO_ACCOUNT))
                {
                    LOG_ERROR("module", "AMDWoW bot trade: supply item {} skipped (missing or bound)", sp.entry);
                    continue;
                }
                supply.push_back(sp);
                supplyEntries.insert(sp.entry);
            } while (r->NextRow());
        hubs.clear();
        if (QueryResult r = WorldDatabase.Query("SELECT map, x, y, z FROM amdwow_bot_spot WHERE name IN ('horde_hub', 'alliance_hub')"))
            do hubs.push_back({ r->Fetch()[0].Get<uint32>(), r->Fetch()[1].Get<float>(), r->Fetch()[2].Get<float>(), r->Fetch()[3].Get<float>() });
            while (r->NextRow());
        LOG_INFO("module", "AMDWoW bot social: {} (trade {}, auction house {} max {}, grudges {}, show-off {}, CB invites {} {}%), {} trade prices",
                 cfg.on ? "on" : "off", cfg.trade ? "on" : "off", cfg.ah ? "on" : "off", cfg.ahMax, cfg.grudge ? "on" : "off",
                 cfg.inspect ? "on" : "off", cfg.cbInvite ? "on" : "off", cfg.cbInvitePct, priceTable.size());
    }

    bool IsRandomBot(Player* p) { return p && sRandomPlayerbotMgr.IsRandomBot(p); }

    int HubOf(Player* p)
    {
        for (size_t i = 0; i < hubs.size(); ++i)
            if (p->GetMapId() == hubs[i].map && p->GetExactDist2d(hubs[i].x, hubs[i].y) <= 90.f)
                return int(i);
        return -1;
    }

    struct Online { std::vector<Player*> bots, real; };
    Online Collect()
    {
        Online o;
        std::shared_lock lock(*HashMapHolder<Player>::GetLock());
        for (auto const& [guid, p] : ObjectAccessor::GetPlayers())
        {
            if (!p || !p->IsInWorld() || p->IsBeingTeleported())
                continue;
            if (IsRandomBot(p))
            {
                if (!AmdwowDuelLabBusy(p))
                    o.bots.push_back(p);
            }
            else if (!Amdwow::Bots::IsBot(p) && p->GetSession() && !p->GetSession()->PlayerLoading())
                o.real.push_back(p);
        }
        return o;
    }

    bool Free(Player* p)   // idle, unled, out of combat, not in a group or an instance
    {
        if (!p->IsAlive() || p->IsInCombat() || p->GetGroup() || p->duel || p->IsMounted() || p->isMoving() || p->GetMap()->Instanceable()
            || p->IsNonMeleeSpellCast(false) || AmdwowInBotRaid(p))
            return false;
        PlayerbotAI* ai = GET_PLAYERBOT_AI(p);
        return ai && (!ai->GetMaster() || ai->GetMaster() == p);
    }

    std::string Link(ItemTemplate const* t)
    {
        std::string name = t->Name1;   // some of our names carry colour codes (Christmas pieces): a link takes the plain name
        for (size_t p; (p = name.find("|c")) != std::string::npos && p + 10 <= name.size();)
            name.erase(p, 10);
        for (size_t p; (p = name.find("|r")) != std::string::npos;)
            name.erase(p, 2);
        static char const* const col[] = { "ff9d9d9d", "ffffffff", "ff1eff00", "ff0070dd", "ffa335ee", "ffff8000", "ffe6cc80", "ffe6cc80" };
        return Acore::StringFormat("|c{}|Hitem:{}:0:0:0:0:0:0:0:0:80|h[{}]|h|r", col[std::min<uint32>(t->Quality, 7)], t->ItemId, name);
    }

    // ------------------------------------------------------------------ trading
    // Same rules as the core for mail/auction (WorldSession::HandleSendMail, HandleAuctionSellItem) plus ours; bag items only.
    bool Tradeable(Player* bot, Item* it)
    {
        if (!it || it->GetOwnerGUID() != bot->GetGUID() || it->IsEquipped() || Player::IsBankPos(it->GetPos()))
            return false;
        ItemTemplate const* t = it->GetTemplate();
        bool listed = t && priceTable.contains(t->ItemId);   // our own priced items (custom materials can be white or quest class)
        if (!t || Amdwow::Bots::IsShowItem(t->ItemId) || (!listed && (t->Quality < ITEM_QUALITY_UNCOMMON || t->Class == ITEM_CLASS_QUEST)) || t->Class == ITEM_CLASS_PROJECTILE   // no ammo (or bots offer their arrows)
            || t->Class == ITEM_CLASS_QUIVER || t->Bonding == BIND_QUEST_ITEM
            || t->Bonding == BIND_WHEN_PICKED_UP || t->StartQuest || t->HasFlag(ITEM_FLAG_CONJURED))
            return false;
        if (it->IsSoulBound() || it->IsBoundAccountWide() || it->IsNotEmptyBag() || it->IsBag() || it->IsWrapped()
            || it->GetUInt32Value(ITEM_FIELD_DURATION) || !it->CanBeTraded(true))
            return false;
        if (t->Name1.find("[disposable items]") != std::string::npos)
            return false;
        return true;
    }

    std::vector<Item*> Sellable(Player* bot)
    {
        std::vector<Item*> v;
        for (uint8 s = INVENTORY_SLOT_ITEM_START; s < INVENTORY_SLOT_ITEM_END; ++s)
            if (Item* it = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, s); it && Tradeable(bot, it))
                v.push_back(it);
        for (uint8 b = INVENTORY_SLOT_BAG_START; b < INVENTORY_SLOT_BAG_END; ++b)
            if (Bag* bag = bot->GetBagByPos(b))
                for (uint32 s = 0; s < bag->GetBagSize(); ++s)
                    if (Item* it = bag->GetItemByPos(uint8(s)); it && Tradeable(bot, it))
                        v.push_back(it);
        return v;
    }

    uint32 PriceGold(Item* it)
    {
        ItemTemplate const* t = it->GetTemplate();
        uint64 g;
        if (auto p = priceTable.find(t->ItemId); p != priceTable.end() && p->second.gold)
            g = p->second.gold;
        else if (t->BuyPrice > 0)
            g = uint64(t->BuyPrice) * 8 / 10 / GOLD;
        else
            g = uint64(t->SellPrice) * 20 / GOLD;
        g *= std::max<uint32>(1, it->GetCount());
        g = std::clamp<uint64>(g, 10, 50000);
        uint32 r = uint32(g);
        if (r > 100) r = r / 10 * 10;   // round like a player would
        return r;
    }

    std::string PriceText(uint32 gold) { return gold >= 1000 && gold % 1000 == 0 ? Acore::StringFormat("{}k", gold / 1000) : Acore::StringFormat("{}g", gold); }

    std::string CurName(uint32 cur)
    {
        if (cur == 3100000)
            return "sbs";   // Shadow Blood Soul, filmed slang
        ItemTemplate const* t = sObjectMgr->GetItemTemplate(cur);
        return t ? t->Name1 : "?";
    }

    struct Offer
    {
        ObjectGuid item;
        uint32 entry = 0, gold = 0, until = 0, curItem = 0, curCount = 0;
        uint32 count = 0;       // stack size the price was posted for
        std::string link;
        ObjectGuid buyer;       // currency sale: reserved for this player until payUntil
        uint32 payUntil = 0;
        std::string Text() const { return curItem ? Acore::StringFormat("{} {}", curCount, CurName(curItem)) : PriceText(gold); }
    };
    std::unordered_map<uint64, Offer> offers;   // bot guid raw -> its current WTS offer
    uint32 wtsTimer = 0, ahTimer = 0;
    uint32 wtsPosted = 0, codSent = 0, ahListed = 0, tradeAsks = 0, reserves = 0, paidSales = 0, paymentsReturned = 0, codPaidIn = 0, supplied = 0;

    std::mutex tradeLock;
    struct TradeAsk { ObjectGuid bot, from; bool buy; };
    std::vector<TradeAsk> tradeAsks_;

    Item* FindItem(Player* bot, ObjectGuid g)
    {
        for (Item* it : Sellable(bot))
            if (it->GetGUID() == g)
                return it;
        return nullptr;
    }

    void WtsPass(Online const& o, uint32 diff)
    {
        uint32 now = Now();
        for (auto it = offers.begin(); it != offers.end();)
            it = (now >= it->second.until && (!it->second.buyer || now >= it->second.payUntil)) ? offers.erase(it) : std::next(it);
        wtsTimer += diff;
        if (wtsTimer < cfg.wtsSec * IN_MILLISECONDS)
            return;
        wtsTimer = 0;
        if (!cfg.trade || o.real.empty())
            return;
        std::vector<Player*> c = o.bots;
        Acore::Containers::RandomShuffle(c);
        // whispers do not cross factions (AllowTwoSide.Interaction.Chat = 0), so only a seller of a faction
        // with a real player online can be answered and paid
        bool team[2] = {};
        for (Player* r : o.real)
            if (r->GetTeamId() <= TEAM_HORDE)
                team[r->GetTeamId()] = true;
        uint32 looked = 0;
        for (Player* p : c)
        {
            if (++looked > 60)
                break;
            if (p->GetTeamId() > TEAM_HORDE || !team[p->GetTeamId()])
                continue;
            if (offers.contains(p->GetGUID().GetRawValue()) || !p->IsAlive() || p->IsInCombat() || PersonalityOf(p) == PERS_SILENT)
                continue;
            std::vector<Item*> items = Sellable(p);
            if (items.empty())
                continue;
            std::vector<Item*> server, stock;
            for (Item* i : items)
            {
                ItemTemplate const* t = i->GetTemplate();
                if (priceTable.contains(t->ItemId))
                    server.push_back(i);
                else if (t->Quality >= ITEM_QUALITY_RARE || t->Class == ITEM_CLASS_GEM
                    || (t->Class == ITEM_CLASS_TRADE_GOODS && t->ItemLevel >= 70))
                    stock.push_back(i);
            }
            Item* it = nullptr;
            if (!server.empty())
                it = server[urand(0, server.size() - 1)];
            else if (!stock.empty() && urand(0, 99) < cfg.stockPct)
                it = stock[urand(0, stock.size() - 1)];
            if (!it)
                continue;
            Offer off;
            off.item = it->GetGUID();
            off.entry = it->GetEntry();
            off.count = it->GetCount();
            off.gold = PriceGold(it);
            if (auto pr = priceTable.find(it->GetEntry()); pr != priceTable.end() && pr->second.curItem)
            {
                off.curItem = pr->second.curItem;
                off.curCount = pr->second.curCount * std::max<uint32>(1, it->GetCount());
            }
            off.until = now + 20 * MINUTE;
            off.link = Link(it->GetTemplate()) + (it->GetCount() > 1 ? Acore::StringFormat("x{}", it->GetCount()) : "");
            if (Amdwow::BotLife::SayKey(p, Amdwow::BotLife::SAY_OFFICER, "trade_wts", nullptr, "", off.link, off.Text()))
            {
                offers[p->GetGUID().GetRawValue()] = off;
                ++wtsPosted;
            }
            return;
        }
    }

    // mails from bots arrive at once (MailScript below); a payment mail to a bot holding an item for its sender too
    std::atomic<bool> botSending{ false };
    std::mutex payLock;
    std::set<std::pair<uint32, uint32>> payExpected;   // (bot low, buyer low)

    bool SendCod(Player* bot, Player* to, Offer const& off, bool cash = true)
    {
        Item* it = FindItem(bot, off.item);   // still there, still tradeable (checked again now)
        if (!it || it->GetCount() != off.count || !to || to->GetSession() == nullptr)
            return false;
        uint32 cod = cash ? std::min<uint64>(uint64(off.gold) * GOLD, MAX_MONEY_AMOUNT) : 0;
        botSending = true;
        uint32 entry = it->GetEntry(), count = it->GetCount();
        CharacterDatabaseTransaction trans = CharacterDatabase.BeginTransaction();
        it->SetNotRefundable(bot);
        bot->MoveItemFromInventory(it->GetBagSlot(), it->GetSlot(), true);
        it->DeleteFromInventoryDB(trans);
        if (it->GetState() == ITEM_UNCHANGED)
            it->FSetState(ITEM_CHANGED);   // as HandleSendMail: owner change gets saved
        it->SetOwnerGUID(to->GetGUID());
        it->SaveToDB(trans);
        MailDraft(it->GetTemplate()->Name1, Acore::StringFormat("{} - {}", it->GetTemplate()->Name1, off.Text()))
            .AddItem(it)
            .AddCOD(cod)
            .SendMailTo(trans, MailReceiver(to), MailSender(bot), MAIL_CHECK_MASK_HAS_BODY);
        bot->SaveInventoryAndGoldToDB(trans);
        CharacterDatabase.CommitTransaction(trans);
        botSending = false;
        if (cash)
            ++codSent;
        LOG_INFO("module", "AMDWoW bot trade: {} sent {} x{} to {} ({})", bot->GetName(), entry, count, to->GetName(), cash ? Acore::StringFormat("COD {} g", off.gold) : "paid " + off.Text());
        return true;
    }

    void SetPayExpected();

    void HandleTradeAsks()
    {
        std::vector<TradeAsk> q;
        {
            std::lock_guard l(tradeLock);
            q.swap(tradeAsks_);
        }
        for (TradeAsk const& a : q)
        {
            Player* bot = ObjectAccessor::FindPlayer(a.bot);
            Player* from = ObjectAccessor::FindPlayer(a.from);
            if (!bot || !from)
                continue;
            ++tradeAsks;
            auto it = offers.find(a.bot.GetRawValue());
            if (it == offers.end())
            {
                Amdwow::BotLife::WhisperKey(bot, from, "trade_none");
                continue;
            }
            Offer off = it->second;
            uint32 now = Now();
            bool reservedForOther = off.buyer && off.buyer != from->GetGUID() && now < off.payUntil;
            if (!a.buy)
            {
                Amdwow::BotLife::WhisperKey(bot, from, reservedForOther ? "trade_gone" : "trade_price", "", off.link, off.Text());
                continue;
            }
            if (off.curItem)
            {
                // currency sale: hold the item for this buyer, he mails the exact payment; checked when it arrives (MailPass)
                if (reservedForOther || !FindItem(bot, off.item))
                {
                    Amdwow::BotLife::WhisperKey(bot, from, "trade_gone");
                    continue;
                }
                for (auto& [b, o2] : offers)   // one reservation per player: a new one replaces the old
                    if (o2.buyer == from->GetGUID() && b != a.bot.GetRawValue())
                    {
                        o2.buyer.Clear();
                        o2.payUntil = 0;
                    }
                it->second.buyer = from->GetGUID();
                it->second.payUntil = now + cfg.reserveMin * MINUTE;
                it->second.until = std::max(it->second.until, it->second.payUntil);
                SetPayExpected();
                ++reserves;
                Amdwow::BotLife::WhisperKey(bot, from, "trade_mail", "", off.link, off.Text());
                LOG_INFO("module", "AMDWoW bot trade: {} holds {} for {} until paid {} x{}", bot->GetName(), off.entry, from->GetName(), off.curItem, off.curCount);
                continue;
            }
            offers.erase(it);
            if (SendCod(bot, from, off))
                Amdwow::BotLife::WhisperKey(bot, from, "trade_sent", "", off.link, off.Text());
            else
                Amdwow::BotLife::WhisperKey(bot, from, "trade_gone");
        }
    }

    void SetPayExpected()
    {
        std::lock_guard l(payLock);
        payExpected.clear();
        uint32 now = Now();
        for (auto const& [b, o] : offers)
            if (o.buyer && now < o.payUntil)
                payExpected.insert({ ObjectGuid(b).GetCounter(), o.buyer.GetCounter() });
    }

    // removes a mail from the bot; its items are destroyed (a payment taken) or sent back to the sender
    void DropMail(Player* bot, Mail* m, bool giveBack)
    {
        // a mail with no sender cannot go back: its items are deleted like a taken payment (else they stay in memory and in
        // item_instance with no owner)
        giveBack = giveBack && m->sender;
        CharacterDatabaseTransaction trans = CharacterDatabase.BeginTransaction();
        CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_DEL_MAIL_BY_ID);
        stmt->SetData(0, m->messageID);
        trans->Append(stmt);
        stmt = CharacterDatabase.GetPreparedStatement(CHAR_DEL_MAIL_ITEM_BY_ID);
        stmt->SetData(0, m->messageID);
        trans->Append(stmt);
        bot->RemoveMail(m->messageID);
        MailDraft draft(m->subject, m->body);
        for (MailItemInfo const& mi : m->items)
        {
            Item* item = bot->GetMItem(mi.item_guid);
            bot->RemoveMItem(mi.item_guid);
            if (!item)
                continue;
            if (giveBack)
                draft.AddItem(item);
            else
            {
                item->DeleteFromDB(trans);
                delete item;
            }
        }
        if (giveBack && m->sender)
        {
            botSending = true;
            draft.AddMoney(m->money).SendReturnToSender(bot->GetSession()->GetAccountId(), m->receiver, m->sender, trans);
            botSending = false;
        }
        CharacterDatabase.CommitTransaction(trans);
        sMailMgr->OnMailDeleted(bot->GetGUID().GetCounter());
        delete m;
    }

    // a payment is right only when it is exactly the price: the currency item alone, the full count, no gold, no COD
    bool PaymentOk(Player* bot, Mail const* m, Offer const& off, std::string& why)
    {
        if (m->COD) { why = "COD on a payment"; return false; }
        if (m->money) { why = "gold in a currency payment"; return false; }
        uint32 got = 0;
        for (MailItemInfo const& mi : m->items)
        {
            Item* item = bot->GetMItem(mi.item_guid);
            if (!item || item->GetEntry() != off.curItem) { why = "wrong item"; return false; }
            got += item->GetCount();
        }
        if (got != off.curCount) { why = Acore::StringFormat("{} {} instead of {}", got, CurName(off.curItem), off.curCount); return false; }
        return true;
    }

    void MailPass(Online const& o)
    {
        uint32 now = Now();
        bool changed = false;
        for (Player* bot : o.bots)
        {
            if (!bot->GetMailSize())
                continue;
            std::vector<Mail*> todo;
            for (Mail* m : bot->GetMails())
                if (m && m->state != MAIL_STATE_DELETED && m->deliver_time <= time_t(now) && m->messageType == MAIL_NORMAL && m->sender
                    && !m->IsReturnedMail())
                    todo.push_back(m);
            for (Mail* m : todo)
            {
                ObjectGuid from(HighGuid::Player, m->sender);
                uint32 acc = sCharacterCache->GetCharacterAccountIdByGuid(from);
                if (!acc || Amdwow::Bots::IsBotAccount(acc))
                    continue;   // bots' own mail: not ours to handle
                Player* buyer = ObjectAccessor::FindPlayer(from);
                if (m->IsCODPayment())
                {
                    // gold for an item the bot sold by COD: take it
                    bot->ModifyMoney(int32(std::min<uint32>(m->money, uint32(MAX_MONEY_AMOUNT))));
                    ++codPaidIn;
                    DropMail(bot, m, false);
                    continue;
                }
                auto it = offers.find(bot->GetGUID().GetRawValue());
                bool reserved = it != offers.end() && it->second.curItem && it->second.buyer == from && now < it->second.payUntil;
                std::string why = reserved ? "" : "nothing held for you";
                if (reserved && PaymentOk(bot, m, it->second, why))
                {
                    Offer off = it->second;
                    if (buyer && SendCod(bot, buyer, off, false))
                    {
                        DropMail(bot, m, false);   // payment taken
                        offers.erase(it);
                        changed = true;
                        ++paidSales;
                        if (buyer)
                            Amdwow::BotLife::WhisperKey(bot, buyer, "trade_paid", "", off.link, off.Text());
                        continue;
                    }
                    why = buyer ? "item gone" : "buyer offline";   // payment goes back either way
                }
                LOG_INFO("module", "AMDWoW bot trade: {} returns a mail from {} ({})", bot->GetName(), from.GetCounter(), why);
                DropMail(bot, m, true);
                ++paymentsReturned;
                if (buyer)
                    Amdwow::BotLife::WhisperKey(bot, buyer, "trade_wrong", "", "", why);
            }
        }
        if (changed)
            SetPayExpected();
    }

    // bots come to own some of our server's tradeable items (the filmed trade goods), a few at a time
    uint32 supplyTimer = 9 * MINUTE * IN_MILLISECONDS;   // first supply pass 1 min after start
    void SupplyPass(Online const& o, uint32 diff)
    {
        supplyTimer += diff;
        if (supplyTimer < 10 * MINUTE * IN_MILLISECONDS)
            return;
        supplyTimer = 0;
        if (!cfg.supplyOn || supply.empty() || o.bots.empty())
            return;
        uint32 total = 0, weights = 0;
        std::vector<Player*> c;
        for (Player* p : o.bots)
        {
            uint32 own = 0;
            for (Item* it : Sellable(p))
                if (supplyEntries.contains(it->GetEntry()))
                    ++own;
            total += own;
            if (own < 2 && p->GetLevel() >= 80 && PersonalityOf(p) != PERS_SILENT)
                c.push_back(p);
        }
        if (total >= cfg.supplyMax || c.empty())
            return;
        for (Supply const& sp : supply)
            weights += sp.weight;
        Acore::Containers::RandomShuffle(c);
        for (uint32 i = 0; i < cfg.supplyPerPass && i < c.size() && total + i < cfg.supplyMax; ++i)
        {
            uint32 r = urand(0, weights - 1);
            Supply const* pick = &supply.front();
            for (Supply const& sp : supply)
            {
                if (r < sp.weight) { pick = &sp; break; }
                r -= sp.weight;
            }
            uint32 count = urand(1, pick->maxCount);
            // gear goes only to a bot that cannot wear it: playerbots equips upgrades from the bags, which would bind it (and a
            // Gold % weapon would change the bot's strength)
            ItemTemplate const* pt = sObjectMgr->GetItemTemplate(pick->entry);
            // A full bag (AddItem fails) or a bot that could wear the gear moves the
            // pick on to the next candidate instead of dropping it.
            bool gear = pt && pt->InventoryType != INVTYPE_NON_EQUIP;
            bool done = false;
            for (size_t j = i; j < c.size() && j < i + 40 && !done; ++j)
            {
                Player* to = c[j];
                if (gear && to->CanUseItem(pt) == EQUIP_ERR_OK)
                    continue;
                ItemPosCountVec dest;
                if (to->CanStoreNewItem(NULL_BAG, NULL_SLOT, dest, pick->entry, count) != EQUIP_ERR_OK)
                    continue;
                if (to->AddItem(pick->entry, count))
                {
                    ++supplied;
                    done = true;
                    LOG_INFO("module", "AMDWoW bot trade: {} got {} x{} (supply)", to->GetName(), pick->entry, count);
                }
            }
            if (!done)
                LOG_INFO("module", "AMDWoW bot trade: supply of {} x{} found no bot (bags full or all could wear it)", pick->entry, count);
        }
    }

    AuctionHouseObject* HouseFor(Player* bot, AuctionHouseEntry const*& entry)
    {
        CreatureTemplate const* t = sObjectMgr->GetCreatureTemplate(bot->GetTeamId() == TEAM_ALLIANCE ? 8671 : 8673);   // Walkman/Gem auctioneers
        if (!t)
            return nullptr;
        entry = AuctionHouseMgr::GetAuctionHouseEntryFromFactionTemplate(t->faction);
        return entry ? sAuctionMgr->GetAuctionsMap(t->faction) : nullptr;
    }

    void AhPass(Online const& o, uint32 diff)
    {
        ahTimer += diff;
        if (ahTimer < 10 * MINUTE * IN_MILLISECONDS)
            return;
        ahTimer = 0;
        if (!cfg.trade || !cfg.ah || o.bots.empty())
            return;
        std::unordered_set<uint64> botGuids;
        for (Player* p : o.bots)
            botGuids.insert(p->GetGUID().GetRawValue());
        // count the bots' listings (online bots' only; offline bots' expire on their own)
        uint32 listed = 0;
        std::unordered_set<AuctionHouseObject*> houses;
        for (Player* p : o.bots)
        {
            AuctionHouseEntry const* e = nullptr;
            if (AuctionHouseObject* h = HouseFor(p, e))
                houses.insert(h);
            if (houses.size() >= 2)
                break;
        }
        for (AuctionHouseObject* h : houses)
            for (auto const& [id, a] : h->GetAuctions())
                if (botGuids.contains(a->owner.GetRawValue()))
                    ++listed;
        if (listed >= cfg.ahMax)
            return;
        std::vector<Player*> c = o.bots;
        Acore::Containers::RandomShuffle(c);
        uint32 done = 0, looked = 0;
        for (Player* p : c)
        {
            if (done >= cfg.ahPerPass || listed + done >= cfg.ahMax || ++looked > 80)
                break;
            if (!p->IsAlive() || p->IsInCombat() || offers.contains(p->GetGUID().GetRawValue()))
                continue;
            std::vector<Item*> items = Sellable(p);
            items.erase(std::remove_if(items.begin(), items.end(), [](Item* i)
                { auto pr = priceTable.find(i->GetEntry()); return pr != priceTable.end() && pr->second.curItem; }), items.end());   // sbs trades stay in chat
            if (items.empty())
                continue;
            Item* it = items[urand(0, items.size() - 1)];
            AuctionHouseEntry const* entry = nullptr;
            AuctionHouseObject* house = HouseFor(p, entry);
            if (!house || !entry)
                continue;
            uint32 buyout = std::min<uint64>(uint64(PriceGold(it)) * GOLD, MAX_MONEY_AMOUNT);
            AuctionEntry* a = new AuctionEntry;
            a->Id = sObjectMgr->GenerateAuctionID();
            a->houseId = AuctionHouseId(entry->houseId);
            a->item_guid = it->GetGUID();
            a->item_template = it->GetEntry();
            a->itemCount = it->GetCount();
            a->owner = p->GetGUID();
            a->startbid = buyout / 10 * 8;
            a->bidder = ObjectGuid::Empty;
            a->bid = 0;
            a->buyout = buyout;
            a->expire_time = GameTime::GetGameTime().count() + 48 * HOUR;
            a->deposit = 0;
            a->auctionHouseEntry = entry;
            sAuctionMgr->AddAItem(it);
            house->AddAuction(a);
            p->MoveItemFromInventory(it->GetBagSlot(), it->GetSlot(), true);
            CharacterDatabaseTransaction trans = CharacterDatabase.BeginTransaction();
            it->DeleteFromInventoryDB(trans);
            it->SaveToDB(trans);
            a->SaveToDB(trans);
            p->SaveInventoryAndGoldToDB(trans);
            CharacterDatabase.CommitTransaction(trans);
            ++done;
            ++ahListed;
            LOG_INFO("module", "AMDWoW bot trade: {} listed {} x{} on the auction house, buyout {} g", p->GetName(), a->item_template, a->itemCount, buyout / GOLD);
        }
    }

    // ------------------------------------------------------------------ grudges and dying
    struct Grudge { uint32 until = 0, nextAct = 0; };
    std::map<std::pair<uint32, uint32>, Grudge> grudges;   // (bot guid, player guid) -> grudge
    uint32 grudgesMade = 0, grudgeAttacks = 0, revenges = 0, deathLines = 0;

    std::mutex killLock;
    struct Kill { ObjectGuid killer, killed; bool byCreature; };
    std::vector<Kill> kills;

    void Attack(Player* bot, Player* target)
    {
        PlayerbotAI* ai = GET_PLAYERBOT_AI(bot);
        if (!ai)
            return;
        ai->GetAiObjectContext()->GetValue<Unit*>("current target")->Set(target);
        bot->SetSelection(target->GetGUID());
        bot->Attack(target, !PlayerbotAI::IsRanged(bot));
    }

    struct DeathTalk { ObjectGuid bot, killer; std::string killerName; uint32 until, upAt; };
    std::vector<DeathTalk> deathTalks;
    constexpr uint32 DEATH_TALK_S = 90;

    void DeathTalkPass()
    {
        uint32 now = Now();
        for (auto it = deathTalks.begin(); it != deathTalks.end();)
        {
            Player* bot = ObjectAccessor::FindPlayer(it->bot);
            if (!bot || now >= it->until)
            {
                it = deathTalks.erase(it);
                continue;
            }
            if (!bot->IsAlive())
                it->upAt = 0;
            else if (!it->upAt)
                it->upAt = now + urand(2, 6);
            else if (now >= it->upAt)
            {
                if (!bot->IsInCombat())
                {
                    bool said = it->killerName.empty()
                        ? Amdwow::BotLife::SayKey(bot, Amdwow::BotLife::SAY_NEAR, "died")
                        : Amdwow::BotLife::SayKey(bot, Amdwow::BotLife::SAY_NEAR, "died_pvp", ObjectAccessor::FindPlayer(it->killer), "", "", "", it->killerName);
                    if (said)
                        ++deathLines;
                }
                it = deathTalks.erase(it);
                continue;
            }
            ++it;
        }
    }

    void HandleKills(Online const& o)
    {
        std::vector<Kill> q;
        {
            std::lock_guard l(killLock);
            q.swap(kills);
        }
        uint32 now = Now();
        for (Kill const& k : q)
        {
            Player* killed = ObjectAccessor::FindPlayer(k.killed);
            if (!killed)
                continue;
            Player* killer = k.byCreature ? nullptr : ObjectAccessor::FindPlayer(k.killer);
            bool killedBot = IsRandomBot(killed);
            // revenge: a bot killed the player it held a grudge against
            if (!k.byCreature && killer && IsRandomBot(killer) && !killedBot)
            {
                auto g = grudges.find({ killer->GetGUID().GetCounter(), killed->GetGUID().GetCounter() });
                if (g != grudges.end())
                {
                    grudges.erase(g);
                    ++revenges;
                    if (urand(0, 99) < 70)
                        Amdwow::BotLife::SayKey(killer, Amdwow::BotLife::SAY_NEAR, "grudge_revenge", killed);
                }
                continue;
            }
            if (!killedBot)
                continue;
            bool realNear = std::any_of(o.real.begin(), o.real.end(), [&](Player* r) { return r->IsInMap(killed) && r->GetDistance(killed) < 40.f; });
            if (cfg.grudge && killer && !Amdwow::Bots::IsBot(killer))
            {
                Grudge& g = grudges[{ killed->GetGUID().GetCounter(), killer->GetGUID().GetCounter() }];
                if (!g.until)
                    ++grudgesMade;
                g.until = now + 2 * HOUR;
                g.nextAct = std::max(g.nextAct, now + 60);   // not the moment it is back on its feet
                if (killed->GetGuild() && urand(0, 99) < 40)
                    Amdwow::BotLife::SayKey(killed, Amdwow::BotLife::SAY_GUILD, "grudge_guild", nullptr, "", "", "", killer->GetName());
            }
            if (cfg.died && realNear && urand(0, 99) < 35)
            {
                std::erase_if(deathTalks, [&](DeathTalk const& d) { return d.bot == k.killed; });
                deathTalks.push_back({ k.killed, killer ? killer->GetGUID() : ObjectGuid::Empty, killer ? killer->GetName() : std::string(), now + DEATH_TALK_S, 0 });
            }
        }
    }

    void GrudgePass(Online const& o)
    {
        uint32 now = Now();
        for (auto it = grudges.begin(); it != grudges.end();)
            it = now >= it->second.until ? grudges.erase(it) : std::next(it);
        if (!cfg.grudge || grudges.empty())
            return;
        std::unordered_map<uint32, Player*> real;
        for (Player* r : o.real)
            real[r->GetGUID().GetCounter()] = r;
        std::unordered_map<uint32, Player*> bots;
        for (Player* b : o.bots)
            bots[b->GetGUID().GetCounter()] = b;
        for (auto& [key, g] : grudges)
        {
            if (now < g.nextAct)
                continue;
            auto b = bots.find(key.first);
            auto r = real.find(key.second);
            if (b == bots.end() || r == real.end())
                continue;
            Player* bot = b->second;
            Player* pl = r->second;
            if (!bot->IsAlive() || bot->IsInCombat() || bot->GetGroup() || AmdwowInBotRaid(bot) || !pl->IsAlive() || !bot->IsInMap(pl)
                || bot->GetDistance(pl) > 40.f || !bot->CanSeeOrDetect(pl) || !bot->IsValidAttackTarget(pl) || pl->IsGameMaster())
                continue;
            g.nextAct = now + 10 * MINUTE;
            ++grudgeAttacks;
            Amdwow::BotLife::SayKey(bot, Amdwow::BotLife::SAY_NEAR, "grudge_see", pl);
            Attack(bot, pl);
        }
    }

    // ------------------------------------------------------------------ showing off
    bool PremiumWeapon(Player* p)
    {
        Item* mh = p->GetItemByPos(INVENTORY_SLOT_BAG_0, EQUIPMENT_SLOT_MAINHAND);
        if (!mh)
            return false;
        uint32 e = mh->GetEntry();
        uint32 glow = mh->GetEnchantmentId(PERM_ENCHANTMENT_SLOT);
        return (e >= 921900 && e <= 921917) || e == 910102 || e == 910104 || (glow >= 60000 && glow < 60100);   // Angel/Destroy/Ares, imperial glow
    }

    std::unordered_map<uint32, uint32> inspectedPlayer, inspectingBot;   // guid -> next allowed time
    struct Look { ObjectGuid bot, target; uint32 at; };
    std::vector<Look> looks;   // bots "inspecting": react when the time comes
    uint32 inspects = 0;

    void InspectPass(Online const& o)
    {
        uint32 now = Now();
        for (auto it = looks.begin(); it != looks.end();)
        {
            if (now < it->at) { ++it; continue; }
            Player* b = ObjectAccessor::FindPlayer(it->bot);
            Player* t = ObjectAccessor::FindPlayer(it->target);
            if (b && t && b->IsInMap(t) && b->GetDistance(t) < 20.f && b->IsAlive() && !b->IsInCombat() && b->CanSeeOrDetect(t))
            {
                b->SetFacingToObject(t);
                if (urand(0, 99) < 50)
                    Amdwow::BotLife::SayKey(b, Amdwow::BotLife::SAY_NEAR, "inspect_wow", t);
                else
                {
                    static uint32 const em[] = { TEXT_EMOTE_DROOL, TEXT_EMOTE_GASP, TEXT_EMOTE_APPLAUD, TEXT_EMOTE_BOW, TEXT_EMOTE_CHEER };
                    WorldPacket data(CMSG_TEXT_EMOTE);
                    data << uint32(em[urand(0, std::size(em) - 1)]) << uint32(0) << t->GetGUID();
                    b->GetSession()->HandleTextEmoteOpcode(data);
                }
            }
            it = looks.erase(it);
        }
        if (!cfg.inspect)
            return;
        for (Player* pl : o.real)
        {
            uint32 g = pl->GetGUID().GetCounter();
            if (now < inspectedPlayer[g] || !pl->IsAlive() || pl->IsInCombat() || !PremiumWeapon(pl))
                continue;
            std::vector<Player*> c;
            for (Player* b : o.bots)
                if (b->IsInMap(pl) && b->GetDistance(pl) <= 12.f && Free(b) && now >= inspectingBot[b->GetGUID().GetCounter()]
                    && b->CanSeeOrDetect(pl) && PersonalityOf(b) != PERS_SILENT)
                    c.push_back(b);
            inspectedPlayer[g] = now + 3 * MINUTE;
            if (c.empty() || urand(0, 99) >= 60)
                continue;
            Player* b = c[urand(0, c.size() - 1)];
            inspectingBot[b->GetGUID().GetCounter()] = now + 15 * MINUTE;
            b->StopMoving();
            b->GetMotionMaster()->Clear();
            b->SetFacingToObject(pl);
            b->SetSelection(pl->GetGUID());
            if (PlayerbotAI* ai = GET_PLAYERBOT_AI(b))
                ai->SetNextCheckDelay(8 * IN_MILLISECONDS);   // stands there looking for a moment
            looks.push_back({ b->GetGUID(), pl->GetGUID(), now + urand(3, 6) });
            ++inspects;
        }
    }

    // bot raid loot for bragging (map threads write, world thread reads)
    std::mutex lootLock;
    std::unordered_map<uint64, std::pair<uint32, uint32>> raidLoot;   // bot guid raw -> (item entry, game time)
    struct Brag { uint32 at; ObjectGuid leader; std::string boss; };
    std::vector<Brag> brags;
    uint32 bragsSaid = 0;

    void BragPass()
    {
        uint32 now = Now();
        for (auto it = brags.begin(); it != brags.end();)
        {
            if (now < it->at) { ++it; continue; }
            Player* leader = ObjectAccessor::FindPlayer(it->leader);
            Group* g = leader ? leader->GetGroup() : nullptr;
            std::vector<std::pair<Player*, uint32>> c;
            if (g)
            {
                std::lock_guard l(lootLock);
                for (GroupReference* ref = g->GetFirstMember(); ref; ref = ref->next())
                    if (Player* m = ref->GetSource(); m && IsRandomBot(m))
                        if (auto l2 = raidLoot.find(m->GetGUID().GetRawValue()); l2 != raidLoot.end() && now - l2->second.second < 5 * MINUTE)
                            c.push_back({ m, l2->second.first });
            }
            if (!c.empty())
            {
                auto [m, entry] = c[urand(0, c.size() - 1)];
                if (ItemTemplate const* t = sObjectMgr->GetItemTemplate(entry))
                    if (Amdwow::BotLife::SayKey(m, Amdwow::BotLife::SAY_OFFICER, "raid_brag", nullptr, it->boss, Link(t)))
                        ++bragsSaid;
            }
            it = brags.erase(it);
        }
    }

    // ------------------------------------------------------------------ clumsy bots and wandering
    bool Clumsy(Player* p) { return Hash(p->GetGUID().GetCounter(), 31) % 100 < 6; }
    uint32 hops = 0, wanders = 0;

    void ClumsyPass(Online const& o)
    {
        if (o.real.empty())
            return;
        std::vector<int> seen;
        for (Player* r : o.real)
            if (int h = HubOf(r); h >= 0)
                seen.push_back(h);
        if (seen.empty())
            return;
        for (Player* p : o.bots)
        {
            if (!Free(p))
                continue;
            int h = HubOf(p);
            if (h < 0 || std::find(seen.begin(), seen.end(), h) == seen.end())
                continue;
            if (cfg.clumsy && Clumsy(p) && urand(0, 99) < 10)
            {
                float a = frand(0.f, 2 * float(M_PI)), d = frand(2.f, 6.f);
                float x = p->GetPositionX() + d * std::cos(a), y = p->GetPositionY() + d * std::sin(a), z = p->GetPositionZ();
                p->UpdateGroundPositionZ(x, y, z);
                if (urand(0, 1))
                    p->GetMotionMaster()->MoveJump(x, y, z, 7.f, 6.f);
                else
                    p->GetMotionMaster()->MovePoint(0, x, y, z);
                ++hops;
                return;   // one a pass
            }
        }
        if (!cfg.wander || urand(0, 99) >= 30)
            return;
        std::vector<Player*> c;
        for (Player* p : o.bots)
            if (Free(p) && HubOf(p) >= 0 && std::find(seen.begin(), seen.end(), HubOf(p)) != seen.end())
                c.push_back(p);
        if (c.empty())
            return;
        Player* p = c[urand(0, c.size() - 1)];
        if (!Amdwow::Bots::HubWander(p))
            return;
        if (PlayerbotAI* ai = GET_PLAYERBOT_AI(p))
            ai->SetNextCheckDelay(20 * IN_MILLISECONDS);
        ++wanders;
    }

    // ------------------------------------------------------------------ City Battle group invites
    constexpr uint32 CB_MAP = 1;
    struct CbInvite { ObjectGuid bot, player; uint32 battle; uint32 until; };
    std::vector<CbInvite> cbInvites;
    std::unordered_map<uint32, uint32> cbInvited;   // player guid -> battle start it was invited in
    struct CbGroup { ObjectGuid::LowType group; ObjectGuid player; std::vector<ObjectGuid> bots; uint32 leaveAt = 0; };
    std::vector<CbGroup> cbGroups;
    uint32 cbInvitesSent = 0, cbAccepted = 0;

    std::mutex joinLock;
    std::vector<std::pair<ObjectGuid::LowType, ObjectGuid>> joins;   // group, member (GroupScript hook)

    bool CbRunning() { return sWorldState->getWorldState(900100) != 0; }   // CityBattle::WS_RUNNING

    void SendInvite(Player* bot, Player* to)
    {
        WorldPacket p(CMSG_GROUP_INVITE, 10 + to->GetName().size());
        p << to->GetName();
        p << uint32(0);
        bot->GetSession()->HandleGroupInviteOpcode(p);
    }

    void Release(Player* b)
    {
        if (PlayerbotAI* ai = GET_PLAYERBOT_AI(b))
        {
            ai->SetMaster(nullptr);
            ai->ResetStrategies(false);
        }
    }

    void CbPass(Online const& o)
    {
        uint32 now = Now();
        bool running = CbRunning();
        static bool wasRunning = false;
        static uint32 battleNo = 0;   // counts battles since start-up: one invite per battle and player
        if (running && !wasRunning)
            ++battleNo;
        wasRunning = running;
        // accepted invites: the player leads, the bot (and up to 2 more) follow him
        std::vector<std::pair<ObjectGuid::LowType, ObjectGuid>> q;
        {
            std::lock_guard l(joinLock);
            q.swap(joins);
        }
        for (auto const& [gid, member] : q)
        {
            auto inv = std::find_if(cbInvites.begin(), cbInvites.end(), [&](CbInvite const& i) { return i.player == member; });
            if (inv == cbInvites.end())
                continue;
            Player* bot = ObjectAccessor::FindPlayer(inv->bot);
            Player* pl = ObjectAccessor::FindPlayer(member);
            Group* g = sGroupMgr->GetGroupByGUID(gid);
            cbInvites.erase(inv);
            if (!bot || !pl || !g || bot->GetGroup() != g || pl->GetGroup() != g)
                continue;
            g->ChangeLeader(pl->GetGUID());
            CbGroup cg;
            cg.group = gid;
            cg.player = pl->GetGUID();
            cg.bots.push_back(bot->GetGUID());
            if (PlayerbotAI* ai = GET_PLAYERBOT_AI(bot)) { ai->SetMaster(pl); ai->ResetStrategies(false); }
            uint32 extra = urand(0, 2);
            for (Player* b : o.bots)
            {
                if (!extra || g->IsFull())
                    break;
                if (b == bot || b->GetTeamId() != pl->GetTeamId() || !b->IsInMap(pl) || b->GetDistance(pl) > 40.f || !Free(b) || b->GetLevel() < 80)
                    continue;
                if (!g->AddMember(b))
                    continue;
                if (PlayerbotAI* ai = GET_PLAYERBOT_AI(b)) { ai->SetMaster(pl); ai->ResetStrategies(false); }
                cg.bots.push_back(b->GetGUID());
                --extra;
            }
            cbGroups.push_back(cg);
            ++cbAccepted;
            Amdwow::BotLife::SayKey(bot, Amdwow::BotLife::SAY_PARTY, "cb_group_join", pl);
            LOG_INFO("module", "AMDWoW bot social: {} accepted a City Battle group from {} ({} bots)", pl->GetName(), bot->GetName(), cg.bots.size());
        }
        for (auto it = cbInvites.begin(); it != cbInvites.end();)
            it = now >= it->until ? cbInvites.erase(it) : std::next(it);
        for (auto it = cbGroups.begin(); it != cbGroups.end();)
        {
            Player* pl = ObjectAccessor::FindConnectedPlayer(it->player);
            Group* g = sGroupMgr->GetGroupByGUID(it->group);
            bool gone = !pl || !g || pl->GetGroup() != g;
            if (!gone)
            {
                // one he removed: back to its own life
                it->bots.erase(std::remove_if(it->bots.begin(), it->bots.end(), [&](ObjectGuid bg)
                {
                    Player* b = ObjectAccessor::FindConnectedPlayer(bg);
                    if (b && b->GetGroup() == g)
                        return false;
                    if (b)
                        Release(b);
                    return true;
                }), it->bots.end());
                if (!it->bots.empty())
                {
                    ++it;
                    continue;
                }
                it = cbGroups.erase(it);
                continue;
            }
            bool said = false;
            for (ObjectGuid bg : it->bots)
                if (Player* b = ObjectAccessor::FindPlayer(bg))
                {
                    if (!said && g && b->GetGroup() == g)
                        said = Amdwow::BotLife::SayKey(b, Amdwow::BotLife::SAY_PARTY, "cb_group_leave", pl);
                    if (b->GetGroup() && b->GetGroup() == g)
                        b->RemoveFromGroup();
                    Release(b);
                }
            it = cbGroups.erase(it);
        }
        if (!running || !cfg.cbInvite || o.real.empty())
            return;
        uint32 battle = battleNo;
        for (Player* pl : o.real)
        {
            uint32 g = pl->GetGUID().GetCounter();
            if (pl->GetMapId() != CB_MAP || pl->GetGroup() || !pl->IsAlive() || pl->IsInCombat() || pl->IsGameMaster()
                || cbInvited[g] == battle)
                continue;
            Player* bot = nullptr;
            for (Player* b : o.bots)
                if (b->GetTeamId() == pl->GetTeamId() && b->IsInMap(pl) && b->GetDistance(pl) <= 40.f && Free(b) && b->GetLevel() >= 80
                    && PersonalityOf(b) != PERS_SILENT && b->CanSeeOrDetect(pl))
                {
                    bot = b;
                    break;
                }
            if (!bot)
                continue;   // ask again on the next pass, while he is near bots
            cbInvited[g] = battle;
            if (urand(0, 99) >= cfg.cbInvitePct)
                continue;
            SendInvite(bot, pl);
            Amdwow::BotLife::WhisperKey(bot, pl, "cb_invite");
            cbInvites.push_back({ bot->GetGUID(), pl->GetGUID(), battle, now + 90 });
            ++cbInvitesSent;
        }
    }
}

// ---------------------------------------------------------------------- public
namespace Amdwow::BotSocial
{
    bool OnTradeWhisper(Player* bot, Player* from, std::string const& msg)
    {
        if (!bot || !from || !cfg.on || !cfg.trade)
            return false;
        std::string m;
        for (char c : msg)
            m += char(std::tolower(static_cast<unsigned char>(c)));
        bool buy = m == "buy" || m.find("i buy") != std::string::npos || m.find("i take") != std::string::npos || m.find("cod") != std::string::npos
            || m.starts_with("buy") || m.find("send it") != std::string::npos || m.find("ill take") != std::string::npos || m.find("i'll take") != std::string::npos;
        bool ask = m.find("how much") != std::string::npos || m.find("price") != std::string::npos || m.find("h/m") != std::string::npos
            || m.find("hm?") != std::string::npos || m.find("wts") != std::string::npos || m.find("selling") != std::string::npos
            || m.find("cost") != std::string::npos;
        if (!buy && !ask)
            return false;
        std::lock_guard l(tradeLock);
        if (tradeAsks_.size() < 50)
            tradeAsks_.push_back({ bot->GetGUID(), from->GetGUID(), buy });
        return true;
    }

    void OnBotRaidKill(Player* leader, std::string const& bossName)
    {
        if (!leader || !cfg.on || urand(0, 99) >= 40)
            return;
        brags.push_back({ Now() + urand(5, 15), leader->GetGUID(), bossName });
    }
}

// ---------------------------------------------------------------------- scripts
class amdwow_botsocial_player : public PlayerScript
{
public:
    amdwow_botsocial_player() : PlayerScript("amdwow_botsocial_player", { PLAYERHOOK_ON_PVP_KILL, PLAYERHOOK_ON_PLAYER_KILLED_BY_CREATURE, PLAYERHOOK_ON_LOOT_ITEM }) { }

    void OnPlayerPVPKill(Player* killer, Player* killed) override
    {
        if (!killer || !killed || killer == killed || (!Amdwow::Bots::IsBot(killer) && !Amdwow::Bots::IsBot(killed)))
            return;
        std::lock_guard l(killLock);
        if (kills.size() < 200)
            kills.push_back({ killer->GetGUID(), killed->GetGUID(), false });
    }

    void OnPlayerKilledByCreature(Creature* /*killer*/, Player* killed) override
    {
        if (!killed || !Amdwow::Bots::IsBot(killed))
            return;
        std::lock_guard l(killLock);
        if (kills.size() < 200)
            kills.push_back({ ObjectGuid::Empty, killed->GetGUID(), true });
    }

    void OnPlayerLootItem(Player* player, Item* item, uint32 /*count*/, ObjectGuid /*lootguid*/) override
    {
        if (!player || !item || !AmdwowInBotRaid(player))
            return;
        ItemTemplate const* t = item->GetTemplate();
        if (!t || (t->Quality < ITEM_QUALITY_EPIC && !(t->ItemId >= 900000 && t->Quality >= ITEM_QUALITY_RARE)))
            return;
        std::lock_guard l(lootLock);
        raidLoot[player->GetGUID().GetRawValue()] = { t->ItemId, Now() };
    }
};

class amdwow_botsocial_group : public GroupScript
{
public:
    amdwow_botsocial_group() : GroupScript("amdwow_botsocial_group", { GROUPHOOK_ON_ADD_MEMBER }) { }

    void OnAddMember(Group* group, ObjectGuid guid) override
    {
        if (!group || !guid.IsPlayer())
            return;
        std::lock_guard l(joinLock);
        if (joins.size() < 100)
            joins.push_back({ group->GetGUID().GetCounter(), guid });
    }
};

// payments to a bot holding an item for the sender, and everything bots send, arrive at once (players' item mail waits
// MailDeliveryDelay = 1 h on this server)
class amdwow_botsocial_mail : public MailScript
{
public:
    amdwow_botsocial_mail() : MailScript("amdwow_botsocial_mail", { MAILHOOK_ON_BEFORE_MAIL_DRAFT_SEND_MAIL_TO }) { }

    void OnBeforeMailDraftSendMailTo(MailDraft* /*draft*/, MailReceiver const& receiver, MailSender const& sender, MailCheckMask& /*checked*/,
                                     uint32& deliverDelay, uint32& /*customExpiration*/, bool& /*deleteItems*/, bool& /*sendMail*/) override
    {
        if (botSending)
        {
            deliverDelay = 0;
            return;
        }
        if (sender.GetMailMessageType() != MAIL_NORMAL)
            return;
        std::lock_guard l(payLock);
        if (payExpected.contains({ receiver.GetPlayerGUIDLow(), sender.GetSenderId() }))
            deliverDelay = 0;
    }
};

class amdwow_botsocial_world : public WorldScript
{
public:
    amdwow_botsocial_world() : WorldScript("amdwow_botsocial_world", { WORLDHOOK_ON_STARTUP, WORLDHOOK_ON_UPDATE }) { }

    void OnStartup() override { LoadAll(); }

    void OnUpdate(uint32 diff) override
    {
        fast += diff;
        slow += diff;
        if (fast < 2 * IN_MILLISECONDS)
            return;
        uint32 step = fast;
        fast = 0;
        if (!cfg.on)
        {
            std::lock_guard l1(killLock); kills.clear();
            std::lock_guard l2(tradeLock); tradeAsks_.clear();
            std::lock_guard l3(joinLock); joins.clear();
            return;
        }
        Online o = Collect();
        HandleTradeAsks();
        MailPass(o);
        SupplyPass(o, step);
        HandleKills(o);
        DeathTalkPass();
        CbPass(o);
        BragPass();
        WtsPass(o, step);
        AhPass(o, step);
        if (slow >= 10 * IN_MILLISECONDS)
        {
            slow = 0;
            GrudgePass(o);
            InspectPass(o);
            ClumsyPass(o);
        }
    }

private:
    uint32 fast = 0, slow = 0;
};

class amdwow_botsocial_commandscript : public CommandScript
{
public:
    amdwow_botsocial_commandscript() : CommandScript("amdwow_botsocial_commandscript") { }

    ChatCommandTable GetCommands() const override
    {
        static ChatCommandTable sub = {
            { "reload", HandleReload, SEC_GAMEMASTER, Console::Yes },
            { "wts",    HandleWts,    SEC_GAMEMASTER, Console::Yes },
            { "ah",     HandleAh,     SEC_GAMEMASTER, Console::Yes },
            { "supply", HandleSupply, SEC_ADMINISTRATOR, Console::Yes },
            { "mail",   HandleMail,   SEC_ADMINISTRATOR, Console::Yes },
            { "takemail", HandleTakeMail, SEC_ADMINISTRATOR, Console::Yes },
            { "",       HandleStats,  SEC_GAMEMASTER, Console::Yes },
        };
        static ChatCommandTable root = { { "botsocial", sub } };
        return root;
    }

    static bool HandleStats(ChatHandler* handler)
    {
        Online o = Collect();
        uint32 withItems = 0, items = 0;
        for (Player* p : o.bots)
            if (size_t n = Sellable(p).size())
                ++withItems, items += n;
        handler->PSendSysMessage("Bot social {}: trade {} (bots with tradeable items {}, items {}; WTS posted {}, {} open offers, trade whispers {}, COD sent {}; auction listings {}).",
            cfg.on ? "on" : "off", cfg.trade ? "on" : "off", withItems, items, wtsPosted, offers.size(), tradeAsks, codSent, ahListed);
        handler->PSendSysMessage("Grudges {} made, {} active, {} attacks, {} revenges; death lines {}; show-off looks {}, brags {}; clumsy hops {}, wanders {}.",
            grudgesMade, grudges.size(), grudgeAttacks, revenges, deathLines, inspects, bragsSaid, hops, wanders);
        handler->PSendSysMessage("City Battle invites {} sent, {} accepted, {} groups now.", cbInvitesSent, cbAccepted, cbGroups.size());
        handler->PSendSysMessage("Currency trade: reservations {}, paid sales {}, payments returned {}, COD money taken {}; supply given {} (next pass in {} s).",
            reserves, paidSales, paymentsReturned, codPaidIn, supplied, (10 * MINUTE * IN_MILLISECONDS - std::min<uint32>(supplyTimer, 10 * MINUTE * IN_MILLISECONDS)) / IN_MILLISECONDS);
        for (auto const& [bot, off] : offers)
            handler->PSendSysMessage("  offer: bot {} item {} for {}, {} s left{}", ObjectGuid(bot).GetCounter(), off.entry, off.Text(),
                off.until > Now() ? off.until - Now() : 0, off.buyer ? Acore::StringFormat(", reserved for {} until +{} s", ObjectGuid(off.buyer).GetCounter(),
                off.payUntil > Now() ? off.payUntil - Now() : 0) : "");
        return true;
    }

    static bool HandleReload(ChatHandler* handler)
    {
        LoadAll();
        handler->PSendSysMessage("Bot social settings reloaded: {} trade prices.", priceTable.size());
        return true;
    }

    static bool HandleWts(ChatHandler* handler)   // post one WTS now (test)
    {
        Online o = Collect();
        wtsTimer = cfg.wtsSec * IN_MILLISECONDS;
        uint32 before = wtsPosted;
        if (o.real.empty())
        {
            handler->SendSysMessage("No real player online: WTS lines need a listener.");
            return true;
        }
        WtsPass(o, 0);
        handler->PSendSysMessage(wtsPosted > before ? "WTS posted." : "No bot with a tradeable item found (or the line failed).");
        return true;
    }

    static bool HandleSupply(ChatHandler* handler)   // run the supply pass now (test)
    {
        uint32 before = supplied;
        supplyTimer = 10 * MINUTE * IN_MILLISECONDS;
        SupplyPass(Collect(), 0);
        handler->PSendSysMessage("Supply pass: {} item(s) given.", supplied - before);
        return true;
    }

    // test helpers: the actor mails through the client's opcodes (mailbox = the actor himself, as for a GM with the mailbox
    // permission), so every check of HandleSendMail / HandleMailTakeItem and our mail hooks runs as for a real player.
    // .botsocial mail <actor> <to> <item entry|0> <count> [money copper] [cod copper]
    // The actor's whole stock of that entry is first set to exactly <count> (one stack), then that stack is attached.
    static bool HandleMail(ChatHandler* handler, std::string actor, std::string to, uint32 entry, uint32 count, Optional<uint32> money, Optional<uint32> cod)
    {
        Player* a = ObjectAccessor::FindPlayerByName(actor, false);
        if (!a)
        {
            handler->SendSysMessage("Usage: .botsocial mail <actor> <to> <item entry|0> <count> [money] [cod]");
            return true;
        }
        Item* it = nullptr;
        if (entry)
        {
            a->DestroyItemCount(entry, a->GetItemCount(entry, false), true, false);
            ItemPosCountVec dest;
            if (a->CanStoreNewItem(NULL_BAG, NULL_SLOT, dest, entry, count) != EQUIP_ERR_OK || !(it = a->StoreNewItem(dest, entry, true)))
            {
                handler->SendSysMessage("Cannot create the item stack.");
                return true;
            }
            a->SendNewItem(it, count, true, false);
        }
        WorldPacket p(CMSG_SEND_MAIL, 64 + to.size());
        p << a->GetGUID() << to << std::string("test payment") << std::string("") << uint32(41) << uint32(0);
        p << uint8(it ? 1 : 0);
        if (it)
            p << uint8(0) << it->GetGUID();
        p << uint32(money.value_or(0)) << uint32(cod.value_or(0)) << uint64(0) << uint8(0);
        uint32 had = a->GetMailSize();
        a->GetSession()->HandleSendMail(p);
        handler->PSendSysMessage("{} mailed {} x{} of {} (money {}, cod {}) to {}; {} of that item left in bags (0 = sent).", a->GetName(),
            it ? "item" : "no item", count, entry, money.value_or(0), cod.value_or(0), to, entry ? a->GetItemCount(entry, false) : 0);
        (void)had;
        return true;
    }

    // .botsocial takemail <actor>: the actor takes every item and all money from his mailbox (pays a COD when one is set)
    static bool HandleTakeMail(ChatHandler* handler, std::string actor)
    {
        Player* a = ObjectAccessor::FindPlayerByName(actor, false);
        if (!a)
        {
            handler->SendSysMessage("Usage: .botsocial takemail <actor>");
            return true;
        }
        std::vector<std::pair<uint32, std::vector<uint32>>> todo;
        std::vector<uint32> moneyMails;
        uint32 now = uint32(GameTime::GetGameTime().count());
        for (Mail const* m : a->GetMails())
        {
            if (!m || m->state == MAIL_STATE_DELETED || m->deliver_time > now)
                continue;
            handler->PSendSysMessage("mail {} from {}: '{}' items {} money {} cod {}", m->messageID, m->sender, m->subject, m->items.size(), m->money, m->COD);
            std::vector<uint32> ids;
            for (MailItemInfo const& mi : m->items)
                ids.push_back(mi.item_guid);
            if (!ids.empty())
                todo.emplace_back(m->messageID, ids);
            if (m->money)
                moneyMails.push_back(m->messageID);
        }
        uint32 taken = 0;
        for (auto const& [id, ids] : todo)
            for (uint32 low : ids)
            {
                WorldPacket p(CMSG_MAIL_TAKE_ITEM, 16);
                p << a->GetGUID() << id << low;
                a->GetSession()->HandleMailTakeItem(p);
                ++taken;
            }
        for (uint32 id : moneyMails)
        {
            WorldPacket p(CMSG_MAIL_TAKE_MONEY, 12);
            p << a->GetGUID() << id;
            a->GetSession()->HandleMailTakeMoney(p);
        }
        handler->PSendSysMessage("{} tried to take {} item(s) and {} money mail(s). Gold now {}.", a->GetName(), taken, moneyMails.size(), a->GetMoney());
        return true;
    }

    static bool HandleAh(ChatHandler* handler)   // run the auction pass now (test)
    {
        Online o = Collect();
        uint32 before = ahListed;
        ahTimer = 10 * MINUTE * IN_MILLISECONDS;
        AhPass(o, 0);
        handler->PSendSysMessage("{} items listed on the auction house.", ahListed - before);
        return true;
    }
};

void AddAmdwowBotSocialScripts()
{
    new amdwow_botsocial_player();
    new amdwow_botsocial_group();
    new amdwow_botsocial_mail();
    new amdwow_botsocial_world();
    new amdwow_botsocial_commandscript();
}
