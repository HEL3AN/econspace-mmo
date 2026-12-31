// Game -- docked: the station's windows on the desk (#297).
//
// The station used to be one screen that covered everything. Now it is windows like any
// other -- the station itself, its market, its hangar, and the missions window that is open
// in space as well -- each resizable, and grouped or stacked as tabs however the player
// likes. They belong to the "docked" context: they are there while the ship is berthed and
// gone, remembered, when it undocks. What they list comes from StationList and MissionList;
// every button is an order to the server, which answers in the snapshot and the journal.
// Part of the Game class; see Game.cpp.
#include "render/Material.h"
#include "core/Game.h"
#include "core/Modules.h"

#include "sim/InventoryList.h"

#include "core/Actions.h"
#include "core/Archetype.h"
#include "core/Fitting.h"
#include "core/Paint.h"
#include "core/StationList.h"
#include "sim/Observation.h"
#include "entities/Station.h"
#include "player/Skills.h"
#include "ui/Theme.h"

#include "raymath.h"
#include <algorithm>
#include <cstdio>
#include <string>
#include <vector>

namespace
{
// A sum of credits short enough for a column: 950, 12.5k, 1.2M.
std::string Credits(double v)
{
    char buf[32];
    if (v >= 1000000.0)
        std::snprintf(buf, sizeof(buf), "%.1fM", v / 1000000.0);
    else if (v >= 10000.0)
        std::snprintf(buf, sizeof(buf), "%.1fk", v / 1000.0);
    else
        std::snprintf(buf, sizeof(buf), "%.0f", v);
    return buf;
}
}  // namespace

RepTier Game::DockedTier() const
{
    if (dockedStation_ == nullptr)
        return RepTier::Neutral;
    return Factions::TierOf(player_.GetReputation(dockedStation_->GetFaction()));
}

void Game::SellCargo(ResourceType type, int amount, const std::string& where)
{
    if (amount <= 0)
        return;
    // An order to the server; ApplyTradeAcks credits the revenue on its acknowledgement, at
    // the server's price, and a refusal comes back in the journal (#219).
    SendAction(Proto::Act::Sell{ type.Index(), amount, where });
}

void Game::RequestSell(ResourceType type, int amount, const std::string& where)
{
    if (amount <= 0)
        return;
    const InventoryList::SellCheck check =
        InventoryList::CheckSell(snapshot_, type, amount, where, false);
    if (check.heldBack > 0)
    {
        pendingSell_ = { type.Index(), std::min(amount, check.held), where };
        return;
    }
    pendingSell_ = {};
    SellCargo(type, amount, where);
}

void Game::BuyCargo(ResourceType type, int amount, const std::string& where)
{
    if (amount <= 0)
        return;
    askedBuy_ = { type.Index(), amount, where };
    // The server counts what the stock, the hold and the money allow; ApplyTradeAcks says what
    // it came to, and a refusal comes back in the journal.
    SendAction(Proto::Act::Buy{ type.Index(), amount, where });
}

const Entity* Game::DockedStructure() const
{
    if (mode_ != GameMode::Docked || dockedStation_ != nullptr)
        return nullptr;
    const Entity* e = FindEntityById(snapshot_.player.dockedStationId);
    return e != nullptr && e->GetKind() == EntityKind::Structure ? e : nullptr;
}

// The berth behind the windows. The station window already names it and its owner.
bool Game::DrawStationHall()
{
    DrawRectangle(0, 0, screenWidth_, screenHeight_, Ui::CurrentTheme().colors.backdrop);
    const Entity* berth = dockedStation_ != nullptr ? dockedStation_ : DockedStructure();
    if (berth == nullptr || screenWidth_ <= 0 || screenHeight_ <= 0)
        return false;

    // Frame it above Station beside the stack of tabs. Use the defaults so moving a
    // window never moves the picture under it. With the HUD hidden the whole view is free.
    Rectangle frame{ 0.0f, 0.0f, (float)screenWidth_, (float)screenHeight_ };
    if (!hudHidden_)
    {
        const Ui::DeskLayout& desk = desk_.Layout();
        const int             station = desk.Find(WIN_STATION);
        const int             market = desk.Find(WIN_MARKET);
        if (station == Ui::DeskLayout::NONE || market == Ui::DeskLayout::NONE ||
            desk.Covered(station))
            return false;
        const Rectangle panel = desk.Spec(station).place;
        const Rectangle stack = desk.Spec(market).place;
        const float     scale = std::min({ Ui::Scale(), frame.width / std::max(1.0f, stack.x),
                                           frame.height / std::max(1.0f, panel.y) });
        if (panel.y > stack.y)
            frame = { panel.x * scale, stack.y * scale, panel.width * scale,
                      (panel.y - stack.y) * scale };
    }

    // In dock the flight proxies stop updating. Sample just the berth and the system's
    // lights on the same clock as in flight, so an orbiting station still turns in the light.
    const double                 now = WorldNow();
    const Interpolation::Bracket around = SceneAt(now);
    auto                         describe = [&](const Entity& e)
    {
        Render::Item        item = e.Describe();
        Interpolation::Pose pose;
        if (ScenePose(around, item.id, pose))
            item.pos = pose.pos;
        return item;
    };
    std::vector<Render::Item> lights;
    for (const auto& e : clientWorld_)
        if (const Archetype* a = e->GetArchetype(); a != nullptr && a->visual.lightRadius > 0.0f)
            lights.push_back(describe(*e));

    const Render::Item item = describe(*berth);
    const float        reach = item.shape != nullptr ? Render::Reach(*item.shape, item.id) : 1.0f;
    Camera2D           view{};
    view.target = item.pos;
    view.offset = { frame.x + frame.width * 0.5f, frame.y + frame.height * 0.5f };
    view.zoom = 0.47f * std::min(frame.width, frame.height) / std::max(0.001f, item.size * reach);
    DrawStarfield();
    BeginMode2D(view);
    Render::Present({ item }, Render::LightsFrom(lights), view, shapeBackend_, now);
    EndMode2D();
    return true;
}

