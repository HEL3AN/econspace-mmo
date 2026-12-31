// Game -- the missions, radar and settings windows, on Ui::Layout (#297).
//
// Presentation only, like GameHud.cpp: each window declares its content every frame with
// the shared widgets, sizes and colours from the theme, and reads its rows from a model
// with no drawing in it. Part of the Game class; see Game.cpp.
#include "core/Game.h"

#include "core/Faction.h"
#include "core/GraphicsSettings.h"
#include "core/Version.h"
#include "entities/Station.h"
#include "sim/MissionList.h"
#include "sim/Overview.h"
#include "sim/Sensor.h"
#include "ui/Fonts.h"
#include "ui/Paint.h"
#include "ui/Theme.h"
#include "ui/Units.h"

#include "raymath.h"
#include <algorithm>
#include <cmath>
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

Color Game::StandingColor(FactionId f) const
{
    const Ui::Theme::Standing& s = Ui::CurrentTheme().standing;
    if (HostileToPlayerFaction(f))
        return s.hostile;
    const RepTier tier = Factions::TierOf(player_.GetReputation(f));
    return tier == RepTier::Liked || tier == RepTier::Allied ? s.friendly : s.neutral;
}

Ui::Mark Game::StandingMark(Sensor::Allegiance a)
{
    // The sharpest shape for the one that matters most, the softest for a friend.
    switch (a)
    {
        case Sensor::Allegiance::Own: return Ui::Mark::Ring;
        case Sensor::Allegiance::Friendly: return Ui::Mark::Circle;
        case Sensor::Allegiance::Neutral: return Ui::Mark::Diamond;
        case Sensor::Allegiance::Hostile: return Ui::Mark::Triangle;
        case Sensor::Allegiance::Unowned: break;
    }
    return Ui::Mark::None;
}

// --- Missions ---------------------------------------------------------------------------

// The goal prompt's state (#364), read from what the missions window reads: the snapshot's
// lists through MissionList, and the nearest station from the client's own proxies.
Goal::Prompt Game::CurrentGoal() const
{
    if (!Goal::Shown(Ui::GoalSetting(), Ui::GoalLearned()) || choosingStart_ || !playerShip_)
        return Goal::Prompt();
    const Goal::Keys keys{ bindings_.Label(KEY_G), bindings_.Label(KEY_J), bindings_.Label(KEY_E),
                           bindings_.Label(KEY_T), bindings_.Label(KEY_O) };
    Goal::State      s;
    s.docked = mode_ == GameMode::Docked;
    s.dockedStationId = snapshot_.player.dockedStationId;
    s.offers = (int)snapshot_.missionOffers.size();
    s.roomForMore = (int)snapshot_.missionActive.size() < MissionSystem::MAX_ACTIVE;
    Obs::View view;
    view.snapshot = &snapshot_;
    view.layout = &layout_.byId;
    view.scannerKey = bindings_.Label(KEY_P);
    view.forPlayer = true;  // a window: names, not ids (#427)
    for (const MissionList::Row& r : MissionList::Build(view, MissionList::Board::Active))
    {
        Goal::Mission m;
        m.title = r.title;
        m.ready = r.ready;
        m.needs = r.needs;
        m.handInId = r.handInId;
        m.handInName = r.handInName;
        m.anywhere = r.job && !r.supply;
        m.supply = r.supply;
        m.aboard = r.aboard;
        s.active.push_back(std::move(m));
    }
    if (s.docked || !s.active.empty())
    {
        const auto& layout = desk_.Layout();
        const int   h = layout.Find(WIN_MISSIONS);
        const int   station = layout.Find(WIN_STATION);
        Goal::Board b;
        b.shown = h != Ui::DeskLayout::NONE && layout.Shown(h);
        b.collapsed = b.shown && layout.Collapsed(h);
        b.offers = missionsTab_ == 1;
        b.stationShown = station != Ui::DeskLayout::NONE && layout.Shown(station);
        b.stationCollapsed = b.stationShown && layout.Collapsed(station);
        b.busy = desk_.KeyboardTaken() || desk_.IsOpen(WIN_MAP) || desk_.IsOpen(WIN_SENSOR);

        if (!s.active.empty())
            s.selected = std::clamp(activeMission_, 0, (int)s.active.size() - 1);
        Goal::Prompt goal = Goal::Next(s, nullptr, keys);
        if (goal.step == Goal::Step::TakeMission && b.shown && b.offers)
        {
            const int suggested = MissionList::FirstDelivery(view);
            const int selected = missionOffer_ ? missionOffer_ : suggested;
            for (const auto& m : snapshot_.missionOffers)
                if (m.offerId == selected)
                {
                    b.localDelivery = suggested != 0 && selected == suggested;
                    b.fits = MissionList::ParcelFits(snapshot_.player, m);
                    break;
                }
        }
        if (!s.active.empty())
        {
            const auto& selected = s.active[s.selected];
            b.readySelected = selected.ready && !selected.supply;
            const auto& m = snapshot_.missionActive[s.selected];
            if ((MissionType)m.type == MissionType::Delivery && selected.aboard &&
                !selected.handInName.empty() &&
                (goal.step == Goal::Step::FlyTo || goal.step == Goal::Step::Undock))
            {
                b.localDelivery = s.docked && selected.handInId != s.dockedStationId;
                if (!s.docked && goal.pointAt == m.destStationId)
                    if (const auto* dest = StationById(m.destStationId))
                    {
                        b.localDelivery = true;
                        b.inReach = nearbyStation_ == dest;
                        b.busy = b.busy || BusyFlying(b.inReach ? m.destStationId : 0) ||
                                 (playerShip_->IsAutopilotOn() && !b.inReach);
                        b.warpOffered =
                            Vector2Distance(dest->GetPosition(), playerShip_->GetPosition()) >
                            Actions::DOCK_WARP_DISTANCE;
                    }
            }
        }
        return Goal::Guide(std::move(goal), b, keys);
    }

    // The E key uses the first station in reach. Otherwise follow the pilot's
    // choice of station, falling back to the nearest one for the first click.
    const Entity* station = nearbyStation_;
    if (!station && selected_ && selected_->GetKind() == EntityKind::Station)
        station = selected_;
    if (!station)
    {
        float best = 0.0f;
        for (const auto& e : clientWorld_)
        {
            if (e->GetKind() != EntityKind::Station)
                continue;
            const float d = Vector2DistanceSqr(e->GetPosition(), playerShip_->GetPosition());
            if (!station || d < best)
            {
                best = d;
                station = e.get();
            }
        }
    }
    if (!station)
        return Goal::Next(s, nullptr, keys);
    s.nearestStationId = station->GetId();
    s.nearestStationName = station->GetName();
    Goal::Flight flight;
    flight.inReach = station == nearbyStation_;
    flight.busy = BusyFlying() || (playerShip_->IsAutopilotOn() && !flight.inReach);
    flight.selected = station == selected_;
    const Ui::DeskLayout& layout = desk_.Layout();
    const int             window = layout.Find(flight.selected ? WIN_TARGET : WIN_OVERVIEW);
    flight.shown = window != Ui::DeskLayout::NONE && layout.Shown(window);
    flight.collapsed = flight.shown && layout.Collapsed(window);
    if (flight.selected)
        flight.warpOffered =
            Vector2Distance(station->GetPosition(), playerShip_->GetPosition()) > Actions::WARP_MIN;
    else if (!flight.inReach)
    {
        const auto& filters = Overview::AllFilters();
        const auto  filter = filters[std::clamp(overviewTab_, 0, (int)filters.size() - 1)];
        flight.stationsListed =
            filter == Overview::Filter::All || filter == Overview::Filter::Destinations;
        if (const auto* here = CurrentSystemInfo())
            s.nearestStationName = Overview::ShortName(s.nearestStationName, here->name);
    }
    return Goal::Next(s, &flight, keys);
}

