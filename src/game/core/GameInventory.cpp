// Game -- the inventory window (#472): every container reachable from where the pilot is,
// what each holds, and moving goods between them.
//
// The containers and their rows come from InventoryList, which the agent's inventory tool
// reads too. A move is an order to the server, which answers in the snapshot and the journal;
// nothing here changes a count by itself. Moves go by the buttons under the table -- the same
// ones a keyboard uses -- or by dragging a row onto another container through
// the window framework's drag and drop (ui/Drag.h). Part of the Game class; see Game.cpp.
#include "core/Game.h"

#include "sim/InventoryList.h"
#include "ui/Drag.h"
#include "ui/Theme.h"

#include <algorithm>
#include <string>
#include <vector>

// Use catalogue ids, never display names. Custom goods inherit their category symbol.
static void GoodsSymbol(Ui::Cell& cell, const GoodDef& good, const Ui::Theme& t)
{
    using Ui::Icon;
    auto set = [&](Icon icon, Color ink)
    {
        cell.chipIcon = icon;
        cell.chip = ink;
    };
    if (good.IsModule())
        set(Icon::Module, t.standing.own);
    else if (good.id == "Ice")
        set(Icon::Ice, t.standing.friendly);
    else if (good.id == "Crystal")
        set(Icon::Crystal, t.standing.own);
    else if (good.id == "Food")
        set(Icon::Food, t.colors.good);
    else if (good.id == "Fuel")
        set(Icon::Fuel, t.colors.instrument);
    else if (good.id == "Ammunition")
        set(Icon::Weapon, t.colors.warn);
    else if (good.id == "RepairPaste")
        set(Icon::Repair, t.standing.own);
    else if (good.id == "Medicine")
        set(Icon::Medicine, t.colors.good);
    else if (good.mined)
        set(Icon::Ore, t.colors.warn);
    else if (good.tier == 1)
        set(Icon::Metal, t.standing.neutral);
    else if (good.tier == 2)
        set(Icon::Components, t.colors.good);
    else
        set(Icon::Cargo, t.colors.text);
}

void Game::RequestMove(const std::string& from, const std::string& to, ResourceType type,
                       int amount)
{
    if (amount <= 0 || from == to)
        return;
    // One verb between any two containers here, by the ids InventoryList gives them.
    SendAction(Proto::Act::Move{ from, to, type.Index(), amount });
}

void Game::TakeWorldDrop()
{
    // Goods let go over no window, in space, are jettisoned into a can (#472): the same move
    // the Jettison button sends, from wherever they were dragged out of.
    if (mode_ != GameMode::Flying || !desk_.WorldOwnsMouse() || !Ui::Drag::Dropping())
        return;
    const Ui::DragPayload* d = Ui::Drag::Take("goods");
    if (d != nullptr && d->item >= 0 && d->item < Goods::Count())
        RequestMove(d->source, "can", ResourceType::FromIndex(d->item), d->amount);
}

void Game::TakeMarketDrop(Ui::Layout& L)
{
    const Ui::DragPayload* d = L.Dropped("marketdrop", 0, "goods");
    if (d == nullptr || d->item < 0 || d->item >= Goods::Count())
        return;
    // The market lists every good in AllResourceTypes order, so a good's index is its row.
    marketSel_ = d->item;
    sellAmount_ = (float)std::max(1, d->amount);
    sellAmountFor_ = marketSel_;
}