// The station's own window: whose it is and what they think of this pilot, the account,
// a bounty to pay if there is one, and the way out.
void Game::DrawStationContent(const Ui::Frame& f)
{
    using Ui::Box;
    using Ui::TextStyle;
    const Ui::Theme& t = Ui::CurrentTheme();
    Ui::Layout&      L = stationLayout_;

    L.Begin(f);
    L.Column(
        Box().Grow().Gap(t.metrics.gap),
        [&]
        {
            if (dockedStation_ == nullptr)
            {
                // A player's structure (#433): whose it is, its storage (#438), the way out.
                const Entity* structure = DockedStructure();
                if (structure == nullptr)
                {
                    L.Text("Not docked", TextStyle::Body().Tint(t.colors.dim));
                    return;
                }
                L.Scroll(
                    Box().Grow().Id("info").Gap(t.metrics.rowGap),
                    [&]
                    {
                        L.Subject(structure->GetName(), "Structure");
                        const auto el = layout_.byId.find(structure->GetId());
                        L.Field("Owner",
                                el != layout_.byId.end() ? OwnerLabel(el->second)
                                                         : structure->GetOwner(),
                                t.colors.text);
                        L.Field("Money", TextFormat("%.0f cr", player_.GetMoney()), t.colors.money);
                        // Its storage (#438) is a container of the inventory window
                        // (#472), where goods are moved; here, how full it is.
                        const Proto::PlayerView& p = snapshot_.player;
                        if (p.storageCap > 0)
                        {
                            L.Field("Storage", TextFormat("%d / %d", p.storageUsed, p.storageCap),
                                    t.colors.text);
                            if (L.Button("inventory",
                                         "Inventory  (" + bindings_.Label(KEY_I) + ")"))
                                desk_.SetOpen(WIN_INVENTORY, true);
                        }
                        DrawLicenceOffer(L);
                        DrawTransfer(L, *structure);
                    });
                if (L.Button("undock", "Undock"))
                    Undock();
                return;
            }
            const FactionId sf = dockedStation_->GetFaction();
            const float     rep = player_.GetReputation(sf);
            const RepTier   tier = Factions::TierOf(rep);
            L.Scroll(
                Box().Grow().Id("info").Gap(t.metrics.rowGap),
                [&]
                {
                    L.Subject(dockedStation_->GetName(),
                              StationRoleName(dockedStation_->GetRole()));
                    // Who runs it, as this pilot sees them (#117).
                    L.Field("Owner", FactionName(sf), StandingColor(sf));
                    L.Field("Standing",
                            TextFormat("%s  %d", Factions::TierName(tier).c_str(), (int)rep),
                            StandingColor(sf));
                    // Docked means attached (#298): the ship is berthed on the station and goes
                    // where it goes. Said, because a station on an orbit moves the whole time
                    // the player is reading its market, and the ship with it.
                    const float carried = Vector2Length(snapshot_.player.vel);
                    L.Field("Berth",
                            carried > 0.5f ? TextFormat("moving with it, %.0f u/s", carried)
                                           : "attached",
                            t.colors.text);
                    L.Divider();
                    L.Field("Money", TextFormat("%.0f cr", player_.GetMoney()), t.colors.money);
                    const Skills& sk = player_.GetSkills();
                    L.Field("Skills",
                            TextFormat(
                                "Pilot %d   Mining %d   Trade %d", sk.GetLevel(SkillType::Piloting),
                                sk.GetLevel(SkillType::Mining), sk.GetLevel(SkillType::Trading)),
                            t.colors.dim);

                    // Wanted here: the bounty is paid to this station's owner. Whether it was
                    // paid, or why not, comes back in the journal (#219), which flashes;
                    // saying "paid" here would be a guess.
                    if (player_.IsWanted(sf))
                    {
                        const double bounty = player_.GetBounty(sf);
                        L.Divider();
                        L.Text(TextFormat("Wanted by %s: a bounty of %.0f cr",
                                          FactionName(sf).c_str(), bounty),
                               TextStyle::Body().Tint(t.colors.bad).Wrap());
                        if (L.Button("bounty", TextFormat("Pay the bounty  %.0f cr", bounty)))
                        {
                            SendAction(Proto::Act::PayBounty{ Factions::Id(sf) });
                        }
                    }
                    DrawLicenceOffer(L);  // building in this system (#431 slice 6, #509)
                });
            if (L.Button("undock", "Undock"))
                Undock();
        });
    L.End();
    L.Draw();
}