// The missions window: the missions taken, or the board of the station the ship is docked
// at, as a table; and the chosen one in full, with what can be done about it. The rows are
// MissionList::Build's and the buttons are Actions' -- the mission's own (take it, hand it
// in) and those of the station it ends at (target it, fly there, dock), the same list the
// right-click menu offers for that station.
void Game::DrawMissionsContent(const Ui::Frame& f)
{
    using Ui::Box;
    using Ui::Size;
    using Ui::TextStyle;
    const Ui::Theme& t = Ui::CurrentTheme();
    Ui::Layout&      L = missionsLayout_;

    Obs::View view;
    view.snapshot = &snapshot_;
    view.layout = &layout_.byId;
    view.scannerKey = bindings_.Label(KEY_P);
    view.forPlayer = true;
    missionsTab_ = std::clamp(missionsTab_, 0, 1);
    const bool                    offers = missionsTab_ == 1;
    std::vector<MissionList::Row> rows =
        MissionList::Build(view, offers ? MissionList::Board::Offers : MissionList::Board::Active);
    const int taken = (int)snapshot_.missionActive.size();

    const bool guide = Goal::Shown(Ui::GoalSetting(), Ui::GoalLearned());
    const int  suggested = offers && guide ? MissionList::FirstDelivery(view) : 0;
    int        sel = -1;
    if (offers)
    {
        // Put a short trip first while learning, but follow a manual choice by
        // offer number even when another pilot takes the row just above it.
        for (auto it = rows.begin(); suggested && it != rows.end(); ++it)
            if (it->offerId == suggested)
            {
                std::rotate(rows.begin(), it, it + 1);
                break;
            }
        for (int i = 0; i < (int)rows.size(); i++)
            if (rows[i].offerId == missionOffer_)
                sel = i;
        if (sel < 0 && !rows.empty())
            sel = 0;
        missionOffer_ = sel < 0 ? 0 : rows[sel].offerId;
    }
    else if (!rows.empty())
        sel = activeMission_ = std::clamp(activeMission_, 0, (int)rows.size() - 1);

    const std::vector<std::string> tabs = {
        std::string(TextFormat("Active  %d / %d", taken, MissionSystem::MAX_ACTIVE)),
        std::string(TextFormat("Offers  %d", (int)snapshot_.missionOffers.size())),
    };

    Ui::TableSpec table;
    table.id = offers ? "offers" : "active";
    table.columns = { { "mission", Size::Grow(), Ui::Align::Start, false },
                      { offers ? "type" : "status", Size::Fixed(72.0f), Ui::Align::Start, false },
                      { "pay", Size::Fixed(62.0f), Ui::Align::End, false } };
    table.rows = (int)rows.size();
    if (offers)
        table.rowKey = [&](int row) { return (uint32_t)rows[row].offerId; };
    else
        table.rowKey = [&](int row) { return missionRevision_ * MissionSystem::MAX_ACTIVE + row; };
    table.empty = !offers                   ? "None taken: a station's board has work"
                  : snapshot_.player.docked ? "This station has no work on its board"
                                            : "The board is a station's: dock to see its work";
    table.cell = [&](int r, int c)
    {
        const MissionList::Row& row = rows[r];
        switch (c)
        {
            case 0: return Ui::Cell{ row.summary, row.ready ? t.colors.good : t.colors.text };
            case 1: return Ui::Cell{ row.status, row.ready ? t.colors.good : t.colors.dim };
            default: return Ui::Cell{ Credits(row.reward), t.colors.money };
        }
    };
    table.rowFill = [&](int r) { return r == sel ? t.colors.selected : Color{ 0, 0, 0, 0 }; };
    table.tooltip = [&](int r)
    { return rows[r].description.empty() ? rows[r].summary : rows[r].description; };

    // The main action stays in reach even with a long description. Use the
    // same station commands as Target, including the pilot's choice of drop.
    std::vector<Actions::Action> acts;
    int                          stationId = 0;
    std::string                  actionKey;
    bool                         fits = true;
    int                          primary = -1;
    auto                         prepare = [&]
    {
        if (sel < 0)
            return;
        const MissionList::Row& m = rows[sel];
        const auto& raw = (offers ? snapshot_.missionOffers : snapshot_.missionActive)[m.index];
        actionKey =
            (offers ? "offer/" : "active/") + std::to_string(raw.offerId) + "/" +
            std::to_string(m.handInId) + "/" +
            (offers ? "" : std::to_string(missionRevision_) + "/" + std::to_string(m.index));
        if (actionKey != missionDetails_)
        {
            L.ScrollToStart("details");
            missionDetails_ = actionKey;
        }
        fits = !offers || MissionList::ParcelFits(snapshot_.player, raw);
        Actions::MissionTarget target;
        target.index = offers ? m.offerId : m.index;
        target.offer = offers;
        target.ready = m.ready;
        target.docked = snapshot_.player.docked;
        target.active = taken;
        acts = Actions::ForMission(target);
        if (!acts.empty())
            primary = 0;

        if (!offers && m.handInHere && !snapshot_.player.docked)
        {
            const Entity* there = m.job ? FindEntityById(m.handInId) : StationById(m.handInId);
            if (!there)
                return;
            stationId = there->GetId();
            const auto from = playerShip_->GetPosition();
            const auto next =
                there == nearbyStation_ ? Actions::Verb::Dock
                : Vector2Distance(there->GetPosition(), from) > Actions::DOCK_WARP_DISTANCE
                    ? Actions::Verb::Warp
                    : Actions::Verb::Follow;
            const bool guiding = guide && m.kind == "delivery" && m.aboard;
            if (guiding && next == Actions::Verb::Follow && primary < 0)
            {
                // A fixed approach point goes stale as the station orbits.
                primary = (int)acts.size();
                acts.push_back(Actions::FollowToBerth(there->GetSize(), DockReach(*there)));
            }
            for (const auto& a : Actions::For(ActionTarget(*there), from))
            {
                if (a.verb != Actions::Verb::Select && a.verb != Actions::Verb::Approach &&
                    a.verb != Actions::Verb::Warp && a.verb != Actions::Verb::Dock)
                    continue;
                if (guiding && primary < 0 && a.verb == next)
                    primary = (int)acts.size();
                acts.push_back(a);
            }
        }
    };
    auto button = [&](int k)
    {
        const auto& a = acts[k];
        const bool  mission = a.verb == Actions::Verb::Accept || a.verb == Actions::Verb::HandIn;
        const std::string id = actionKey + (k == primary ? "/main/" : "/more/") +
                               std::to_string((int)a.verb) + "/" + std::to_string(k);
        const auto        role = k == primary ? Ui::ButtonRole::Primary : Ui::ButtonRole::Normal;
        const bool        enabled = !mission || (fits && !MissionPending());
        const auto        icon = a.verb == Actions::Verb::Warp     ? Ui::Icon::Warp
                                 : a.verb == Actions::Verb::Follow ? Ui::Icon::Follow
                                 : a.verb == Actions::Verb::Dock   ? Ui::Icon::Dock
                                                                   : Ui::Icon::Missions;
        const std::string label = mission && !fits ? "Not enough room"
                                  : mission ? a.label + "   " + Credits(rows[sel].reward) + " cr"
                                            : a.label;
        if (L.Button(id, label, role, enabled,
                     k == primary ? std::optional<Ui::Icon>(icon) : std::nullopt))
            Perform(a, mission ? 0 : stationId, { 0.0f, 0.0f });
    };

    // The selected job and secondary actions scroll independently of the list.
    auto details = [&]
    {
        if (sel < 0)
            return;
        const MissionList::Row& m = rows[sel];
        const bool  first = offers && suggested && m.offerId == suggested && Ui::GoalLearned() == 0;
        const auto& job = (offers ? snapshot_.missionOffers : snapshot_.missionActive)[m.index];
        const bool  parcel = m.kind == "delivery" && m.handInHere && job.targetCount > 0;
        L.Subject(parcel ? m.handInName : m.title, first     ? "First trip  /  Delivery"
                                                   : offers  ? "Mission offer"
                                                   : m.ready ? "Ready to hand in"
                                                             : "Active mission");
        if (parcel)
        {
            L.Field(!offers && m.aboard ? "Aboard" : "Parcel",
                    std::to_string(job.targetCount) + " " +
                        ResourceName(ResourceType::FromIndex(job.resource)),
                    t.colors.text);
            if (!fits)
                L.Text("Make room in your hold before accepting this delivery.",
                       TextStyle::Small().Tint(t.colors.warn).Wrap());
            else if (offers)
                L.Text("Accept loads the parcel. Dock at the destination and hand it in for pay.",
                       TextStyle::Body().Wrap());
            else if (!m.ready && guide && m.aboard)
                L.Text(snapshot_.player.docked
                           ? "Undock, then open Missions with " + bindings_.Label(KEY_J) +
                                 " for the flight controls."
                           : "Fly to the station. When in range, press " + bindings_.Label(KEY_E) +
                                 " to dock.",
                       TextStyle::Body().Wrap());
        }
        else
            L.Text(m.description, TextStyle::Body().Wrap());
        // Who gave it, in the instruments' colours: allegiance is the viewer's (#117).
        L.Field("Issuer", FactionName(m.faction), StandingColor(m.faction));
        L.Field("Reward", TextFormat("%.0f cr", m.reward), t.colors.money);
        if (m.marketValue > 0.0)
            L.Field("Market value", TextFormat("%.0f cr", m.marketValue), t.colors.dim);
        L.Field("Standing", TextFormat("%+.1f", m.rep), t.colors.text);
        if (!offers && !parcel)
        {
            L.Field("Progress", m.status, m.ready ? t.colors.good : t.colors.text);
            if (m.progress >= 0.0f)
                L.Bar(m.progress, m.ready ? t.colors.good : t.colors.accent);
        }
        if (m.job)
        {
            // A faction plan's job (#345): where the work is, how long it has, and no station
            // to go back to -- the faction pays by wire.
            L.Field("Where", m.where, t.colors.text);
            // A siege's job: the side it is for is the issuer's; this is the other (#407).
            if (m.siege)
                L.Field("Against", FactionName(m.against), StandingColor(m.against));
            // An escort's convoy, where it is now (#430), and whether the pilot has joined it.
            if (!m.convoy.empty())
                L.Field("Convoy", m.convoy, m.handInHere ? t.colors.accent : t.colors.text);
            if (m.kind == "escort" && !offers)
                L.Field("Joined", m.rode ? "yes" : "not yet",
                        m.rode ? t.colors.text : t.colors.dim);
            if (!m.due.empty())
                L.Field("Time", m.due, m.due == "overdue" ? t.colors.warn : t.colors.text);
            if (m.supply)
            {
                // Delivered by itself there (#429): beside the site, or docked in its system.
                L.Field("Deliver at",
                        (m.siteName.empty() ? std::string("the site") : m.siteName) + " (" +
                            m.where + ")",
                        t.colors.text);
                L.Text("Beside it, undocked, or docked at any station there: the goods go over "
                       "on arrival.",
                       TextStyle::Small().Tint(t.colors.dim).Wrap());
            }
            else
                L.Field("Hand in", "anywhere", t.colors.text);
        }
        else
        {
            // A market's contract (#343) is on the clock too, and may be for another system.
            if (!m.where.empty())
                L.Field("Where", m.where, t.colors.text);
            if (!m.due.empty())
                L.Field("Time", m.due, m.due == "overdue" ? t.colors.warn : t.colors.text);
            if (!parcel)
                L.Field("Hand in at", m.handInHere ? m.handInName : "another system",
                        m.handInHere ? t.colors.text : t.colors.dim);
        }
        // The destination is already the heading. Keep the warning if the
        // parcel has gone missing instead of repeating where to dock.
        if (!m.needs.empty() && !(parcel && m.aboard))
            L.Text("Needs: " + m.needs, TextStyle::Small().Tint(t.colors.dim).Wrap());

        if (offers && snapshot_.player.docked && taken >= MissionSystem::MAX_ACTIVE)
            L.Text("Hand in a mission before taking another.",
                   TextStyle::Small().Tint(t.colors.warn).Wrap());
        if ((int)acts.size() <= (primary >= 0 ? 1 : 0))
            return;
        L.Divider();
        int k = 0;
        while (k < (int)acts.size())
        {
            if (k == primary)
            {
                ++k;
                continue;
            }
            L.Row(Box().GrowX().Gap(t.metrics.rowGap),
                  [&]
                  {
                      button(k++);
                      if (k == primary)
                          ++k;
                      if (k < (int)acts.size())
                          button(k++);
                  });
        }
    };

    // Side by side once there is room for a list and a description that wraps sensibly.
    const bool wide = f.Area().width >= Ui::Px(600.0f);
    L.Begin(f);
    L.Column(
        Box().Grow().Gap(t.metrics.gap),
        [&]
        {
            L.Tabs("tabs", tabs, missionsTab_);
            auto list = [&]
            {
                const Ui::TableEvents ev = L.Table(table);
                if (ev.clicked >= 0)
                {
                    sel = ev.clicked;
                    if (offers)
                        missionOffer_ = rows[sel].offerId;
                    else
                        activeMission_ = sel;
                }
                prepare();
            };
            auto pane = [&](Box box)
            {
                L.Column(box.Gap(t.metrics.rowGap),
                         [&]
                         {
                             L.Scroll(Box().Id("details").Grow().Gap(t.metrics.rowGap), details);
                             if (primary >= 0)
                                 button(primary);
                         });
            };
            if (wide)
                L.Row(Box().Grow().Gap(t.metrics.padding),
                      [&]
                      {
                          L.Column(Box().Width(Size::Percent(0.5f)).Height(Size::Grow()), list);
                          pane(Box().Grow());
                      });
            else
            {
                // The list keeps a share of the height, so a long description scrolls
                // in its own pane rather than pushing the list away.
                const float share = !offers && rows.size() == 1 ? 0.24f : 0.35f;
                L.Column(Box().GrowX().Height(Size::Percent(share)), list);
                L.Divider();
                pane(Box().Grow());
            }
        });
    L.End();
    L.Draw();
}

