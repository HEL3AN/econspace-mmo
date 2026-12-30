// Game -- the Trade window (#473): a direct trade with another pilot docked at the same
// station. Presentation only: what each side has put in, who has confirmed and what a chart is
// worth to the reader are the server's description (Proto::TradeView), and a confirm carries
// the revision it was shown, so a change made after it was looked at cannot be confirmed.
// Goods go in by dragging a row out of the inventory onto the window, or by the buttons.
// Part of the Game class; see Game.cpp.
#include "core/Game.h"

#include "core/StationList.h"
#include "sim/InventoryList.h"
#include "ui/Drag.h"
#include "ui/Theme.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <string>
#include <vector>

namespace
{
// How long a confirm waits after the offer last moved, so a button under the cursor is not
// pressed on what was there a moment ago.
constexpr double CONFIRM_DELAY = 1.2;

// Keep a long item name or chart report in its own side of the offer. Only the owner
// has a withdrawal button, and its width stays the same from line to line.
bool OfferLine(Ui::Layout& L, const std::string& id, const std::string& label, Ui::TextStyle style,
               bool mine)
{
    const auto& m = Ui::CurrentTheme().metrics;
    bool        pressed = false;
    L.Row(Ui::Box().GrowX().Gap(m.rowGap).Align(Ui::Align::Start, Ui::Align::Center),
          [&]
          {
              L.Column(Ui::Box().GrowX(), [&] { L.Text(label, style.Wrap()); });
              if (mine)
                  L.Row(Ui::Box().Width(Ui::Size::Fixed(m.menuBar + 2 * m.gap)),
                        [&] { pressed = L.Button("withdraw/" + id, "Take back"); });
          });
    return pressed;
}

void AddAsset(Exchange::Bundle& bundle, const Proto::OfferView& o)
{
    if (o.kind == "ship")
        bundle.ships.push_back(o.ref);
    else
        bundle.structures.push_back(std::atoi(o.ref.c_str()));
}
}  // namespace

void Game::SendDeal(const std::string& action, const std::string& with,
                    const Exchange::Bundle& bundle, int rev)
{
    Proto::Act::Deal d;
    d.action = action;
    d.with = with;
    d.bundle = bundle;
    d.rev = rev;
    SendAction(d);
}

// The ships and structures that may go in a deal are asked for when a window that offers them is
// drawn and nothing has been heard for a while: the server sends them once, with the next snapshot.
void Game::AskOffers()
{
    if (GetTime() - offersAsked_ > 3.0)
    {
        SendDeal("list", "", {});
        offersAsked_ = GetTime();
    }
}

// One ship or structure of a bundle (#473 slice 5): what it is, every line the server says a
// buyer needs, and -- in red -- why it cannot be traded as it stands. Returns whether the button
// to take it back was pressed.
bool Game::DrawOffer(Ui::Layout& L, const Proto::OfferView& o, const std::string& id, bool takeBack)
{
    using Ui::Box;
    using Ui::TextStyle;
    const Ui::Theme& t = Ui::CurrentTheme();
    bool             pressed = false;
    L.Column(Box().GrowX().Gap(t.metrics.rowGap).Pad(0, t.metrics.rowGap),
             [&]
             {
                 pressed = OfferLine(L, id, (o.kind == "ship" ? "Ship  " : "Structure  ") + o.title,
                                     TextStyle::Strong(), takeBack);
                 for (const std::string& line : o.lines)
                     L.Text(line, TextStyle::Small().Tint(t.colors.text).Wrap());
                 if (!o.problem.empty())
                     L.Text("Cannot be traded now: " + o.problem,
                            TextStyle::Small().Tint(t.colors.bad).Wrap());
             });
    return pressed;
}