// The market (#343): every good the system trades, what the market pays and asks for it, how
// many it holds and how much is in the hold; the chosen one in full, with how much to sell and
// to buy. Side by side when wide, one above the other when narrow, as the missions window is.
void Game::DrawMarketContent(const Ui::Frame& f)
{
    using Ui::Box;
    using Ui::Size;
    using Ui::TextStyle;
    const Ui::Theme& t = Ui::CurrentTheme();
    Ui::Layout&      L = marketLayout_;

    StationList::MarketInput in;
    in.prices = snapshot_.marketPrices;
    in.asks = snapshot_.marketAsk;
    in.stock = snapshot_.marketStock;
    in.cargo = snapshot_.player.cargoByType;
    in.makes = snapshot_.marketMakes;
    in.tradeBonus = player_.GetSkills().GetBonus(SkillType::Trading);
    in.standing = DockedTier();
    in.money = player_.GetMoney();
    in.holdFree = std::max(0, snapshot_.player.cargoCap - snapshot_.player.cargoUsed);
    in.fee = MarketFeeHere();
    const std::vector<StationList::MarketRow> rows = StationList::Market(in);
    marketSel_ = rows.empty() ? -1 : std::clamp(marketSel_, 0, (int)rows.size() - 1);
    // A new row starts at all of it: the usual sale is the whole hold.
    if (marketSel_ >= 0 && sellAmountFor_ != marketSel_)
    {
        // ...less what a mission needs, which is only sold on purpose (#650).
        const InventoryList::Reserved rsv = InventoryList::ReservedFor(snapshot_);
        const int                     free = rsv.Free(rows[marketSel_].type, rows[marketSel_].hold);
        sellAmount_ = (float)(free > 0 ? free : rows[marketSel_].hold);
        buyAmount_ = (float)std::min(10, std::max(1, rows[marketSel_].canBuy));
        sellAmountFor_ = marketSel_;
    }
    // ...and a row bought into since it was chosen offers what is now in the hold.
    if (marketSel_ >= 0 && sellAmount_ < 1.0f)
        sellAmount_ = (float)rows[marketSel_].hold;

    Ui::TableSpec table;
    table.id = "market";
    table.columns = { { "good", Size::Grow(), Ui::Align::Start, false },
                      { "bid", Size::Fit(44.0f), Ui::Align::End, false },
                      { "ask", Size::Fit(44.0f), Ui::Align::End, false },
                      { "stock", Size::Fit(40.0f), Ui::Align::End, false },
                      { "hold", Size::Fit(32.0f), Ui::Align::End, false } };
    table.rows = (int)rows.size();
    table.cell = [&](int r, int c)
    {
        const StationList::MarketRow& row = rows[r];
        const Color                   tone = row.hold > 0 ? t.colors.text : t.colors.dim;
        switch (c)
        {
            case 0: return Ui::Cell{ row.name, row.hold > 0 ? t.colors.text : t.colors.dim };
            case 1: return Ui::Cell{ TextFormat("%.1f", row.price), tone };
            case 2: return Ui::Cell{ TextFormat("%.1f", row.ask), t.colors.money };
            case 3:
                return Ui::Cell{ std::to_string(row.stock),
                                 row.stock > 0 ? t.colors.text : t.colors.bad };
            default: return Ui::Cell{ row.hold > 0 ? std::to_string(row.hold) : "-", tone };
        }
    };
    table.rowFill = [&](int r)
    { return r == marketSel_ ? t.colors.selected : Color{ 0, 0, 0, 0 }; };

    static const char* const TIERS[] = { "raw", "refined", "component" };
    auto                     details = [&]
    {
        if (marketSel_ < 0)
            return;
        const StationList::MarketRow& m = rows[marketSel_];
        L.Subject(m.name, TIERS[std::clamp(m.tier, 0, 2)]);
        L.Field("Fee included", TextFormat("%.1f%%", in.fee * 100.0), t.colors.dim);
        L.Field("Sell one", TextFormat("%.1f cr", m.perUnit), t.colors.money);
        L.Field("Buy one", TextFormat("%.1f cr", m.buyUnit), t.colors.money);
        const int volume = Goods::Volume(m.type);
        L.Field("Volume per unit", TextFormat("%d m3", volume), t.colors.text);
        L.Field("Cost per m3", TextFormat("%.1f cr", m.buyUnit / volume), t.colors.money);
        L.Field("In the hold", m.hold > 0 ? InventoryList::Units(m.type, m.hold) : "none",
                t.colors.text);
        const InventoryList::Reserved reserved = InventoryList::ReservedFor(snapshot_);
        const int                     reservedHere = reserved.Of(m.type);
        const int                     freeHere = reserved.Free(m.type, m.hold);
        if (reservedHere > 0)
            L.Text(reserved.Note(m.type), TextStyle::Small().Tint(t.colors.warn).Wrap());
        L.Field("The market holds", std::to_string(m.stock), t.colors.text);
        if (pendingSell_.type != m.type.Index())
            pendingSell_ = {};

        if (m.hold > 0)
        {
            L.Divider();
            L.Field("All of it", TextFormat("%.0f cr", m.worth), t.colors.money);
            L.Row(Box().GrowX().Gap(t.metrics.rowGap).Align(Ui::Align::Start, Ui::Align::Center),
                  [&]
                  {
                      L.Text("Sell", TextStyle::Label());
                      L.NumberField("amount", sellAmount_, 1.0f, (float)m.hold);
                  });
            const int amount = std::clamp((int)sellAmount_, 1, m.hold);
            L.Row(Box().GrowX().Gap(t.metrics.rowGap),
                  [&]
                  {
                      if (L.Button("sell", TextFormat("Sell %d", amount)))
                          RequestSell(m.type, amount);
                      if (L.Button("sellall", "Sell all"))
                          RequestSell(m.type, m.hold);
                  });
            // The units a mission needs are only sold on a second click (#650).
            if (pendingSell_.type == m.type.Index())
            {
                const int into = std::max(0, pendingSell_.amount - freeHere);
                L.Text(TextFormat("%d of these %d are reserved for a mission. Selling them "
                                  "leaves it short.",
                                  into, pendingSell_.amount),
                       TextStyle::Small().Tint(t.colors.bad).Wrap());
                if (L.Button("sellforce", TextFormat("Sell all %d anyway", pendingSell_.amount)))
                {
                    SellCargo(m.type, pendingSell_.amount);
                    pendingSell_ = {};
                }
                if (freeHere > 0 &&
                    L.Button("sellfree", TextFormat("Sell only the free %d", freeHere),
                             Ui::ButtonRole::Primary))
                {
                    SellCargo(m.type, freeHere);
                    pendingSell_ = {};
                }
                if (L.Button("sellkeep", "Keep them"))
                    pendingSell_ = {};
            }
        }

        L.Divider();
        if (m.canBuy <= 0)
        {
            const char* why = m.stock <= 0 ? "The market has none."
                              : snapshot_.player.cargoUsed >= snapshot_.player.cargoCap
                                  ? "The hold is full."
                                  : "Not enough money for one.";
            L.Text(why, TextStyle::Small().Tint(t.colors.dim).Wrap());
        }
        else
        {
            L.Row(Box().GrowX().Gap(t.metrics.rowGap).Align(Ui::Align::Start, Ui::Align::Center),
                  [&]
                  {
                      L.Text("Units", TextStyle::Label());
                      L.NumberField("buyamount", buyAmount_, 1.0f, (float)m.canBuy);
                  });
            const int amount = std::clamp((int)buyAmount_, 1, m.canBuy);
            L.Field("To hold", TextFormat("%d m3", amount * volume), t.colors.text);
            L.Field("Est. cost", TextFormat("~%.0f cr", m.buyUnit * amount), t.colors.money);
            L.Row(Box().GrowX().Gap(t.metrics.rowGap),
                  [&]
                  {
                      if (L.Button("buy", TextFormat("Buy %d", amount), Ui::ButtonRole::Primary))
                          BuyCargo(m.type, amount);
                      // The most there is room and money for -- only when it is more than the
                      // amount above, or the two buttons say the same thing (#427).
                      if (m.canBuy > amount &&
                          L.Button("buymax", TextFormat("Buy most: %d", m.canBuy)))
                          BuyCargo(m.type, m.canBuy);
                  });
        }
        // The hangar here (#472): sold from and bought into as the hold is.
        const Proto::HangarView& hg = snapshot_.player.hangar;
        if (hg.capacity > 0 && hg.owed <= 0.0)
        {
            const size_t gi = (size_t)m.type.Index();
            const int    kept = gi < hg.goods.size() ? hg.goods[gi] : 0;
            const int    room = std::max(0, hg.capacity - InventoryList::Volume(hg.goods));
            L.Divider();
            L.Field("In your hangar",
                    TextFormat("%s   (%d m3 free)",
                               kept > 0 ? InventoryList::Units(m.type, kept).c_str() : "none",
                               room),
                    t.colors.text);
            // Side by side where there is room for both labels, one above the other where not:
            // "Sell 0 from hangar" was cut off at 1280 x 720 (#649).
            const bool stacked = f.Area().width < Ui::Px(560.0f);
            auto       twoButtons = [&](auto&& body)
            {
                if (stacked)
                    L.Column(Box().GrowX().Gap(t.metrics.rowGap), body);
                else
                    L.Row(Box().GrowX().Gap(t.metrics.rowGap), body);
            };
            twoButtons(
                [&]
                {
                    if (L.Button("sellhangar", TextFormat("Sell %d from hangar", kept), false,
                                 kept > 0))
                        SellCargo(m.type, kept, "hangar");
                    const int n =
                        std::min(std::max(1, (int)buyAmount_), m.BuyLimit(room, in.money));
                    if (L.Button("buyhangar",
                                 n > 0 ? TextFormat("Buy %d to hangar", n) : "Buy to hangar", false,
                                 n > 0))
                        BuyCargo(m.type, n, "hangar");
                });
        }
        L.Text("Each unit traded moves the price of the next.",
               TextStyle::Small().Tint(t.colors.dim).Wrap());
    };

    const bool wide = f.Area().width >= Ui::Px(480.0f);
    L.Begin(f);
    TakeMarketDrop(L);
    // A good dragged over the market (#472) lights the whole window: it is the target.
    const bool lit = L.DropHover("marketdrop", 0, "goods");
    L.Column(Box()
                 .Grow()
                 .Gap(t.metrics.gap)
                 .Id("marketdrop")
                 .Border(lit ? t.colors.accent : Color{}, lit ? 1.0f : 0.0f),
             [&]
             {
                 L.Row(Box().GrowX().Gap(t.metrics.gap).Align(Ui::Align::Start, Ui::Align::Center),
                       [&]
                       {
                           L.Text("Hold", TextStyle::Label());
                           L.Text(InventoryList::Room(snapshot_.player.cargoUsed,
                                                      snapshot_.player.cargoCap),
                                  TextStyle::Body().Wrap());
                           L.Spacer();
                           L.Text("Money", TextStyle::Label());
                           L.Text(TextFormat("%.0f cr", player_.GetMoney()),
                                  TextStyle::Strong().Tint(t.colors.money));
                       });
                 auto list = [&]
                 {
                     const Ui::TableEvents ev = L.Table(table);
                     if (ev.clicked >= 0)
                         marketSel_ = ev.clicked;
                 };
                 auto pane = [&](Box box)
                 { L.Scroll(box.Id("details").Gap(t.metrics.rowGap), details); };
                 if (wide)
                     L.Row(Box().Grow().Gap(t.metrics.padding),
                           [&]
                           {
                               L.Column(Box().Width(Size::Percent(0.58f)).Height(Size::Grow()),
                                        list);
                               pane(Box().Grow());
                           });
                 else
                 {
                     L.Column(Box().GrowX().Height(Size::Percent(0.42f)), list);
                     L.Divider();
                     pane(Box().Grow());
                 }
             });
    L.End();
    L.Draw();
}