// --- Radar ------------------------------------------------------------------------------

// The radar (#297): a free view of the system that does not follow the ship. A toolbar laid
// out like any window, and below it the scope, which takes whatever room the window has and
// is drawn by hand -- a picture, not a layout. In the scope: drag pans, the wheel zooms, a
// click selects, a right click opens the menu on a thing or on a point.
//
// An instrument, so allegiance is shown here, as this pilot sees it, in the theme's standing
// colours (#117); things nobody owns are told apart by shape rather than by colour.
void Game::DrawRadarContent(const Ui::Frame& f)
{
    if (!SystemViewReady())
        return;
    using Ui::Box;
    using Ui::Size;
    using Ui::TextStyle;
    const Ui::Theme& t = Ui::CurrentTheme();
    Ui::Layout&      L = radarLayout_;

    const Vector2 sp = snapshot_.player.pos;  // M4c: the radar reads the snapshot
    if (!radarInit_)                          // on first display, center on the player
    {
        radarCenter_ = sp;
        radarInit_ = true;
    }

    // Base scale -- from the system's extent (stable while panning), over the smaller side
    // of where the scope was last drawn.
    float maxR = 600.0f;
    for (const auto& e : snapshot_.entities)
        maxR = fmaxf(maxR, sqrtf(e.pos.x * e.pos.x + e.pos.y * e.pos.y));
    maxR *= 1.1f;
    auto scaleOf = [&](Rectangle r)
    { return r.width > 0.0f ? (fminf(r.width, r.height) / 2.0f) / maxR * radarZoom_ : 0.0f; };

    // Pick from the last picture the pilot actually saw. A hidden or tabbed-out
    // radar must not carry a press or a stale set of blips into its next showing.
    const bool previous = radarFrame_ + 1 == frameIndex_;
    if (!previous)
    {
        radarBlips_.clear();
        radarDragging_ = false;
    }
    radarFrame_ = frameIndex_;

    bool        centre = false, zoomIn = false, zoomOut = false;
    const float lastScale = scaleOf(radarScope_);
    L.Begin(f);
    L.Column(
        Box().Grow().Gap(t.metrics.rowGap),
        [&]
        {
            L.Row(Box().GrowX().Gap(t.metrics.rowGap).Align(Ui::Align::Start, Ui::Align::Center),
                  [&]
                  {
                      L.Column(Box().Width(Size::Fixed(56.0f)),
                               [&] { centre = L.Button("centre", "Ship"); });
                      L.Tooltip("centre", "Centre the radar on your ship");
                      L.Column(Box().Width(Size::Fixed(30.0f)),
                               [&] { zoomOut = L.Button("out", "-"); });
                      L.Column(Box().Width(Size::Fixed(30.0f)),
                               [&] { zoomIn = L.Button("in", "+"); });
                      L.Spacer();
                      // How far across the scope reaches, side to side.
                      if (lastScale > 0.0f)
                          L.Text(Ui::Distance(radarScope_.width / lastScale) +
                                     (f.Area().width < Ui::Px(225) ? "" : " across"),
                                 TextStyle::Small().Tint(t.colors.dim));
                  });
            L.Row(Box().Id("scope").Grow().Border(t.colors.border, t.metrics.border), [] {});
            if (const auto* e = SelectedContact())
            {
                const std::string id = "target/" + std::to_string(e->id);
                const std::string name = Overview::LabelOf(*e);
                const std::string range = "  " + Ui::Distance(Vector2Distance(e->pos, sp));
                auto              width = [&](std::string_view text)
                { return Ui::MeasureString(Ui::Face::Strong, L.U(t.fontSize.body), text).x; };
                const auto label =
                    Ui::Ellipsize(name, f.Area().width - L.U(46) - width(range), width);
                if (L.Button(id, label + range, Ui::ButtonRole::Normal, true, Ui::Icon::Target))
                    desk_.Reveal(WIN_TARGET);
                L.Tooltip(id, "Open Target for " + name);
            }
            else
                L.Row(Box()
                          .GrowX()
                          .Height(Size::Fixed(t.metrics.buttonHeight + t.metrics.padding))
                          .Align(Ui::Align::Center, Ui::Align::Center),
                      [&]
                      {
                          L.Text("Drag to pan  /  Wheel to zoom",
                                 TextStyle::Small().Tint(t.colors.dim));
                      });
        });
    L.End();
    const Rectangle r = L.BoxOf("scope");
    radarScope_ = r;
    L.Draw();
    if (r.width <= 0.0f || r.height <= 0.0f)
        return;

    if (centre)
        radarCenter_ = sp;
    if (zoomIn || zoomOut)
        radarZoom_ = Clamp(radarZoom_ * (zoomIn ? 1.25f : 0.8f), 0.25f, 12.0f);

    const Vector2 c{ r.x + r.width / 2.0f, r.y + r.height / 2.0f };
    const float   scale = scaleOf(r);
    auto          toRadar = [&](Vector2 w) -> Vector2
    { return { c.x + (w.x - radarCenter_.x) * scale, c.y + (w.y - radarCenter_.y) * scale }; };
    auto toWorld = [&](Vector2 s) -> Vector2
    { return { radarCenter_.x + (s.x - c.x) / scale, radarCenter_.y + (s.y - c.y) / scale }; };

    // Over it only when the radar's window owns the mouse (#297).
    const Vector2 m = f.Mouse();
    const bool    over = f.Hovered(r);
    const float   pick = Ui::Px(7.0f);

    if (over)
    {
        const float wheel = f.Wheel();
        if (wheel != 0.0f)
            radarZoom_ = Clamp(radarZoom_ * (1.0f + wheel * 0.12f), 0.25f, 12.0f);
    }
    if (previous && over && f.Pressed(MOUSE_BUTTON_LEFT))
    {
        radarPressId_ = Sensor::PickBlip(radarBlips_, m, pick);
        radarDragging_ = true;
        radarDragMoved_ = false;
        radarDragLast_ = m;
        radarPressPos_ = m;
    }
    if (radarDragging_)
    {
        // A press keeps the window the mouse's owner until it is let go (#297).
        if (fabsf(m.x - radarPressPos_.x) + fabsf(m.y - radarPressPos_.y) > Ui::Px(4.0f))
            radarDragMoved_ = true;
        if (f.Down(MOUSE_BUTTON_LEFT))
        {
            radarCenter_.x -= (m.x - radarDragLast_.x) / scale;
            radarCenter_.y -= (m.y - radarDragLast_.y) / scale;
            radarDragLast_ = m;
        }
        else
        {
            radarDragging_ = false;
            if (!radarDragMoved_)
            {
                if (Entity* hit = FindEntityById(radarPressId_))
                {
                    selected_ = hit;
                    ShowSelection();
                }
                else if (radarPressId_ == 0)
                    selected_ = nullptr;
            }
        }
    }
    if (previous && over && f.Pressed(MOUSE_BUTTON_RIGHT))
    {
        const int id = Sensor::PickBlip(radarBlips_, m, pick);
        if (Entity* hit = FindEntityById(id))
            OpenContextMenu(hit);
        else if (id == 0)
            OpenContextMenuAt(toWorld(m));
    }

    const Sensor::Standing standing = ViewerStanding();
    const float            u = Ui::Scale();  // the blips follow the interface's scale
    const int              selId = selected_ != nullptr ? selected_->GetId() : 0;
    radarBlips_.clear();
    BeginScissorMode((int)r.x, (int)r.y, (int)r.width, (int)r.height);
    for (const auto& e : snapshot_.entities)
    {
        const Vector2 p = toRadar(e.pos);
        if (!CheckCollisionPointRec(p, r))
            continue;
        radarBlips_.emplace_back(e.id, p);
        const Sensor::Allegiance a = Sensor::Classify(e, standing);
        Color                    col = Sensor::ColorOf(a);
        switch (e.kind)
        {
            // Unowned: one colour, told apart by shape -- none of them a standing's shape.
            case Proto::EntityKind::Star: DrawCircleV(p, 4.5f * u, col); break;
            case Proto::EntityKind::Planet:
                DrawCircleLinesV(p, 4.0f * u, col);
                DrawCircleV(p, 1.5f * u, col);
                break;
            case Proto::EntityKind::Field:  // a scatter of rocks, not a hostile's triangle
                DrawCircleV({ p.x - 2.5f * u, p.y + 1.5f * u }, 1.3f * u, col);
                DrawCircleV({ p.x + 2.5f * u, p.y + 1.5f * u }, 1.3f * u, col);
                DrawCircleV({ p.x, p.y - 2.5f * u }, 1.3f * u, col);
                break;
            case Proto::EntityKind::Nebula: DrawCircleLinesV(p, 6.0f * u, Fade(col, 0.5f)); break;
            case Proto::EntityKind::Derelict:
                DrawLineEx({ p.x - 3 * u, p.y - 3 * u }, { p.x + 3 * u, p.y + 3 * u }, u, col);
                DrawLineEx({ p.x - 3 * u, p.y + 3 * u }, { p.x + 3 * u, p.y - 3 * u }, u, col);
                break;
            case Proto::EntityKind::Gate: DrawPolyLinesEx(p, 4, 4.5f * u, 0.0f, u, col); break;
            // Someone's: the colour is their side, as this pilot sees it, and a hostile one
            // carries the hostile triangle above it, so the colour is never the only sign.
            case Proto::EntityKind::Station:
                DrawRectangleV({ p.x - 3.0f * u, p.y - 3.0f * u }, { 6.0f * u, 6.0f * u }, col);
                if (a == Sensor::Allegiance::Hostile)
                    Ui::DrawMark({ p.x, p.y - 7.5f * u }, 2.6f * u, Ui::Mark::Triangle, col);
                break;
            // Yours or someone else's -- the one allegiance a structure has yet (#39). Yours
            // has a dot in it.
            case Proto::EntityKind::Structure:
            {
                const auto l = layout_.byId.find(e.id);
                const bool mine = l != layout_.byId.end() && OursOwner(l->second.owner);
                col = mine ? t.standing.own : t.standing.neutral;
                DrawRectangleLinesEx({ p.x - 3.0f * u, p.y - 3.0f * u, 6.0f * u, 6.0f * u }, u,
                                     col);
                if (mine)
                    DrawCircleV(p, 1.2f * u, col);
                break;
            }
            // Ships: a shape per standing (#362), the same as the overview's chips.
            default: Ui::DrawMark(p, 3.6f * u, StandingMark(a), col); break;
        }
        // The convoy an escort job has this pilot fly with (#430): a ring round each of its
        // ships, doubled round the hauler -- a shape, so it is not colour alone (#362).
        const Obs::ConvoyPart part = Obs::ConvoyPartOf(snapshot_, e.id);
        if (part != Obs::ConvoyPart::None)
        {
            DrawCircleLinesV(p, 5.5f * u, t.colors.accent);
            if (part == Obs::ConvoyPart::Hauler)
                DrawCircleLinesV(p, 9.0f * u, t.colors.accent);
        }
        if (e.id != 0 && e.id == selId)
            DrawCircleLinesV(p, 7.0f * u, t.colors.text);
    }

    // The player's own ship.
    const Vector2 pp = toRadar(sp);
    if (CheckCollisionPointRec(pp, r))
        Ui::DrawMark(pp, 5.5f * u, StandingMark(Sensor::Allegiance::Own), t.standing.own);

    EndScissorMode();
    const int hoverId =
        over && !(radarDragging_ && radarDragMoved_) ? Sensor::PickBlip(radarBlips_, m, pick) : 0;

    // The blip under the cursor, by name, distance and standing (#362): a reading a pilot
    // can get without selecting it, and the standing in words as well as colour and shape.
    if (hoverId != 0)
        for (const auto& e : snapshot_.entities)
            if (e.id == hoverId)
            {
                const Sensor::Allegiance a = Sensor::Classify(e, standing);
                std::string              label =
                    Overview::LabelOf(e) + "  " + Ui::Distance(Vector2Distance(e.pos, sp));
                if (a != Sensor::Allegiance::Unowned)
                    label += std::string("  ") + Sensor::Word(a);
                switch (Obs::ConvoyPartOf(snapshot_, e.id))
                {
                    case Obs::ConvoyPart::Hauler: label += "  your convoy"; break;
                    case Obs::ConvoyPart::Escort: label += "  convoy escort"; break;
                    case Obs::ConvoyPart::None: break;
                }
                Ui::PostTooltip(label, m);
                break;
            }
}