void Game::DrawTradeContent(const Ui::Frame& f)
{
    using Ui::Align;
    using Ui::Box;
    using Ui::ButtonRole;
    using Ui::Icon;
    using Ui::Size;
    using Ui::TextStyle;
    const auto&             t = Ui::CurrentTheme();
    const auto&             m = t.metrics;
    const auto&             c = t.colors;
    Ui::Layout&             L = tradeLayout_;
    const Proto::TradeView& trade = snapshot_.player.trade;
    const bool              live = !trade.with.empty() && mode_ == GameMode::Docked;
    const double            now = GetTime();
    if (trade.with != tradeWithSeen_)
    {
        // A draft for one pilot must not become an offer to another.
        tradeChart_.clear();
        tradeCredits_ = 0;
        tradeAmount_ = 1;
        tradeGood_ = -1;
        tradeShip_.clear();
        tradeStruct_.clear();
        tradeTab_ = 0;
    }
    if (trade.rev != tradeRevSeen_ || trade.with != tradeWithSeen_)
    {
        tradeRevSeen_ = trade.rev;
        tradeWithSeen_ = trade.with;
        tradeChangedAt_ = now;
    }

    // Fields follow the pilot and selected item through edits. An action on the offer
    // also belongs to the revision visible when the pilot pressed it.
    const std::string partner = "trade/" + trade.with + "/";
    const std::string offer = partner + std::to_string(trade.rev) + "/";
    const auto row = [&] { return Box().GrowX().Gap(m.gap).Align(Align::Start, Align::Center); };
    L.Begin(f);
    const float room = f.Area().width / L.ScaleFactor() - L.ScrollGutter();

    auto invitations = [&]
    {
        for (const std::string& who : trade.invites)
            L.Row(row(),
                  [&]
                  {
                      L.Column(Box().GrowX(),
                               [&]
                               {
                                   L.Text(who + " asks to trade", TextStyle::Strong().Wrap());
                                   if (live)
                                       L.Text("Switching ends this trade.",
                                              TextStyle::Small().Tint(c.warn).Wrap());
                               });
                      if (L.Button(partner + "accept/" + who, live ? "Switch trade" : "Accept",
                                   ButtonRole::Primary))
                          SendDeal("open", who);
                  });
    };
    if (!live)
    {
        L.Scroll(Box().Id("trade-start").Grow().Gap(m.gap),
                 [&]
                 {
                     if (mode_ != GameMode::Docked)
                     {
                         L.Text("Dock at a station to trade with another pilot.",
                                TextStyle::Body().Wrap());
                         return;
                     }
                     invitations();
                     if (!trade.asking.empty())
                     {
                         L.Text("Waiting for " + trade.asking + " to accept",
                                TextStyle::Strong().Wrap());
                         if (L.Button("cancel-request/" + trade.asking, "Cancel invitation"))
                             SendDeal("cancel");
                         L.Divider();
                     }
                     L.Text("Invite a pilot", TextStyle::Heading().Wrap());
                     L.Text("Choose someone docked at this station.", TextStyle::Body().Wrap());
                     L.Row(row(),
                           [&]
                           {
                               Ui::TextFieldOptions opt;
                               opt.placeholder = "Pilot name";
                               const auto edit = L.TextField("tradewith", tradeWith_, opt);
                               const bool ask = L.Button("ask", "Invite", ButtonRole::Primary,
                                                         !tradeWith_.empty(), Icon::Trade);
                               if ((ask || edit.submitted) && !tradeWith_.empty())
                                   SendDeal("open", tradeWith_);
                           });
                     L.Text("Nothing changes hands until both pilots confirm.",
                            TextStyle::Label().Wrap());
                 });
        L.End();
        L.Draw();
        return;
    }

    const std::string drop = partner + "drop";
    if (const Ui::DragPayload* d = L.Dropped(drop, 0, "goods"))
        if (d->item >= 0 && d->item < Goods::Count() && d->amount > 0)
        {
            Exchange::Bundle b;
            b.goods.push_back({ d->item, d->amount, d->source == "hold" ? "" : d->source });
            SendDeal("put", "", b);
        }
    const bool  lit = L.DropHover(drop, 0, "goods");
    const auto  all = InventoryList::Reachable(snapshot_.player);
    const auto* hold = InventoryList::Find(all, "hold");
    const auto  reserved = InventoryList::ReservedFor(snapshot_);
    const auto  fromHold = [](const Exchange::GoodLine& g)
    { return g.from.empty() || g.from == "hold"; };

    auto side = [&](const Proto::TradeSideView& v, bool mine)
    {
        L.Column(
            Box().GrowX().Gap(m.rowGap),
            [&]
            {
                L.Row(row(),
                      [&]
                      {
                          L.Text(mine ? "You give" : "You receive", TextStyle::Strong().Wrap());
                          L.Spacer();
                          L.Text(v.confirmed ? "Confirmed" : "Pending",
                                 TextStyle::Label().Tint(v.confirmed ? c.good : c.dim).Wrap());
                      });
                L.Divider();
                if (OfferLine(L, offer + "credits", std::to_string(v.credits) + " cr",
                              { Ui::Face::Numbers, t.fontSize.title, v.credits ? c.money : c.dim },
                              mine && v.credits > 0))
                {
                    Exchange::Bundle b;
                    b.credits = v.credits;
                    SendDeal("withdraw", "", b);
                }
                if (v.goods.empty() && v.charts.empty() && v.assets.empty())
                    L.Text("No items", TextStyle::Label());
                for (const auto& g : v.goods)
                {
                    const bool  known = g.type >= 0 && g.type < Goods::Count();
                    std::string text =
                        known ? InventoryList::Units(ResourceType::FromIndex(g.type), g.amount)
                              : std::to_string(g.amount) + " unknown";
                    if (!fromHold(g))
                        text += " from " + g.from;
                    if (OfferLine(L, offer + "goods/" + std::to_string(g.type) + "/" + g.from, text,
                                  TextStyle::Body(), mine))
                    {
                        Exchange::Bundle b;
                        b.goods.push_back(g);
                        SendDeal("withdraw", "", b);
                    }
                    if (mine && hold && known && fromHold(g))
                    {
                        const auto type = ResourceType::FromIndex(g.type);
                        if (reserved.Of(type) > 0 &&
                            g.amount > reserved.Free(type, hold->Amount(type)))
                            L.Text(reserved.Note(type), TextStyle::Small().Tint(c.warn).Wrap());
                    }
                }
                for (const auto& chart : v.charts)
                    if (OfferLine(L, offer + "chart/" + chart.system, "Chart  " + chart.text,
                                  TextStyle::Body(), mine))
                    {
                        Exchange::Bundle b;
                        b.charts.push_back(chart.system);
                        SendDeal("withdraw", "", b);
                    }
                for (const auto& asset : v.assets)
                    if (DrawOffer(L, asset, offer + asset.kind + "/" + asset.ref, mine))
                    {
                        Exchange::Bundle b;
                        AddAsset(b, asset);
                        SendDeal("withdraw", "", b);
                    }
            });
    };

    auto goods = [&]
    {
        const auto rows = hold ? InventoryList::Rows(*hold, {}) : std::vector<InventoryList::Row>{};
        L.Text("Drag goods here from Cargo or choose from your hold.", TextStyle::Label().Wrap());
        if (rows.empty())
        {
            tradeGood_ = -1;
            L.Text("Your hold is empty.", TextStyle::Body().Wrap());
            return;
        }
        const int   current = std::max(0, InventoryList::RowIndex(rows, tradeGood_));
        const int   picked = L.Picker(partner + "goods", current, (int)rows.size(),
                                      [&](int i) { return rows[i].name; });
        const auto& item = rows[(size_t)picked];
        const int   type = item.type.Index();
        if (type != tradeGood_)
        {
            tradeGood_ = type;
            tradeAmount_ = 1;
        }
        int left = item.amount;
        for (const auto& g : trade.mine.goods)
            if (g.type == type && fromHold(g))
                left -= g.amount;
        if (left <= 0)
        {
            L.Text("All available units are already in your offer.", TextStyle::Label().Wrap());
            return;
        }
        const std::string key = "goods/" + std::to_string(type);
        tradeAmount_ = std::clamp(tradeAmount_, 1.0f, (float)left);
        L.Row(row(),
              [&]
              {
                  L.Text(std::to_string(left) + " available", TextStyle::Label().Wrap());
                  L.WholeField(partner + key, tradeAmount_, 1.0f, (float)left);
                  if (L.Button(offer + "put/" + key, "Add", ButtonRole::Normal, true, Icon::Cargo))
                  {
                      Exchange::Bundle b;
                      b.goods.push_back({ type, (int)tradeAmount_, "" });
                      SendDeal("put", "", b);
                  }
              });
        if (reserved.Of(item.type) > 0 && (int)tradeAmount_ > reserved.Free(item.type, left))
            L.Text(reserved.Note(item.type), TextStyle::Small().Tint(c.warn).Wrap());
    };

    auto assets = [&]
    {
        std::vector<const Proto::OfferView*> ships, structures;
        for (const auto& o : offers_)
        {
            const auto& given = trade.mine.assets;
            if (std::none_of(given.begin(), given.end(), [&](const Proto::OfferView& a)
                             { return a.kind == o.kind && a.ref == o.ref; }))
                (o.kind == "ship" ? ships : structures).push_back(&o);
        }
        auto picker = [&](const std::string& kind, std::string& ref,
                          const std::vector<const Proto::OfferView*>& list)
        {
            if (list.empty())
            {
                ref.clear();
                return;
            }
            const int   current = std::max(0, StationList::OfferIndex(list, ref));
            const int   picked = L.Picker(partner + kind, current, (int)list.size(),
                                          [&](int i)
                                          {
                                            return kind + " " + std::to_string(i + 1) + " of " +
                                                   std::to_string(list.size());
                                          });
            const auto& o = *list[(size_t)picked];
            ref = o.ref;
            const std::string id = offer + o.kind + "/" + ref;
            DrawOffer(L, o, id, false);
            if (L.Button("put/" + id, "Add " + o.kind, ButtonRole::Normal, o.problem.empty(),
                         o.kind == "ship" ? Icon::Ship : Icon::Structure))
            {
                Exchange::Bundle b;
                AddAsset(b, o);
                SendDeal("put", "", b);
            }
        };
        picker("Ship", tradeShip_, ships);
        picker("Structure", tradeStruct_, structures);
        if (ships.empty() && structures.empty())
            L.Text(offersHeard_ ? "No other ships or structures to offer here."
                                : "Checking ships and structures...",
                   TextStyle::Label().Wrap());
    };

    auto editor = [&]
    {
        L.Text("Add to your offer", TextStyle::Strong().Wrap());
        static const std::vector<std::string> tabs{ "Goods", "Credits", "Charts", "Assets" };
        static const std::vector<std::string> compact{ "Goods", "Cr", "Map", "Assets" };
        L.Tabs(partner + "add", room >= L.TabsWidth(tabs) ? tabs : compact, tradeTab_);
        if (tradeTab_ == 0)
            goods();
        else if (tradeTab_ == 1)
        {
            const double left =
                std::max(0.0, std::floor(snapshot_.player.money) - (double)trade.mine.credits);
            tradeCredits_ = std::clamp(tradeCredits_, 0.0f, (float)left);
            L.Text(TextFormat("%.0f cr available before fees", left), TextStyle::Label().Wrap());
            L.Row(row(),
                  [&]
                  {
                      L.WholeField(partner + "credits", tradeCredits_, 0, (float)left);
                      if (L.Button(offer + "put/credits", "Add credits", false, tradeCredits_ >= 1))
                      {
                          Exchange::Bundle b;
                          b.credits = (long long)tradeCredits_;
                          SendDeal("put", "", b);
                      }
                  });
        }
        else if (tradeTab_ == 2)
        {
            L.Text("Offer a copy of a system you charted.", TextStyle::Label().Wrap());
            L.Row(row(),
                  [&]
                  {
                      Ui::TextFieldOptions opt;
                      opt.placeholder = "System name";
                      L.TextField(partner + "chart", tradeChart_, opt);
                      if (L.Button(offer + "put/chart", "Add chart", ButtonRole::Normal,
                                   !tradeChart_.empty(), Icon::Map))
                      {
                          Exchange::Bundle b;
                          b.charts.push_back(tradeChart_);
                          SendDeal("put", "", b);
                          tradeChart_.clear();
                      }
                  });
        }
        else
            assets();
    };

    AskOffers();
    const double wait = CONFIRM_DELAY - (now - tradeChangedAt_);
    L.Column(Box().Grow().Id(drop).Gap(m.gap).Border(lit ? c.accent : Color{}, m.border),
             [&]
             {
                 L.Row(row(),
                       [&]
                       {
                           L.Column(Box().GrowX(),
                                    [&]
                                    {
                                        L.Text("Trading with", TextStyle::Label());
                                        L.Text(trade.with, TextStyle::Strong().Wrap());
                                    });
                           L.Column(Box().Align(Align::End, Align::Center),
                                    [&]
                                    {
                                        L.Text("Fee per pilot", TextStyle::Label());
                                        L.Text(Exchange::FeeText(trade.fee),
                                               { Ui::Face::Numbers, t.fontSize.body, c.money });
                                    });
                       });

                 // The partner and final commands stay visible while the bundle or editor scrolls.
                 // Leave each side room for a credit amount and the withdrawal control.
                 L.Scroll(Box().Grow().Id(offer + "review").Gap(m.gap),
                          [&]
                          {
                              if (room >= 2 * (m.formLabel + m.menuBar + m.gap))
                                  L.Row(Box().GrowX().Gap(2 * m.gap),
                                        [&]
                                        {
                                            side(trade.mine, true);
                                            side(trade.theirs, false);
                                        });
                              else
                              {
                                  side(trade.mine, true);
                                  side(trade.theirs, false);
                              }
                              L.Divider();
                              editor();
                              invitations();
                          });
                 L.Divider();
                 if (!trade.problem.empty())
                     L.Text(trade.problem, TextStyle::Body().Tint(c.bad).Wrap());
                 else if (trade.theirs.confirmed)
                     L.Text(trade.with + " confirmed. Review both sides before confirming.",
                            TextStyle::Label().Tint(c.good).Wrap());
                 else
                     L.Text(trade.mine.confirmed
                                ? "Waiting for " + trade.with + ". Edits reset both confirmations."
                                : "Changing either offer resets both confirmations.",
                            TextStyle::Label().Wrap());
                 L.Row(Box().GrowX().Gap(m.gap),
                       [&]
                       {
                           const std::string label =
                               trade.mine.confirmed ? "Confirmed"
                               : wait > 0 ? TextFormat("Review %.1f s", std::ceil(wait * 10) / 10)
                                          : "Confirm trade";
                           if (L.Button(offer + "confirm", label, ButtonRole::Primary,
                                        wait <= 0 && !trade.mine.confirmed, Icon::Trade))
                               SendDeal("confirm", "", {}, trade.rev);
                           if (L.Button(partner + "cancel", "Cancel trade"))
                               SendDeal("cancel");
                       });
             });
    L.End();
    L.Draw();
}
