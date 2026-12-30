// Game -- the Contracts window (#473): the exchange contracts a pilot may take here or has
// posted, and a form to post one. Presentation only: what a contract gives and asks, what taking
// it costs and whether this pilot may are the server's description (Proto::DealView), a chart
// is told as what is new to the reader, and a price far from the market's is marked. Posting
// and taking are orders to the server (Proto::Act::Board).
// Part of the Game class; see Game.cpp.
#include "core/Game.h"
#include "core/StationList.h"

#include "sim/InventoryList.h"
#include "ui/Theme.h"

#include <algorithm>
#include <cctype>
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
    using Ui::TextStyle;
    const auto& t = Ui::CurrentTheme();
    Ui::Layout& L = boardLayout_;
    L.Begin(f);
    L.Column(
        Box().Grow().Gap(t.metrics.gap),
        [&]
        {
            if (mode_ != GameMode::Docked)
            {
                L.Text("Dock at a station to read or post contracts.", TextStyle::Body().Wrap());
                return;
            }
            static const std::vector<std::string> tabs{ "Browse", "Post exchange", "Hire courier" };
            static const std::vector<std::string> compact{ "Browse", "Exchange", "Courier" };
            L.Tabs("board_tabs",
                   f.Area().width / L.ScaleFactor() >= L.TabsWidth(tabs) ? tabs : compact,
                   boardTab_);
            if (boardTab_ == 0)
                DrawContractList(f);
            else
                DrawContractForm();
        });
    L.End();
    L.Draw();
}