// --- Settings ---------------------------------------------------------------------------

float Game::AutoUiScale() const
{
    return Ui::AutoUserScale(GetMonitorHeight(GetCurrentMonitor()), Ui::DisplayScale());
}

// `s` <= 0: back to what this screen suggests, and nothing kept in the file.
void Game::ApplyUiScale(float s)
{
    Ui::OverrideDisplayScale(0.0f);  // a --uiscale run is over
    uiScaleLocked_ = false;
    if (s > 0.0f)
        Ui::ChooseUserScale(s);
    else
        Ui::UseAutoUserScale(AutoUiScale());
    SaveSettings();
}

void Game::SetLowGraphics(bool low)
{
    Ui::SetLowGraphicsSetting(low);
    SaveSettings();
}

bool Game::SaveSettings() const
{
    if (!uiSettingsWritable_)
        return false;
    if (Ui::SaveUiSettings(uiSettingsPath_))
        return true;
    TraceLog(LOG_WARNING, "UI settings: cannot write %s", uiSettingsPath_.c_str());
    return false;
}

void Game::DrawKeyPrompt(Ui::Layout& L)
{
    using Ui::Box;
    using Ui::TextStyle;
    const auto& t = Ui::CurrentTheme();
    const bool  restore = restoreKeys_;
    L.Scroll(Box().Id("bindingPrompt").Grow().Gap(t.metrics.gap),
             [&]
             {
                 L.Text(restore ? "Restore default keys?" : bindings_.Action(bindingEdit_),
                        TextStyle::Title().Wrap());
                 if (!bindingError_.empty())
                     L.Text(bindingError_, TextStyle::Body().Tint(t.colors.warn).Wrap());
                 if (restore)
                 {
                     L.Text("Remove all custom keys on this computer. Window positions and other "
                            "settings stay the same.",
                            TextStyle::Body().Wrap());
                     return;
                 }
                 L.Text("Current key   " + bindings_.Label(bindingEdit_), TextStyle::Body().Wrap());
                 L.Text("Press a new key or Esc to cancel.",
                        TextStyle::Strong().Tint(t.colors.accent).Wrap());
                 if (bindingEdit_ == KEY_TAB || bindingEdit_ == KEY_L || bindingEdit_ == KEY_F)
                     L.Text("The Shift command follows this key.", TextStyle::Body().Wrap());
                 L.Text("Use A to Z, 0 to 9, Tab, Space, F2 to F8, comma, period, minus, equals or "
                        "keypad plus.",
                        TextStyle::Small().Tint(t.colors.dim).Wrap());
                 L.Text("Arrows, Enter, Esc and system shortcuts are reserved.",
                        TextStyle::Small().Tint(t.colors.dim).Wrap());
             });
    L.Row(Box().GrowX().Gap(t.metrics.gap),
          [&]
          {
              if (L.Button("cancelKeys", "Cancel"))
                  CancelKeyEdit();
              if (restore && L.Button("confirmKeys", "Restore", Ui::ButtonRole::Primary))
                  ApplyBindings({});
          });
}

