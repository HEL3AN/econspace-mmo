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
    Goal::State s;
    s.docked = mode_ == GameMode::Docked;
    s.dockedStationId = snapshot_.player.dockedStationId;
    s.offers = (int)snapshot_.missionOffers.size();
    s.roomForMore = (int)snapshot_.missionActive.size() < MissionSystem::MAX_ACTIVE;
    Obs::View view;
    view.snapshot = &snapshot_;
    view.layout = &layout_.byId;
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
        return Goal::Next(s);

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
        return Goal::Next(s);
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
    return Goal::Next(s, &flight);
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
    view.forPlayer = true;
    missionsTab_ = std::clamp(missionsTab_, 0, 1);
    const bool                          offers = missionsTab_ == 1;
    const std::vector<MissionList::Row> rows =
        MissionList::Build(view, offers ? MissionList::Board::Offers : MissionList::Board::Active);
    const int taken = (int)snapshot_.missionActive.size();

    // Something is always chosen while there is anything to choose: the details pane is the
    // point of the window, and an empty one asks for a click nobody knows to make.
    int& sel = missionsSel_[missionsTab_];
    sel = rows.empty() ? -1 : std::clamp(sel, 0, (int)rows.size() - 1);

    const std::vector<std::string> tabs = {
        std::string(TextFormat("Active  %d / %d", taken, MissionSystem::MAX_ACTIVE)),
        std::string(TextFormat("Offers  %d", (int)snapshot_.missionOffers.size())),
    };

    Ui::TableSpec table;
    table.id = "missions";
    table.columns = { { "mission", Size::Grow(), Ui::Align::Start, false },
                      { offers ? "type" : "progress", Size::Fixed(64.0f), Ui::Align::Start, false },
                      { "reward", Size::Fixed(56.0f), Ui::Align::End, false } };
    table.rows = (int)rows.size();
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

    // The chosen mission in full, and its buttons.
    auto details = [&]
    {
        if (sel < 0)
            return;
        const MissionList::Row& m = rows[sel];
        L.Subject(m.title, offers ? "Mission offer" : "Active mission");
        L.Text(m.description, TextStyle::Body().Wrap());
        // Who gave it, in the instruments' colours: allegiance is the viewer's (#117).
        L.Field("Issuer", FactionName(m.faction), StandingColor(m.faction));
        L.Field("Reward", TextFormat("%.0f cr", m.reward), t.colors.money);
        if (m.marketValue > 0.0)
            L.Field("Market value", TextFormat("%.0f cr", m.marketValue), t.colors.dim);
        L.Field("Standing", TextFormat("%+.1f", m.rep), t.colors.text);
        if (!offers)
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
            L.Field("Hand in at", m.handInHere ? m.handInName : "another system",
                    m.handInHere ? t.colors.text : t.colors.dim);
        }
        if (!m.needs.empty())
            L.Text("Needs: " + m.needs, TextStyle::Small().Tint(t.colors.dim).Wrap());

        // What can be done: the mission's own actions, then the station's that take the ship
        // there. The rest of the station's menu -- orbit, keep -- is the selected-item
        // window's, one click away through Target.
        Actions::MissionTarget target;
        target.index = offers ? m.offerId : m.index;  // an offer by its number (#425)
        target.offer = offers;
        target.ready = m.ready;
        target.docked = snapshot_.player.docked;
        target.active = taken;
        std::vector<Actions::Action> acts = Actions::ForMission(target);
        int                          stationId = 0;
        // Where it ends, when that is here: the station it is handed in at, or a supply job's
        // site -- flown to the same way, and docked at only if it is a station.
        Entity* there = nullptr;
        if (m.handInHere && !snapshot_.player.docked)
        {
            if (m.job)
            {
                for (const auto& e : clientWorld_)
                    if (e->GetId() == m.handInId)
                        there = e.get();
            }
            else
                there = StationById(m.handInId);
        }
        if (there != nullptr)
        {
            stationId = there->GetId();
            for (const Actions::Action& a :
                 Actions::For(ActionTarget(*there), playerShip_->GetPosition()))
                if (a.verb == Actions::Verb::Select || a.verb == Actions::Verb::Approach ||
                    a.verb == Actions::Verb::Warp || a.verb == Actions::Verb::Dock)
                    acts.push_back(a);
        }
        if (offers && snapshot_.player.docked && taken >= MissionSystem::MAX_ACTIVE)
            L.Text(TextFormat("%d missions taken: hand one in before taking another", taken),
                   TextStyle::Small().Tint(t.colors.warn).Wrap());
        if (acts.empty())
            return;
        L.Divider();
        // Two to a row, as in the selected-item window.
        for (size_t i = 0; i < acts.size(); i += 2)
            L.Row(Box().GrowX().Gap(t.metrics.rowGap),
                  [&]
                  {
                      for (size_t k = i; k < std::min(acts.size(), i + 2); k++)
                      {
                          const std::string id = "act" + std::to_string(k);
                          const bool        mission = acts[k].verb == Actions::Verb::Accept ||
                                                      acts[k].verb == Actions::Verb::HandIn;
                          if (L.Button(id, acts[k].label,
                                       mission ? Ui::ButtonRole::Primary : Ui::ButtonRole::Normal))
                              Perform(acts[k], mission ? 0 : stationId, { 0.0f, 0.0f });
                      }
                  });
    };

    // Side by side once there is room for a list and a description that wraps sensibly.
    const bool wide = f.Area().width >= Ui::Px(520.0f);
    L.Begin(f);
    L.Column(Box().Grow().Gap(t.metrics.gap),
             [&]
             {
                 L.Tabs("tabs", tabs, missionsTab_);
                 auto list = [&]
                 {
                     const Ui::TableEvents ev = L.Table(table);
                     if (ev.clicked >= 0)
                         sel = ev.clicked;
                 };
                 auto pane = [&](Box box)
                 { L.Scroll(box.Id("details").Gap(t.metrics.rowGap), details); };
                 if (wide)
                     L.Row(Box().Grow().Gap(t.metrics.padding),
                           [&]
                           {
                               L.Column(Box().Width(Size::Percent(0.5f)).Height(Size::Grow()),
                                        list);
                               pane(Box().Grow());
                           });
                 else
                 {
                     // The list keeps a share of the height, so a long description scrolls
                     // in its own pane rather than pushing the list away.
                     L.Column(Box().GrowX().Height(Size::Percent(0.42f)), list);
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
    if (uiSettingsWritable_ && !Ui::SaveUiSettings(uiSettingsPath_))
        TraceLog(LOG_WARNING, "UI settings: cannot write %s", uiSettingsPath_.c_str());
}

void Game::SetLowGraphics(bool low)
{
    Ui::SetLowGraphicsSetting(low);
    if (uiSettingsWritable_ && !Ui::SaveUiSettings(uiSettingsPath_))
        TraceLog(LOG_WARNING, "UI settings: cannot write %s", uiSettingsPath_.c_str());
}

// The settings window: what the display shows, how the interface is sized, and the keys.
// Every setting here is applied as it is chosen and kept where it was kept before: the UI
// scale in ui_settings.json, the screen treatment in look.json, the window layout in
// ui_layout.json.
void Game::DrawSettingsContent(const Ui::Frame& f)
{
    using Ui::Box;
    using Ui::Size;
    using Ui::TextStyle;
    const Ui::Theme& t = Ui::CurrentTheme();
    Ui::Layout&      L = settingsLayout_;

    struct Res
    {
        int w, h;
    };
    static const Res   modes[] = { { 1280, 720 }, { 1600, 900 }, { 1920, 1080 } };
    static const float scales[] = { 1.0f, 1.25f, 1.5f, 2.0f };
    // The keys, as HandleInput reads them. Not rebindable yet; this is the list to learn.
    static const char* const keys[][2] = {
        { "W  /  Up", "Thrust" },
        { "S  /  Down", "Brake" },
        { "A D  /  Left Right", "Turn" },
        { "E", "Dock, near a station" },
        { "X", "Stabiliser" },
        { "M", "Mining laser" },
        { "Tab / Shift+Tab", "Select next or previous ship" },
        { "L", "Lock selection or make its lock active" },
        { "Shift+L", "Release selected lock or active lock" },
        { "F / Shift+F", "Toggle guns / stop all guns" },
        { "Space", "Hold to fire weapon group 1" },
        { "1 - 8", "Toggle a module slot" },
        { "P", "Scanner" },
        { "C", "Camera back to the ship" },
        { "Middle drag", "Look around" },
        { "Wheel", "Zoom" },
        { "T", "Target" },
        { "O", "Overview" },
        { "R", "Radar" },
        { "J", "Missions" },
        { "I", "Cargo" },
        { "G", "Galaxy map" },
        { "N", "Name this system, on the map" },
        { "V", "Sensor screen" },
        { "Esc", "Close what is on top" },
        { "F9", "What a frame costs" },
        { "F10", "Screen treatment" },
        { "F11", "Fullscreen" },
    };

    // The scale's slider moves a draft; letting go applies it. Applied while held, the
    // window would grow under the cursor and the slider run away from it.
    if (!scaleDragging_)
        scaleDraft_ = Ui::UserScale();

    const bool wide = f.Area().width >= Ui::Px(440.0f);
    L.Begin(f);
    L.Column(
        Box().Grow().Gap(t.metrics.gap),
        [&]
        {
            L.Tabs("tabs", { "Display", "Interface", "Keys" }, settingsTab_);
            // Which build this is, on every tab: the first thing to ask about a bug report (#400).
            L.Text(std::string(Version::NAME) + "  (" + Version::NUMBER + ")",
                   TextStyle::Small().Tint(t.colors.dim));
            if (settingsTab_ == 2)
            {
                Ui::TableSpec table;
                table.id = "keys";
                table.columns = { { "key", Size::Fixed(wide ? 140.0f : 112.0f) },
                                  { "does", Size::Grow() } };
                table.rows = (int)(sizeof(keys) / sizeof(keys[0]));
                table.cell = [&](int r, int c)
                { return Ui::Cell{ keys[r][c], c == 0 ? t.colors.accent : t.colors.text }; };
                table.tooltip = [&](int r)
                { return std::string(keys[r][0]) + "  -  " + keys[r][1]; };
                L.Table(table);
                return;
            }

            L.Scroll(
                Box().Grow().Id("page").Gap(t.metrics.gap),
                [&]
                {
                    // A form: each setting's name on the left, its controls beside it, and
                    // what needs saying about it under the controls.
                    auto hint = [&](const std::string& text, Color c)
                    { L.FormRow("", [&] { L.Text(text, TextStyle::Small().Tint(c).Wrap()); }); };
                    if (settingsTab_ == 0)
                    {
                        L.FormRow("Resolution",
                                  [&]
                                  {
                                      // Side by side when there is room for three, one above
                                      // the other otherwise.
                                      Box group = Box().GrowX().Gap(t.metrics.rowGap);
                                      if (!wide)
                                          group.Column();
                                      L.Open(group);
                                      for (int i = 0; i < 3; i++)
                                      {
                                          const Res& r = modes[i];
                                          const bool current =
                                              screenWidth_ == r.w && screenHeight_ == r.h;
                                          if (L.Button("res" + std::to_string(i),
                                                       TextFormat("%d x %d", r.w, r.h), current))
                                              ApplyResolution(r.w, r.h);
                                      }
                                      L.Close();
                                  });

                        const bool fs = IsWindowState(FLAG_BORDERLESS_WINDOWED_MODE);
                        L.FormRow("Fullscreen",
                                  [&]
                                  {
                                      if (L.Button("fullscreen", fs ? "On" : "Off", fs))
                                          ToggleBorderlessWindowed();
                                  });
                        L.Tooltip("fullscreen", "Borderless, the size of the monitor (F11)");

                        const bool low = Ui::LowGraphicsSetting();
                        L.FormRow("Low graphics",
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
                            return;
                        }

                        const bool on = treatment_.Config().enabled;
                        L.FormRow("Screen treatment",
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

                        // How large a planet or a station may be painted at full detail (#553).
                        // Presets and the two values; kept on this machine, never sent.
                        struct Preset
                        {
                            const char* name;
                            float       mp;
                        };
                        static const Preset presets[] = { { "Laptop", 0.5f },
                                                          { "Desktop", 1.0f },
                                                          { "High", 2.0f } };
                        auto                saveBudgets = [&]
                        {
                            if (uiSettingsWritable_ && !Ui::SaveUiSettings(uiSettingsPath_))
                                TraceLog(LOG_WARNING, "UI settings: cannot write %s",
                                         uiSettingsPath_.c_str());
                        };
                        const GraphicsSettings graphics = CurrentGraphics(treatment_.Config());
                        if (!budgetDragging_)
                        {
                            paintDraft_ = graphics.paintBudget;
                            builtDraft_ = graphics.builtBudget;
                        }
                        L.FormRow(
                            "Paint quality",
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
                                              std::fabs(graphics.paintBudget - presets[i].mp) <
                                                  0.001f &&
                                              std::fabs(graphics.builtBudget - presets[i].mp) <
                                                  0.001f,
                                          presets[i].mp });
                                choices.push_back({ "paintDefault", "Default",
                                                    Ui::PaintBudgetSetting() <= 0.0f &&
                                                        Ui::BuiltBudgetSetting() <= 0.0f,
                                                    0.0f });
                                const size_t perRow = wide ? 4 : 2;
                                L.Column(
                                    Box().GrowX().Gap(t.metrics.rowGap),
                                    [&]
                                    {
                                        for (size_t r = 0; r < choices.size(); r += perRow)
                                            L.Row(Box().GrowX().Gap(t.metrics.rowGap),
                                                  [&]
                                                  {
                                                      for (size_t i = r;
                                                           i < std::min(r + perRow, choices.size());
                                                           i++)
                                                      {
                                                          const Choice& c = choices[i];
                                                          if (!L.Button(c.id, c.label, c.on))
                                                              continue;
                                                          Ui::SetPaintBudgetSetting(c.mp);
                                                          Ui::SetBuiltBudgetSetting(c.mp);
                                                          saveBudgets();
                                                      }
                                                  });
                                    });
                            });
                        L.Tooltip("paintDefault", "What the game ships with (look.json)");
                        L.FormRow("Planets and stars",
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
                        L.FormRow("Stations and ships",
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
                            saveBudgets();
                        }
                        hint("Million pixels a body may cover before it is painted smaller and "
                             "scaled up. A faster graphics card can take more and look sharper "
                             "close up; a slow one wants less.",
                             t.colors.dim);

                        // How stations and structures are drawn (#618): flat as ever, or as lit
                        // solids with more and more of the light worked out. This machine's.
                        {
                            const int shown = shapeBackend_.BuiltLookNow();
                            L.FormRow(
                                "Built objects",
                                [&]
                                {
                                    L.Column(
                                        Box().GrowX().Gap(t.metrics.rowGap),
                                        [&]
                                        {
                                            const size_t perRow = wide ? 3 : 2;
                                            // The five looks, then the look's own.
                                            for (int r = 0; r <= Render::BuiltLook::COUNT;
                                                 r += (int)perRow)
                                                L.Row(
                                                    Box().GrowX().Gap(t.metrics.rowGap),
                                                    [&]
                                                    {
                                                        for (int i = r;
                                                             i <
                                                             std::min(r + (int)perRow,
                                                                      Render::BuiltLook::COUNT + 1);
                                                             i++)
                                                        {
                                                            const bool own =
                                                                i == Render::BuiltLook::COUNT;
                                                            const bool on =
                                                                own ? Ui::BuiltLookSetting() < 0
                                                                    : Ui::BuiltLookSetting() == i;
                                                            if (!L.Button(
                                                                    "builtLook" + std::to_string(i),
                                                                    own ? "Default"
                                                                        : Render::BuiltLook::Name(
                                                                              i),
                                                                    on))
                                                                continue;
                                                            Ui::SetBuiltLookSetting(own ? -1 : i);
                                                            saveBudgets();
                                                        }
                                                    });
                                        });
                                });
                            L.Tooltip("builtLook5",
                                      "What the game ships with (look.json): shadows");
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
                                hint("Stations, structures and outposts as lit solids, leaned "
                                     "toward you. Basic is cheapest; shadows and occlusion cost "
                                     "more on a weak graphics card. Drops a step by itself if "
                                     "frames get slow.",
                                     t.colors.dim);
                        }
                    }
                    else
                    {
                        // How a crime is treated before it is done (#651); the pilot's, kept by
                        // the server with the account, so it follows them to any machine.
                        L.FormRow("Safety",
                                  [&]
                                  {
                                      static const char* names[] = { "Green", "Yellow", "Red" };
                                      for (int i = 0; i < 3; i++)
                                          if (L.Button("safety" + std::to_string(i), names[i],
                                                       snapshot_.player.safety == i))
                                              SendAction(Proto::Act::SetSafety{ i });
                                  });
                        hint(snapshot_.player.safety == 0
                                 ? "Green: a criminal act -- locking a lawful ship in a system "
                                   "under law -- is refused, naming the law."
                             : snapshot_.player.safety == 1
                                 ? "Yellow: a criminal act is asked about first; lock again to go "
                                   "ahead."
                                 : "Red: criminal acts go ahead. The law, the police and the "
                                   "flag are yours to answer.",
                             snapshot_.player.safety == 2 ? t.colors.warn : t.colors.dim);
                        // Every theme in data/ui_themes/; the one in use lit.
                        // One under another: five names in a line are wider than the window.
                        L.FormRow("Theme",
                                  [&]
                                  {
                                      L.Column(Box().GrowX().Gap(t.metrics.rowGap),
                                               [&]
                                               {
                                                   for (size_t i = 0; i < themes_.size(); i++)
                                                       if (L.Button("theme" + std::to_string(i),
                                                                    themes_[i].name,
                                                                    themes_[i].id == t.id))
                                                           themeToUse_ = themes_[i].id;
                                               });
                                  });
                        // Off until asked for: the world is drawn into a texture and blurred
                        // every frame, which a laptop's GPU feels (#297).
                        const bool blurOn = Ui::BlurSetting();
                        L.FormRow("Blur behind windows",
                                  [&]
                                  {
                                      if (Ui::LowGraphicsSetting())
                                      {
                                          L.Text("Off in Low graphics", TextStyle::Small());
                                          return;
                                      }
                                      if (L.Button("blur", blurOn ? "On" : "Off", blurOn))
                                      {
                                          Ui::SetBlurSetting(!blurOn);
                                          if (uiSettingsWritable_ &&
                                              !Ui::SaveUiSettings(uiSettingsPath_))
                                              TraceLog(LOG_WARNING, "UI settings: cannot write %s",
                                                       uiSettingsPath_.c_str());
                                      }
                                  });
                        if (!Ui::LowGraphicsSetting())
                            hint(t.style.blurs
                                     ? "Blurs the view behind windows. Turn it off to reduce "
                                       "GPU load."
                                     : "This theme ignores blur. The setting is saved for "
                                       "themes that support it, such as Glass HUD.",
                                 t.colors.dim);
                        // The instruments over the world view (#361): the marker on the
                        // player's own ship and the standing brackets on the others.
                        const bool bracketsOn = Ui::BracketSetting();
                        L.FormRow(
                            "Brackets in space",
                            [&]
                            {
                                if (L.Button("brackets", bracketsOn ? "On" : "Off", bracketsOn))
                                {
                                    Ui::SetBracketSetting(!bracketsOn);
                                    if (uiSettingsWritable_ && !Ui::SaveUiSettings(uiSettingsPath_))
                                        TraceLog(LOG_WARNING, "UI settings: cannot write %s",
                                                 uiSettingsPath_.c_str());
                                }
                            });
                        hint("A mark on your ship, and on every ship in view one in the colour "
                             "of its standing toward you.",
                             t.colors.dim);
                        // What the playtest learns its machines from (#363).
                        const bool shareOn = Ui::SharePerfSetting();
                        L.FormRow("Share performance data with the server",
                                  [&]
                                  {
                                      if (L.Button("shareperf", shareOn ? "On" : "Off", shareOn))
                                      {
                                          Ui::SetSharePerfSetting(!shareOn);
                                          if (uiSettingsWritable_ &&
                                              !Ui::SaveUiSettings(uiSettingsPath_))
                                              TraceLog(LOG_WARNING, "UI settings: cannot write %s",
                                                       uiSettingsPath_.c_str());
                                      }
                                  });
                        hint("Every few minutes: your graphics card and driver, the window size, "
                             "these settings and frame times, sent to the server you play on. "
                             "Nothing else about your computer.",
                             t.colors.dim);
                        // Orange and blue for the standings, over any theme (#362).
                        const bool cbOn = Ui::ColourBlindSetting();
                        L.FormRow("Colour-blind palette",
                                  [&]
                                  {
                                      if (L.Button("cblind", cbOn ? "On" : "Off", cbOn))
                                      {
                                          Ui::SetColourBlindSetting(!cbOn);
                                          if (uiSettingsWritable_ &&
                                              !Ui::SaveUiSettings(uiSettingsPath_))
                                              TraceLog(LOG_WARNING, "UI settings: cannot write %s",
                                                       uiSettingsPath_.c_str());
                                      }
                                  });
                        hint("Standings in orange and blue rather than red and green, on the "
                             "radar, the overview and the brackets. Each is a shape as well.",
                             t.colors.dim);
                        // The goal prompt (#364). Turning it on again starts the count again:
                        // a player who asks for it back wants to see it.
                        const bool goalOn =
                            Ui::GoalSetting() && Ui::GoalLearned() < Goal::LEARNED_AFTER;
                        L.FormRow("What to do next",
                                  [&]
                                  {
                                      if (L.Button("goal", goalOn ? "On" : "Off", goalOn))
                                      {
                                          Ui::SetGoalSetting(!goalOn);
                                          if (!goalOn)
                                              Ui::SetGoalLearned(0);
                                          if (uiSettingsWritable_ &&
                                              !Ui::SaveUiSettings(uiSettingsPath_))
                                              TraceLog(LOG_WARNING, "UI settings: cannot write %s",
                                                       uiSettingsPath_.c_str());
                                      }
                                  });
                        hint("A line under the system's name with the next step, until you have "
                             "handed in a few missions.",
                             t.colors.dim);
                        L.FormRow("Interface scale",
                                  [&]
                                  {
                                      if (L.Slider("scale", scaleDraft_, Ui::MIN_USER_SCALE,
                                                   Ui::MAX_USER_SCALE))
                                          scaleDragging_ = true;
                                      L.Text(TextFormat("%.0f%%", scaleDraft_ * 100.0f),
                                             TextStyle::Body());
                                  });
                        if (scaleDragging_ && !f.Down(MOUSE_BUTTON_LEFT))
                        {
                            scaleDragging_ = false;
                            ApplyUiScale(std::round(scaleDraft_ * 20.0f) / 20.0f);  // 5% steps
                        }
                        L.FormRow(
                            "",
                            [&]
                            {
                                // Four in a line when there is room, two by two
                                // otherwise: in a wider face four ran off the window.
                                Box group = Box().GrowX().Gap(t.metrics.rowGap);
                                if (!wide)
                                    group.Column();
                                L.Open(group);
                                for (int row = 0; row < (wide ? 1 : 2); row++)
                                    L.Row(Box().GrowX().Gap(t.metrics.rowGap),
                                          [&]
                                          {
                                              const int n = wide ? 4 : 2;
                                              for (int k = 0; k < n; k++)
                                              {
                                                  const int   i = row * n + k;
                                                  const float s = scales[i];
                                                  const bool  current =
                                                      !uiScaleLocked_ && Ui::UserScaleChosen() &&
                                                      fabsf(Ui::UserScale() - s) < 0.01f;
                                                  if (L.Button("scale" + std::to_string(i),
                                                               TextFormat("%.0f%%", s * 100.0f),
                                                               current))
                                                      ApplyUiScale(s);
                                              }
                                          });
                                L.Close();
                            });
                        if (uiScaleLocked_)
                            hint("Set for this run by --uiscale; choosing one here keeps it.",
                                 t.colors.dim);
                        hint("Times what the display asks for, which is " +
                                 std::string(TextFormat("%.0f%%", Ui::DisplayScale() * 100.0f)) +
                                 " here.",
                             t.colors.dim);
                        // Until one is chosen, the scale is what this screen suggests (#362).
                        const bool auto_ = !Ui::UserScaleChosen() && !uiScaleLocked_;
                        L.FormRow("",
                                  [&]
                                  {
                                      if (L.Button("scaleauto",
                                                   TextFormat("Automatic  %.0f%%",
                                                              AutoUiScale() * 100.0f),
                                                   auto_))
                                          ApplyUiScale(0.0f);
                                  });
                        L.Tooltip("scaleauto", "What this screen's size and DPI suggest; "
                                               "choosing a scale above replaces it");

                        L.FormRow("Windows",
                                  [&]
                                  {
                                      if (L.Button("reset", "Reset layout"))
                                          desk_.ResetLayout();
                                  });
                        hint("Every window back where it started: unpinned, ungrouped and out of "
                             "its tabs.",
                             t.colors.dim);
                    }
                });
        });
    L.End();
    L.Draw();
}
