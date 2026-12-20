// Game -- the Contracts window (#473): the exchange contracts a pilot may take here or has
// posted, and a form to post one. Presentation only: what a contract gives and asks, what taking
// it costs and whether this pilot may are the server's description (Proto::DealView), a chart
// is told as what is new to the reader, and a price far from the market's is marked. Posting
// and taking are orders to the server (Proto::Act::Board).
// Part of the Game class; see Game.cpp.
#include "core/Game.h"

#include "sim/InventoryList.h"
#include "ui/Theme.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <string>

namespace
{
std::string Said(const std::vector<Exchange::GoodLine>& goods, long long credits,
                 const std::vector<std::string>&      charts,
                 const std::vector<Proto::OfferView>& assets = {})
{
    const std::vector<ResourceType> types = AllResourceTypes();
    std::string                     out;
    auto add = [&](const std::string& part) { out += (out.empty() ? "" : ", ") + part; };
    for (const Exchange::GoodLine& g : goods)
        add(std::to_string(g.amount) + " " +
            (g.type >= 0 && (size_t)g.type < types.size() ? ResourceName(types[(size_t)g.type])
                                                          : std::string("?")));
    if (credits > 0)
        add(std::to_string(credits) + " cr");
    for (const std::string& c : charts)
        add("a chart (" + c + ")");
    for (const Proto::OfferView& o : assets)
        add((o.kind == "ship" ? "ship " : "structure ") + o.title);
    return out.empty() ? std::string("nothing") : out;
}

std::string Lowered(std::string s)
{
    for (char& c : s)
        c = (char)std::tolower((unsigned char)c);
    return s;
}
}  // namespace

void Game::SendBoard(const Proto::Act::Board& b)
{
    SendAction(b);
}