void Game::DrawKeySettings(Ui::Layout& L)
{
    using Ui::Box;
    using Ui::TextStyle;
    const auto& t = Ui::CurrentTheme();
    const float width = L.Area().width / L.ScaleFactor();
    const bool  shortStack = L.Area().height / L.ScaleFactor() < 5 * t.metrics.buttonHeight;
    const bool  compact = L.Area().height / L.ScaleFactor() < 10 * t.metrics.buttonHeight;
    if (EditingKey())
    {
        DrawKeyPrompt(L);
        return;
    }
    std::vector<std::string> tabs{ "General", "Flight", "Combat" };
    if (L.TabsWidth(tabs) > width)
        tabs = { "Main", "Fly", "Fight" };
    if (!shortStack)
        L.Tabs("keySections", tabs, keyPage_);
    const float keys = std::min(104.0f, (width - L.ScrollGutter()) * 0.4f);
    auto        section = [&](const char* title)
    {
        L.Text(title, TextStyle::Caption().Wrap());
        L.Divider();
    };
    auto row = [&](const std::string& name, const std::string& action, int original = KEY_NULL)
    {
        L.Row(Box().GrowX().Gap(t.metrics.gap).Align(Ui::Align::Start, Ui::Align::Center),
              [&]
              {
                  L.Column(Box().Width(Ui::Size::Fixed(keys)),
                           [&]
                           {
                               if (original == KEY_NULL)
                                   L.Text(name, TextStyle::Strong().Wrap());
                               else if (L.Button("assign" + std::to_string(original), name,
                                                 bindings_.Key(original) != original,
                                                 uiSettingsWritable_))
                               {
                                   L.ScrollToStart("bindingPrompt");
                                   bindingEdit_ = original;
                               }
                           });
                  L.Column(Box().GrowX(), [&] { L.Text(action, TextStyle::Body().Wrap()); });
              });
    };
    const auto bind = [&](int original, const std::string& action)
    { row(bindings_.Label(original), action, original); };
    auto defaults = [&]
    {
        // A second click in the same position should cancel, even inside a short stack.
        L.Row(Box().GrowX().Gap(t.metrics.gap),
              [&]
              {
                  if (L.Button("restoreKeys", width < 220 ? "Defaults" : "Default keys", false,
                               uiSettingsWritable_ && bindings_.HasOverrides()))
                  {
                      L.ScrollToStart("bindingPrompt");
                      restoreKeys_ = true;
                  }
                  L.Spacer();
              });
    };
    L.Scroll(Box().Id("commands", keyPage_).Grow().Gap(t.metrics.gap),
             [&]
             {
                 if (shortStack)
                     L.Tabs("keySections", tabs, keyPage_);
                 if (!uiSettingsWritable_)
                     L.Text("This settings file is read-only. Keys cannot be changed.",
                            TextStyle::Small().Tint(t.colors.warn).Wrap());
                 else if (!compact)
                     L.Text("Select a key to change it on this computer.",
                            TextStyle::Small().Tint(t.colors.dim).Wrap());
                 if (keyPage_ == 0)
                 {
                     if (!compact)
                         section("In flight and at a station");
                     row("Enter", "Open chat or send a message");
                     bind(KEY_I, "Cargo and storage");
                     bind(KEY_J, "Missions");
                     bind(KEY_G, "Open or close the galaxy map");
                     bind(KEY_N, "Name a selected system on the map when allowed");
                     row("Esc", "Cancel an edit or drag, or close the top window");
                     L.Text("Typing in a field pauses flight shortcuts.",
                            TextStyle::Small().Tint(t.colors.dim).Wrap());
                     section("Windows and cargo");
                     row("Drag title", "Move a window or drop it on a title to stack tabs");
                     row("Shift + drag", "Move a window on its own or move a whole cargo stack");
                     section("Display");
                     row("F9", "Frame times");
                     row("F10", "Screen treatment");
                     row("F11", "Borderless fullscreen");
                 }
                 else if (keyPage_ == 1)
                 {
                     if (!compact)
                         section("Flying");
                     bind(KEY_W, "Thrust (also Up)");
                     bind(KEY_S, "Brake (also Down)");
                     bind(KEY_A, "Turn left (also Left)");
                     bind(KEY_D, "Turn right (also Right)");
                     bind(KEY_E, "Dock within reach of a station");
                     bind(KEY_X, "Toggle the stabiliser");
                     bind(KEY_M, "Toggle the mining laser");
                     section("View and navigation");
                     row("Left click", "Select an object");
                     row("Right click", "Show available actions");
                     row("Middle drag", "Look around");
                     row("Wheel", "Zoom over space");
                     bind(KEY_C, "Return the camera to your ship");
                     bind(KEY_O, "Overview");
                     bind(KEY_R, "Radar");
                     bind(KEY_P, "Scanner");
                     bind(KEY_V, "Switch between sensors and flight");
                 }
                 else
                 {
                     if (!compact)
                         section("Targets in flight");
                     bind(KEY_TAB, "Select the next ship, hostiles first");
                     row("Shift + " + bindings_.Label(KEY_TAB), "Select the previous ship");
                     bind(KEY_T, "Show or hide Target, or leave sensors for Target");
                     bind(KEY_L, "Lock the selection or make its lock active");
                     row("Shift + " + bindings_.Label(KEY_L),
                         "Release the selected or active lock");
                     section("Guns and modules");
                     bind(KEY_F, "Toggle guns on the active lock");
                     row("Shift + " + bindings_.Label(KEY_F),
                         "Stop all guns after their current cycles");
                     bind(KEY_SPACE, "Hold to fire weapon group 1");
                     for (int i = 0; i < 8; ++i)
                         bind(KEY_ONE + i, "Toggle module " + std::to_string(i + 1));
                 }
                 if (shortStack)
                     defaults();
             });
    if (!shortStack)
        defaults();
}