void Game::DrawHangarRent(Ui::Layout& L)
{
    using Ui::Box;
    using Ui::TextStyle;
    const Ui::Theme&         t = Ui::CurrentTheme();
    const Proto::HangarView& h = snapshot_.player.hangar;
    if (h.capacity <= 0)
        return;
    // A member's hangar in a corporation's structure has no rent to set (#555): free room.
    if (h.rentPerUnit <= 0.0 || h.periodDays <= 0.0)
    {
        L.Field("Hangar", TextFormat("%d volume, free", h.free), t.colors.text);
        return;
    }
    const int most = std::max(0, h.most - h.free);
    if (rentFor_ != h.rented)  // the field follows what the server says is rented
    {
        rentUnits_ = (float)h.rented;
        rentFor_ = h.rented;
    }
    // Two lines, so the goods below keep the room: what it is, and the field to change it. The
    // terms are the rent button's tooltip.
    const std::string paid =
        h.rented > 0 && h.paidUntil > 0.0
            ? TextFormat(", paid %.0f days more",
                         std::max(0.0, (h.paidUntil - snapshot_.time) / 86400.0))
            : std::string();
    L.Field("Hangar", TextFormat("%d free + %d rented%s", h.free, h.rented, paid.c_str()),
            t.colors.text);
    if (h.owed > 0.0)
    {
        L.Text(TextFormat("Closed: %.0f cr of rent is owed. Docking here pays it when the money "
                          "is there.",
                          h.owed),
               TextStyle::Small().Tint(t.colors.bad).Wrap());
        if (L.Button("payowed", TextFormat("Pay %.0f cr", h.owed), true))
        {
            SendAction(Proto::Act::RentHangar{ h.rented });
        }
        return;
    }
    L.Row(Box().GrowX().Gap(t.metrics.rowGap).Align(Ui::Align::Start, Ui::Align::Center),
          [&]
          {
              L.Text("Rent", TextStyle::Label());
              L.NumberField("rent", rentUnits_, 0.0f, (float)most);
              const int want = std::clamp((int)rentUnits_, 0, most);
              // A rent begun pays a whole period; more units pay for what is left of it.
              const double period = h.periodDays * 86400.0;
              const double left = h.rented > 0 && h.paidUntil > snapshot_.time && period > 0.0
                                      ? (h.paidUntil - snapshot_.time) / period
                                      : 1.0;
              const double cost = want > h.rented
                                      ? (h.rented > 0 ? (want - h.rented) * h.rentPerUnit * left
                                                      : want * h.rentPerUnit)
                                      : 0.0;
              if (L.Button("setrent",
                           want > h.rented ? TextFormat("Rent %d  ~%.0f cr", want, cost)
                                           : TextFormat("Rent %d", want),
                           true, want != h.rented))
              {
                  SendAction(Proto::Act::RentHangar{ want });
              }
              L.Tooltip(
                  "setrent",
                  TextFormat("Volume on top of the %d free, at most %d here. %.1f cr per volume "
                             "every %.0f days, to the station's owner; more is paid now for "
                             "what is left of the period. Unpaid, the hangar closes until "
                             "it is paid; nothing in it is lost.",
                             h.free, most, h.rentPerUnit, h.periodDays));
          });
}

void Game::DrawAssetsTab(Ui::Layout& L)
{
    using Ui::Box;
    using Ui::Size;
    using Ui::TextStyle;
    const Ui::Theme& t = Ui::CurrentTheme();
    // Asked for when the tab is open and nothing was heard for a while: the server sends it
    // once, with the next snapshot.
    if (GetTime() - assetsAsked_ > 5.0 && !assetsHeard_)
    {
        SendAction(Proto::Act::RequestAssets{});
        assetsAsked_ = GetTime();
    }
    L.Row(Box().GrowX().Gap(t.metrics.rowGap).Align(Ui::Align::Start, Ui::Align::Center),
          [&]
          {
              if (L.Button("assets_refresh", "Refresh"))
              {
                  SendAction(Proto::Act::RequestAssets{});
                  assetsAsked_ = GetTime();
              }
              L.Text(TextFormat("%d places", (int)assets_.size()),
                     TextStyle::Small().Tint(t.colors.dim));
          });
    if (assets_.empty())
    {
        L.Text(assetsHeard_ ? "You keep nothing anywhere." : "Asking where your things are...",
               TextStyle::Small().Tint(t.colors.dim).Wrap());
        return;
    }
    assetSel_ = std::clamp(assetSel_, 0, (int)assets_.size() - 1);
    auto          units = [](const Proto::AssetView& a) { return InventoryList::Volume(a.goods); };
    Ui::TableSpec table;
    table.id = "assets";
    table.columns = { { "place", Size::Grow(), Ui::Align::Start, false },
                      { "system", Size::Fit(90.0f), Ui::Align::Start, false },
                      { "m3", Size::Fit(40.0f), Ui::Align::End, false } };
    table.rows = (int)assets_.size();
    table.cell = [&](int r, int c)
    {
        const Proto::AssetView& a = assets_[(size_t)r];
        const Color             tone = a.locked ? t.colors.bad : t.colors.text;
        if (c == 0)
            return Ui::Cell{ a.name, tone };
        if (c == 1)
            return Ui::Cell{ a.systemName.empty() ? "-" : a.systemName, t.colors.dim };
        return Ui::Cell{ std::to_string(units(a)), tone };
    };
    table.rowFill = [&](int r) { return r == assetSel_ ? t.colors.selected : Color{ 0, 0, 0, 0 }; };
    L.Column(Box().GrowX().Height(Size::Percent(0.5f)),
             [&]
             {
                 const Ui::TableEvents ev = L.Table(table);
                 if (ev.clicked >= 0)
                     assetSel_ = ev.clicked;
             });
    const Proto::AssetView& a = assets_[(size_t)assetSel_];
    L.Scroll(Box().Id("asset_details").Grow().Gap(t.metrics.rowGap),
             [&]
             {
                 L.Text(a.name, TextStyle::Strong().Wrap());
                 if (!a.note.empty())
                     L.Text(a.note,
                            TextStyle::Small().Tint(a.locked ? t.colors.bad : t.colors.dim).Wrap());
                 const std::vector<ResourceType> types = AllResourceTypes();
                 for (size_t i = 0; i < a.goods.size() && i < types.size(); i++)
                     if (a.goods[i] > 0)
                         L.Field(ResourceName(types[i]), InventoryList::Units(types[i], a.goods[i]),
                                 t.colors.text);
                 if (!a.system.empty() && a.system != snapshot_.systemId &&
                     L.Button("assets_route", TextFormat("Route to %s", a.systemName.c_str())))
                     PlotMapRoute(a.system);
             });
}