// A ship was lost (#344): what went with it, what insurance paid and where the pilot woke --
// the snapshot's last loss, in full, until it is put away.
void Game::DrawLossContent(const Ui::Frame& f)
{
    using Ui::Box;
    using Ui::TextStyle;
    const Ui::Theme&       t = Ui::CurrentTheme();
    Ui::Layout&            L = lossLayout_;
    const Proto::LossView& loss = snapshot_.player.loss;
    const std::string starter = GetShipCatalog().empty() ? "starter" : GetShipCatalog()[0].name;
    const bool        docked = mode_ != GameMode::Flying;
    L.Begin(f);
    const float room = f.Area().width / L.ScaleFactor() - L.ScrollGutter();
    auto        line = [&](const std::string& text, TextStyle style)
    { L.Text(L.BreakLongWords(text, style, room), style.Wrap()); };
    L.Column(Box().Grow().Gap(t.metrics.gap),
             [&]
             {
                 // A fresh report starts at the top even if the previous one was scrolled.
                 L.Scroll(
                     Box().Id("report", loss.seq).Grow().Gap(t.metrics.rowGap),
                     [&]
                     {
                         line(loss.hull + " destroyed", TextStyle::Heading().Tint(t.colors.warn));
                         line("Lost in " + loss.system, TextStyle::Body());
                         L.Divider();
                         L.Field("Hull and fit", TextFormat("%.0f cr", loss.value), t.colors.text);
                         L.Field(
                             "Cargo lost",
                             TextFormat("%d %s", loss.cargo, loss.cargo == 1 ? "unit" : "units"),
                             t.colors.text);
                         L.Field("Insurance paid", TextFormat("%.0f cr", loss.paid),
                                 loss.paid > 0.0 ? t.colors.good : t.colors.text);
                         L.Divider();
                         line("Free replacement", TextStyle::Caption().Tint(t.colors.dim));
                         line(starter, TextStyle::Strong());
                         line(loss.wokeAt.empty() ? "You woke in space."
                                                  : "You woke at " + loss.wokeAt + ".",
                              TextStyle::Body());
                         // Only the server knows whether anything survived the loss.
                         if (loss.value > 0.0 || loss.cargo > 0)
                             line("If a wreck remains, any pilot can salvage it.",
                                  TextStyle::Small().Tint(t.colors.dim));
                     });
                 if (L.Button("ok", docked ? "Back to station" : "Back to flight",
                              Ui::ButtonRole::Primary, true,
                              docked ? Ui::Icon::Station : Ui::Icon::Flight))
                     desk_.SetOpen(WIN_LOSS, false);
             });
    L.End();
    L.Draw();
}

// The hangar: every hull, which one is flown, which are owned (switching is free), and what
// the rest cost here; the chosen one in full, with the one thing that can be done about it
// -- or why it cannot be, before the server says so.
void Game::DrawHangarContent(const Ui::Frame& f)
{
    using Ui::Box;
    using Ui::Size;
    using Ui::TextStyle;
    const Ui::Theme& t = Ui::CurrentTheme();
    Ui::Layout&      L = hangarLayout_;

    std::vector<StationList::HangarRow> rows =
        StationList::Hangar(GetShipCatalog(), snapshot_.player.ownedShips, CurrentShipIndex(),
                            player_.GetMoney(), snapshot_.player.cargoUsed, DockedTier());
    {
        // Where each owned hull is parked, from the snapshot (#472 slice 8).
        const Proto::PlayerView& pv = snapshot_.player;
        for (StationList::HangarRow& r : rows)
            for (size_t k = 0; k < pv.ownedShips.size(); k++)
                if (r.key >= 0 && pv.ownedShips[k] == r.key)
                {
                    r.here = k >= pv.shipHere.size() || pv.shipHere[k] != 0;
                    r.place = k < pv.shipPlaces.size() ? pv.shipPlaces[k] : std::string();
                }
    }
    if (hangarSel_ < 0)
        for (size_t k = 0; k < rows.size(); k++)
            if (rows[k].key == CurrentShipIndex())
                hangarSel_ = (int)k;
    hangarSel_ = rows.empty() ? -1 : std::clamp(hangarSel_, 0, (int)rows.size() - 1);

    Obs::View view;
    view.snapshot = &snapshot_;
    view.layout = &layout_.byId;
    // Whether a hull of this account is insured (#344): the snapshot's word, per owned hull.
    auto insured = [&](int index)
    {
        const Proto::PlayerView& p = snapshot_.player;
        for (size_t k = 0; k < p.ownedShips.size() && k < p.insured.size(); k++)
            if (p.ownedShips[k] == index)
                return p.insured[k] > 0.0;
        return false;
    };
    auto state = [&](const StationList::HangarRow& r)
    {
        switch (r.berth)
        {
            case StationList::Berth::Current:
                return std::string(insured(r.key) ? "flying, ins." : "flying");
            case StationList::Berth::Owned:
                if (!r.here)
                    return std::string("parked away");
                return std::string(insured(r.key) ? "owned, ins." : "owned");
            case StationList::Berth::ForSale: break;
        }
        return Credits(r.price);
    };

    Ui::TableSpec table;
    table.id = "hangar";
    table.columns = { { "hull", Size::Grow(), Ui::Align::Start, false },
                      { "speed", Size::Fit(40.0f), Ui::Align::End, false },
                      { "hold", Size::Fit(36.0f), Ui::Align::End, false },
                      { "", Size::Fit(76.0f), Ui::Align::End, false } };
    table.rows = (int)rows.size();
    table.cell = [&](int r, int c)
    {
        const StationList::HangarRow& row = rows[r];
        const bool                    flying = row.berth == StationList::Berth::Current;
        switch (c)
        {
            case 0: return Ui::Cell{ row.name, flying ? t.colors.good : t.colors.text };
            case 1: return Ui::Cell{ TextFormat("%.0f", row.speed), t.colors.text };
            case 2: return Ui::Cell{ std::to_string(row.cargo), t.colors.text };
            default:
                return Ui::Cell{ state(row), flying ? t.colors.good
                                             : row.berth == StationList::Berth::Owned
                                                 ? t.colors.text
                                             : row.affordable ? t.colors.money
                                                              : t.colors.dim };
        }
    };
    table.rowFill = [&](int r)
    { return r == hangarSel_ ? t.colors.selected : Color{ 0, 0, 0, 0 }; };

    auto details = [&]
    {
        if (hangarSel_ < 0)
            return;
        const StationList::HangarRow& h = rows[hangarSel_];
        L.Subject(h.name, h.berth == StationList::Berth::ForSale ? "For sale" : state(h));
        // Read off the hull's design (#279 step 5), as the server flies it.
        L.Field("Top speed", TextFormat("%.0f u/s", h.speed), t.colors.text);
        L.Field("Turn", TextFormat("%.1f rad/s", h.turn), t.colors.text);
        L.Field("Hold", std::to_string(h.cargo), t.colors.text);
        L.Field("Mining", TextFormat("%.1f a second", h.mining), t.colors.text);
        L.Field("Hull", TextFormat("%.0f", h.hull), t.colors.text);
        L.Field("Guns", TextFormat("%.0f a shot", h.damage), t.colors.text);
        if (h.berth == StationList::Berth::ForSale)
            L.Field("Price here", TextFormat("%.0f cr", h.price), t.colors.money);
        L.Divider();
        // What losing it would cost, and the policy against it (#344): the server's sums
        // (Obs::QuoteInsurance), refused here for the reasons the server would give.
        if (h.berth != StationList::Berth::ForSale)
        {
            const Obs::InsuranceQuote q = Obs::QuoteInsurance(view, h.key);
            L.Field("Worth here", TextFormat("%.0f cr", q.value), t.colors.text);
            if (q.cover > 0.0)
                L.Field("Insured",
                        TextFormat("%.0f cr, pays %.0f if lost", q.cover,
                                   InsurancePayout(q.cover, q.value)),
                        t.colors.good);
            else
                L.Field("Insured", q.value > 0.0 ? "no" : "free to replace",
                        q.value > 0.0 ? t.colors.warn : t.colors.dim);
            if (q.problem.empty())
            {
                if (L.Button("insure", TextFormat("Insure  %.0f cr", q.premium), true))
                {
                    SendAction(Proto::Act::InsureShip{ h.key });
                }
                L.Text(TextFormat("Pays %.0f cr if it is lost. A lost ship is gone with its fit "
                                  "and cargo.",
                                  q.payout),
                       TextStyle::Small().Tint(t.colors.dim).Wrap());
            }
            L.Divider();
        }
        if (h.berth == StationList::Berth::Current)
        {
            L.Text("The ship you are flying.", TextStyle::Small().Tint(t.colors.dim).Wrap());
            return;
        }
        // Said before the server would refuse it: a hold smaller than the cargo (#219), money
        // short of the price.
        if (!h.holdFits)
        {
            L.Text(TextFormat("The hold carries %d; this hull takes %d. Sell some first.",
                              snapshot_.player.cargoUsed, h.cargo),
                   TextStyle::Small().Tint(t.colors.warn).Wrap());
            return;
        }
        if (!h.affordable)
        {
            L.Text(TextFormat("%.0f cr short.", h.price - player_.GetMoney()),
                   TextStyle::Small().Tint(t.colors.warn).Wrap());
            return;
        }
        if (h.berth == StationList::Berth::Owned && !h.here)
        {
            L.Text(TextFormat("Parked at %s. Dock there to switch to it.", h.place.c_str()),
                   TextStyle::Small().Tint(t.colors.warn).Wrap());
        }
        else if (h.berth == StationList::Berth::Owned)
        {
            if (L.Button("switch", "Switch to it", true))
            {
                SendAction(Proto::Act::SwitchShip{ h.key });
            }
        }
        // The purchase is the server's: it charges, records the ship as owned and refits,
        // and the snapshot brings all three back (#5).
        else if (L.Button("buy", TextFormat("Buy  %.0f cr", h.price), true))
        {
            SendAction(Proto::Act::BuyShip{ h.index });
        }
    };

    const bool wide = f.Area().width >= Ui::Px(480.0f);
    L.Begin(f);
    L.Column(Box().Grow().Gap(t.metrics.gap),
             [&]
             {
                 L.Tabs("tabs", { "Ships", "Fit" }, hangarTab_);
                 if (hangarTab_ == 1)
                 {
                     DrawFitTab(L, wide);
                     return;
                 }
                 auto list = [&]
                 {
                     const Ui::TableEvents ev = L.Table(table);
                     if (ev.clicked >= 0)
                         hangarSel_ = ev.clicked;
                 };
                 auto pane = [&](Box box)
                 { L.Scroll(box.Id("details").Gap(t.metrics.rowGap), details); };
                 if (wide)
                     L.Row(Box().Grow().Gap(t.metrics.padding),
                           [&]
                           {
                               L.Column(Box().Width(Size::Percent(0.55f)).Height(Size::Grow()),
                                        list);
                               pane(Box().Grow());
                           });
                 else
                 {
                     L.Column(Box().GrowX().Height(Size::Percent(0.42f)), list);
                     L.Divider();
                     pane(Box().Grow());
                 }
             });
    L.End();
    L.Draw();
}