// The tabs are local to this window. A scale, theme or key reference belongs to the machine,
// safety to the account on the server, and the window placement to the local pilot profile.
void Game::DrawSettingsContent(const Ui::Frame& f)
{
    using Ui::Box;
    using Ui::TextStyle;
    const auto& t = Ui::CurrentTheme();
    Ui::Layout& L = settingsLayout_;
    L.Begin(f);
    std::vector<std::string> tabs{ "Display", "Interface", "Pilot", "Keys" };
    const float              width = f.Area().width / L.ScaleFactor();
    if (L.TabsWidth(tabs) > width)
        tabs = { "Screen", "UI", "Pilot", "Keys" };
    const bool shortStack = f.Area().height / L.ScaleFactor() < 5 * t.metrics.buttonHeight;
    L.Column(
        Box().Grow().Gap(shortStack ? t.metrics.rowGap : t.metrics.gap),
        [&]
        {
            if (L.TabsWidth(tabs) > width)
            {
                // A tab dropped onto a small radar can be narrower than our own minimum.
                L.Row(Box().GrowX().Gap(t.metrics.rowGap),
                      [&]
                      {
                          for (int i = 0; i < 4; ++i)
                              if (L.Button("page" + std::to_string(i), i ? tabs[i] : "View",
                                           settingsTab_ == i) &&
                                  settingsTab_ != i)
                              {
                                  settingsTab_ = i;
                                  reviewLayout_ = false;
                              }
                      });
            }
            else if (L.Tabs("tabs", tabs, settingsTab_))
                reviewLayout_ = false;
            if (settingsTab_ != 3 && EditingKey())
                CancelKeyEdit();
            if (settingsTab_ == 3)
                DrawKeySettings(L);
            else if (settingsTab_ == 2)
                DrawPilotSettings(L);
            else
                L.Scroll(
                    Box().Grow().Id(settingsTab_ == 0 ? "display" : "interface").Gap(t.metrics.gap),
                    [&]
                    {
                        if (settingsTab_ == 0)
                            DrawDisplaySettings(f, L);
                        else
                            DrawInterfaceSettings(f, L);
                    });

            if (!shortStack && (settingsTab_ != 3 ||
                                f.Area().height / L.ScaleFactor() >= 10 * t.metrics.buttonHeight))
                L.Text(std::string(Version::NAME) + "  (" + Version::NUMBER + ")",
                       TextStyle::Small().Tint(t.colors.dim));
        });
    L.End();
    L.Draw();
}