void Game::DrawContractList(const Ui::Frame& f)
{
    using Ui::Box;
    using Ui::ButtonRole;
    using Ui::Icon;
    using Ui::Size;
    using Ui::TextStyle;
    const auto& t = Ui::CurrentTheme();
    const auto& c = t.colors;
    const auto& m = t.metrics;
    Ui::Layout& L = boardLayout_;
    const auto& board = snapshot_.player.board;
    if (board.empty())
    {
        L.Text("No contracts available", TextStyle::Title().Wrap());
        L.Text("You can post an exchange or hire a courier at this station.",
               TextStyle::Body().Tint(c.dim).Wrap());
        if (L.Button("new_contract", "Post an exchange", ButtonRole::Primary, true, Icon::Trade))
            boardTab_ = 1;
        return;
    }

    const Proto::DealView* selected = StationList::SelectedContract(board, boardId_);
    const bool             wide = f.Area().width >= Ui::Px(660);
    const bool             compact = (wide ? f.Area().width * 0.48f : f.Area().width) < Ui::Px(390);
    Ui::TableSpec          table;
    table.id = "board";
    table.columns = { { "Contract", Size::Fit(), Ui::Align::Start, false, true, m.rowHeight },
                      { "Offer", Size::Grow() } };
    if (!compact)
        table.columns.push_back({ "Issuer", Size::Grow() });
    table.rows = (int)board.size();
    table.rowHeight = m.rowHeight + m.gap;
    table.rowKey = [&](int row) { return (uint32_t)board[row].id; };
    table.rowFill = [&](int row) { return board[row].id == boardId_ ? c.selected : Color{}; };
    table.cell = [&](int row, int column)
    {
        const auto& d = board[row];
        const bool  courier = d.kind == "courier";
        if (column == 0)
        {
            Ui::Cell cell{ "#" + std::to_string(d.id), c.text, Ui::Face::Numbers };
            cell.chip = d.carried || d.mine ? c.instrument : c.accent;
            cell.chipIcon = courier ? Icon::Cargo : Icon::Trade;
            return cell;
        }
        if (column == 2)
            return Ui::Cell{ d.mine ? "Yours" : d.issuer, d.mine ? c.instrument : c.dim };
        if (courier)
            return Ui::Cell{ (d.carried ? "Deliver to " : "Courier to ") + d.dest, c.text };
        return Ui::Cell{ Said(d.give, d.giveCredits, d.giveCharts, d.giveAssets), c.text };
    };
    table.tooltip = [&](int row)
    {
        const auto& d = board[row];
        return d.issuer + "  /  " +
               (d.kind == "courier" ? "Courier to " + d.dest
                                    : "Exchange for " + Said(d.ask, d.askCredits, {}));
    };
    auto list = [&]
    {
        const auto ev = L.Table(table);
        if (ev.clicked >= 0)
        {
            selected = &board[ev.clicked];
            boardId_ = selected->id;
        }
    };
    auto details = [&]
    {
        if (!selected)
        {
            L.Text("Select a contract to review its terms.", TextStyle::Body().Tint(c.dim).Wrap());
            return;
        }
        const auto&       d = *selected;
        const bool        courier = d.kind == "courier";
        const std::string key = std::to_string(d.id);
        const auto        term = [&](const char* label, const std::string& value)
        { L.FormRow(label, [&] { L.Text(value, TextStyle::Body().Wrap()); }); };
        L.Scroll(
            Box().Id("terms_" + key).Grow().Gap(m.rowGap),
            [&]
            {
                L.Text(std::string(courier ? "Courier #" : "Exchange #") + key +
                           (d.mine ? "   /   Your contract" : "   /   " + d.issuer),
                       TextStyle::Title().Wrap());
                term(courier ? "Pick up at" : "Station", d.place);
                if (!d.to.empty())
                    term("Offered to", d.to);
                if (courier)
                {
                    term("Deliver to", d.dest);
                    term("Cargo", Said(d.give, 0, {}));
                    if (!d.carrier.empty())
                        term("Carrier", d.carrier);
                    L.Field("Reward", std::to_string(d.giveCredits) + " cr", c.good);
                    L.Field("Collateral", std::to_string(d.collateral) + " cr", c.warn);
                    const std::string cover =
                        TextFormat("Covers %.0f%% of the %.0f cr cargo value at destination.",
                                   d.cover * 100.0, d.value);
                    L.Text(cover, TextStyle::Small()
                                      .Tint(d.mine && d.cover < 0.5 && d.value > 0 ? c.bad : c.dim)
                                      .Wrap());
                    if (d.mine)
                        L.Text("If delivery fails, you receive only the collateral for the lost "
                               "cargo.",
                               TextStyle::Small().Tint(c.warn).Wrap());
                    else
                    {
                        L.Text("You lose the collateral if you miss the delivery deadline.",
                               TextStyle::Small().Tint(c.warn).Wrap());
                        L.Field("Delivery fee", Exchange::FeeText(d.fee), c.dim);
                        L.Field("Net reward", Exchange::FeeText((double)d.giveCredits - d.fee),
                                c.good);
                    }
                    if (d.quoteFee > 0)
                        L.Field("Freight service",
                                TextFormat("%.0f cr   /   %.0f h", d.quoteFee, d.quoteHours),
                                c.text);
                    else if (!d.quoteWhy.empty())
                        term("No freight", d.quoteWhy);
                }
                else
                {
                    const std::string give =
                        Said(d.give, d.giveCredits, d.giveCharts, d.giveAssets);
                    const std::string ask = Said(d.ask, d.askCredits, {});
                    term(d.mine ? "Held for sale" : "You receive", give);
                    term(d.mine ? "You ask" : "You give", ask);
                    if (!d.mine)
                        L.Field("Market fee", Exchange::FeeText(d.fee), c.money);
                    for (const auto& o : d.giveAssets)
                        DrawOffer(L, o, "asset_" + key + o.kind + o.ref, false);
                }
                const double hours = std::max(0.0, (d.deadline - snapshot_.time) / 3600.0);
                L.Field("Time left",
                        hours < 24 ? TextFormat("%.1f h", hours)
                                   : TextFormat("%.1f days", hours / 24),
                        c.dim);
                if (!d.note.empty())
                    L.Text("Check the price. This offer " + d.note,
                           TextStyle::Body().Tint(c.bad).Wrap());
                if (!d.why.empty() && (!d.mine || d.carried) &&
                    std::none_of(d.giveAssets.begin(), d.giveAssets.end(),
                                 [&](const auto& o) { return o.problem == d.why; }))
                    L.Text(d.why, TextStyle::Body().Tint(c.warn).Wrap());
            });

        // A press belongs to the action and contract the pilot saw before this snapshot.
        auto action = [&](const std::string& verb, const std::string& label, Icon icon,
                          bool enabled, ButtonRole role = ButtonRole::Primary, bool corp = false)
        {
            if (L.Button(verb + (corp ? "_corp_" : "_") + key, label, role, enabled, icon))
            {
                Proto::Act::Board order;
                order.id = d.id;
                order.action = verb;
                order.corp = corp;
                SendBoard(order);
            }
        };
        L.Row(Box().GrowX().Gap(m.gap),
              [&]
              {
                  if (d.carried)
                      action("deliver", "Hand in cargo", Icon::Dock, d.canDeliver);
                  else if (d.mine)
                  {
                      if (d.carrier.empty())
                      {
                          if (courier && d.canService)
                              action("service",
                                     TextFormat("Send by freight for %.0f cr", d.quoteFee),
                                     Icon::Cargo, true);
                          action("cancel", "Withdraw contract", Icon::Release, true,
                                 ButtonRole::Normal);
                      }
                      else
                          L.Text("Delivery in progress", TextStyle::Strong().Tint(c.accent));
                  }
                  else
                  {
                      action("accept", courier ? "Accept delivery" : "Accept exchange",
                             courier ? Icon::Cargo : Icon::Trade, d.canAccept);
                      const auto role = corpView_.RoleOf(Lowered(pilotName_));
                      const bool ship = std::any_of(d.giveAssets.begin(), d.giveAssets.end(),
                                                    [](const auto& o) { return o.kind == "ship"; });
                      if (!corpView_.id.empty() && (role == "ceo" || role == "director") && !ship)
                          action("accept", "Accept for corp", Icon::Corp, d.here,
                                 ButtonRole::Normal, true);
                  }
              });
    };
    if (wide)
        L.Row(Box().Grow().Gap(m.padding),
              [&]
              {
                  L.Column(Box().Width(Size::Percent(0.48f)).Height(Size::Grow()), list);
                  L.Column(Box().Grow().Gap(m.gap), details);
              });
    else
    {
        // Leave the spare height to the terms, especially the courier's delivery deadline.
        const float listHeight = m.rowHeight + m.gap + table.rows * table.rowHeight;
        const float limit = 0.30f * f.Area().height / L.ScaleFactor();
        L.Column(Box().GrowX().Height(Size::Fixed(std::min(listHeight, limit))), list);
        L.Divider();
        L.Column(Box().Grow().Gap(m.rowGap), details);
    }
}