void Game::ChangeFitDraft(const std::string& in, const std::string& on, const std::string& module,
                          int by)
{
    for (size_t k = 0; k < fitDraft_.size(); k++)
        if (fitDraft_[k].module == module && fitDraft_[k].in == in && fitDraft_[k].on == on)
        {
            fitDraft_[k].count += by;
            if (fitDraft_[k].count <= 0)
                fitDraft_.erase(fitDraft_.begin() + (long)k);
            return;
        }
    if (by > 0)
    {
        Ships::FitLine l;
        l.module = module;
        l.in = in;
        l.on = on;
        l.count = by;
        fitDraft_ = Ships::Normalized(fitDraft_);
        fitDraft_.push_back(l);
        fitDraft_ = Ships::Normalized(fitDraft_);
    }
}

// The painter (#552): a pilot's own colours inside the palette livery they wear. Colours are
// the cells of Paint's grid -- a hue, a tone, a strength -- so every combination is one the
// art direction has seen; a tone the band could not have against this hull is disabled, so the
// contrast rule is seen before it is broken and never an error after a click. The docked ship
// wears the draft meanwhile; nothing is sent until Apply.
void Game::DrawPaintPainter(Ui::Layout& L)
{
    using Ui::Box;
    using Ui::Size;
    using Ui::TextStyle;
    const Ui::Theme&      t = Ui::CurrentTheme();
    const std::string&    wearing = snapshot_.player.livery;
    const std::string     palette = Paint::PaletteOf(wearing);
    const Render::Livery* from = palette.empty() ? nullptr : Render::Materials::FindLivery(palette);
    if (from == nullptr || from->id != palette || !from->palette)
    {
        L.Text("Pick a culture above to paint it in your own colours",
               TextStyle::Small().Tint(t.colors.dim));
        return;
    }
    if (pilotPaintFor_ != wearing)
    {
        std::string  pal;
        bool         painted = false;
        Paint::Paint p;
        if (!(Paint::Split(wearing, pal, painted, p) && painted))
        {
            p.base =
                Paint::Nearest(Paint::Role::Base, { from->base.r, from->base.g, from->base.b });
            p.band = Paint::Nearest(Paint::Role::Band,
                                    { from->accent.r, from->accent.g, from->accent.b });
            p.pattern = (int)(from->params[2] + 0.5f);
            p.light = from->style[2] < 0.15f   ? 0
                      : from->style[2] < 0.5f  ? 1
                      : from->style[2] < 0.85f ? 2
                                               : 3;
        }
        pilotPaint_ = Paint::Snap(p);
        pilotPaintFor_ = wearing;
    }
    auto color = [](Paint::Role role, Paint::Cell c)
    {
        const Paint::Rgb rgb = Paint::RgbOf(role, c);
        return Color{ rgb[0], rgb[1], rgb[2], 255 };
    };

    L.Divider();
    L.Text("Paint  " + palette, TextStyle::Small().Tint(t.colors.dim));
    for (Paint::Role role : { Paint::Role::Base, Paint::Role::Band })
    {
        const bool        isBase = role == Paint::Role::Base;
        Paint::Cell&      cell = isBase ? pilotPaint_.base : pilotPaint_.band;
        const Paint::Cell other = isBase ? pilotPaint_.band : pilotPaint_.base;
        auto              allowed = [&](Paint::Cell c)
        { return isBase ? Paint::Contrasts(c, other) : Paint::Contrasts(other, c); };
        const char* idHue = isBase ? "ph_base" : "ph_band";
        const char* idTone = isBase ? "pt_base" : "pt_band";
        const char* idStr = isBase ? "ps_base" : "ps_band";
        L.Text(isBase ? "Hull" : "Band", TextStyle::Caption().Tint(t.colors.dim));
        for (int row = 0; row < 2; row++)
            L.Row(Box().Gap(2.0f),
                  [&]
                  {
                      for (int h = row * 12; h < row * 12 + 12; h++)
                          if (L.Swatch(idHue, (uint32_t)h, color(role, { h, cell.l, cell.s }),
                                       h == cell.h))
                              cell.h = h;
                  });
        L.Row(Box().Gap(2.0f).Align(Ui::Align::Start, Ui::Align::Center),
              [&]
              {
                  L.Text("tone", TextStyle::Caption().Tint(t.colors.dim));
                  for (int l = 0; l < Paint::LIGHTS; l++)
                  {
                      const Paint::Cell c{ cell.h, l, cell.s };
                      const bool        ok = allowed(c);
                      if (L.Swatch(idTone, (uint32_t)l, color(role, c), l == cell.l, ok))
                          cell.l = l;
                      if (!ok)
                          L.Tooltip(idTone,
                                    std::string("too close to the ") + (isBase ? "band" : "hull") +
                                        " in lightness: a livery has two tones",
                                    (uint32_t)l);
                  }
                  L.Spacer(6.0f);
                  L.Text("strength", TextStyle::Caption().Tint(t.colors.dim));
                  for (int s = 0; s < Paint::SATS; s++)
                      if (L.Swatch(idStr, (uint32_t)s, color(role, { cell.h, cell.l, s }),
                                   s == cell.s))
                          cell.s = s;
              });
    }
    L.Row(Box().GrowX().Gap(t.metrics.gap),
          [&]
          {
              static const char* const PATTERNS[] = { "", "bands", "spine", "chevrons" };
              for (int p = Paint::PATTERN_MIN; p <= Paint::PATTERN_MAX; p++)
                  if (L.Button(std::string("pp_") + PATTERNS[p], PATTERNS[p],
                               p == pilotPaint_.pattern))
                      pilotPaint_.pattern = p;
          });
    L.Row(Box().GrowX().Gap(t.metrics.gap),
          [&]
          {
              static const char* const LIGHT[] = { "cold", "white", "warm", "amber" };
              for (int p = 0; p <= Paint::LIGHT_MAX; p++)
                  if (L.Button(std::string("pl_") + LIGHT[p], LIGHT[p], p == pilotPaint_.light))
                      pilotPaint_.light = p;
          });

    // The hull and its marking, as they will be painted.
    {
        const Color hull = color(Paint::Role::Base, pilotPaint_.base);
        const Color band = color(Paint::Role::Band, pilotPaint_.band);
        auto        mark = [&](float w, float h)
        { L.Row(Box().Width(Size::Fixed(w)).Height(Size::Fixed(h)).Fill(band), [] {}); };
        L.Row(Box()
                  .Width(Size::Fixed(150.0f))
                  .Height(Size::Fixed(22.0f))
                  .Fill(hull)
                  .Border(t.colors.border, t.metrics.border)
                  .Align(Ui::Align::Start, Ui::Align::Center),
              [&]
              {
                  if (pilotPaint_.pattern == 1)
                  {
                      mark(18.0f, 22.0f);
                      L.Spacer();
                      mark(18.0f, 22.0f);
                  }
                  else if (pilotPaint_.pattern == 2)
                  {
                      L.Spacer(20.0f);
                      mark(110.0f, 5.0f);
                  }
                  else
                      for (int i = 0; i < 4; i++)
                      {
                          L.Spacer(14.0f);
                          mark(8.0f, 22.0f);
                      }
              });
    }

    const std::string spec = Paint::Format(palette, Paint::Snap(pilotPaint_));
    paintPreview_ = spec;
    paintPreviewAt_ = GetTime();
    L.Row(Box().GrowX().Gap(t.metrics.gap),
          [&]
          {
              if (L.Button("paint_apply", "Apply paint", false, spec != wearing))
              {
                  SendAction(Proto::Act::SetLivery{ spec });
              }
              if (L.Button("paint_clear", "Back to the palette", false, wearing != palette))
              {
                  SendAction(Proto::Act::SetLivery{ palette });
              }
          });
}