void Game::DrawDisplaySettings(const Ui::Frame& f, Ui::Layout& L)
{
    using Ui::Box;
    using Ui::TextStyle;
    const auto& t = Ui::CurrentTheme();
    const float width = L.Area().width / L.ScaleFactor() - L.ScrollGutter();
    const bool  wide = width >= 440.0f;
    auto        hint = [&](const std::string& text, Color c)
    { L.Text(text, TextStyle::Small().Tint(c).Wrap()); };
    auto form = [&](const char* title, auto controls)
    {
        if (width >= 300.0f)
            L.FormRow(title, controls);
        else
        {
            L.Text(title, TextStyle::Label().Wrap());
            L.Row(Box().GrowX().Gap(t.metrics.rowGap).Align(Ui::Align::Start, Ui::Align::Center),
                  controls);
        }
    };
    L.Text("Window size", TextStyle::Caption());
    struct Res
    {
        int w, h;
    };
    static const Res modes[] = { { 1280, 720 }, { 1600, 900 }, { 1920, 1080 } };
    Box              group = Box().GrowX().Gap(t.metrics.rowGap);
    if (width < 300.0f)
        group.Column();
    L.Open(group);
    for (int i = 0; i < 3; i++)
    {
        const Res& r = modes[i];
        const bool current = screenWidth_ == r.w && screenHeight_ == r.h;
        if (L.Button("res" + std::to_string(i), TextFormat("%d x %d", r.w, r.h), current))
            ApplyResolution(r.w, r.h);
    }
    L.Close();
    const bool fs = IsWindowState(FLAG_BORDERLESS_WINDOWED_MODE);
    form("Fullscreen",
         [&]
         {
             if (L.Button("fullscreen", fs ? "On" : "Off", fs))
                 ToggleBorderlessWindowed();
         });
    L.Tooltip("fullscreen", "Borderless, the size of the monitor (F11)");

    L.Divider();
    L.Text("Graphics", TextStyle::Caption());
    const bool low = Ui::LowGraphicsSetting();
    form("Low graphics",
         [&]
         {
             if (L.Button("lowGraphics", low ? "On" : "Off", low))
                 SetLowGraphics(!low);
         });
    L.Tooltip("lowGraphics", "Use 2D and skip screen effects on a slower GPU.");
    if (low)
    {
        hint("Stations and structures use 2D. Screen effects and blur are off. "
             "Paint is capped at 0.5 MP. Turn off Low graphics to restore "
             "your settings.",
             t.colors.dim);
    }
    else
    {
        const bool on = treatment_.Config().enabled;
        form("Screen treatment",
             [&]
             {
                 if (L.Button("treat", on ? "On" : "Off", on))
                 {
                     treatment_.Config().enabled = !on;
                     SaveTreatment();
                 }
                 if (L.Button("tune", "Tune...", desk_.IsOpen(WIN_LOOK)))
                     desk_.Toggle(WIN_LOOK);
             });
        L.Tooltip("tune", "Every pass of the treatment, one by one (F10)");
        if (!treatment_.Available())
            hint("This machine compiled none of its shaders: the picture is drawn "
                 "without it.",
                 t.colors.warn);

        L.Divider();
        L.Text("Detail", TextStyle::Caption());
        // How large a planet or a station may be painted at full detail (#553).
        // Presets and the two values; kept on this machine, never sent.
        struct Preset
        {
            const char* name;
            float       mp;
        };
        static const Preset    presets[] = { { "Laptop", 0.5f },
                                             { "Desktop", 1.0f },
                                             { "High", 2.0f } };
        const GraphicsSettings graphics = CurrentGraphics(treatment_.Config());
        if (!budgetDragging_)
        {
            paintDraft_ = graphics.paintBudget;
            builtDraft_ = graphics.builtBudget;
        }
        form("Paint quality",
             [&]
             {
                 // Four in a line when there is room, two by two otherwise.
                 struct Choice
                 {
                     std::string id, label;
                     bool        on;
                     float       mp;  // 0: the look's own
                 };
                 std::vector<Choice> choices;
                 for (int i = 0; i < 3; i++)
                     choices.push_back(
                         { "paintPreset" + std::to_string(i), presets[i].name,
                           Ui::PaintBudgetSetting() > 0.0f &&
                               std::fabs(graphics.paintBudget - presets[i].mp) < 0.001f &&
                               std::fabs(graphics.builtBudget - presets[i].mp) < 0.001f,
                           presets[i].mp });
                 choices.push_back(
                     { "paintDefault", "Default",
                       Ui::PaintBudgetSetting() <= 0.0f && Ui::BuiltBudgetSetting() <= 0.0f,
                       0.0f });
                 const size_t perRow = wide ? 4 : 2;
                 L.Column(Box().GrowX().Gap(t.metrics.rowGap),
                          [&]
                          {
                              for (size_t r = 0; r < choices.size(); r += perRow)
                                  L.Row(Box().GrowX().Gap(t.metrics.rowGap),
                                        [&]
                                        {
                                            for (size_t i = r;
                                                 i < std::min(r + perRow, choices.size()); i++)
                                            {
                                                const Choice& c = choices[i];
                                                if (!L.Button(c.id, c.label, c.on))
                                                    continue;
                                                Ui::SetPaintBudgetSetting(c.mp);
                                                Ui::SetBuiltBudgetSetting(c.mp);
                                                SaveSettings();
                                            }
                                        });
                          });
             });
        L.Tooltip("paintDefault", "What the game ships with (look.json)");
        form("Planets and stars",
             [&]
             {
                 if (L.Slider("paintBudget", paintDraft_, Ui::MIN_PAINT_BUDGET,
                              Ui::MAX_PAINT_BUDGET, true))
                 {
                     budgetDragging_ = true;
                     Ui::SetPaintBudgetSetting(paintDraft_);
                 }
                 L.Text(TextFormat("%.2f MP", paintDraft_), TextStyle::Body());
             });
        form("Stations and ships",
             [&]
             {
                 if (L.Slider("builtBudget", builtDraft_, Ui::MIN_PAINT_BUDGET,
                              Ui::MAX_PAINT_BUDGET, true))
                 {
                     budgetDragging_ = true;
                     Ui::SetBuiltBudgetSetting(builtDraft_);
                 }
                 L.Text(TextFormat("%.2f MP", builtDraft_), TextStyle::Body());
             });
        if (budgetDragging_ && !f.Down(MOUSE_BUTTON_LEFT))
        {
            budgetDragging_ = false;
            SaveSettings();
        }
        hint("Detail limits in megapixels. Higher values look sharper up close and use more GPU "
             "time.",
             t.colors.dim);

        // How stations and structures are drawn (#618): flat as ever, or as lit
        // solids with more and more of the light worked out. This machine's.
        {
            const int shown = shapeBackend_.BuiltLookNow();
            form("Built objects",
                 [&]
                 {
                     L.Column(Box().GrowX().Gap(t.metrics.rowGap),
                              [&]
                              {
                                  const size_t perRow = wide ? 3 : 2;
                                  // The five looks, then the look's own.
                                  for (int r = 0; r <= Render::BuiltLook::COUNT; r += (int)perRow)
                                      L.Row(Box().GrowX().Gap(t.metrics.rowGap),
                                            [&]
                                            {
                                                for (int i = r;
                                                     i < std::min(r + (int)perRow,
                                                                  Render::BuiltLook::COUNT + 1);
                                                     i++)
                                                {
                                                    const bool own = i == Render::BuiltLook::COUNT;
                                                    const bool on =
                                                        own ? Ui::BuiltLookSetting() < 0
                                                            : Ui::BuiltLookSetting() == i;
                                                    if (!L.Button("builtLook" + std::to_string(i),
                                                                  own ? "Default"
                                                                      : Render::BuiltLook::Name(i),
                                                                  on))
                                                        continue;
                                                    Ui::SetBuiltLookSetting(own ? -1 : i);
                                                    SaveSettings();
                                                }
                                            });
                              });
                 });
            L.Tooltip("builtLook5", "What the game ships with (look.json): shadows");
            if (!shapeBackend_.Built3DProblem().empty())
                hint("This machine could not make solids: built objects are "
                     "drawn flat.",
                     t.colors.warn);
            else if (shapeBackend_.BuiltLookReduced())
                hint(TextFormat("Frames were slow with stations in view: drawn as "
                                "%s for now. Choose a look again to retry.",
                                Render::BuiltLook::Name(shown)),
                     t.colors.warn);
            else
                hint("Lighting steps down automatically if frames slow down near stations.",
                     t.colors.dim);
        }
    }
    L.Divider();
    const bool share = Ui::SharePerfSetting();
    form("Share performance data",
         [&]
         {
             if (L.Button("shareperf", share ? "On" : "Off", share))
             {
                 Ui::SetSharePerfSetting(!share);
                 SaveSettings();
             }
         });
    hint("When enabled, this client sends your GPU, driver, window size, graphics settings and "
         "frame times to this server every few minutes.",
         t.colors.dim);
}