void Game::DrawContractForm()
{
    using InventoryList::Container;
    using Ui::Box;
    using Ui::TextStyle;
    const auto& t = Ui::CurrentTheme();
    const auto& c = t.colors;
    const auto& m = t.metrics;
    Ui::Layout& L = boardLayout_;
    AskOffers();
    const bool        courier = boardTab_ == 2;
    const std::string mode = courier ? "courier" : "exchange";

    // Build the order from the visible controls. Switching kinds cannot include a
    // hidden ship or a payment requested on the other form.
    Proto::Act::Board order;
    order.action = "post";
    order.kind = mode;
    const auto all = InventoryList::Reachable(snapshot_.player);
    const auto types = AllResourceTypes();
    const auto role = corpView_.RoleOf(Lowered(pilotName_));
    const bool director = !corpView_.id.empty() && (role == "ceo" || role == "director");
    const auto available = [&](const Container& box)
    {
        if (box.putOnly || box.closed)
            return false;
        return boardCorp_ ? box.id.rfind("storage", 0) == 0
                          : box.id == "hold" || box.id == "hangar";
    };
    const std::string drop = "draft_" + mode;
    const bool        lit = L.DropHover(drop, 0, "goods");
    if (const auto* payload = L.Dropped(drop, 0, "goods"))
    {
        const Container* source = InventoryList::Find(all, payload->source);
        if (source && available(*source))
        {
            boardSource_ = source->id;
            giveGood_ = payload->item;
            giveAmount_ = (float)payload->amount;
        }
    }

    std::string problem;
    auto        heading = [&](const char* title)
    {
        L.Divider();
        L.Text(title, TextStyle::Title());
    };
    auto cargo = [&]
    {
        std::vector<const Container*> sources;
        int                           source = -1;
        for (const auto& box : all)
            if (available(box))
            {
                if (box.id == boardSource_)
                    source = (int)sources.size();
                sources.push_back(&box);
            }
        if (source < 0 && !sources.empty() && giveAmount_ < 1)
        {
            source = 0;
            boardSource_ = sources.front()->id;
        }
        if (source < 0)
        {
            if (giveAmount_ >= 1)
            {
                problem = "Cargo source unavailable. Choose the cargo again.";
                if (L.Button("clear_source", "Remove unavailable cargo"))
                    giveAmount_ = 0;
            }
            else
                L.Text("No accessible storage at this station.",
                       TextStyle::Body().Tint(c.dim).Wrap());
            return;
        }
        L.FormRow("From",
                  [&]
                  {
                      const int picked = L.Picker("source", source, (int)sources.size(),
                                                  [&](int i) { return sources[i]->name; });
                      if (picked != source)
                      {
                          source = picked;
                          boardSource_ = sources[source]->id;
                          giveGood_ = -1;
                          giveAmount_ = 0;
                      }
                  });
        const auto rows = InventoryList::Rows(*sources[source], {});
        int        index = InventoryList::RowIndex(rows, giveGood_);
        if (index < 0 && giveAmount_ >= 1)
        {
            problem = "The selected stack is gone. Check your offer.";
            if (L.Button("clear_missing", "Remove missing stack"))
                giveAmount_ = 0;
            return;
        }
        if (rows.empty())
        {
            L.Text("No goods here. You can drag a stack from Cargo.",
                   TextStyle::Body().Tint(c.dim).Wrap());
            return;
        }
        index = std::max(0, index);
        L.FormRow("Goods",
                  [&]
                  {
                      index = L.Picker("giving_" + boardSource_, index, (int)rows.size(),
                                       [&](int i)
                                       {
                                           return rows[i].name + "  /  " +
                                                  std::to_string(rows[i].amount) + " available";
                                       });
                  });
        const auto& chosen = rows[index];
        if (giveGood_ != chosen.type.Index())
        {
            giveGood_ = chosen.type.Index();
            giveAmount_ = 0;
        }
        const int limit = std::min(chosen.amount, Exchange::MAX_UNITS);
        L.FormRow("Quantity",
                  [&]
                  {
                      L.WholeField("units_" + boardSource_ + "_" + std::to_string(giveGood_),
                                   giveAmount_, 0, (float)limit);
                      if (L.Button("all_" + boardSource_ + "_" + std::to_string(giveGood_), "All"))
                          giveAmount_ = (float)limit;
                  });
        if (giveAmount_ > limit)
            problem = "Quantity exceeds the available stack.";
        else if (giveAmount_ >= 1)
            order.giving.goods.push_back(
                { giveGood_, (int)giveAmount_, boardSource_ == "hold" ? "" : boardSource_ });
        if (boardSource_ == "hold")
        {
            const auto reserved = InventoryList::ReservedFor(snapshot_);
            if (reserved.Of(chosen.type))
                L.Text(reserved.Note(chosen.type), TextStyle::Small().Tint(c.warn).Wrap());
        }
    };

    auto asset = [&](const std::string& kind, const char* label, std::string& ref)
    {
        std::vector<const Proto::OfferView*> list;
        for (const auto& o : offers_)
            if (o.kind == kind)
                list.push_back(&o);
        const int current = StationList::OfferIndex(list, ref);
        if (current < 0 && !ref.empty())
        {
            problem = "An offered asset is no longer available.";
            if (L.Button("clear_" + kind, "Remove unavailable " + kind))
                ref.clear();
            return;
        }
        if (list.empty())
            return;
        int picked = current;
        L.FormRow(label,
                  [&]
                  {
                      picked = L.Picker(kind, current + 1, (int)list.size() + 1, [&](int i)
                                        { return i == 0 ? "None" : list[i - 1]->title; }) -
                               1;
                  });
        ref = picked < 0 ? "" : list[picked]->ref;
        if (picked < 0)
            return;
        const auto& o = *list[picked];
        DrawOffer(L, o, kind + ref, false);
        if (!o.problem.empty())
            problem = "Review the " + kind + " before posting.";
        if (kind == "ship")
            order.giving.ships.push_back(ref);
        else
            order.giving.structures.push_back(std::atoi(ref.c_str()));
    };

    auto destination = [&]
    {
        L.FormRow("Deliver to",
                  [&]
                  {
                      Ui::TextFieldOptions opt;
                      opt.placeholder = "Search known stations";
                      L.TextField("boarddest", boardDest_, opt);
                  });
        const auto                      want = Lowered(boardDest_);
        std::vector<const std::string*> hits;
        for (const auto& dest : destinations_)
        {
            const auto name = Lowered(dest);
            if (name == want)
                order.dest = dest;
            if (name.find(want) != std::string::npos)
                hits.push_back(&dest);
        }
        if (!want.empty() && hits.size() == 1)
            order.dest = *hits.front();
        if (!order.dest.empty())
            L.Text(order.dest, TextStyle::Strong().Tint(c.good).Wrap());
        else if (hits.empty())
            L.Text(!offersHeard_           ? "Looking up destinations..."
                   : destinations_.empty() ? "You know no other station with a hangar."
                                           : "No matching station.",
                   TextStyle::Body().Tint(c.dim).Wrap());
        else
        {
            constexpr size_t shown = 4;
            for (size_t i = 0; i < std::min(hits.size(), shown); ++i)
                if (L.Button("dest_" + *hits[i], *hits[i]))
                    boardDest_ = *hits[i];
            if (hits.size() > shown)
                L.Text("Type a station name to narrow the list.",
                       TextStyle::Small().Tint(c.dim).Wrap());
        }
        L.FormRow("Collateral", [&] { L.WholeField("bcollateral", boardCollateral_, 0, 1.0e9f); });
        order.collateral = (long long)boardCollateral_;
        L.Text("The courier deposits this amount. You receive it if the cargo fails to arrive.",
               TextStyle::Small().Tint(c.dim).Wrap());
    };

    L.Scroll(
        Box().Id(drop).Grow().Gap(m.rowGap).Border(lit ? c.accent : Color{}, m.border),
        [&]
        {
            if (director || boardCorp_)
                L.FormRow(
                    "Issuer",
                    [&]
                    {
                        if (L.Button("boardcorp", boardCorp_ ? "Corporation" : "Personal",
                                     boardCorp_ ? Ui::ButtonRole::Selected : Ui::ButtonRole::Normal,
                                     true, boardCorp_ ? Ui::Icon::Corp : Ui::Icon::Ship))
                        {
                            boardCorp_ = !boardCorp_;
                            boardSource_ = boardCorp_ ? "storage" : "hold";
                            giveAmount_ = 0;
                            giveCredits_ = 0;
                            boardShip_.clear();
                            boardStruct_.clear();
                        }
                    });
            if (boardCorp_ && !director)
                problem = "Only a CEO or director can post for the corporation.";
            order.corp = boardCorp_;
            L.Text(courier ? "Cargo and reward" : "You offer", TextStyle::Title());
            cargo();
            L.FormRow(courier ? "Reward (cr)" : "Credits",
                      [&]
                      {
                          L.WholeField(boardCorp_ ? "treasury" : "gcredits", giveCredits_, 0,
                                       boardCorp_ ? 1.0e9f
                                                  : (float)std::max(0.0, snapshot_.player.money));
                      });
            order.giving.credits = (long long)giveCredits_;
            if (courier)
            {
                heading("Delivery");
                destination();
            }
            else
            {
                if (!boardCorp_)
                    asset("ship", "Ship", boardShip_);
                asset("structure", "Structure", boardStruct_);
                heading("You request");
                if (!types.empty())
                {
                    askGood_ = std::clamp(askGood_, 0, (int)types.size() - 1);
                    L.FormRow("Goods",
                              [&]
                              {
                                  const int picked =
                                      L.Picker("asking", askGood_, (int)types.size(),
                                               [&](int i) { return ResourceName(types[i]); });
                                  if (picked != askGood_)
                                  {
                                      askGood_ = picked;
                                      askAmount_ = 0;
                                  }
                              });
                    L.FormRow("Quantity",
                              [&]
                              {
                                  L.WholeField("ask_" + std::to_string(askGood_), askAmount_, 0,
                                               (float)Exchange::MAX_UNITS);
                              });
                    if (askAmount_ >= 1)
                        order.asking.goods.push_back(
                            { types[askGood_].Index(), (int)askAmount_, "" });
                }
                L.FormRow("Credits", [&] { L.WholeField("acredits", askCredits_, 0, 1.0e9f); });
                order.asking.credits = (long long)askCredits_;
            }
            heading("Terms");
            L.FormRow("Offered to",
                      [&]
                      {
                          Ui::TextFieldOptions opt;
                          opt.placeholder = "Anyone, pilot or corp:TICKER";
                          L.TextField("boardto", boardTo_, opt);
                      });
            order.to = boardTo_;
            L.FormRow("Days", [&] { L.WholeField("boarddays", boardDays_, 1, 14); });
            order.days = (int)boardDays_;
            L.Text("Posting holds your offer immediately. Unclaimed items are returned when the "
                   "contract expires.",
                   TextStyle::Small().Tint(c.dim).Wrap());
        });

    if (problem.empty())
        problem =
            StationList::PostingProblem(order, offersHeard_, postingFee_, snapshot_.player.money);
    L.Divider();
    if (offersHeard_)
    {
        const double total = postingFee_ + order.giving.credits;
        L.Text((boardCorp_ ? "Treasury pays " : "Due now ") + Exchange::FeeText(total) +
                   "  /  includes " + Exchange::FeeText(postingFee_) + " posting fee",
               TextStyle::Strong().Tint(c.money).Wrap());
    }
    if (!problem.empty())
        L.Text(problem, TextStyle::Body().Tint(c.warn).Wrap());
    else if (!courier && order.asking.Empty())
        L.Text("You are asking for nothing in return.", TextStyle::Body().Tint(c.warn).Wrap());
    // A click that commits a pending field edit must not post terms the pilot has yet to see.
    const std::string key =
        mode + "/" + boardSource_ + "/" + std::to_string(giveGood_) + "/" +
        std::to_string(askGood_) + "/" + boardShip_ + "/" + boardStruct_ + "/" + order.dest + "/" +
        std::to_string(order.corp) + "/" + std::to_string((int)giveAmount_) + "/" +
        std::to_string((int)askAmount_) + "/" + std::to_string(order.giving.credits) + "/" +
        std::to_string(order.asking.credits) + "/" + std::to_string(order.collateral) + "/" +
        std::to_string(order.days) + "/" + std::to_string(postingFee_) + "/" + order.to;
    if (L.Button("post/" + key, courier ? "Post courier contract" : "Post exchange",
                 Ui::ButtonRole::Primary, problem.empty(),
                 courier ? Ui::Icon::Cargo : Ui::Icon::Trade))
    {
        SendBoard(order);
        boardTab_ = 0;
    }
}