void Game::DrawBoardContent(const Ui::Frame& f)
{
    using Ui::Box;
    using Ui::Size;
    using Ui::TextStyle;
    const Ui::Theme&                    t = Ui::CurrentTheme();
    Ui::Layout&                         L = boardLayout_;
    const std::vector<Proto::DealView>& board = snapshot_.player.board;
    const std::vector<ResourceType>     types = AllResourceTypes();

    L.Begin(f);
    L.Column(
        Box().Grow().ScrollY().Id("boardcol").Gap(t.metrics.rowGap),
        [&]
        {
            if (mode_ != GameMode::Docked)
            {
                L.Text("Dock at a station to read its contracts.",
                       TextStyle::Body().Tint(t.colors.dim).Wrap());
                return;
            }
            if (board.empty())
                L.Text("No contracts here or yours.", TextStyle::Body().Tint(t.colors.dim));
            else
            {
                boardSel_ = std::clamp(boardSel_, 0, (int)board.size() - 1);
                Ui::TableSpec table;
                table.id = "board";
                table.columns = { { "by", Size::Fit(90.0f), Ui::Align::Start, false },
                                  { "gives / carries", Size::Grow(), Ui::Align::Start, false },
                                  { "asks / pays", Size::Grow(), Ui::Align::Start, false } };
                table.rows = (int)board.size();
                table.cell = [&](int r, int c)
                {
                    const Proto::DealView& d = board[(size_t)r];
                    const Color            tone = d.mine        ? t.colors.accent
                                                  : d.canAccept ? t.colors.good
                                                                : t.colors.dim;
                    if (c == 0)
                        return Ui::Cell{ d.issuer, tone };
                    if (d.kind == "courier")
                        return c == 1 ? Ui::Cell{ "carry " + Said(d.give, 0, {}) + " to " + d.dest,
                                                  t.colors.text }
                                      : Ui::Cell{ "reward " + std::to_string(d.giveCredits) +
                                                      " cr, collateral " +
                                                      std::to_string(d.collateral) + " cr",
                                                  t.colors.text };
                    if (c == 1)
                        return Ui::Cell{ Said(d.give, d.giveCredits, {}, d.giveAssets) +
                                             (d.giveCharts.empty() ? "" : " + chart"),
                                         t.colors.text };
                    return Ui::Cell{ Said(d.ask, d.askCredits, {}), t.colors.text };
                };
                table.rowFill = [&](int r)
                { return r == boardSel_ ? t.colors.selected : Color{ 0, 0, 0, 0 }; };
                const Ui::TableEvents ev = L.Table(table);
                if (ev.clicked >= 0)
                    boardSel_ = ev.clicked;
                const Proto::DealView& d = board[(size_t)boardSel_];
                L.Text("#" + std::to_string(d.id) + " at " + d.place +
                           (d.to.empty() ? "" : ", offered to " + d.to),
                       TextStyle::Strong().Wrap());
                const bool courier = d.kind == "courier";
                if (courier)
                {
                    L.Field("Carry", Said(d.give, 0, {}), t.colors.text);
                    L.Field("To", d.dest, t.colors.text);
                    L.Field("Reward", std::to_string(d.giveCredits) + " cr", t.colors.good);
                    const std::string value = TextFormat("%.0f", d.value);
                    if (d.mine)
                    {
                        // The issuer's: what the collateral does not cover is theirs to lose.
                        const bool thin = d.cover < 0.5 && d.value > 0.0;
                        L.Field("Collateral asked",
                                std::to_string(d.collateral) + " cr, covering " +
                                    TextFormat("%.0f%%", d.cover * 100.0) + " of the goods' " +
                                    value + " cr value there",
                                t.colors.text);
                        if (thin)
                            L.Text("Your risk: if the courier does not deliver, the collateral "
                                   "repays you only " +
                                       std::to_string(d.collateral) + " of the " + value +
                                       " cr the goods are worth.",
                                   TextStyle::Small().Tint(t.colors.bad).Wrap());
                    }
                    else
                    {
                        // The carrier's: the collateral is what they put up and may lose.
                        L.Field("You put up",
                                std::to_string(d.collateral) +
                                    " cr, which you lose if the goods do not arrive",
                                t.colors.text);
                        L.Text(std::string("It covers ") + TextFormat("%.0f%%", d.cover * 100.0) +
                                   " of the goods' " + value +
                                   " cr value there; what it does not cover is the issuer's "
                                   "risk, not yours.",
                               TextStyle::Small().Tint(t.colors.dim).Wrap());
                    }
                    if (d.quoteFee > 0.0)
                        L.Field("Freight service",
                                TextFormat("%.0f cr, %.0f h, for the same route", d.quoteFee,
                                           d.quoteHours),
                                t.colors.text);
                    else if (!d.quoteWhy.empty())
                        L.Field("Freight service", "will not carry it: " + d.quoteWhy,
                                t.colors.dim);
                    if (!d.carrier.empty())
                        L.Field("Carried by", d.carrier, t.colors.dim);
                }
                else
                {
                    L.Field("Gives", Said(d.give, d.giveCredits, d.giveCharts, d.giveAssets),
                            t.colors.text);
                    L.Field("Asks", Said(d.ask, d.askCredits, {}), t.colors.text);
                    // A ship or a structure it gives: described in full, for the one who would
                    // take it, and what would stop them is said before they press the button.
                    for (const Proto::OfferView& o : d.giveAssets)
                        DrawOffer(L, o, "b" + std::to_string(d.id) + o.ref, false);
                }
                const double left = (d.deadline - snapshot_.time) / 86400.0;
                L.Field("Time left", TextFormat("%.1f days", std::max(0.0, left)), t.colors.dim);
                if (courier && !d.mine && !d.carried)
                    L.Field("Market fee",
                            TextFormat("%.0f cr, out of the reward on delivery", d.fee),
                            t.colors.dim);
                else if (!courier && !d.mine)
                    L.Field("Market fee", TextFormat("%.0f cr, paid by whoever takes it", d.fee),
                            t.colors.dim);
                if (!d.note.empty())
                    L.Text("Check the price: it " + d.note,
                           TextStyle::Small().Tint(t.colors.bad).Wrap());
                // A refusal the deal block already says in red, under the ship or the structure it
                // is about, is not said again above the buttons.
                bool said = false;
                for (const Proto::OfferView& o : d.giveAssets)
                    said = said || (!o.problem.empty() && o.problem == d.why);
                if (!d.why.empty() && (!d.mine || d.carried) && !said)
                    L.Text(d.why, TextStyle::Small().Tint(t.colors.dim).Wrap());
                L.Row(Box().GrowX().Gap(t.metrics.gap),
                      [&]
                      {
                          if (d.carried)
                          {
                              if (L.Button("deliver", "Hand in", true, d.canDeliver))
                              {
                                  Proto::Act::Board b;
                                  b.action = "deliver";
                                  b.id = d.id;
                                  SendBoard(b);
                              }
                              return;
                          }
                          if (d.mine && courier && d.carrier.empty() && d.canService &&
                              L.Button("service", TextFormat("Send by freight: %.0f cr, %.0f h",
                                                             d.quoteFee, d.quoteHours)))
                          {
                              Proto::Act::Board b;
                              b.action = "service";
                              b.id = d.id;
                              SendBoard(b);
                          }
                          if (!d.mine &&
                              L.Button("take", courier ? "Carry it" : "Take it", true, d.canAccept))
                          {
                              Proto::Act::Board b;
                              b.action = "accept";
                              b.id = d.id;
                              SendBoard(b);
                          }
                          // Only a CEO or a director acts for a corporation, and not for a ship:
                          // a pilot who may not is not shown a button that would refuse them.
                          bool forShip = false;
                          for (const Proto::OfferView& o : d.giveAssets)
                              forShip = forShip || o.kind == "ship";
                          const std::string role = corpView_.RoleOf(Lowered(pilotName_));
                          const bool mayForCorp = !corpView_.id.empty() &&
                                                  (role == "ceo" || role == "director") && !forShip;
                          if (!d.mine && mayForCorp &&
                              L.Button("takecorp", "Take for corporation", false, d.here))
                          {
                              Proto::Act::Board b;
                              b.action = "accept";
                              b.id = d.id;
                              b.corp = true;
                              SendBoard(b);
                          }
                          if (d.mine && d.carrier.empty() && L.Button("cancel", "Take back"))
                          {
                              Proto::Act::Board b;
                              b.action = "cancel";
                              b.id = d.id;
                              SendBoard(b);
                          }
                      });
            }
            L.Divider();
            L.Row(Box().GrowX().Gap(t.metrics.gap).Align(Ui::Align::Start, Ui::Align::Center),
                  [&]
                  {
                      L.Text("POST A CONTRACT", TextStyle::Label());
                      if (L.Button("boardkind", boardCourier_ ? "Kind: courier" : "Kind: exchange"))
                          boardCourier_ = !boardCourier_;
                  });
            // What it gives: a good of the hold, credits.
            const std::vector<InventoryList::Container> all =
                InventoryList::Reachable(snapshot_.player);
            const InventoryList::Container* hold =
                InventoryList::Find(all, boardCorp_ ? "storage" : "hold");
            const std::vector<InventoryList::Row> rows = hold != nullptr
                                                             ? InventoryList::Rows(*hold, {})
                                                             : std::vector<InventoryList::Row>();
            L.Row(Box().GrowX().Gap(t.metrics.gap).Align(Ui::Align::Start, Ui::Align::Center),
                  [&]
                  {
                      L.Text("Give", TextStyle::Label());
                      if (rows.empty())
                          L.Text("(an empty hold)", TextStyle::Small().Tint(t.colors.dim));
                      else
                      {
                          giveGood_ = std::clamp(giveGood_, 0, (int)rows.size() - 1);
                          if (L.Button("ggprev", "<"))
                              giveGood_ = (giveGood_ + (int)rows.size() - 1) % (int)rows.size();
                          L.Text(rows[(size_t)giveGood_].name + " (" +
                                     std::to_string(rows[(size_t)giveGood_].amount) + ")",
                                 TextStyle::Body());
                          if (L.Button("ggnext", ">"))
                              giveGood_ = (giveGood_ + 1) % (int)rows.size();
                          L.NumberField("gamount", giveAmount_, 0.0f,
                                        (float)rows[(size_t)giveGood_].amount);
                      }
                  });
            L.Row(Box().GrowX().Gap(t.metrics.gap).Align(Ui::Align::Start, Ui::Align::Center),
                  [&]
                  {
                      L.Text(boardCourier_ ? "   reward" : "   and credits", TextStyle::Small());
                      L.NumberField("gcredits", giveCredits_, 0.0f,
                                    (float)std::max(0.0, snapshot_.player.money));
                  });
            // A ship parked here, or a structure of this system, may be given too (never in a
            // courier contract, and a ship never for a corporation).
            AskOffers();
            std::vector<const Proto::OfferView*> ships, structs;
            for (const Proto::OfferView& o : offers_)
                (o.kind == "ship" ? ships : structs).push_back(&o);
            auto picker = [&](const char* id, const char* what, int& sel,
                              const std::vector<const Proto::OfferView*>& list)
            {
                if (list.empty() || boardCourier_)
                    return;
                sel = std::clamp(sel, 0, (int)list.size());  // 0: none
                L.Row(Box().GrowX().Gap(t.metrics.gap).Align(Ui::Align::Start, Ui::Align::Center),
                      [&]
                      {
                          const std::string tag = id;
                          L.Text(what, TextStyle::Label());
                          if (L.Button(tag + "prev", "<"))
                              sel = (sel + (int)list.size()) % ((int)list.size() + 1);
                          L.Text(sel == 0 ? std::string("none") : list[(size_t)sel - 1]->title,
                                 TextStyle::Body());
                          if (L.Button(tag + "next", ">"))
                              sel = (sel + 1) % ((int)list.size() + 1);
                      });
                if (sel > 0)
                    DrawOffer(L, *list[(size_t)sel - 1], std::string(id), false);
            };
            picker("bship", "Ship", boardShip_, ships);
            picker("bstruct", "Structure", boardStruct_, structs);
            // The destination: a search over the stations this pilot knows, listed as the server
            // sends them ("Station, System"); picking one fills the field, and a name that only
            // one of them has is enough (#648).
            std::vector<const std::string*> hits;
            bool                            destExact = false;
            if (boardCourier_)
            {
                const std::string want = Lowered(boardDest_);
                for (const std::string& d : destinations_)
                {
                    destExact = destExact || Lowered(d) == want;
                    if (want.empty() || Lowered(d).find(want) != std::string::npos)
                        hits.push_back(&d);
                }
                Ui::TextFieldOptions dopt;
                dopt.placeholder = "carry to: search the stations you know";
                L.Row(Box().GrowX().Gap(t.metrics.gap).Align(Ui::Align::Start, Ui::Align::Center),
                      [&]
                      {
                          L.TextField("boarddest", boardDest_, dopt);
                          L.Text("collateral", TextStyle::Small());
                          L.NumberField("bcollateral", boardCollateral_, 0.0f, 1.0e9f);
                      });
                if (destExact)
                    L.Text("Carried to " + boardDest_ + ".",
                           TextStyle::Small().Tint(t.colors.good).Wrap());
                else if (destinations_.empty())
                    L.Text(offersHeard_ ? "You know no other station that keeps hangars."
                                        : "Asking the server for the stations you know...",
                           TextStyle::Small().Tint(t.colors.dim).Wrap());
                else if (hits.empty())
                    L.Text("No station you know matches \"" + boardDest_ + "\".",
                           TextStyle::Small().Tint(t.colors.bad).Wrap());
                else
                {
                    constexpr size_t SHOWN = 4;
                    for (size_t i = 0; i < hits.size() && i < SHOWN; ++i)
                        if (L.Button("dest" + std::to_string(i), *hits[i], hits.size() == 1))
                            boardDest_ = *hits[i];
                    if (hits.size() > SHOWN)
                        L.Text(std::to_string(hits.size() - SHOWN) +
                                   " more: type to narrow the list.",
                               TextStyle::Small().Tint(t.colors.dim));
                }
            }
            else
            {
                L.Row(Box().GrowX().Gap(t.metrics.gap).Align(Ui::Align::Start, Ui::Align::Center),
                      [&]
                      {
                          L.Text("Ask", TextStyle::Label());
                          askGood_ = std::clamp(askGood_, 0, std::max(0, (int)types.size() - 1));
                          if (L.Button("agprev", "<"))
                              askGood_ = (askGood_ + (int)types.size() - 1) % (int)types.size();
                          L.Text(types.empty() ? "" : ResourceName(types[(size_t)askGood_]),
                                 TextStyle::Body());
                          if (L.Button("agnext", ">"))
                              askGood_ = (askGood_ + 1) % std::max(1, (int)types.size());
                          L.NumberField("aamount", askAmount_, 0.0f, 100000.0f);
                      });
                L.Row(Box().GrowX().Gap(t.metrics.gap).Align(Ui::Align::Start, Ui::Align::Center),
                      [&]
                      {
                          L.Text("   and credits", TextStyle::Small());
                          L.NumberField("acredits", askCredits_, 0.0f, 1.0e9f);
                      });
            }
            Ui::TextFieldOptions opt;
            opt.placeholder = "to anyone, or a pilot's name, or corp:TICKER";
            L.Row(Box().GrowX().Gap(t.metrics.gap).Align(Ui::Align::Start, Ui::Align::Center),
                  [&]
                  {
                      L.TextField("boardto", boardTo_, opt);
                      L.Text("days", TextStyle::Small());
                      L.NumberField("boarddays", boardDays_, 1.0f, 14.0f);
                  });
            // What posting costs, before it is posted: the credits it puts up (a courier's
            // reward, an exchange's gift) and the flat fee. A corporation pays from its treasury,
            // which this window does not know, so only a pilot's own money is weighed.
            const double fee = postingFee_;
            const double put = std::floor(std::max(0.0f, giveCredits_));
            const double total = put + fee;
            const double money = std::floor(snapshot_.player.money);
            const bool   affordable = boardCorp_ || total <= money;
            if (offersHeard_)
                L.Text(std::string(boardCourier_ ? "Cost to post: " : "Credits it puts up: ") +
                           TextFormat("%.0f cr %s + %.0f cr posting fee = %.0f cr", put,
                                      boardCourier_ ? "reward" : "given", fee, total) +
                           (boardCorp_ ? " (from the treasury)"
                                       : TextFormat(" of the %.0f cr you have", money)) +
                           (affordable ? "" : " -- more than you have"),
                       TextStyle::Small().Tint(affordable ? t.colors.text : t.colors.bad).Wrap());
            L.Row(Box().GrowX().Gap(t.metrics.gap),
                  [&]
                  {
                      if (L.Button("boardcorp",
                                   boardCorp_ ? "As corporation: on" : "As corporation: off"))
                          boardCorp_ = !boardCorp_;
                      const bool anything =
                          boardCourier_
                              ? !rows.empty() && giveAmount_ >= 1.0f && giveCredits_ >= 1.0f &&
                                    (destExact || hits.size() == 1)
                              : (!rows.empty() && giveAmount_ >= 1.0f) || giveCredits_ >= 1.0f ||
                                    boardShip_ > 0 || boardStruct_ > 0;
                      if (L.Button("post", "Post", true, anything && affordable))
                      {
                          Proto::Act::Board b;
                          b.action = "post";
                          b.corp = boardCorp_;
                          b.to = boardTo_;
                          b.days = (int)boardDays_;
                          if (!rows.empty() && giveAmount_ >= 1.0f)
                              b.giving.goods.push_back({ rows[(size_t)giveGood_].type.Index(),
                                                         (int)giveAmount_,
                                                         boardCorp_ ? "storage" : "" });
                          b.giving.credits = (long long)giveCredits_;
                          if (!boardCourier_)
                          {
                              if (boardShip_ > 0 && boardShip_ <= (int)ships.size())
                                  b.giving.ships.push_back(ships[(size_t)boardShip_ - 1]->ref);
                              if (boardStruct_ > 0 && boardStruct_ <= (int)structs.size())
                                  b.giving.structures.push_back(
                                      std::atoi(structs[(size_t)boardStruct_ - 1]->ref.c_str()));
                          }
                          if (boardCourier_)
                          {
                              b.kind = "courier";
                              b.dest = !destExact && hits.size() == 1 ? *hits[0] : boardDest_;
                              b.collateral = (long long)boardCollateral_;
                          }
                          else
                          {
                              if (askAmount_ >= 1.0f && !types.empty())
                                  b.asking.goods.push_back(
                                      { types[(size_t)askGood_].Index(), (int)askAmount_, "" });
                              b.asking.credits = (long long)askCredits_;
                          }
                          SendBoard(b);
                      }
                  });
            L.Text(
                boardCourier_
                    ? "A courier carries the goods in their hold to the station named, for the "
                      "reward; they put up the collateral you set, and lose it to you if the goods "
                      "do not arrive. The board shows what share of the goods' value it covers. "
                      "Held by the server from the moment it is posted; a flat fee to post."
                    : "Held by the server from the moment it is posted. A flat fee to post; the "
                      "market's fee is paid by whoever takes it. What is not taken goes back to "
                      "you.",
                TextStyle::Small().Tint(t.colors.dim).Wrap());
        });
    L.End();
    L.Draw();
}