void Game::DrawInterfaceSettings(const Ui::Frame& f, Ui::Layout& L)
{
    using Ui::Box;
    using Ui::TextStyle;
    const auto& t = Ui::CurrentTheme();
    const float width = L.Area().width / L.ScaleFactor() - L.ScrollGutter();
    auto        hint = [&](const std::string& text)
    { L.Text(text, TextStyle::Small().Tint(t.colors.dim).Wrap()); };

    // Apply the slider only on release. Changing scale mid-drag moves its track.
    if (!scaleDragging_)
        scaleDraft_ = Ui::UserScale();
    L.Text("Interface scale", TextStyle::Caption());
    L.Row(Box().GrowX().Gap(t.metrics.gap).Align(Ui::Align::Start, Ui::Align::Center),
          [&]
          {
              if (L.Slider("scale", scaleDraft_, Ui::MIN_USER_SCALE, Ui::MAX_USER_SCALE))
                  scaleDragging_ = true;
              L.Text(TextFormat("%.0f%%", scaleDraft_ * 100.0f), TextStyle::Body());
          });
    if (scaleDragging_ && !f.Down(MOUSE_BUTTON_LEFT))
    {
        scaleDragging_ = false;
        ApplyUiScale(std::round(scaleDraft_ * 20.0f) / 20.0f);
    }

    static const float scales[] = { 1.0f, 1.25f, 1.5f, 2.0f };
    const int          across = width >= 265.0f ? 4 : 2;
    for (int first = 0; first < 4; first += across)
        L.Row(Box().GrowX().Gap(t.metrics.rowGap),
              [&]
              {
                  for (int i = first; i < first + across; ++i)
                  {
                      const bool current = !uiScaleLocked_ && Ui::UserScaleChosen() &&
                                           fabsf(Ui::UserScale() - scales[i]) < 0.01f;
                      if (L.Button("scale" + std::to_string(i),
                                   TextFormat("%.0f%%", scales[i] * 100.0f), current))
                          ApplyUiScale(scales[i]);
                  }
              });
    const bool automatic = !Ui::UserScaleChosen() && !uiScaleLocked_;
    if (L.Button("scaleauto", TextFormat("Automatic  %.0f%%", AutoUiScale() * 100.0f), automatic))
        ApplyUiScale(0.0f);
    if (uiScaleLocked_)
        hint("Scale was set for this run. Choose one here to save it.");
    L.Tooltip("scaleauto", TextFormat("Use the screen size and DPI. Display scale is %.0f%%.",
                                      Ui::DisplayScale() * 100));
    L.Divider();

    L.Text("Theme", TextStyle::Caption());
    const size_t columns = width >= 280.0f ? 2 : 1;
    for (size_t first = 0; first < themes_.size(); first += columns)
        L.Row(Box().GrowX().Gap(t.metrics.rowGap),
              [&]
              {
                  for (size_t i = first; i < std::min(first + columns, themes_.size()); ++i)
                  {
                      const std::string id = "theme" + std::to_string(i);
                      if (L.Button(id, themes_[i].name, themes_[i].id == t.id))
                          themeToUse_ = themes_[i].id;
                      L.Tooltip(id, themes_[i].name);
                  }
              });
    const bool blurOn = Ui::BlurSetting();
    L.FormRow("Blur behind windows",
              [&]
              {
                  if (Ui::LowGraphicsSetting())
                      L.Text("Off in Low graphics", TextStyle::Small().Wrap());
                  else if (L.Button("blur", blurOn ? "On" : "Off", blurOn))
                  {
                      Ui::SetBlurSetting(!blurOn);
                      SaveSettings();
                  }
              });
    if (!Ui::LowGraphicsSetting())
        hint(t.style.blurs ? "Turn off background blur to reduce GPU load."
                           : "Only themes such as Glass HUD use this setting.");
    L.Divider();
    L.Text("Flight aids", TextStyle::Caption());
    const bool brackets = Ui::BracketSetting();
    L.FormRow("Brackets in space",
              [&]
              {
                  if (L.Button("brackets", brackets ? "On" : "Off", brackets))
                  {
                      Ui::SetBracketSetting(!brackets);
                      SaveSettings();
                  }
              });
    hint("Mark your ship and show other ships' standings in space.");
    const bool palette = Ui::ColourBlindSetting();
    L.FormRow("Colour-blind palette",
              [&]
              {
                  if (L.Button("cblind", palette ? "On" : "Off", palette))
                  {
                      Ui::SetColourBlindSetting(!palette);
                      SaveSettings();
                  }
              });
    hint("Use orange and blue for standings on radar, Overview and brackets.");
    const bool next = Ui::GoalSetting() && Ui::GoalLearned() < Goal::LEARNED_AFTER;
    L.FormRow("What to do next",
              [&]
              {
                  if (L.Button("goal", next ? "On" : "Off", next))
                  {
                      Ui::SetGoalSetting(!next);
                      if (!next)
                          Ui::SetGoalLearned(0);
                      SaveSettings();
                  }
              });
    hint("Show a hint until you finish a few missions. Turn it back on to restart the guide.");
}

void Game::DrawPilotSettings(Ui::Layout& L)
{
    using Ui::Box;
    using Ui::TextStyle;
    const auto& t = Ui::CurrentTheme();
    const float room = L.Area().width / L.ScaleFactor() - L.ScrollGutter();

    // The review occupies the same page. Its two commands always stay reachable.
    L.Scroll(
        Box().Id(reviewLayout_ ? "resetReview" : "pilot").Grow().Gap(t.metrics.gap),
        [&]
        {
            if (reviewLayout_)
            {
                L.Text("Reset window layout?", TextStyle::Title().Tint(t.colors.warn).Wrap());
                L.Text(L.BreakLongWords("For " + pilotName_ + " on this server.", TextStyle::Body(),
                                        room),
                       TextStyle::Body().Wrap());
                L.Divider();
                L.Text("Restore default positions, sizes and tabs. This removes your groups and "
                       "pins and expands collapsed windows.",
                       TextStyle::Body().Wrap());
                L.Text("Your theme, scale, safety and other pilots' layouts stay the same.",
                       TextStyle::Small().Tint(t.colors.dim).Wrap());
                return;
            }

            L.Text(L.BreakLongWords(pilotName_, TextStyle::Title(), room),
                   TextStyle::Title().Wrap());
            L.Text("Safety on this server", TextStyle::Caption());
            L.Row(Box().GrowX().Gap(t.metrics.rowGap),
                  [&]
                  {
                      static const char* names[] = { "Green", "Yellow", "Red" };
                      for (int i = 0; i < 3; i++)
                          if (L.Button("safety" + std::to_string(i), names[i],
                                       snapshot_.player.safety == i))
                              SendAction(Proto::Act::SetSafety{ i });
                  });
            L.Text(snapshot_.player.safety == 0
                       ? "Blocks criminal actions such as locking a lawful ship in protected space."
                   : snapshot_.player.safety == 1
                       ? "Asks before a criminal action. Repeat the action on the same target "
                         "before the warning expires."
                       : "Allows criminal actions without confirmation. Police can respond and you "
                         "can be flagged.",
                   TextStyle::Body()
                       .Tint(snapshot_.player.safety == 2 ? t.colors.warn : t.colors.text)
                       .Wrap());
            L.Divider();
            L.Text("Window layout", TextStyle::Caption());
            L.Text("Drag a title to move its window. Drop it on another title to stack tabs. Use "
                   "the pin to keep it in place.",
                   TextStyle::Body().Wrap());
            L.Text("This computer remembers your layout for this pilot and server.",
                   TextStyle::Small().Tint(t.colors.dim).Wrap());
        });
    if (L.Area().height / L.ScaleFactor() >= 5 * t.metrics.buttonHeight)
        L.Divider();
    const bool review = reviewLayout_;
    L.Row(Box().GrowX().Gap(t.metrics.gap),
          [&]
          {
              if (review)
              {
                  if (L.Button("cancelLayout", "Cancel"))
                      reviewLayout_ = false;
                  if (L.Button("confirmLayout", "Reset now", Ui::ButtonRole::Primary))
                  {
                      reviewLayout_ = false;
                      desk_.ResetLayout();
                  }
              }
              else
              {
                  // The first click is in the left half, over Cancel in the review.
                  if (L.Button("reviewLayout", "Reset layout"))
                  {
                      L.ScrollToStart("resetReview");
                      reviewLayout_ = true;
                  }
                  L.Spacer();
              }
          });
}