void Game::DrawInventoryContent(const Ui::Frame& f)
{
    using InventoryList::Container;
    using InventoryList::Preset;
    using Ui::Box;
    using Ui::Size;
    using Ui::TextStyle;
    const Ui::Theme& t = Ui::CurrentTheme();
    Ui::Layout&      L = inventoryLayout_;
    const auto&      m = t.metrics;

    const std::vector<Container> all =
        InventoryList::Reachable(snapshot_, layout_.byId, pilotName_);
    if (InventoryList::Find(all, inventorySel_) == nullptr)
        inventorySel_ = all.front().id;  // the hold is always there
    const Container&                      sel = *InventoryList::Find(all, inventorySel_);
    static const std::vector<float>       NO_PRICES;
    const bool                            docked = mode_ == GameMode::Docked;
    const InventoryList::Reserved         reserved = InventoryList::ReservedFor(snapshot_);
    const std::vector<InventoryList::Row> rows =
        InventoryList::Rows(sel, docked ? snapshot_.marketPrices : NO_PRICES, inventoryFilter_);

    // The good chosen; a new choice -- another good, another container -- starts at all of it.
    int chosen = -1;
    for (int i = 0; i < (int)rows.size(); i++)
        if (rows[i].type.Index() == inventoryGood_)
            chosen = i;
    if (chosen < 0 && !rows.empty())
    {
        chosen = 0;
        inventoryGood_ = rows[0].type.Index();
    }
    // Clicks hit last frame's controls. Bind them to this stack even if a snapshot
    // replaces the selection while the pointer is over a move or jettison button.
    const std::string key = sel.id + ":" + std::to_string(inventoryGood_);
    if (chosen >= 0 && inventoryAmountFor_ != key)
    {
        inventoryAmount_ = (float)rows[chosen].amount;
        inventoryAmountFor_ = key;
    }
    const int available = chosen >= 0 ? rows[chosen].amount : 0;
    auto      quantity = [&]
    { return std::clamp((int)inventoryAmount_, std::min(1, available), available); };
    const bool  shift = IsKeyDown(KEY_LEFT_SHIFT) || IsKeyDown(KEY_RIGHT_SHIFT);
    const bool  shortWindow = f.Area().height < Ui::Px(260.0f);
    const float gap = shortWindow ? m.border : m.rowGap;
    // A second gauge needs the same scrolling space as a second container in a low window.
    const bool single = all.size() == 1 && snapshot_.player.locked.empty() &&
                        snapshot_.player.shipments.empty() && !(shortWindow && sel.ore > 0);
    const bool beside = !single && f.Area().width >= Ui::Px(420.0f);

    L.Begin(f);
    // Drop targets keep their full bounds while scrolling. Only take a drop in
    // the visible part of the list, never on a card scrolled behind the goods.
    const bool inList = inventoryTab_ == 0 && (single || f.Hovered(L.BoxOf("containers")));
    const Ui::DragPayload* dragged = Ui::Drag::Active() ? Ui::Drag::Current() : nullptr;
    auto                   containers = [&]
    {
        for (int i = 0; i < (int)all.size(); i++)
        {
            const Container&  c = all[i];
            const std::string id = "cont_" + c.id;
            if (inList)
            {
                if (const Ui::DragPayload* d = L.Dropped(id, 0, "goods"))
                    if (d->source != c.id && d->item >= 0 && d->item < Goods::Count())
                        RequestMove(d->source, c.id, ResourceType::FromIndex(d->item), d->amount);
                // A module dragged off a socket leaves the draft. Apply moves the goods (#572).
                if (const Ui::DragPayload* d = L.Dropped(id, 0, "unfit"))
                {
                    const size_t slash = d->source.find('/');
                    if (slash != std::string::npos)
                        ChangeFitDraft(d->source.substr(0, slash), d->source.substr(slash + 1),
                                       d->label, -d->amount);
                }
            }
            const bool isSel = c.id == inventorySel_;
            const bool lit = inList && dragged != nullptr && dragged->source != c.id &&
                             L.DropHover(id, 0, dragged->kind);
            // A division shows what it holds against the structure's whole room, which is
            // said once above the first of them (#555): its own capacity is what the others
            // leave, and a different number on each line says nothing about the structure.
            const bool  pooled = c.pool > 0;
            const int   used = c.Used(), capacity = pooled ? c.pool : c.capacity;
            const float frac = capacity > 0 ? (float)used / (float)capacity : 0.0f;
            if (pooled && (i == 0 || all[i - 1].pool == 0))
                L.Field("Storage", InventoryList::Room(c.poolUsed, c.pool), t.colors.text);
            L.Column(Box()
                         .Id(id)
                         .GrowX()
                         .Pad(single ? 0.0f : m.gap, gap)
                         .Gap(m.rowGap)
                         .Fill(lit                ? t.colors.hover
                               : isSel && !single ? t.colors.selected
                                                  : Color{})
                         .Border(lit ? t.colors.accent : Color{}, m.border)
                         .ThemeCorners(),
                     [&]
                     {
                         const std::string label = c.closed ? c.name + " (closed)"
                                                   : single ? "Used"
                                                            : c.name;
                         const std::string room = pooled ? TextFormat("%d m3", used)
                                                         : InventoryList::Room(used, c.capacity);
                         L.Gauge(label, frac,
                                 c.closed       ? t.colors.bad
                                 : frac >= 1.0f ? t.colors.warn
                                                : t.standing.own,
                                 room, beside);
                         // The ore hold inside it: a second bar for the room mined goods alone
                         // may fill (#572).
                         if (c.ore > 0)
                         {
                             const int ore = std::min(c.OreUsed(), c.ore);
                             L.Gauge("Ore hold", (float)ore / (float)c.ore, t.colors.accent,
                                     InventoryList::Room(ore, c.ore), beside);
                         }
                     });
            if (inList && L.Clicked(id))
                inventorySel_ = c.id;
        }
        // Hangars at stations that refuse the pilot, and goods on their way (#472 slice 6).
        for (const Proto::LockedHangarView& lk : snapshot_.player.locked)
        {
            const int n = InventoryList::Volume(lk.goods);
            L.Text(TextFormat("%s, %s: %d m3%s", lk.name.c_str(), lk.system.c_str(), n,
                              lk.hostile ? " out of reach" : ""),
                   TextStyle::Small().Tint(lk.hostile ? t.colors.bad : t.colors.dim).Wrap());
            if (lk.why.empty())
            {
                if (L.Button("fetch_" + lk.key,
                             TextFormat("Bring here: %.0f cr, %.0f h", lk.fee, lk.hours)))
                {
                    SendAction(Proto::Act::Deliver{ lk.key, -1, 0 });
                }
            }
            else
                L.Text(lk.why, TextStyle::Small().Tint(t.colors.dim).Wrap());
        }
        for (const Proto::ShipmentView& s : snapshot_.player.shipments)
        {
            const int n = InventoryList::Volume(s.goods);
            L.Text(
                TextFormat("On its way: %d m3 from %s, %.0f h to go", n, s.from.c_str(), s.hours),
                TextStyle::Small().Tint(t.colors.dim).Wrap());
        }
    };

    // Keep each container's scroll position. A hold in space has no local prices.
    Ui::TableSpec table;
    table.id = "goods_" + sel.id;
    table.rowHeight = shortWindow ? m.rowHeight : m.rowHeight + m.buttonHeight + m.rowGap;
    table.columns = { { "Good", Size::Grow(), Ui::Align::Start, false, true,
                        table.rowHeight * 0.75f },
                      { "Qty", Size::Fit(44.0f), Ui::Align::End },
                      { "m3", Size::Fit(44.0f), Ui::Align::End } };
    if (std::any_of(rows.begin(), rows.end(),
                    [](const InventoryList::Row& r) { return r.price > 0.0f; }))
        table.columns.push_back({ "Value", Size::Fit(60.0f), Ui::Align::End });
    table.rows = (int)rows.size();
    table.empty = inventoryFilter_.empty() ? "Empty." : "Nothing by that name.";
    table.cell = [&](int r, int c)
    {
        const InventoryList::Row& row = rows[r];
        switch (c)
        {
            case 0:
            {
                Ui::Cell cell{ row.name, t.colors.text };
                GoodsSymbol(cell, Goods::Def(row.type), t);
                return cell;
            }
            case 1:
                return Ui::Cell{ std::to_string(row.amount),
                                 sel.id == "hold" && reserved.Of(row.type) > 0 ? t.colors.warn
                                                                               : t.colors.text };
            case 2: return Ui::Cell{ std::to_string(row.volume * row.amount), t.colors.text };
            default:
                return Ui::Cell{ row.price > 0.0f ? TextFormat("%.0f", row.value) : "-",
                                 t.colors.text };
        }
    };
    table.rowFill = [&](int r) { return r == chosen ? t.colors.selected : Color{ 0, 0, 0, 0 }; };
    table.rowMark = [&](int) { return t.colors.instrument; };
    table.tooltip = [&](int r)
    {
        const InventoryList::Row& row = rows[r];
        std::string               tip = InventoryList::Units(row.type, row.amount);
        tip += TextFormat("   %d m3 each", row.volume);
        if (row.price > 0.0f)
            tip += TextFormat("   %.1f cr each, %.1f cr/m3", row.price, row.perVolume);
        tip += "   Drag ";
        if (all.size() > 1)
            tip += "to another container or ";
        tip += docked ? "to market" : "into space to jettison";
        return tip + "   Shift: drag all";
    };
    // A row carries the amount set for it if it is the chosen one, everything otherwise; Shift
    // carries everything always.
    table.drag = [&](int r, Ui::DragPayload& out)
    {
        const InventoryList::Row& row = rows[r];
        out.kind = "goods";
        out.source = sel.id;
        out.item = row.type.Index();
        out.available = row.amount;
        out.amount = r == chosen && !shift ? quantity() : row.amount;
        out.label = std::to_string(out.amount) + " " + row.name;
        return true;
    };

    auto actions = [&]
    {
        if (sel.id == "hangar" && (sel.closed || chosen < 0))
            DrawHangarRent(L);
        if (chosen < 0)
            return;
        const InventoryList::Row& row = rows[chosen];
        // The table shows whole stacks. This line follows the quantity being handled.
        L.Row(Box().GrowX().Gap(m.gap).Align(Ui::Align::Start, Ui::Align::Center),
              [&]
              {
                  const int amount = quantity();
                  L.Text(row.name, TextStyle::Strong().Wrap());
                  L.Text(row.price > 0.0f ? TextFormat("%d x %.1f cr", amount, row.price)
                                          : TextFormat("%d x %d m3", amount, row.volume),
                         TextStyle::Label().Wrap());
                  L.Spacer();
                  L.Text(row.price > 0.0f ? TextFormat("%.0f cr", amount * (double)row.price)
                                          : TextFormat("%d m3", amount * row.volume),
                         { Ui::Face::Numbers, t.fontSize.title,
                           row.price > 0.0f ? t.colors.money : t.colors.text });
              });
        if (sel.id == "hold" && reserved.Of(row.type) > 0)
            L.Text(reserved.Note(row.type), TextStyle::Small().Tint(t.colors.warn).Wrap());
        L.Row(Box().GrowX().Gap(m.rowGap).Align(Ui::Align::Start, Ui::Align::Center),
              [&]
              {
                  L.NumberField("amount_" + key, inventoryAmount_, 1.0f, (float)available);
                  const struct
                  {
                      const char* id;
                      const char* label;
                      Preset      preset;
                  } presets[] = { { "p1", "1", Preset::One },
                                  { "p10", "10", Preset::Ten },
                                  { "phalf", "Half", Preset::Half },
                                  { "pall", "All", Preset::All } };
                  for (const auto& p : presets)
                      if (L.Button(key + "_" + p.id, p.label))
                          inventoryAmount_ =
                              (float)InventoryList::PresetAmount(p.preset, available);
              });
        // Pressing a button can commit the number field on this very frame.
        const int amount = quantity();
        for (const Container& to : all)
        {
            if (to.id == sel.id || to.takeOnly)
                continue;
            const int n = InventoryList::Movable(sel, to, row.type, amount);
            if (L.Button("move_" + key + "_" + to.id,
                         TextFormat("Move %d to %s", n, to.name.c_str()), Ui::ButtonRole::Normal,
                         n > 0, Ui::Icon::Next))
                RequestMove(sel.id, to.id, row.type, n);
        }
        // In space, out of the hold into a can beside the ship (#472).
        if (!docked && sel.id == "hold" &&
            L.Button("jettison_" + key, TextFormat("Jettison %d into a can", amount),
                     Ui::ButtonRole::Normal, amount > 0, Ui::Icon::Cargo))
            RequestMove("hold", "can", row.type, amount);
        if (sel.id == "hangar" && !sel.closed)
            DrawHangarRent(L);
    };

    auto details = [&]
    {
        const Ui::TableEvents ev = L.Table(table);
        if (ev.clicked >= 0)
            inventoryGood_ = rows[ev.clicked].type.Index();
        if (chosen < 0 && sel.id != "hangar")
            return;
        // Leave the table its own scroll area. A long destination list, rent
        // terms or a reservation can never push the last action out of reach.
        L.Divider();
        const int   before = quantity();
        const float tools = m.rowHeight + 2 * m.buttonHeight + m.padding + 4 * m.rowGap;
        L.Scroll(Box()
                     .Id("actions_" + sel.id)
                     .GrowX()
                     .Gap(m.rowGap)
                     .Height(shortWindow ? Size::Percent(0.40f) : Size::Fixed(tools)),
                 actions);
        // The same press can arm a drag in the table and commit a new quantity
        // below it. Refresh the payload before the cursor starts moving.
        if (chosen >= 0 && ev.clicked == chosen && !shift && before != quantity())
        {
            Ui::DragPayload payload;
            if (table.drag(chosen, payload))
                Ui::Drag::Arm(payload, f.Mouse());
        }
    };

    L.Column(Box().Grow().Gap(gap),
             [&]
             {
                 L.Row(Box().GrowX().Gap(m.gap).Align(Ui::Align::Start, Ui::Align::Center),
                       [&]
                       {
                           L.Tabs("itabs", { "Here", "Assets" }, inventoryTab_);
                           if (inventoryTab_ == 0)
                               L.TextField("filter", inventoryFilter_,
                                           { "Filter by name", 32, Size::Grow() });
                       });
                 if (inventoryTab_ == 1)
                 {
                     DrawAssetsTab(L);
                     return;
                 }
                 if (beside)
                     L.Row(Box().Grow().Gap(m.padding),
                           [&]
                           {
                               L.Scroll(Box()
                                            .Id("containers")
                                            .Width(Size::Percent(0.32f))
                                            .Height(Size::Grow())
                                            .Gap(m.rowGap),
                                        containers);
                               L.Column(Box().Grow().Gap(gap), details);
                           });
                 else
                 {
                     if (single)
                         L.Column(Box().GrowX().Gap(m.rowGap), containers);
                     else
                         L.Scroll(Box()
                                      .Id("containers")
                                      .GrowX()
                                      .Gap(m.rowGap)
                                      .Height(Size::Fixed(shortWindow ? m.rowHeight + 2 * m.rowGap
                                                                      : 2 * m.rowHeight + m.gap)),
                                  containers);
                     L.Column(Box().Grow().Gap(gap), details);
                 }
             });
    L.End();
    L.Draw();
}