// The Fit tab (#279): the ship being flown, socket by socket. A fit is drawn up here and
// nothing is sent until Apply; the numbers beside it are Obs::QuoteFit's, the server's own
// rules and price, so what the tab says is what the server does.
void Game::DrawFitTab(Ui::Layout& L, bool wide)
{
    using Ui::Box;
    using Ui::Size;
    using Ui::TextStyle;
    const Ui::Theme& t = Ui::CurrentTheme();

    Obs::View view;
    view.snapshot = &snapshot_;
    view.layout = &layout_.byId;
    const Ships::Design* hull = Obs::CurrentHull(view);
    const Ships::Design* now = Obs::CurrentDesign(view);
    if (hull == nullptr || now == nullptr)
    {
        L.Text("No ship yet.", TextStyle::Small().Tint(t.colors.dim));
        return;
    }
    if (fitDraftFor_ != now->id)
    {
        fitDraft_ = Ships::PlayerLines(*now);  // a player's fit sets no scale
        fitDraftFor_ = now->id;
    }

    // The design library (#279 step 3): the saved designs, the one chosen, and what it is.
    const std::vector<Obs::SavedDesignRow> saved = Obs::SavedDesigns(view);
    const Obs::SavedDesignRow*             chosen = nullptr;
    for (const Obs::SavedDesignRow& r : saved)
        if (r.name == designSel_)
            chosen = &r;
    if (chosen == nullptr)
        designSel_.clear();

    const Ships::Catalogue&               ships = Archetypes::ShipCatalogue();
    const std::vector<Ships::SocketGroup> groups = Ships::Sockets(ships, *hull, fitDraft_);
    fitSel_ = groups.empty() ? 0 : std::clamp(fitSel_, 0, (int)groups.size() - 1);
    const Obs::FitQuote q = Obs::QuoteFit(view, fitDraft_);

    Ui::TableSpec table;
    table.id = "sockets";
    table.columns = { { "socket", Size::Grow(), Ui::Align::Start, false },
                      { "used", Size::Fit(44.0f), Ui::Align::End, false } };
    table.rows = (int)groups.size();
    table.cell = [&](int r, int c)
    {
        const Ships::SocketGroup& g = groups[r];
        if (c == 0)
            return Ui::Cell{ g.in + " " + g.on, t.colors.text };
        return Ui::Cell{ TextFormat("%d/%d", g.used, g.capacity), g.used > g.capacity ? t.colors.bad
                                                                  : g.used == 0 ? t.colors.dim
                                                                                : t.colors.text };
    };
    table.rowFill = [&](int r) { return r == fitSel_ ? t.colors.selected : Color{ 0, 0, 0, 0 }; };

    auto change = [&](const Ships::SocketGroup& g, const std::string& module, int by)
    { ChangeFitDraft(g.in, g.on, module, by); };

    auto details = [&]
    {
        L.Text(q.hull + (now->id == hull->id ? "" : "  (refitted)"), TextStyle::Title());
        if (!groups.empty())
        {
            const Ships::SocketGroup& g = groups[fitSel_];
            // What is mirrored comes in pairs (Ships::Validate), so it moves two at a time.
            const int step = g.on == "side" || g.on == "edge" ? 2 : 1;
            // A module dragged here from the inventory or the market fits this socket
            // (#472 slice 10): the same draft a "+" makes, applied by the same Apply.
            if (const Ui::DragPayload* d = L.Dropped("fit", 0, "goods"))
                if (d->item >= 0 && d->item < Goods::Count())
                {
                    const std::string& id = Goods::Def(ResourceType::FromIndex(d->item)).module;
                    if (std::find(g.modules.begin(), g.modules.end(), id) != g.modules.end())
                        change(g, id, step);
                }
            L.Text(TextFormat("%s %s: %d of %d", g.in.c_str(), g.on.c_str(), g.used, g.capacity),
                   TextStyle::Small().Tint(t.colors.dim));
            for (size_t k = 0; k < g.modules.size(); k++)
            {
                const std::string& m = g.modules[k];
                int                n = 0;
                for (const Ships::FitLine& l : fitDraft_)
                    if (l.module == m && l.in == g.in && l.on == g.on)
                        n = l.count;
                L.Row(Box().GrowX().Gap(t.metrics.gap),
                      [&]
                      {
                          // The name in a column of its own, so the buttons line up row to row.
                          L.Row(Box().Id("fitmod", (uint32_t)k).Width(Size::Percent(0.45f)),
                                [&]
                                {
                                    L.Text(m, TextStyle::Body().Tint(n > 0 ? t.colors.text
                                                                           : t.colors.dim));
                                });
                          // Dragged off its socket into the inventory, a fitted module comes
                          // off the draft as "-" does (#572): the payload names the socket
                          // group as "in/on" and the module by its id.
                          if (n > 0)
                          {
                              Ui::DragPayload p;
                              p.kind = "unfit";
                              p.source = g.in + "/" + g.on;
                              p.label = m;
                              p.amount = std::min(step, n);
                              p.available = n;
                              L.DragSource("fitmod", (uint32_t)k, p);
                          }
                          if (L.Button("dec" + std::to_string(k), "-") && n > 0)
                              change(g, m, -std::min(step, n));
                          L.Text(std::to_string(n), TextStyle::Body().Tint(t.colors.text));
                          if (L.Button("inc" + std::to_string(k), "+"))
                              change(g, m, step);
                      });
            }
        }
        L.Divider();
        // Before and after, as the server would fly it.
        auto line = [&](const char* label, float a, float b, const char* fmt)
        {
            const std::string text = std::string(TextFormat(fmt, a)) + "  >  " + TextFormat(fmt, b);
            L.Field(label, text, b > a ? t.colors.good : b < a ? t.colors.warn : t.colors.text);
        };
        line("Top speed", q.before.maxSpeed, q.after.maxSpeed, "%.0f");
        line("Turn", q.before.turnSpeed, q.after.turnSpeed, "%.2f");
        line("Hold", (float)q.before.cargoCapacity, (float)q.after.cargoCapacity, "%.0f");
        line("Mining", q.before.miningRate, q.after.miningRate, "%.1f");
        line("Scanner", 1.0f + q.before.scan, 1.0f + q.after.scan, "%.1fx");
        line("Armour", q.before.armour, q.after.armour, "%.0f");
        line("Hull", q.before.hull, q.after.hull, "%.0f");
        line("Guns", q.before.damage, q.after.damage, "%.0f");
        // What the guns do a second, and what they keep up (#619 slice 4): the burst is every gun
        // firing while the capacitor lasts, the sustained what its refill pays for. The ship's
        // own base gun is free; a gun that costs energy is held to the recharge.
        {
            line("Burst dps", q.before.damage / Ships::PLAYER_FIRE_INTERVAL,
                 q.after.damage / Ships::PLAYER_FIRE_INTERVAL, "%.0f");
            line("Sustained dps", q.before.sustained / Ships::PLAYER_FIRE_INTERVAL,
                 q.after.sustained / Ships::PLAYER_FIRE_INTERVAL, "%.0f");
            line("Capacitor", q.before.energy, q.after.energy, "%.0f");
            line("Recharge", q.before.recharge, q.after.recharge, "%.0f/s");
            const float draw = Ships::EnergyDraw(q.after.modules);
            if (draw > 0.0f)
            {
                const bool over = draw > q.after.recharge;
                L.Field("Guns draw", TextFormat("%.0f/s of %.0f/s", draw, q.after.recharge),
                        over ? t.colors.warn : t.colors.good);
                if (over)
                    L.Text(TextFormat("Fired together the guns empty the capacitor in %.0f s, then "
                                      "fire at %.0f%%.",
                                      q.after.energy / (draw - q.after.recharge),
                                      100.0f * q.after.recharge / draw),
                           TextStyle::Small().Tint(t.colors.warn).Wrap());
            }
            line("Shield", q.before.shield, q.after.shield, "%.0f");
        }
        // What the structure is made of, as the fit would have it (#557): the armour a hit
        // takes first, then the hull, each as its share of the two.
        {
            const float whole = q.after.armour + q.after.hull;
            if (whole > 0.0f)
            {
                L.Text("Structure: armour then hull", TextStyle::Small().Tint(t.colors.dim));
                L.Bar(q.after.armour / whole, t.colors.warn);
                L.Bar(q.after.hull / whole, t.colors.good);
            }
        }
        // ...and what the guns are made of: a share of the volley for each damage type, the
        // rest the base gun's, which is untyped and does the same to every layer.
        {
            const std::vector<std::string>& types = Archetypes::ShipCatalogue().damageTypes;
            float                           typed = 0.0f;
            if (q.after.damage > 0.0f)
                L.Text("Damage mix", TextStyle::Small().Tint(t.colors.dim));
            for (size_t k = 0; k < types.size() && k < q.after.mix.size(); k++)
                if (q.after.mix[k] > 0.005f)
                {
                    typed += q.after.mix[k];
                    L.Gauge(types[k], q.after.mix[k], t.colors.accent);
                }
            if (q.after.damage > 0.0f && typed < 0.995f)
                L.Gauge("untyped", 1.0f - typed, t.colors.accent);
        }
        // Weapon groups (#619 slice 3): every weapon of the ship as it flies now, with a group to
        // pick for it (1-4). The fire key holds group 1 on. The module shortcuts and the `module`
        // tool switch any. The groups are kept with the design, so one applied from the library
        // comes back as it was left.
        {
            const std::vector<Proto::ModuleView>& mods = snapshot_.player.modules;
            bool                                  any = false;
            for (const Proto::ModuleView& m : mods)
                any = any || m.kind == (int)Ships::ModuleKind::Weapon;
            if (any)
            {
                L.Divider();
                L.Text("Weapon groups", TextStyle::Title());
                L.Text("Pick a group for each weapon. In flight, hold " +
                           bindings_.Label(KEY_SPACE) +
                           " to fire group 1. Use the key in brackets to toggle a slot.",
                       TextStyle::Small().Tint(t.colors.dim).Wrap());
                for (size_t k = 0; k < mods.size(); ++k)
                {
                    const Proto::ModuleView& m = mods[k];
                    if (m.kind != (int)Ships::ModuleKind::Weapon)
                        continue;
                    L.Row(Box().GrowX().Gap(t.metrics.rowGap),
                          [&]
                          {
                              L.Row(Box().Width(Size::Percent(0.4f)),
                                    [&]
                                    {
                                        const auto key =
                                            k < 8 ? " [" + bindings_.Label(KEY_ONE + (int)k) + "]"
                                                  : "";
                                        L.Text(std::to_string(k + 1) + key + "  " +
                                                   Obs::ModuleName(m.id),
                                               TextStyle::Body().Wrap());
                                    });
                              L.Text("Group", TextStyle::Small().Tint(t.colors.dim));
                              for (int g = 1; g <= Ships::MAX_GROUPS; ++g)
                                  if (L.Button("grp" + std::to_string(k) + "_" + std::to_string(g),
                                               std::to_string(g), m.group == g) &&
                                      m.group != g)
                                      SendAction(Proto::Act::Module{ (int)k + 1, g, 0, true });
                          });
                }
                const std::vector<Ships::FitLine> flown = Ships::PlayerLines(*now);
                bool                              same = flown.size() == fitDraft_.size();
                for (size_t k = 0; same && k < flown.size(); ++k)
                    same = flown[k].module == fitDraft_[k].module &&
                           flown[k].in == fitDraft_[k].in && flown[k].on == fitDraft_[k].on &&
                           flown[k].count == fitDraft_[k].count;
                if (!same)
                    L.Text("Groups are of the fit being flown; apply a refit to group its guns.",
                           TextStyle::Small().Tint(t.colors.dim));
            }
        }
        if (q.changed && !q.design.id.empty())
        {
            L.Field("Modules",
                    TextFormat("%d from hold and hangar, %d to buy", q.fromHere, q.toBuy),
                    q.toBuy > 0 ? t.colors.warn : t.colors.text);
            if (q.toBuy > 0)
                L.Field("Buy here", Credits(q.price) + " cr", t.colors.money);
        }
        // The verdict as the fit is edited, the server's own (Obs::QuoteFit): whether the fit
        // is one a ship may fly, and whether this yard would take it now -- but not the
        // "nothing has changed" of a tab just opened.
        const bool drafted = q.changed || q.design.id.empty();
        if (drafted && q.ok)
            L.Text("The yard would take this fit.", TextStyle::Small().Tint(t.colors.good).Wrap());
        else if (drafted)
            L.Text(
                q.problem,
                TextStyle::Small().Tint(q.design.id.empty() ? t.colors.bad : t.colors.warn).Wrap());
        // A saved design drawn up here is applied as that design; any other fit as a refit.
        // Apply is there once something has changed, and lit only when the server would take
        // it: a fit that would be refused says why above instead of being sent.
        const bool draftIsChosen = chosen != nullptr && q.design.id == chosen->id;
        L.Row(Box().GrowX().Gap(t.metrics.gap),
              [&]
              {
                  if (!draftIsChosen && drafted)
                  {
                      std::string label = "Apply";
                      if (!q.design.id.empty() && q.toBuy > 0)
                          label += "  " + Credits(q.price) + " cr";
                      const std::vector<Actions::Action> apply =
                          Actions::ForRefit(fitDraft_, q.ok, q.changed);
                      if (L.Button("apply", label, Ui::ButtonRole::Primary, !apply.empty()))
                          Perform(apply.front(), 0, { 0.0f, 0.0f });
                  }
                  if (L.Button("reset", "Reset"))
                      fitDraftFor_.clear();
              });

        // The paint (#516): a livery from the palette, art and never allegiance (#117). It is
        // the pilot's, so every ship they fly wears it; the server keeps it with the account.
        L.Divider();
        {
            const std::string& wearing = snapshot_.player.livery;
            L.Text("Livery  " +
                       (wearing.empty()
                            ? std::string("plain")
                            : Paint::PaletteOf(wearing) +
                                  (wearing.find('/') == std::string::npos ? "" : ", painted")),
                   TextStyle::Small().Tint(t.colors.dim));
            std::vector<std::string> options = { "default" };
            for (const Render::Livery& l : Render::Materials::Liveries())
                if (l.palette)
                    options.push_back(l.id);
            // Three to a row: the tab is narrow at the default window size.
            for (size_t first = 0; first < options.size(); first += 3)
                L.Row(
                    Box().GrowX().Gap(t.metrics.gap),
                    [&]
                    {
                        for (size_t k = first; k < std::min(first + 3, options.size()); k++)
                        {
                            const std::string& id = options[k];
                            const bool         current =
                                id == "default" ? wearing.empty() : id == Paint::PaletteOf(wearing);
                            if (L.Button("livery_" + id, id == "default" ? "plain" : id, !current))
                            {
                                SendAction(Proto::Act::SetLivery{ id });
                            }
                        }
                    });
        }

        DrawPaintPainter(L);

        // The library: a name, and what can be done with it and with the design chosen.
        L.Divider();
        L.Text(TextFormat("Saved designs  %d of %d", (int)saved.size(), Ships::LIBRARY_MAX),
               TextStyle::Small().Tint(t.colors.dim));
        if (chosen != nullptr)
        {
            std::string about;
            if (!chosen->known)
                about = "Not known here yet.";
            else if (chosen->flown)
                about = "The ship you fly is this design.";
            else if (!chosen->thisHull)
                about = "For the " + chosen->hull + ": switch to one to apply it.";
            else if (!chosen->quote.ok)
                about = chosen->quote.problem;
            if (!about.empty())
                L.Text(about,
                       TextStyle::Small()
                           .Tint(chosen->thisHull && !chosen->flown ? t.colors.warn : t.colors.dim)
                           .Wrap());
        }
        Ui::TextFieldOptions opt;
        opt.placeholder = "a name for this fit";
        opt.maxLength = Ships::DESIGN_NAME_MAX;
        L.TextField("design_name", designName_, opt);
        Actions::LibraryTarget lib;
        std::string            why;
        lib.typed = designName_;
        lib.typedOk = Ships::ValidDesignName(designName_, why);
        lib.fit = fitDraft_;
        lib.room = (int)saved.size() < Ships::LIBRARY_MAX;
        for (const Obs::SavedDesignRow& r : saved)
            lib.typedTaken = lib.typedTaken || r.name == designName_;
        if (chosen != nullptr)
        {
            lib.selected = chosen->name;
            lib.canApply = chosen->thisHull && chosen->quote.ok;
        }
        L.Row(Box().GrowX().Gap(t.metrics.gap),
              [&]
              {
                  for (const Actions::Action& a : Actions::ForLibrary(lib))
                  {
                      std::string label = a.label;
                      if (a.verb == Actions::Verb::ApplyDesign)  // the price, before the click
                          label += chosen->quote.toBuy > 0
                                       ? "  " + Credits(chosen->quote.price) + " cr"
                                       : std::string();
                      if (a.verb == Actions::Verb::SaveDesign && lib.typedTaken)
                          label = "Save over";
                      if (L.Button("lib" + std::to_string((int)a.verb), label,
                                   a.verb == Actions::Verb::ApplyDesign))
                      {
                          Perform(a, 0, { 0.0f, 0.0f });
                          if (a.verb == Actions::Verb::DeleteDesign)
                              designSel_.clear();
                          if (a.verb == Actions::Verb::RenameDesign)
                              designSel_ = a.renameTo;
                      }
                  }
              });
        if (!designName_.empty() && !lib.typedOk)
            L.Text(why, TextStyle::Small().Tint(t.colors.warn).Wrap());
        else if (lib.typedOk && !lib.room && !lib.typedTaken)
            L.Text("The library is full: delete a design to save another.",
                   TextStyle::Small().Tint(t.colors.warn).Wrap());
    };

    // The saved designs, each with the hull it is for and how fast it would fly.
    Ui::TableSpec library;
    library.id = "designs";
    library.columns = { { "design", Size::Grow(), Ui::Align::Start, false },
                        { "hull", Size::Fit(48.0f), Ui::Align::Start, false },
                        { "speed", Size::Fit(36.0f), Ui::Align::End, false } };
    library.rows = (int)saved.size();
    library.cell = [&](int r, int c)
    {
        const Obs::SavedDesignRow& row = saved[r];
        const Color ink = row.flown ? t.colors.good : row.thisHull ? t.colors.text : t.colors.dim;
        switch (c)
        {
            case 0: return Ui::Cell{ row.name, ink };
            case 1: return Ui::Cell{ row.known ? row.hull : std::string("?"), ink };
            default:
                return Ui::Cell{ row.known ? TextFormat("%.0f", row.stats.maxSpeed) : "", ink };
        }
    };
    library.rowFill = [&](int r)
    { return saved[r].name == designSel_ ? t.colors.selected : Color{ 0, 0, 0, 0 }; };

    auto list = [&]
    {
        const Ui::TableEvents ev = L.Table(table);
        if (ev.clicked >= 0)
            fitSel_ = ev.clicked;
    };
    auto designs = [&]
    {
        const Ui::TableEvents ev = L.Table(library);
        if (ev.clicked < 0)
            return;
        // Chosen: its name is in the field to rename from, and a design of this hull is drawn
        // up in the tab, so its price and numbers are the ones beside it.
        const Obs::SavedDesignRow& r = saved[ev.clicked];
        designSel_ = r.name;
        designName_ = r.name;
        if (r.thisHull)
            if (const Ships::Design* d = Archetypes::FindDesign(r.id))
                fitDraft_ = Ships::PlayerLines(*d);
    };
    auto pane = [&](Box box) { L.Scroll(box.Id("fit").Gap(t.metrics.rowGap), details); };
    if (wide)
        L.Row(Box().Grow().Gap(t.metrics.padding),
              [&]
              {
                  L.Column(Box().Width(Size::Percent(0.4f)).Height(Size::Grow()).Gap(t.metrics.gap),
                           [&]
                           {
                               L.Column(Box().GrowX().Height(Size::Percent(0.55f)), list);
                               L.Column(Box().Grow(), designs);
                           });
                  pane(Box().Grow());
              });
    else
    {
        L.Row(Box().GrowX().Height(Size::Percent(0.35f)).Gap(t.metrics.padding),
              [&]
              {
                  L.Column(Box().Width(Size::Percent(0.5f)).Height(Size::Grow()), list);
                  L.Column(Box().Grow(), designs);
              });
        L.Divider();
        pane(Box().Grow());
    }
}
