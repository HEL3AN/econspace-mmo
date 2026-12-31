// Game — windows, HUD and the station screen.
//
// Presentation only: this file reads state and draws it, and holds no rules of its own.
// It is the largest of the three because a game is mostly interface, and keeping it apart
// is what keeps the other two readable.
//
// Part of the Game class; see Game.cpp.
#include "core/Game.h"
#include "render/TreatmentPanel.h"
#include "render/Perf.h"
#include "sim/InventoryList.h"
#include "sim/Observation.h"
#include "sim/Overview.h"
#include "sim/PlayerStep.h"

#include "core/World.h"
#include "core/WorldLoader.h"
#include "entities/Star.h"
#include "entities/Planet.h"
#include "entities/Station.h"
#include "entities/AsteroidField.h"
#include "entities/NpcShip.h"
#include "entities/Nebula.h"
#include "entities/Derelict.h"
#include "entities/JumpGate.h"
#include "entities/Structure.h"
#include "economy/Resource.h"
#include "ui/Button.h"
#include "ui/UiTheme.h"
#include "ui/Desk.h"
#include "ui/Input.h"
#include "ui/Paint.h"
#include "ui/Units.h"
#include "render/Textures.h"
#include "raymath.h"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <sstream>
#include <cmath>
#include <cstdio>
#include <string>
#include <algorithm>
#include <fstream>

// The menu bar (Neocom): a strip of window buttons down the left edge, as wide as the theme
// says, at the interface's scale.
static float MenuBarW()
{
    return Ui::Px(Ui::CurrentTheme().metrics.menuBar);
}

void Game::DrawStarfield()
{
    const float tileW = 2560.0f, tileH = 1440.0f;

    // The camera's motion this frame, in screen pixels. A jump of more than a screen is a
    // cut -- a new system, a recentre -- and the sky neither scrolls nor streaks across it.
    Vector2 move = { (camera_.target.x - skyLastTarget_.x) * camera_.zoom,
                     (camera_.target.y - skyLastTarget_.y) * camera_.zoom };
    if (!skyPrimed_ || fabsf(move.x) > tileW || fabsf(move.y) > tileH)
        move = { 0.0f, 0.0f };
    skyPrimed_ = true;
    skyLastTarget_ = camera_.target;
    skyScroll_.x = fmodf(skyScroll_.x + move.x, tileW * 100.0f);  // bounded, and a whole
    skyScroll_.y = fmodf(skyScroll_.y + move.y, tileH * 100.0f);  // number of tiles

    for (const BgStar& s : bgStars_)
    {
        float x = fmodf(s.base.x - skyScroll_.x * s.depth, tileW);
        float y = fmodf(s.base.y - skyScroll_.y * s.depth, tileH);
        if (x < 0)
            x += tileW;
        if (y < 0)
            y += tileH;
        if (x > screenWidth_ || y > screenHeight_)
            continue;
        const Color c{ s.shade, s.shade, s.shade, 255 };

        // Moving faster than a few pixels a frame, a point becomes a streak along the way it
        // came: in warp the sky shows the speed instead of strobing. Capped, so a star never
        // becomes a line across the screen.
        const float sx = move.x * s.depth, sy = move.y * s.depth;
        const float len = sqrtf(sx * sx + sy * sy);
        if (len < 3.0f)
        {
            DrawPixel((int)x, (int)y, c);
            continue;
        }
        const float k = std::min(len, 140.0f) / len;
        DrawLineEx({ x, y }, { x + sx * k, y + sy * k }, 1.0f, Fade(c, 0.75f));
    }
}

void Game::DrawWorld()
{
    DrawStarfield();
    Render::Perf::Mark(Render::Perf::Phase::Sky);

    BeginMode2D(camera_);

    // System boundary — a faint ring at the radius limit. An instrument, so not on a picture
    // of the place (--nohud), and traced at its size on screen: as raylib's thirty-six-sided
    // circle a million units across, it was straight chords thousands of units inside the
    // true edge, crossing the screen wherever one happened to fall (#426).
    if (!hudHidden_)
        Render::DrawGuideCircle({ 0.0f, 0.0f }, World::SYSTEM_RADIUS, camera_,
                                Fade(Ui::PANEL_BORDER, 0.5f));

    // The world is drawn from the client proxies (reconciled from the snapshot), not from
    // the server's live objects (M4c). Each proxy describes itself and the active backend
    // decides what that becomes (#35) — the client no longer knows how a station looks.
    {
        std::vector<Render::Item> scene;
        scene.reserve(clientWorld_.size());
        for (const auto& e : clientWorld_)
            scene.push_back(e->Describe());
        Render::MarkSettled(scene);  // a planet with a station near it shows cities (#515)
        // The system lights itself (#119): the stars are already in the scene, because
        // they are in the layout the server sent on entry, so nothing new crosses the
        // wire. A system with two of them is lit by two of them.
        const Render::Lighting lights = Render::LightsFrom(scene);
        // The camera goes with them: a material shades a fragment by where it fell
        // relative to the object, so it has to know where the object landed (#121).
        // On the world's clock, so this station turns as it does for everyone else (#192).
        Render::Present(std::move(scene), lights, camera_, shapeBackend_, WorldNow());
    }
    Render::Perf::Mark(Render::Perf::Phase::World);

    // Destination-station markers for active delivery missions. We draw them only if
    // the destination station is in the CURRENT system (by id), and at its rendered
    // position — otherwise after a jump the marker would "hang" at the coordinates of a station
    // from another system.
    const auto& renderedWorld = clientWorld_;
    for (const Mission& m : missions_.Active())
    {
        if (m.type != MissionType::Delivery || m.destStationId == 0)
            continue;
        for (const auto& e : renderedWorld)
        {
            if (e->GetKind() != EntityKind::Station || e->GetId() != m.destStationId)
                continue;
            Vector2 p = e->GetPosition();
            float   r = e->GetSize() + 16.0f;
            DrawCircleLines(p.x, p.y, r, GOLD);
            DrawCircleLines(p.x, p.y, r + 4.0f, Fade(GOLD, 0.4f));
            break;
        }
    }

    // The selected target's ring — at the object's rendered position, not the snapshot:
    // the body is drawn by interpolation "in the past", and a ring from the fresh snapshot
    // would run ahead of it. selected_ is a proxy, so its position is what was drawn.
    const bool bracket =
        selected_ && Ui::BracketSetting() &&
        (selected_->GetKind() == EntityKind::Npc || selected_->GetKind() == EntityKind::PlayerShip);
    if (selected_ && !hudHidden_ && !bracket)
        DrawCircleLines(
            selected_->GetPosition().x, selected_->GetPosition().y,
            Render::ShownSize(selected_->GetKind(), selected_->GetSize(), camera_.zoom) + 10.0f,
            WHITE);

    // Where a plain move-to is heading is worth a marker. An orbit or keep-at-range steers
    // the autopilot at a point that runs ahead of the ship all the way round (#157); drawn,
    // that is a line the ship chases forever, and in EVE a ship in orbit simply orbits.
    if (playerShip_->IsAutopilotOn() && playerShip_->GetHoldMode() == HoldMode::None)
    {
        Vector2 t = playerShip_->GetAutopilotTarget();
        DrawCircleLines(t.x, t.y, 14.0f, GREEN);
        DrawLineEx(playerShip_->GetPosition(), t, 1.0f, Fade(GREEN, 0.4f));
    }

    // Mining beam to the field.
    if (miningBeamField_ != nullptr)
    {
        DrawLineEx(playerShip_->GetPosition(), miningBeamField_->GetPosition(), 3.0f,
                   Fade(ORANGE, 0.7f));
    }

    // Weapon range (#619 slice 2): where the guns are at their best, a solid ring, and where
    // they have lost half of it, a faint one -- of the guns as a whole, never one per weapon.
    if (weaponOn_)
    {
        const Ships::Profile pf = Ships::ProfileOf(playerShip_->GetGuns());
        const Vector2        at = playerShip_->GetPosition();
        if (pf.optimal > 0.0f)
        {
            DrawCircleLines(at.x, at.y, pf.optimal, Fade(SKYBLUE, 0.30f));
            DrawCircleLines(at.x, at.y, pf.optimal + pf.falloff, Fade(SKYBLUE, 0.10f));
        }
        else
            DrawCircleLines(at.x, at.y, Sim::PLAYER_WEAPON_RANGE, Fade(SKYBLUE, 0.15f));
    }

    // The moment an omen lands (#617 slice 3): a hot disc that swells and fades, soft-edged by
    // drawing it as a few nested ones. Its size is the field's with a floor in pixels, so it is
    // seen from across a system as well as from beside it.
    flashes_.erase(std::remove_if(flashes_.begin(), flashes_.end(),
                                  [](const Flash& f) { return GetTime() - f.startedAt > 2.5; }),
                   flashes_.end());
    for (const Flash& f : flashes_)
    {
        const float t = (float)((GetTime() - f.startedAt) / 2.5);
        const float reach = std::max(f.size * 4.0f, 90.0f / std::max(0.0001f, camera_.zoom));
        const float fade = (1.0f - t) * (1.0f - t);
        for (int k = 0; k < 4; k++)
        {
            const float r = reach * (0.25f + 0.75f * t) * (1.0f - 0.22f * (float)k);
            DrawCircleV(f.pos, r,
                        Fade(k < 2 ? Color{ 255, 170, 90, 255 } : Color{ 255, 240, 200, 255 },
                             0.22f * fade));
        }
    }

    // Weapon beams for this frame: thinner and fainter as the shot hit worse (#619 slice 2).
    for (const Beam& b : beams_)
        DrawLineEx(b.a, b.b, 1.0f + 1.5f * b.quality, Fade(b.color, 0.35f + 0.65f * b.quality));

    // Drawn last and on its own, so it stays on top of the beams and range rings above.
    Render::Item ship = playerShip_->Describe();
    ship.pos = shipDrawPos_;  // between simulation steps, as the camera sees it
    ship.heading = shipDrawHeading_;
    shapeBackend_.Draw(ship);

    // The ship's marker is an instrument and is drawn with them, over the world in screen
    // space (DrawSpaceBrackets), so it reads the same at every zoom.

    EndMode2D();
    Render::Perf::Mark(Render::Perf::Phase::Overlay);
}

void Game::SetupWindows()
{
    using Ui::Anchor;
    using Ui::Icon;
    using Ui::Layer;
    using Ui::WindowSpec;
    enum MenuGroup
    {
        ShipControls,
        NavigationTools,
        Commerce,
        Social,
        Preferences
    };

    // A window the player arranges: placed from a corner, kept per account.
    auto panel =
        [](const char* id, const char* label, const char* tip, Anchor anchor, Rectangle place)
    {
        WindowSpec s;
        s.id = id;
        s.menuLabel = label;
        s.menuTip = tip;
        s.layer = Layer::Panels;
        s.anchor = anchor;
        s.place = place;
        s.persist = true;
        return s;
    };
    // Something drawn and kept elsewhere that still takes part in the order, the mouse and
    // Esc: a screen, the menu bar, a popup.
    auto surface = [](const char* id, const char* label, Layer layer, Ui::EscRule esc)
    {
        WindowSpec s;
        s.id = id;
        s.menuLabel = label;
        s.layer = layer;
        s.esc = esc;
        return s;
    };
    // Where the station's stack of tabs stands (#364): beside the station window, under the
    // location plate and the goal line.
    constexpr Rectangle DOCKED_STACK{ 344.0f, 96.0f, 520.0f, 500.0f };
    auto                fullScreen = [this]() {
        return Rectangle{ 0.0f, 0.0f, (float)screenWidth_, (float)screenHeight_ };
    };

    // The places are the ones the windows have always
    // had at 1280 x 720; anchored, they now keep to their side at any other size.
    // The status window is laid out by Ui::Layout (#297), so it can be any size: resizable,
    // and no smaller than two gauges and a field. As tall as what it holds (#427): it was
    // made taller than that once, and the rest was an empty panel over the world. Taller by the
    // capacitor gauge (#619 slice 4); the module bar's slots are one line each.
    WindowSpec status = panel(WIN_STATUS, "Status", "Status: the ship and its pilot",
                              Anchor::TopLeft, { 72.0f, 8.0f, 272.0f, 452.0f });
    status.resizable = true;
    status.minSize = { 200.0f, 150.0f };
    // Ship details and individual module slots remain one click away.
    status.menu = { Icon::Ship, ShipControls };
    desk_.AddWindow(status, "STATUS", false, [this](Ui::Frame& f) { DrawStatusContent(f); });
    // Flight stays on the lower edge when there is room. A separate id keeps every
    // existing Status placement and lets pilots close or move the controls independently.
    WindowSpec flight = panel(WIN_FLIGHT, "Flight", "Flight: condition, manoeuvre and guns",
                              Anchor::Bottom, { 0.0f, 8.0f, 740.0f, 174.0f });
    flight.context = CTX_SPACE;
    flight.esc = Ui::EscRule::Ignore;
    flight.resizable = true;
    flight.minSize = { 240.0f, 160.0f };
    flight.instrument = true;
    flight.fitBottom = true;
    flight.menu = { Icon::Flight, ShipControls };
    desk_.AddWindow(flight, "FLIGHT", true, [this](Ui::Frame& f) { DrawFlightContent(f); });
    // Read the contact and its orders directly under the compact overview.
    WindowSpec target = panel(WIN_TARGET, "Target", "Selected object and commands",
                              Anchor::TopRight, { 26.0f, 210.0f, 366.0f, 384.0f });
    target.resizable = true;
    target.minSize = { 240.0f, 160.0f };
    // The windows that look at space are space's: docked, they are put away and come back
    // as they were on undocking (#297). The station's windows take their place.
    target.context = CTX_SPACE;
    target.menu = { Icon::Target, ShipControls, "Target" };
    desk_.AddWindow(target, "TARGET", false, [this](Ui::Frame& f) { DrawTargetContent(f); });
    // Open from the start: it is the instrument a player flies by (#157), and a player who
    // has to know a key exists before they can navigate has not been told how to play.
    WindowSpec overview = panel(WIN_OVERVIEW, "Overview", "Overview: what is in the system",
                                Anchor::TopRight, { 26.0f, 2.0f, 245.0f, 194.0f });
    overview.resizable = true;
    overview.minSize = { 245.0f, 160.0f };
    overview.expandedSize = { 360.0f, 350.0f };
    overview.context = CTX_SPACE;
    overview.menu = { Icon::Overview, NavigationTools, "List" };
    desk_.AddWindow(overview, "OVERVIEW", true, [this](Ui::Frame& f) { DrawOverviewContent(f); });
    // The radar is a picture drawn by hand inside a layout (#297): its toolbar is laid out,
    // the scope takes whatever room is left, so it can be any size.
    // The local instruments share the column below the shortcuts. Leave the right
    // column to Overview and Target, with the bottom gap for flight controls.
    constexpr Rectangle SCAN_PANEL{ 26.0f, 166.0f, 240.0f, 216.0f };
    WindowSpec          radar =
        panel(WIN_RADAR, "Radar", "Radar: the space around you", Anchor::TopLeft,
              { SCAN_PANEL.x, SCAN_PANEL.y + SCAN_PANEL.height + 8.0f, SCAN_PANEL.width, 288.0f });
    radar.resizable = true;
    radar.minSize = { 180.0f, 180.0f };
    radar.context = CTX_SPACE;
    radar.menu = { Icon::Radar, NavigationTools };
    desk_.AddWindow(radar, "RADAR", false, [this](Ui::Frame& f) { DrawRadarContent(f); });
    // A list of missions and the chosen one in full: one above the other when narrow, side
    // by side when wide. A tab of the station's market (below), so docked it is beside the
    // station rather than on top of it; in space the same place is left of the selected item
    // and under the goal line, clear of the overview, which is open from the start.
    WindowSpec missions = panel(WIN_MISSIONS, "Missions", "Missions: work taken and offered",
                                Anchor::TopLeft, DOCKED_STACK);
    missions.resizable = true;
    missions.minSize = { 240.0f, 220.0f };
    missions.tabOf = WIN_MARKET;
    // Kept where it was put, never found open at the next login (#427): it is opened to do
    // something -- take work, hand it in -- and an old one reopened over whatever the
    // pilot opens first is in the way. The goal line says when it is wanted.
    missions.reopen = false;
    missions.menu = { Icon::Missions, Commerce, "Jobs" };
    desk_.AddWindow(missions, "MISSIONS", false, [this](Ui::Frame& f) { DrawMissionsContent(f); });
    // Chat (#347): the local channel and private lines. Two windows showing the one log, one
    // per context, because no place is free in both: in space it is bottom left, under the
    // status window; docked, that is the station's and the stack beside it fills the rest, so
    // there it opens on the right, where the overview was. Shut at a first launch (#649): the
    // menu bar and Enter open it.
    // The ship's scanner (#346): a pass, and what it found. Space's: docked, nothing scans.
    WindowSpec scanner =
        panel(WIN_SCANNER, "Scanner", "Scanner: find what is hidden", Anchor::TopLeft, SCAN_PANEL);
    scanner.resizable = true;
    scanner.minSize = { 240.0f, 180.0f };
    scanner.context = CTX_SPACE;
    scanner.menu = { Icon::Scanner, NavigationTools, "Scan" };
    desk_.AddWindow(scanner, "SCANNER", false, [this](Ui::Frame& f) { DrawScannerContent(f); });
    WindowSpec chat = panel(WIN_CHAT, "Chat", "Chat: local and private  (Enter)",
                            Anchor::BottomLeft, { 72.0f, 8.0f, 440.0f, 210.0f });
    chat.resizable = true;
    chat.minSize = { 280.0f, 130.0f };
    chat.context = CTX_SPACE;
    chat.menu = { Icon::Chat, Social };
    desk_.AddWindow(chat, "CHAT", false, [this](Ui::Frame& f) { DrawChatContent(f); });
    WindowSpec chatDocked = chat;
    chatDocked.id = WIN_CHAT_DOCKED;
    chatDocked.anchor = Anchor::TopRight;
    chatDocked.place = { 8.0f, 96.0f, 400.0f, 320.0f };
    chatDocked.context = CTX_DOCKED;
    desk_.AddWindow(chatDocked, "CHAT", false, [this](Ui::Frame& f) { DrawChatContent(f); });
    // The corporation (#347): in space and docked alike, where the station's stack stands.
    WindowSpec corp = panel(WIN_CORP, "Corp", "Corporation: its members, invites, founding one",
                            Anchor::TopLeft, { 344.0f, 96.0f, 380.0f, 396.0f });
    corp.resizable = true;
    corp.minSize = { 280.0f, 220.0f };
    corp.reopen = false;  // as the missions: opened for a task (#427)
    corp.menu = { Icon::Corp, Social };
    desk_.AddWindow(corp, "CORPORATION", false, [this](Ui::Frame& f) { DrawCorpContent(f); });
    // A direct trade with a pilot docked at the same station (#473): opened for the task and
    // not reopened at the next login.
    // Keep the market usable beside Trade at 1280 wide. A saved size still wins.
    WindowSpec trade =
        panel(WIN_TRADE, "Trade", "Trade: swap goods, credits and charts with a pilot",
              Anchor::TopRight, { 8.0f, DOCKED_STACK.y, 400.0f, DOCKED_STACK.height });
    trade.resizable = true;
    trade.minSize = { 300.0f, 260.0f };
    trade.context = CTX_DOCKED;
    trade.reopen = false;
    trade.menu = { Icon::Trade, Commerce };
    desk_.AddWindow(trade, "TRADE", false, [this](Ui::Frame& f) { DrawTradeContent(f); });
    // The exchange contracts (#473): a tab of the station's market, like the missions.
    WindowSpec board = panel(WIN_BOARD, "Contracts", "Contracts: what pilots put up here",
                             Anchor::TopLeft, DOCKED_STACK);
    board.resizable = true;
    board.minSize = { 300.0f, 300.0f };
    board.tabOf = WIN_MARKET;
    board.reopen = false;
    board.menu = { Icon::Contracts, Commerce, "Board" };
    desk_.AddWindow(board, "CONTRACTS", false, [this](Ui::Frame& f) { DrawBoardContent(f); });
    // Open below the cargo shortcut. The desk also makes room for station windows at dock.
    WindowSpec inventory =
        panel(WIN_INVENTORY, "Cargo", "Inventory: the hold, and storage where you are",
              Anchor::TopLeft, { 26.0f, 166.0f, 470.0f, 406.0f });
    inventory.resizable = true;
    inventory.minSize = { 300.0f, 220.0f };
    inventory.offsetContext = CTX_DOCKED;
    inventory.contextOffset = { DOCKED_STACK.x + DOCKED_STACK.width + 8.0f, DOCKED_STACK.y };
    inventory.menu = { Icon::Cargo, Commerce };
    desk_.AddWindow(inventory, "CARGO", false, [this](Ui::Frame& f) { DrawInventoryContent(f); });

    // The two screens cover the world view and the windows; whichever opened last is on top.
    // Covering means the windows are not drawn at all while one is open: the map is drawn
    // translucent over the world, and the panels used to show through it (#297).
    auto screen = [&surface](const char* id, const char* label, const char* tip, Ui::EscRule esc)
    {
        WindowSpec s = surface(id, label, Layer::Screen, esc);
        s.menuTip = tip;
        s.covers = true;
        return s;
    };
    Ui::Desk::Surface map;
    map.bounds = fullScreen;
    map.draw = [this]() { DrawGalaxyMap(); };
    auto mapSpec = screen(WIN_MAP, "Map", "Galaxy map and routes", Ui::EscRule::Close);
    mapSpec.menu = { Icon::Map, NavigationTools };
    desk_.AddSurface(mapSpec, false, map);
    Ui::Desk::Surface sensor;
    sensor.bounds = [this]() {
        return Rectangle{ MenuBarW(), 0.0f, screenWidth_ - MenuBarW(), (float)screenHeight_ };
    };
    sensor.draw = [this]() { DrawSensorScreen(); };
    WindowSpec sensorSpec =
        screen(WIN_SENSOR, "Sensor", "Sensor grid around your ship", Ui::EscRule::Close);
    sensorSpec.context = CTX_SPACE;  // a readout of the space around the ship
    sensorSpec.menu = { Icon::Sensor, NavigationTools };
    desk_.AddSurface(sensorSpec, false, sensor);

    WindowSpec settings = panel(WIN_SETTINGS, "Settings", "Display, interface, pilot and keys",
                                Anchor::Top, { 0.0f, 100.0f, 360.0f, 460.0f });
    settings.resizable = true;
    settings.minSize = { 260.0f, 240.0f };
    settings.reopen = false;  // opened for a moment: never found open at the next login (#364)
    settings.menu = { Icon::Settings, Preferences, "Setup" };
    desk_.AddWindow(settings, "SETTINGS", false, [this](Ui::Frame& f) { DrawSettingsContent(f); });

    // Docked (#297): the station is windows like any other, in the "docked" context -- there
    // while the ship is berthed, put away as they were when it leaves. They used to be one
    // screen over everything; now they can be moved, resized, grouped and stacked as tabs,
    // and the missions window stands beside them. Where the target and overview windows
    // are in space, which are put away while docked.
    WindowSpec station =
        panel(WIN_STATION, "Station", "The station: its owner, your standing, undocking",
              Anchor::TopLeft, { 72.0f, 368.0f, 264.0f, 300.0f });
    station.resizable = true;
    station.minSize = { 220.0f, 200.0f };
    station.context = CTX_DOCKED;
    station.menu = { Icon::Station, ShipControls };
    desk_.AddWindow(station, "STATION", true, [this](Ui::Frame& f) { DrawStationContent(f); });
    // Docking used to put these on top of each other (#364): now they tile -- the station
    // on the left under the status window, and beside it one stack, the market with the
    // hangar and the missions as its tabs, wide enough for each to lay out side by side.
    WindowSpec market = panel(WIN_MARKET, "Market", "Market: sell what is in the hold",
                              Anchor::TopLeft, DOCKED_STACK);
    market.resizable = true;
    market.minSize = { 240.0f, 220.0f };
    market.context = CTX_DOCKED;
    market.menu = { Icon::Market, Commerce };
    desk_.AddWindow(market, "MARKET", true, [this](Ui::Frame& f) { DrawMarketContent(f); });
    WindowSpec hangar = panel(WIN_HANGAR, "Hangar", "Hangar: switch, buy or refit a ship",
                              Anchor::TopLeft, DOCKED_STACK);
    hangar.resizable = true;
    hangar.minSize = { 240.0f, 220.0f };
    hangar.context = CTX_DOCKED;
    hangar.tabOf = WIN_MARKET;
    hangar.menu = { Icon::Hangar, ShipControls };
    desk_.AddWindow(hangar, "HANGAR", true, [this](Ui::Frame& f) { DrawHangarContent(f); });

    // A ship was lost (#344): what went, what insurance paid and where the pilot woke. Opened
    // by the snapshot that first says so, in space or docked alike; never found open at login.
    WindowSpec loss = panel(WIN_LOSS, "", "", Anchor::Top, { 0.0f, 120.0f, 380.0f, 300.0f });
    loss.resizable = true;
    loss.minSize = { 280.0f, 220.0f };
    loss.reopen = false;
    // Above the station's windows, which come forward on the dock that comes with it.
    loss.layer = Layer::Overlay;
    desk_.AddWindow(loss, "SHIP LOST", false, [this](Ui::Frame& f) { DrawLossContent(f); });

    // In space only the two shortcuts under the system name take the mouse. Docked,
    // on the map and on the sensor screen the full strip is always available.
    auto strip = [this]() { return Rectangle{ 0.0f, 0.0f, MenuBarW(), (float)screenHeight_ }; };
    Ui::Desk::Surface bar;
    bar.bounds = [this, strip]() { return CompactMenu() ? quickBounds_ : strip(); };
    bar.isOpen = [this]() { return !hudHidden_; };
    bar.draw = [this]()
    {
        if (CompactMenu())
            DrawQuick();
        else
            DrawMenuBar(WIN_MENUBAR);
    };
    // A window dragged to the left snaps against it rather than sliding under it.
    WindowSpec barSpec = surface(WIN_MENUBAR, "", Layer::Modal, Ui::EscRule::Ignore);
    barSpec.snapTarget = true;
    desk_.AddSurface(barSpec, false, bar);

    // The same strip opened temporarily in flight. Esc closes it and leaves the
    // shortcuts in place. Its appearance never rearranges the pilot's windows.
    Ui::Desk::Surface flyout;
    flyout.bounds = strip;
    flyout.draw = [this]()
    {
        if (CompactMenu())
            DrawMenuBar(WIN_FLYOUT);
    };
    desk_.AddSurface(surface(WIN_FLYOUT, "", Layer::Modal, Ui::EscRule::Close), false, flyout);

    Ui::Desk::Surface menu;
    menu.bounds = [this]() { return contextMenu_.Bounds(); };
    menu.isOpen = [this]() { return contextMenu_.IsOpen(); };
    menu.onClose = [this]() { contextMenu_.Close(); };
    menu.draw = [this]() { contextMenu_.Draw(); };
    desk_.AddSurface(surface(WIN_CONTEXT, "", Layer::Popup, Ui::EscRule::Close), false, menu);

    // F10's panel (#120): a window like the others, on the one layer the treatment never
    // reaches -- a settings window seen through the effect it is adjusting cannot be read
    // while adjusting it. It groups and stacks with nothing below it for the same reason.
    // No context: the look is tuned in space and docked alike.
    WindowSpec look = panel(WIN_LOOK, "", "", Anchor::TopRight, { 316.0f, 8.0f, 320.0f, 520.0f });
    look.layer = Layer::Overlay;
    look.resizable = true;
    look.minSize = { 260.0f, 200.0f };
    desk_.AddWindow(look, "SCREEN TREATMENT", false,
                    [this](Ui::Frame& f) { DrawTreatmentContent(f); });

    Ui::Desk::Surface session;
    session.bounds = fullScreen;
    session.draw = [this]() { DrawGameMenu(); };
    session.onClose = [this]()
    {
        gameMenuRow_ = 0;
        confirmExit_ = Exit::None;
    };
    desk_.AddSurface(surface(WIN_SESSION, "", Layer::Session, Ui::EscRule::Fallback), false,
                     session);
}

// Changes the window size; if fullscreen mode is active — exits it first.
void Game::ApplyResolution(int w, int h)
{
    if (IsWindowState(FLAG_BORDERLESS_WINDOWED_MODE))
        ToggleBorderlessWindowed();
    SetWindowSize(w, h);
    int mon = GetCurrentMonitor();
    SetWindowPosition((GetMonitorWidth(mon) - w) / 2, (GetMonitorHeight(mon) - h) / 2);

    // The windows keep to their anchors on their own (#297); the sizes are updated ahead of
    // time only because GetScreenWidth picks them up next frame.
    screenWidth_ = w;
    screenHeight_ = h;
}

static Ui::Icon ContactIcon(Proto::EntityKind kind, bool hostile)
{
    using Ui::Icon;
    using Kind = Proto::EntityKind;
    switch (kind)
    {
        case Kind::PlayerShip:
        case Kind::Npc: return hostile ? Icon::Ship : Icon::Flight;
        case Kind::Station: return Icon::Station;
        case Kind::Structure: return Icon::Structure;
        case Kind::Derelict: return Icon::Wreck;
        case Kind::Gate: return Icon::Gate;
        case Kind::Field: return Icon::Mine;
        case Kind::Planet: return Icon::Planet;
        case Kind::Nebula: return Icon::Sensor;
        default: return Icon::Target;
    }
}

// The overview (#157), on Ui::Layout (#297): the filters as tabs, and a table that sorts by
// its headings and scrolls -- the playtest found the old list cut off where the window
// ended. What goes in it and in what order is Overview::Build's, which a test can hold;
// this only draws it. Read from the snapshot (M4c); a click maps back to the proxy by id.
void Game::DrawOverviewContent(const Ui::Frame& f)
{
    if (!SystemViewReady())
        return;
    using Ui::Box;
    using Ui::Icon;
    using Ui::Size;
    const Ui::Theme& t = Ui::CurrentTheme();
    Ui::Layout&      L = overviewLayout_;
    const int        window = desk_.Layout().Find(WIN_OVERVIEW);
    const bool       compact = desk_.Layout().Instrument(window);
    const bool       canSwitch = desk_.Layout().CanToggleSize(window);

    const std::vector<Overview::Filter>& filters = Overview::AllFilters();
    overviewTab_ = std::clamp(overviewTab_, 0, (int)filters.size() - 1);

    // The table's columns are the model's sorts.
    static const Overview::Sort      SORTS[] = { Overview::Sort::Name, Overview::Sort::Kind,
                                                 Overview::Sort::Distance };
    const std::vector<Overview::Row> rows = Overview::Build(
        snapshot_.entities, snapshot_.player.pos, filters[overviewTab_],
        SORTS[std::clamp(overviewSort_.column, 0, 2)],
        [this](const Proto::EntitySnapshot& e)
        { return e.kind == Proto::EntityKind::Npc && HostileToPlayerFaction(e.faction); });

    const int  selId = selected_ != nullptr ? selected_->GetId() : 0;
    const bool holding = playerShip_ && playerShip_->GetHoldMode() != HoldMode::None;
    const int  heldId = holding ? playerShip_->GetHoldTargetId() : 0;

    // Whose each row is, as this pilot sees it: the chip before the name (#361), in the
    // same standing colours as the radar and the brackets in the world view, and in the
    // radar's shapes so it never rests on colour alone (#362).
    const Sensor::Standing standing = ViewerStanding();
    auto                   chipOf = [&](const Proto::EntitySnapshot& e, Ui::Cell& cell)
    {
        Sensor::Allegiance a = Sensor::Classify(e, standing);
        if (e.kind == Proto::EntityKind::Structure)
        {
            const auto l = layout_.byId.find(e.id);
            const bool mine = l != layout_.byId.end() && OursOwner(l->second.owner);
            a = mine ? Sensor::Allegiance::Own : Sensor::Allegiance::Neutral;
            // A corp mate's is a friend's (#347): their batteries hold fire for this pilot.
            if (!mine && l != layout_.byId.end() && InMyCorp(l->second.owner))
                a = Sensor::Allegiance::Friendly;
        }
        else if (e.kind == Proto::EntityKind::PlayerShip && InMyCorp(e.name))
            a = Sensor::Allegiance::Friendly;
        if (a == Sensor::Allegiance::Unowned)
            return;
        cell.chip = Sensor::ColorOf(a);
        cell.chipMark = StandingMark(a);
    };

    Ui::TableSpec table;
    if (compact)
    {
        table.id = "contacts";
        table.columns = { { "Object", Size::Grow(), Ui::Align::Start, false, true,
                            t.metrics.rowHeight },
                          { "Range", Size::Fit(), Ui::Align::End } };
        table.rowHeight = t.metrics.rowHeight + 2.0f * t.metrics.gap;
        table.rowMark = [&](int r) { return rows[r].hostile ? t.standing.hostile : t.colors.text; };
    }
    else
    {
        table.id = "overview";
        table.columns = { { "name", Size::Grow(), Ui::Align::Start, true, true },
                          { "type", Size::Fit(0.0f, 96.0f), Ui::Align::Start, true },
                          { "dist", Size::Fit(), Ui::Align::End, true },
                          { "rad/s", Size::Fit(), Ui::Align::End, false } };
        table.sort = &overviewSort_;
    }
    table.rows = (int)rows.size();
    table.rowKey = [&](int r) { return (uint32_t)rows[r].entity->id; };
    table.empty = filters[overviewTab_] == Overview::Filter::Hostile ? "nothing hostile in sight"
                                                                     : "nothing here";
    table.cell = [&](int r, int c)
    {
        const Overview::Row& row = rows[r];
        const bool           held = row.entity->id != 0 && row.entity->id == heldId;
        switch (c)
        {
            // Hostiles in the instruments' hostile colour, because this list is where
            // allegiance belongs: the instrument, not the world view (#117). What the ship is
            // holding station on is marked: a standing order with no visible sign of running
            // is an order a player cannot trust.
            case 0:
            {
                // Another pilot under their corporation's ticker (#347).
                std::string name =
                    row.entity->kind == Proto::EntityKind::PlayerShip ? Tagged(row.name) : row.name;
                // The system's own name is in the header: cut it from the front (#663).
                if (const WorldLoader::SystemInfo* here = CurrentSystemInfo(); here != nullptr)
                    name = Overview::ShortName(name, here->name);
                // The convoy an escort job has this pilot fly with (#430), in the accent: it
                // is what the pilot is here for, and the list is where that is said (#117).
                const bool convoy =
                    Obs::ConvoyPartOf(snapshot_, row.entity->id) != Obs::ConvoyPart::None;
                Ui::Cell cell{ name, row.hostile      ? t.standing.hostile
                                     : held || convoy ? t.colors.accent
                                                      : t.colors.text };
                if (!compact)
                    chipOf(*row.entity, cell);
                else
                {
                    cell.chip = cell.color;
                    cell.chipIcon = ContactIcon(row.entity->kind, row.hostile);
                }
                return cell;
            }
            case 1:
                if (compact)
                    return Ui::Cell{ Ui::Distance(row.distance),
                                     row.hostile ? t.standing.hostile : t.colors.text };
                switch (Obs::ConvoyPartOf(snapshot_, row.entity->id))
                {
                    case Obs::ConvoyPart::Hauler: return Ui::Cell{ "your convoy", t.colors.accent };
                    case Obs::ConvoyPart::Escort:
                        return Ui::Cell{ "convoy escort", t.colors.accent };
                    case Obs::ConvoyPart::None: break;
                }
                // A pilot flagged a criminal is free to shoot (#431 slice 10): said in the
                // list, the instrument, never on the ship itself (#117).
                if (row.entity->kind == Proto::EntityKind::PlayerShip && row.entity->criminal)
                    return Ui::Cell{ "criminal", t.standing.hostile };
                // Locks (#619), in the list where relations are read: one on you, and yours.
                if (const Proto::LockedByView* by = LockingMe(row.entity->id))
                    return Ui::Cell{ by->held ? "LOCKED ON YOU" : "locking you",
                                     t.standing.hostile };
                if (const Proto::LockView* lk = MyLock(row.entity->id))
                    return Ui::Cell{ lk->held ? (lk->active ? "LOCKED *" : "locked")
                                              : TextFormat("lock %.0f%%", lk->progress * 100.0f),
                                     t.colors.accent };
                return Ui::Cell{ row.kind, t.colors.dim };
            // The rate it crosses the guns' line of sight (#619 slice 2): why a gun misses.
            case 3:
                if (row.entity->kind != Proto::EntityKind::Npc &&
                    row.entity->kind != Proto::EntityKind::PlayerShip)
                    return Ui::Cell{ "", t.colors.dim };
                return Ui::Cell{ TextFormat("%.2f",
                                            Obs::AngularVelocityOf(snapshot_.player, *row.entity)),
                                 t.colors.dim };
            default: return Ui::Cell{ Ui::Distance(row.distance), t.colors.dim };
        }
    };
    table.rowFill = [&](int r)
    {
        const int id = rows[r].entity->id;
        if (id != 0 && id == selId)
            return t.colors.selected;
        if (id != 0 && id == heldId)
            return t.colors.hover;
        return Color{ 0, 0, 0, 0 };
    };
    // The whole name and the exact distance, for a row cut short.
    table.tooltip = [&](int r)
    { return std::string(TextFormat("%s  -  %.0f", rows[r].name.c_str(), rows[r].distance)); };

    const bool overlay = t.style.panel == Ui::PanelStyle::Overlay;
    if (compact)
        Ui::DrawSurface(f.Area());

    L.Begin(f);
    L.Column(
        Box()
            .Grow()
            .Pad(compact && overlay ? t.metrics.padding : 0, 0)
            .Gap(compact ? t.metrics.rowGap : t.metrics.gap),
        [&]
        {
            if (compact)
            {
                const auto& m = t.metrics;
                L.Row(Box()
                          .GrowX()
                          .Height(Size::Fixed(overlay ? m.titleHeight : m.titleHeight + 2 * m.gap))
                          .Gap(m.padding)
                          .Align(Ui::Align::Start, Ui::Align::Center),
                      [&]
                      {
                          const auto side = Size::Fixed(m.rowHeight);
                          L.Open(Box()
                                     .Width(side)
                                     .Height(side)
                                     .Fill(t.colors.titleText)
                                     .Icon(Icon::Radar));
                          L.Close();
                          L.Text("Overview", Ui::TextStyle::Title().Tint(t.colors.titleText));
                          if (overviewTab_ != 0)
                              L.Text(Overview::Label(filters[overviewTab_]),
                                     Ui::TextStyle::Small());
                          L.Spacer();
                          const bool hot = L.Hovered("full");
                          L.Row(Box()
                                    .Id("full")
                                    .Pad(m.padding, m.rowGap)
                                    .Fill(hot && canSwitch ? t.colors.hover : Color{}),
                                [&] {
                                    L.Text("Full", Ui::TextStyle::Body().Tint(hot && canSwitch
                                                                                  ? t.colors.text
                                                                                  : t.colors.dim));
                                });
                          L.Tooltip("full",
                                    canSwitch ? "Show filters and all columns" : "Unpin to expand");
                          if (canSwitch && L.Clicked("full"))
                              desk_.ToggleSize(window);
                      });
                L.Divider();
            }
            else
            {
                std::vector<std::string> tabs;
                for (Overview::Filter filter : filters)
                    tabs.push_back(Overview::Label(filter));
                L.Tabs("tabs", tabs, overviewTab_);
            }
            const Ui::TableEvents ev = L.Table(table);
            if (!compact && canSwitch)
                L.Row(Box().GrowX().Align(Ui::Align::End, Ui::Align::Center),
                      [&]
                      {
                          if (L.Button("compact", "Compact"))
                              desk_.ToggleSize(window);
                      });
            // Left: select it. Right: what to do about it -- approach, orbit, warp, dock.
            const int hit = ev.clicked >= 0 ? ev.clicked : ev.rightClicked;
            if (hit >= 0)
            {
                if (Entity* contact = FindEntityById(rows[hit].entity->id))
                {
                    selected_ = contact;
                    if (ev.clicked >= 0)
                        ShowSelection();
                    else
                        OpenContextMenu(contact);
                }
            }
        });
    L.End();
    L.Draw();
}

// The selected-item window (#297), as EVE has it: what the target is, and what to do about
// it. The buttons are Actions::For -- the list the right-click menu shows and the agent's
// tools mirror -- and the range control is the one the orbit, keep and follow buttons use,
// the player's own distance rather than one of the menu's three presets (#298).
void Game::DrawTargetContent(const Ui::Frame& f)
{
    using Ui::Box;
    using Ui::Size;
    using Ui::TextStyle;
    const Ui::Theme& t = Ui::CurrentTheme();
    Ui::Layout&      L = targetLayout_;

    // Read the selected target from the snapshot by id (M4c). If it's not there (vanished),
    // there's no target.
    const Proto::EntitySnapshot* e = SelectedContact();

    L.Begin(f);
    if (e == nullptr)
    {
        L.Scroll(
            Box().Grow().Id("empty").Gap(t.metrics.gap),
            [&]
            {
                L.Text("Select an object", TextStyle::Title());
                L.Text("Click an object in space or in Overview. Press " +
                           bindings_.Label(KEY_TAB) + " to cycle through ships.",
                       TextStyle::Body().Tint(t.colors.dim).Wrap());
                if (L.Button("cycle", "Next ship", Ui::ButtonRole::Normal, true, Ui::Icon::Next))
                    CycleTarget(1);
                if (L.Button("overview", "Overview", Ui::ButtonRole::Normal, true,
                             Ui::Icon::Overview))
                    desk_.Reveal(WIN_OVERVIEW);
            });
        L.End();
        L.Draw();
        return;
    }

    // A new target starts at its own default range; the player's choice stays with the
    // target it was made for.
    if (holdRangeFor_ != e->id)
    {
        holdRange_ = Actions::DefaultRange(e->size);
        holdRangeFor_ = e->id;
    }
    // From just outside the object to far enough to stand off a planet; nearer than anything
    // a sublight hold would take minutes to cross. The overview and a warp cover the rest.
    const float lo = std::max(e->size * 1.1f, 30.0f);
    const float hi = std::max(60000.0f, lo * 4.0f);
    holdRange_ = std::clamp(holdRange_, lo, hi);

    const std::vector<Actions::Action> actions =
        selected_ != nullptr ? Actions::For(ActionTarget(*selected_), playerShip_->GetPosition())
                             : std::vector<Actions::Action>();
    const float              dist = Vector2Distance(e->pos, snapshot_.player.pos);
    const Sensor::Allegiance allegiance = Sensor::Classify(*e, ViewerStanding());
    const bool               heldHere =
        playerShip_->GetHoldMode() != HoldMode::None && playerShip_->GetHoldTargetId() == e->id;

    using Actions::Action;
    using Actions::Verb;
    using Ui::ButtonRole;
    using Ui::Icon;
    const auto  commands = Actions::GroupTargetCommands(actions);
    const auto& m = t.metrics;
    const bool ship = e->kind == Proto::EntityKind::Npc || e->kind == Proto::EntityKind::PlayerShip;
    const bool hostile = allegiance == Sensor::Allegiance::Hostile;
    const Proto::LockView*     lock = MyLock(e->id);
    const Proto::LockedByView* by = LockingMe(e->id);
    const float                room = f.Area().width - L.U(L.ScrollGutter());
    const bool                 narrow = room < L.U(290.0f);
    const std::string          key = "target/" + std::to_string(e->id) + "/";

    auto subject = [&]
    {
        const std::string name = Overview::LabelOf(*e);
        const std::string distance = Ui::Distance(dist);
        const float       side = narrow ? m.buttonHeight : m.rowHeight * 2;
        const TextStyle   title{ Ui::Face::Strong, narrow ? t.fontSize.title : t.fontSize.heading,
                               t.colors.titleText };
        const TextStyle   digits{ Ui::Face::Numbers, t.fontSize.title, t.colors.text };
        const auto        width = [&](std::string_view text)
        { return Ui::MeasureString(title.face, L.U(title.size), text).x; };
        const float right =
            std::max(Ui::MeasureString(digits.face, L.U(digits.size), distance).x,
                     Ui::MeasureString(Ui::Face::Regular, L.U(t.fontSize.label), "Distance").x);
        L.Row(Box().GrowX().Id("subject").Gap(m.gap).Align(Ui::Align::Start, Ui::Align::Center),
              [&]
              {
                  L.Row(Box()
                            .Width(Size::Fixed(side))
                            .Height(Size::Fixed(side))
                            .Icon(ContactIcon(e->kind, hostile))
                            .Fill(Sensor::ColorOf(allegiance)),
                        [] {});
                  L.Column(
                      Box().GrowX(),
                      [&]
                      {
                          L.Text(Ui::Ellipsize(name, room - L.U(side + 2 * m.gap) - right, width),
                                 title);
                          L.Text(
                              Overview::KindWord(*e),
                              TextStyle::Label().Tint(hostile ? t.standing.hostile : t.colors.dim));
                      });
                  L.Column(Box().Align(Ui::Align::End, Ui::Align::Center),
                           [&]
                           {
                               L.Text("Distance", TextStyle::Label());
                               L.Text(distance, digits);
                           });
              });
        L.Tooltip("subject", Actions::Heading(name, dist));
    };

    auto button = [&](const Action& a, bool primary)
    {
        // A click belongs to the contact and the verb that was on screen, even if a lock
        // changes or another contact is selected between frames.
        const bool        stop = a.verb == Verb::Attack && weaponOn_;
        const std::string label = stop ? "Stop fire" : a.label;
        Icon              icon = Icon::Target;
        switch (a.verb)
        {
            case Verb::Lock: icon = Icon::Lock; break;
            case Verb::Unlock: icon = Icon::Unlock; break;
            case Verb::Attack: icon = stop ? Icon::Stop : Icon::Fire; break;
            case Verb::Approach: icon = Icon::Approach; break;
            case Verb::Warp: icon = Icon::Warp; break;
            case Verb::Dock: icon = Icon::Dock; break;
            case Verb::Mine: icon = Icon::Mine; break;
            case Verb::Jump: icon = Icon::Gate; break;
            case Verb::Investigate: icon = Icon::Wreck; break;
            case Verb::Defence: icon = Icon::Shield; break;
            case Verb::Build: icon = Icon::Structure; break;
            case Verb::Dismantle: icon = Icon::Repair; break;
            case Verb::Take: icon = Icon::Station; break;
            default: break;
        }
        const std::string id = key + label;
        if (L.Button(id, label, primary ? ButtonRole::Primary : ButtonRole::Normal, true, icon))
        {
            if (stop)
                SetWeapons(false);
            else
                Perform(a, e->id, {});
        }
        if (a.verb == Verb::Lock)
            L.Tooltip(id, "Acquire a lock. Wait for confirmation before attacking.");
        else if (a.verb == Verb::SetActive)
            L.Tooltip(id, "Aim the weapons at this lock");
        else if (a.verb == Verb::Unlock)
            L.Tooltip(id, "Release this lock and free its slot");
    };

    auto interaction = [&]
    {
        if (commands.interaction.empty())
            return;
        L.Row(Box().GrowX().Gap(m.rowGap),
              [&]
              {
                  for (const Action& a : commands.interaction)
                      button(a, &a == &commands.interaction.front() && a.verb != Verb::Unlock);
              });
    };

    // Keep the subject in view. In short windows it scrolls with the orders,
    // and the main command comes first so it fits even at the minimum height.
    const bool pin = f.Area().height >= L.U(7 * (m.buttonHeight + m.rowGap));
    if (pin)
        L.Column(Box().GrowX().Pad(0, 0, 0, m.gap), subject);
    L.Scroll(
        Box()
            .Grow()
            .Id(pin ? "details" : "target", (uint32_t)e->id)
            .Gap(std::max(m.rowGap, m.gap - m.border)),
        [&]
        {
            if (!pin)
            {
                subject();
                interaction();
            }
            if (ship)
            {
                ShipStats  shipStats;
                const bool shield = e->kind == Proto::EntityKind::PlayerShip;
                const bool armour = StatsOfDesign(e->design, shipStats) && shipStats.armour > 0.0f;
                const bool stacked = narrow && shield && armour;
                L.Row(Box().GrowX().Gap(m.gap).Align(Ui::Align::Start, Ui::Align::End),
                      [&]
                      {
                          if (shield)
                              L.Gauge("Shield", e->shieldFrac, t.standing.own, {}, stacked);
                          if (armour)
                              L.Gauge("Armour", e->armourFrac, t.colors.warn, {}, stacked);
                          L.Gauge("Hull", e->hullFrac,
                                  e->hullFrac > 0.3f ? t.colors.titleText : t.colors.bad, {},
                                  stacked);
                      });
            }

            // Our lock and the other pilot's lock are independent.
            const float omega = ship ? Obs::AngularVelocityOf(snapshot_.player, *e) : 0.0f;
            if (ship || lock || by)
                L.Row(Box().GrowX().Gap(m.rowGap),
                      [&]
                      {
                          if (lock)
                              L.Text(lock->held
                                         ? (lock->active ? "Active lock" : "Lock held")
                                         : TextFormat("Locking %.0f%%", lock->progress * 100.0f),
                                     TextStyle::Strong().Tint(t.colors.accent).Wrap());
                          else
                              L.Text("No lock", TextStyle::Body().Tint(t.colors.dim));
                          L.Spacer();
                          if (by)
                              L.Text(by->held ? "Locked on you" : "Locking you",
                                     TextStyle::Strong().Tint(t.standing.hostile).Wrap());
                          else if (ship)
                              L.Text(TextFormat("Angular %.2f rad/s", omega), TextStyle::Label());
                      });

            if (pin)
                interaction();
            float suggested = 0.0f;
            if (ship)
            {
                const auto  aim = Obs::EstimateVolley(playerShip_->GetGuns(), dist, omega, e->size);
                const Color tint =
                    aim.trackingLimited || aim.quality <= 0.66f ? t.colors.warn : t.colors.good;
                L.Row(Box().GrowX().Gap(t.metrics.gap),
                      [&]
                      {
                          L.Text("Volley (est.)", TextStyle::Label());
                          L.Text(aim.percent, TextStyle::Strong().Tint(tint));
                          L.Spacer();
                          if (aim.trackingLimited)
                          {
                              const bool orbit =
                                  heldHere && playerShip_->GetHoldMode() == HoldMode::Orbit;
                              if (orbit && aim.holdRange >= lo)
                              {
                                  // Keep the normal range field and Hold button available. This
                                  // shortcut uses the fitted guns' range for this target alone.
                                  const float       range = std::min(aim.holdRange, hi);
                                  const std::string id = "hold-optimal/" + std::to_string(e->id);
                                  if (L.Button(id, "Hold " + Ui::Distance(range),
                                               ButtonRole::Normal, true, Icon::Hold))
                                      suggested = range;
                                  L.Tooltip(
                                      id,
                                      "Tracking limit. Leave orbit and hold in range of every gun");
                              }
                              else
                                  L.Text("Tracking limit", TextStyle::Body().Tint(tint).Wrap());
                          }
                          else if (aim.quality <= 0.33f && !playerShip_->GetGuns().empty())
                              L.Text(aim.quality == 0.0f ? "Out of reach" : "Move closer",
                                     TextStyle::Body().Tint(tint).Wrap());
                      });
                if (by)
                    L.Field("Angular", TextFormat("%.2f rad/s", omega), t.colors.dim);
            }

            L.Divider();
            L.Row(Box().GrowX().Gap(m.rowGap),
                  [&]
                  {
                      for (const Action& a : commands.travel)
                          button(a, false);
                      if (heldHere && L.Button(key + "release", "Release", ButtonRole::Normal, true,
                                               Icon::Release))
                          ReleaseHold();
                  });
            if (e->id != 0)
            {
                L.Row(Box().GrowX().Gap(t.metrics.gap).Align(Ui::Align::Start, Ui::Align::Center),
                      [&]
                      {
                          L.Text("Range", TextStyle::Label());
                          // By ratio: 200 to 400 is as large a step as 20 000 to 40 000.
                          L.Column(Box().GrowX(), [&]
                                   { L.Slider(key + "rangeSlider", holdRange_, lo, hi, true); });
                          L.Column(Box().Width(Size::Fixed(72.0f)),
                                   [&] { L.NumberField(HoldRangeField(), holdRange_, lo, hi); });
                      });
                // Clicking the shortcut also commits any text being edited. Apply
                // the new order after that commit so the field and the order agree.
                if (suggested > 0.0f)
                {
                    holdRange_ = suggested;
                    Action keep;
                    keep.verb = Verb::Keep;
                    keep.distance = suggested;
                    Perform(keep, e->id, {});
                }
                L.Row(Box().GrowX().Gap(t.metrics.rowGap),
                      [&]
                      {
                          struct Hold
                          {
                              Icon          icon;
                              Actions::Verb verb;
                              const char*   tip;
                          };
                          // Named as the menu names them (#365): the range is beside them.
                          static const Hold holds[] = {
                              { Icon::Orbit, Actions::Verb::Orbit, "Circle it at this range" },
                              { Icon::Hold, Actions::Verb::Keep,
                                "Hold this distance from it, moving only as much as that takes" },
                              { Icon::Follow, Actions::Verb::Follow,
                                "Hold this distance and match its velocity" },
                          };
                          for (const Hold& h : holds)
                          {
                              // Lit while it is the order the ship is flying.
                              const bool on = heldHere && Actions::HoldMode(h.verb) ==
                                                              (int)playerShip_->GetHoldMode() + 2;
                              const std::string id = key + Actions::Name(h.verb);
                              if (L.Button(id, Actions::Name(h.verb),
                                           on ? ButtonRole::Selected : ButtonRole::Normal, true,
                                           h.icon))
                              {
                                  Actions::Action a;
                                  a.verb = h.verb;
                                  a.distance = holdRange_;
                                  Perform(a, e->id, { 0.0f, 0.0f });
                              }
                              L.Tooltip(id, h.tip);
                          }
                      });
            }

            for (const Action& a : commands.more)
                button(a, false);

            L.Divider();
            // The active ship already has its own gauges above. Show the switcher
            // when there is another lock to address or a different selection.
            for (const Proto::LockView& lk : snapshot_.player.locks)
            {
                if (ship && lk.active && lk.id == e->id && snapshot_.player.locks.size() == 1)
                    continue;
                const Proto::EntitySnapshot* lt = nullptr;
                for (const auto& es : snapshot_.entities)
                    if (es.id == lk.id)
                    {
                        lt = &es;
                        break;
                    }
                const std::string name = lt != nullptr ? Overview::LabelOf(*lt) : "(out of sight)";
                std::string       state;
                if (!lk.held)
                    state = TextFormat("Locking %.0f%%", lk.progress * 100.0f);
                else if (lt == nullptr)
                    state = "Lock held";
                else
                {
                    if (lt->kind == Proto::EntityKind::PlayerShip)
                        state += TextFormat("Shield %.0f%%  ", lt->shieldFrac * 100.0f);
                    ShipStats stats;
                    if (StatsOfDesign(lt->design, stats) && stats.armour > 0.0f)
                        state += TextFormat("Armour %.0f%%  ", lt->armourFrac * 100.0f);
                    state += TextFormat("Hull %.0f%%", lt->hullFrac * 100.0f);
                }
                const std::string id = "lock/" + std::to_string(lk.id);
                if (L.Button(id, name + "  " + state,
                             lk.active ? ButtonRole::Selected : ButtonRole::Normal, true,
                             Icon::Lock))
                    SendAction(Proto::Act::SetActive{ lk.id });
                L.Tooltip(id, lk.active ? "Active lock" : "Make this lock active");
            }

            if (e->kind == Proto::EntityKind::Npc || e->kind == Proto::EntityKind::Station)
                // Allegiance, in the instruments' colours (#117).
                L.Field("Faction", FactionName(e->faction), Sensor::ColorOf(allegiance));
            if (e->kind == Proto::EntityKind::Station)
            {
                if (const Station* station = StationById(e->id))
                {
                    L.Field("Type", StationRoleName(station->GetRole()), t.colors.text);
                    const float rep = player_.GetReputation(e->faction);
                    L.Field("Standing",
                            TextFormat("%s  %d", Factions::TierName(Factions::TierOf(rep)).c_str(),
                                       (int)rep),
                            StandingColor(e->faction));
                    const float reach = DockReach(*station);
                    L.Field("Docking range", Ui::Distance(reach), t.colors.text);
                    const auto dock = bindings_.Label(KEY_E);
                    L.Text(dist <= reach
                               ? "In range. Press " + dock + " to request docking."
                               : "Dock starts the approach. Press " + dock + " when in range.",
                           TextStyle::Body()
                               .Tint(dist <= reach ? t.colors.good : t.colors.dim)
                               .Wrap());
                }
            }
            // Another pilot's corporation (#347), a corp mate's in the friendly colour.
            if (e->kind == Proto::EntityKind::PlayerShip)
            {
                const std::string tick = TickerOf(e->name);
                const bool        mate = InMyCorp(e->name);
                L.Field("Corporation",
                        tick.empty() ? std::string("none")
                        : mate       ? corpView_.name + " [" + tick + "]"
                                     : "[" + tick + "]",
                        mate ? t.standing.friendly : t.colors.text);
                // What the law says of them (#431 slice 10): shooting a criminal is no crime.
                L.Field("Security status", TextFormat("%+.1f", e->securityStatus),
                        e->securityStatus < 0.0f ? t.colors.warn : t.colors.text);
                if (e->criminal)
                    L.Field("Flag", "criminal: free to shoot", t.standing.hostile);
            }
            // A hauler's hold (#343), or what a wreck or a can still holds (#472).
            if (e->kind == Proto::EntityKind::Npc && e->cargo >= 0 && e->cargo < Goods::Count() &&
                e->cargoAmount > 0)
                L.Field("Cargo",
                        TextFormat("%d %s", e->cargoAmount,
                                   ResourceName(ResourceType::FromIndex(e->cargo)).c_str()),
                        t.colors.text);
            else if (e->kind == Proto::EntityKind::Derelict && InventoryList::Total(e->holds) > 0)
            {
                L.Text("Holds", Ui::TextStyle::Label());
                L.Text(InventoryList::Describe(e->holds),
                       Ui::TextStyle::Body().Tint(t.colors.text).Wrap());
            }
            else if (e->kind == Proto::EntityKind::Structure)
            {
                const auto l = layout_.byId.find(e->id);
                if (l != layout_.byId.end())
                {
                    const Proto::EntityLayout& el = l->second;
                    const bool                 mine = el.owner == pilotName_;
                    L.Field("Owner", mine ? "you" : OwnerLabel(el),
                            OursOwner(el.owner)  ? t.standing.own
                            : InMyCorp(el.owner) ? t.standing.friendly
                                                 : t.colors.text);
                    const double now = worldClock_.Now(GetTime());
                    if (el.completesAt > now)
                    {
                        // The site's progress is the clock's, not a figure the server sends
                        // (#136).
                        const double span = el.completesAt - el.startedAt;
                        const float  p = span > 0.0 ? (float)((now - el.startedAt) / span) : 1.0f;
                        L.Field("Building", TextFormat("%.0f s left", el.completesAt - now),
                                t.colors.dim);
                        L.Bar(Clamp(p, 0.0f, 1.0f), t.colors.warn);
                    }
                    else if (el.expiresAt > 0.0)
                        L.Field("Stands", TextFormat("%.0f min more", (el.expiresAt - now) / 60.0),
                                t.colors.dim);
                    // Whether it stands by the holder's leave (#431 slice 6): a trespasser is
                    // anyone's to shoot, and that is worth seeing before firing.
                    switch ((LicenceState)el.licence)
                    {
                        case LicenceState::Licensed:
                            L.Field(
                                "Licence",
                                TextFormat("paid, %.0f h more", (el.licenceUntil - now) / 3600.0),
                                t.colors.text);
                            break;
                        case LicenceState::Unpaid:
                            L.Field("Licence",
                                    TextFormat("unpaid, lapses in %.0f h",
                                               (el.licenceUntil - now) / 3600.0),
                                    t.colors.warn);
                            break;
                        case LicenceState::Trespass:
                            L.Field("Licence", "none: trespassing, lawless to shoot", t.colors.bad);
                            break;
                        case LicenceState::None: break;
                    }
                    // Its hull, from the proxy, which knows its blueprint and its time line: a
                    // site's grows as it goes up (#39).
                    if (const Entity* p = FindEntityById(e->id))
                        if (p->GetKind() == EntityKind::Structure)
                        {
                            const Structure& s = *static_cast<const Structure*>(p);
                            const float      h = s.HullFraction(now);
                            L.Field("Hull", TextFormat("%.0f%%", h * 100.0f), t.colors.text);
                            L.Bar(h, h > 0.3f ? t.colors.good : t.colors.bad);
                            // What it mends (#431 D1): fire below this rate does nothing.
                            if (s.MendRate() > 0.0f)
                                L.Field("Mends", TextFormat("%.0f hull/s", s.MendRate()),
                                        t.colors.dim);
                            else if (!s.Mends())
                                L.Field("Mends", "nothing: unsupplied", t.colors.warn);
                        }
                    // Its owner sets its rules, and so does their corporation's CEO or a
                    // director (#347).
                    if (ManagesFor(el.owner) && selected_ != nullptr &&
                        ActionTarget(*selected_).armed)
                        DrawDefenceControls(L, el);
                }
            }
            else if (e->kind == Proto::EntityKind::Field && e->ore >= 0)
            {
                L.Field("Ore", ResourceName(ResourceType::FromIndex(e->ore)), t.colors.text);
                // Where a field the world's events made is in its life (#617): an omen is a
                // body falling in with nothing yet to mine, and it ends at a moment.
                if (!e->phase.empty())
                    L.Field("Stage",
                            e->phase == "arriving"
                                ? (e->arrivesIn > 0.0
                                       ? "incoming, arrives in " + Overview::ArrivesIn(e->arrivesIn)
                                       : std::string("incoming, not yet landed"))
                                : (e->stage.empty() ? e->phase : e->stage),
                            e->phase == "arriving" ? t.colors.warn : t.colors.text);
                // What is left (#348): mined by everyone, growing back slowly.
                if (e->oreMax > 0 && e->phase != "arriving")
                {
                    // A field with a life holds less as it ages (#617): of what it can hold now.
                    const int   cap = e->oreCap >= 0 ? std::min(e->oreCap, e->oreMax) : e->oreMax;
                    const float left = (float)e->oreLeft / (float)std::max(1, cap);
                    L.Field("Left",
                            TextFormat("%d left (cap %d)", std::min(e->oreLeft, cap), e->oreMax),
                            left > 0.3f ? t.colors.text : t.colors.warn);
                    L.Bar(Clamp(left, 0.0f, 1.0f), left > 0.3f ? t.colors.good : t.colors.warn);
                }
                const auto lay = layout_.byId.find(e->id);
                if (lay != layout_.byId.end() && lay->second.expiresAt > 0.0 &&
                    e->phase != "arriving")
                {
                    const double gone =
                        std::max(0.0, lay->second.expiresAt - worldClock_.Now(GetTime()));
                    L.Field(
                        "Disperses in",
                        TextFormat("%d h %02d min", (int)(gone / 3600.0), (int)(gone / 60.0) % 60),
                        t.colors.dim);
                }
            }
            else if (e->kind == Proto::EntityKind::Gate)
            {
                // An unstable mouth (#342 S4): counted down by the clock, as a site is, and
                // only for small ships until somebody anchors it.
                const auto l = layout_.byId.find(e->id);
                if (l != layout_.byId.end() && l->second.expiresAt > 0.0)
                {
                    const double left =
                        std::max(0.0, l->second.expiresAt - worldClock_.Now(GetTime()));
                    L.Field(
                        "Collapses in",
                        TextFormat("%d h %02d min", (int)(left / 3600.0), (int)(left / 60.0) % 60),
                        t.colors.warn);
                    L.Field("Passage", "small ships only", t.colors.dim);
                }
            }
        });
    L.End();
    L.Draw();
}

// One's own armed structure's rules of engagement (#340): the four modes, the threshold or
// the allow-list the chosen one reads, and what it costs in this system -- the law is the
// system's holder's, as the server will judge it. A change is sent at once; the layout's
// delta says when the server has taken it.
void Game::DrawDefenceControls(Ui::Layout& L, const Proto::EntityLayout& el)
{
    using Ui::Box;
    using Ui::TextStyle;
    const Ui::Theme& t = Ui::CurrentTheme();
    const Defence&   now = el.defence;
    if (defenceFor_ != el.id || defenceSeen_ != now)
    {
        defenceFor_ = el.id;
        defenceSeen_ = now;
        defenceThreshold_ = now.threshold;
        defenceList_ = AllowListText(now);
    }
    Defence want = now;
    bool    send = false;

    L.Divider();
    L.Text("RULES OF ENGAGEMENT", TextStyle::Label());
    static const Engage modes[] = { Engage::Hold, Engage::Return, Engage::Enemies,
                                    Engage::Strangers };
    static const char*  tips[] = {
        "Never fires, not even back",
        "Fires back at whoever shot at it in the last minute",
        ("Also fires first at factions you stand below the threshold with, and at players "
          "wanted by a lawful faction"),
        "Fires at everyone but you and the names on the allow-list",
    };
    for (int row = 0; row < 2; row++)
        L.Row(Box().GrowX().Gap(t.metrics.rowGap),
              [&]
              {
                  for (int k = row * 2; k < row * 2 + 2; k++)
                  {
                      const std::string id = std::string("roe_") + EngageName(modes[k]);
                      if (L.Button(id, EngageLabel(modes[k]), now.engage == modes[k]) &&
                          now.engage != modes[k])
                      {
                          want.engage = modes[k];
                          send = true;
                      }
                      L.Tooltip(id, tips[k]);
                  }
              });
    if (now.engage == Engage::Enemies)
        L.FormRow("Below standing",
                  [&]
                  {
                      if (L.NumberField("roe_threshold", defenceThreshold_, Defence::THRESHOLD_MIN,
                                        Defence::THRESHOLD_MAX))
                      {
                          want.threshold = defenceThreshold_;
                          send = true;
                      }
                  });
    if (now.engage == Engage::Strangers)
    {
        L.Text("Holds fire for (players and factions, by commas):",
               TextStyle::Body().Tint(t.colors.dim));
        Ui::TextFieldOptions opt;
        opt.placeholder = "nobody";
        opt.maxLength = 512;
        if (L.TextField("roe_list", defenceList_, opt).submitted)
        {
            ReadAllowList(defenceList_, want);
            send = true;
        }
    }

    // What the chosen mode costs here: the law the server will judge it by.
    bool      lawful = false;
    FactionId law = Factions::Unaffiliated();
    for (const Proto::GalaxySystemStat& g : galaxyState_.systems)
        if (g.id == layout_.systemId)
        {
            law = g.controller;
            lawful = g.claimed && Factions::IsLawful(law);
        }
    const bool costly =
        lawful && (now.engage == Engage::Enemies || now.engage == Engage::Strangers);
    L.Text(DefenceCost(now.engage, lawful, law),
           TextStyle::Body().Wrap().Tint(costly ? t.colors.warn : t.colors.dim));

    if (send && want != now)
    {
        SendAction(Proto::Act::SetDefence{ el.id, want });
    }
}

bool Game::CompactMenu() const
{
    return mode_ == GameMode::Flying && !desk_.IsOpen(WIN_MAP) && !desk_.IsOpen(WIN_SENSOR) &&
           CurrentSystemInfo();
}

// A menu press takes effect between frames.
void Game::HandleMenuBar()
{
    // The bar is laid out while it is drawn, which is where a click on it is seen; the window
    // it stands for is opened or closed here, before anything else is drawn.
    if (desk_.IsOpen(WIN_SENSOR) && (menuToggle_ == WIN_TARGET || menuToggle_ == WIN_SENSOR))
        LeaveSensor(menuToggle_ == WIN_TARGET);
    else if (!menuToggle_.empty())
        desk_.Toggle(menuToggle_);
    if (!CompactMenu() || (!menuToggle_.empty() && menuToggle_ != WIN_FLYOUT))
        desk_.SetOpen(WIN_FLYOUT, false);
    menuToggle_.clear();
    // A theme picked in Settings, likewise switched to between frames: it rasterises every
    // font again, which a layout half declared in the old one must not see.
    if (!themeToUse_.empty() && Ui::UseTheme(themeToUse_))
    {
        Ui::SetThemeSetting(themeToUse_);
        reviewLayout_ = false;
        SaveSettings();
    }
    themeToUse_.clear();
}

void Game::DrawQuick()
{
    using Ui::Align;
    using Ui::Box;
    using Ui::Size;
    using Ui::TextStyle;
    if (quickBounds_.width <= 0 || quickBounds_.height <= 0)
        return;

    const auto& t = Ui::CurrentTheme();
    const auto& m = t.metrics;
    const auto& c = t.colors;
    const auto& p = snapshot_.player;
    const bool  overlay = t.style.panel == Ui::PanelStyle::Overlay;
    const bool  open = desk_.IsOpen(WIN_FLYOUT);
    Ui::Layout& L = quickLayout_;
    L.Begin(desk_.SurfaceFrame(WIN_MENUBAR, quickBounds_));
    const float glyph = m.rowHeight + m.barHeight;
    const Size  side = Size::Fixed(glyph);
    const auto  cargoKey = bindings_.Label(KEY_I);
    const float gap = open ? m.rowGap : m.gap + m.border;
    const float menu = m.menuBar + t.fontSize.small;
    const auto  label = [&](const char* id) {
        return TextStyle{ Ui::Face::Strong, t.fontSize.title, L.Hovered(id) ? c.accent : c.text };
    };
    L.Row(Box().Grow(),
          [&]
          {
              L.Row(Box().Id(WIN_INVENTORY).Grow().Gap(gap).Align(Align::Start, Align::Center),
                    [&]
                    {
                        L.Row(Box().Id("box").Width(side).Height(side), [] {});
                        L.Text("Cargo", label(WIN_INVENTORY));
                        const TextStyle digits{ Ui::Face::Numbers, t.fontSize.body, c.dim };
                        const TextStyle keyStyle =
                            overlay ? TextStyle{ Ui::Face::Strong, t.fontSize.label, c.dim }
                                    : digits;
                        const auto  shortcut = overlay ? "[" + cargoKey + "]" : cargoKey;
                        const float keyWidth = std::max(
                            L.U(m.rowHeight),
                            std::ceil(
                                Ui::MeasureString(keyStyle.face, L.U(keyStyle.size), shortcut).x) +
                                2 * L.U(m.border));
                        const float available =
                            quickBounds_.width - L.U(menu) - L.U(glyph) -
                            Ui::MeasureString(Ui::Face::Strong, L.U(t.fontSize.title), "Cargo").x;
                        const bool showKey = available >= keyWidth + (open ? 2 : 3) * L.U(gap);
                        if (!open)
                        {
                            const auto measure = [&](std::string_view s)
                            { return Ui::MeasureString(digits.face, L.U(digits.size), s).x; };
                            const float room =
                                available - 2 * L.U(gap) - (showKey ? keyWidth + L.U(gap) : 0);
                            std::string volume = TextFormat("%d / %d", p.cargoUsed, p.cargoCap);
                            if (measure(volume) > room)
                                volume = TextFormat("%d/%d", p.cargoUsed, p.cargoCap);
                            L.Text(Ui::Ellipsize(volume, room, measure), digits);
                        }
                        if (showKey)
                            L.Row(Box()
                                      .Width(Size::Fixed(keyWidth / L.ScaleFactor()))
                                      .Height(Size::Fixed(m.rowHeight))
                                      .Align(Align::Center, Align::Center)
                                      .Border(overlay ? Color{} : c.border, m.border),
                                  [&] { L.Text(shortcut, keyStyle); });
                    });
              L.Row(Box()
                        .Id(WIN_FLYOUT)
                        .Grow()
                        .Width(Size::Fixed(menu))
                        .Gap(m.rowGap)
                        .Align(Align::End, Align::Center),
                    [&]
                    {
                        L.Row(Box().Id("list").Width(side).Height(side), [] {});
                        L.Text("Menu", label(WIN_FLYOUT));
                    });
          });
    L.Tooltip(WIN_INVENTORY,
              "Cargo (" + cargoKey + ")   " + InventoryList::Room(p.cargoUsed, p.cargoCap));
    L.Tooltip(WIN_FLYOUT, open ? "Close menu (Esc)" : "Open windows and settings");
    if (L.Clicked(WIN_INVENTORY))
        menuToggle_ = WIN_INVENTORY;
    if (L.Clicked(WIN_FLYOUT))
        menuToggle_ = WIN_FLYOUT;
    L.End();
    L.Draw(overlay);
    const auto icon = overlay ? Ui::DrawHudIcon : Ui::DrawIcon;
    icon(Ui::Icon::Cargo, L.BoxOf("box"), c.text);
    icon(open ? Ui::Icon::Close : Ui::Icon::Overview, L.BoxOf("list"), c.text);
}

// The menu bar down the left edge, laid out like a window (#297): one button per window,
// named in a word rather than a three-letter code, the open ones lit, and the key that opens
// each one said when the cursor rests on it.
// The desk supplies availability, names and open state. Group its switches
// by task without changing window registration, stacking or saved layouts.
void Game::DrawMenuBar(const char* owner)
{
    using Ui::Align;
    using Ui::Box;
    using Ui::Size;
    const auto items = desk_.MenuSlots();

    const Ui::Theme& t = Ui::CurrentTheme();
    const auto&      m = t.metrics;
    const bool       overlay = t.style.panel == Ui::PanelStyle::Overlay;
    Ui::Layout&      L = menuLayout_;
    const Rectangle  area{ 0.0f, 0.0f, MenuBarW(), (float)screenHeight_ };
    if (overlay)
        desk_.CoverWindows(area);
    L.Begin(desk_.SurfaceFrame(owner, area));

    // Clay rounds each length separately. Budget whole pixels so even the last
    // switch fits at fractional scales. A short screen puts labels beside icons.
    auto startsGroup = [&](size_t i)
    { return i && items[i - 1].style.group != items[i].style.group; };
    int gaps = 2;  // top and bottom
    for (size_t i = 0; i < items.size(); ++i)
        if (startsGroup(i))
            ++gaps;
    const float line = L.LinePx(Ui::TextStyle::Small());
    const float count = (float)std::max<size_t>(1, items.size());
    const float spare = std::floor((area.height - count * line) / gaps);
    const float gap = std::max(L.U(m.border), std::min(L.U(m.gap), spare));
    const float share = std::floor((area.height - gaps * gap) / count);
    const float height = std::max(0.0f, std::min(L.U(m.titleHeight + m.rowHeight + m.gap), share));
    const float scale = L.ScaleFactor();
    const Vector2 size{ m.menuBar, height / scale };

    L.Column(
        Box().Grow().Pad(0, gap / scale).Fill(overlay ? Color{} : t.colors.shade),
        [&]
        {
            for (size_t i = 0; i < items.size(); ++i)
            {
                const auto& slot = items[i];
                if (slot.id == WIN_SETTINGS)
                    L.Spacer();  // Settings always lives at the foot of the bar
                if (startsGroup(i))
                    L.Row(Box()
                              .GrowX()
                              .Height(Size::Fixed(gap / scale))
                              .Pad(m.gap, 0)
                              .Align(Align::Center, Align::Center),
                          [&] { L.Divider(); });

                if (L.WindowSwitch(slot.id, slot.label, slot.open, slot.shown, size,
                                   slot.style.shortName))
                    menuToggle_ = slot.id;
                if (L.Hovered(slot.id))
                {
                    // The pilot can change shortcuts after the desk has been registered.
                    static const std::map<std::string, int> shortcuts{
                        { WIN_TARGET, KEY_T },   { WIN_OVERVIEW, KEY_O }, { WIN_RADAR, KEY_R },
                        { WIN_MISSIONS, KEY_J }, { WIN_SCANNER, KEY_P },  { WIN_INVENTORY, KEY_I },
                        { WIN_MAP, KEY_G },      { WIN_SENSOR, KEY_V }
                    };
                    const auto it = shortcuts.find(slot.id);
                    L.Tooltip(slot.id, it == shortcuts.end()
                                           ? slot.tip
                                           : slot.tip + "  (" + bindings_.Label(it->second) + ")");
                }
            }
        });
    L.End();
    L.Draw(overlay);
    const auto icon = overlay ? Ui::DrawHudIcon : Ui::DrawIcon;
    for (const auto& slot : items)
    {
        const bool  hot = L.Hovered(slot.id);
        const Color ink = overlay && hot      ? t.colors.titleText
                          : slot.shown || hot ? t.colors.accent
                          : slot.open         ? t.colors.text
                                              : t.colors.dim;
        icon(slot.style.icon, L.BoxOf(slot.id, 1), ink);
    }
    if (!overlay)
        DrawLineEx({ area.width, 0.0f }, { area.width, area.height }, L.U(m.border),
                   t.colors.border);
}

// The module bar (#619 slice 3, documents/combat_and_flight.md 3.5): the status window's WPN chip
// grown into one row per active module, with its shortcut, the module's
// name, its weapon group, and when it is on but not firing, why ("no lock", "out of range"). A row
// is lit while its module is on and carries a fill under it while a cycle runs (a cycle always
// completes, so the fill outlasts a click that switches it off). A click is the key. Colours are
// the instruments' (accent), never an object's (#117).
void Game::DrawModuleBar(Ui::Layout& L)
{
    // The reason a slot waits, in a word that always fits the row with a margin; the tooltip has
    // the whole of it.
    auto ShortWhy = [](const std::string& why) -> std::string
    {
        if (why == "out of range")
            return "range";
        if (why == "no energy")
            return "no cap";
        if (why == "no effect yet")
            return "no effect";
        return why;  // "no lock", "no ammo"
    };
    using Ui::Box;
    using Ui::TextStyle;
    const Ui::Theme&                      t = Ui::CurrentTheme();
    const std::vector<Proto::ModuleView>& mods = snapshot_.player.modules;
    if (mods.empty())
        return;
    const bool  overlay = t.style.panel == Ui::PanelStyle::Overlay;
    const Color emptyAmmo = overlay ? t.colors.warn : t.colors.bad;
    L.Column(Box().GrowX().Gap(t.metrics.rowGap).Id("modbar"),
             [&]
             {
                 for (size_t i = 0; i < mods.size() && i < 8; ++i)
                 {
                     const Proto::ModuleView& m = mods[i];
                     const bool               weapon = m.kind == (int)Ships::ModuleKind::Weapon;
                     const bool               hot = L.Hovered("slot", (uint32_t)i);
                     const Color              ink = !m.on     ? t.colors.dim
                                                    : overlay ? t.colors.instrument
                                                              : t.colors.accent;
                     L.Column(
                         Box()
                             .Id("slot", (uint32_t)i)
                             .GrowX()
                             .Pad(t.metrics.gap * 0.5f, t.metrics.rowGap)
                             .Fill(overlay ? Ui::CommandFill(t, hot, m.on)
                                   : m.on  ? Fade(t.colors.accent, 0.22f)
                                           : Color{})
                             .Border(overlay ? Color{}
                                     : m.on  ? t.colors.accent
                                     : hot   ? t.colors.dim
                                             : t.colors.track,
                                     t.metrics.border)
                             .ThemeCorners(),
                         [&]
                         {
                             L.Row(Box().GrowX().Gap(t.metrics.gap),
                                   [&]
                                   {
                                       L.Text(bindings_.Label(KEY_ONE + (int)i) + "  " +
                                                  Obs::ModuleName(m.id),
                                              (overlay ? TextStyle::Strong() : TextStyle::Caption())
                                                  .Tint(ink)
                                                  .Wrap());
                                       // Shots left, for a gun that fires from the hold.
                                       if (m.ammo >= 0)
                                           L.Text(TextFormat("%d", m.ammo),
                                                  TextStyle::Caption().Tint(
                                                      m.ammo == 0 ? emptyAmmo : t.colors.text));
                                       L.Spacer();
                                       // Why a slot that is on is not firing replaces its
                                       // group, in the warning colour: "no energy", "no ammo".
                                       if (m.on && !m.why.empty())
                                           L.Text(ShortWhy(m.why),
                                                  TextStyle::Caption().Tint(t.colors.warn));
                                       else if (weapon)
                                           L.Text(TextFormat("G%d", m.group),
                                                  TextStyle::Caption().Tint(t.colors.dim));
                                   });
                             if (m.left > 0.0f && m.cycle > 0.0f)
                                 L.Bar(std::clamp(1.0f - m.left / m.cycle, 0.0f, 1.0f),
                                       t.colors.accent);
                         });
                     L.Tooltip("slot", ModuleHint(m, (int)i + 1), (uint32_t)i);
                     if (L.Clicked("slot", (uint32_t)i))
                         SendAction(Proto::Act::Module{ (int)i + 1, 0, -1, false });
                 }
             });
}

bool Game::BusyFlying(int dockingAt) const
{
    // Following the berth is how the pilot stays in reach of a moving station.
    const bool atBerth = dockingAt && playerShip_->GetHoldMode() == HoldMode::Follow &&
                         playerShip_->GetHoldTargetId() == dockingAt;
    return EditingKey() || desk_.KeyboardTaken() || playerShip_->IsWarping() ||
           (playerShip_->GetHoldMode() != HoldMode::None && !atBerth) || snapshot_.player.mining ||
           !snapshot_.player.locks.empty() || weaponOn_;
}

std::string Game::Manoeuvre() const
{
    // Said as what it does (#309): a keep holds a distance from the target, and "keeping
    // at range" left the player to guess which distance and why the ship moved.
    const HoldMode    hm = playerShip_->GetHoldMode();
    const Entity*     t = FindEntityById(playerShip_->GetHoldTargetId());
    const std::string name = t ? t->GetName() : std::string("?");
    const float       range = playerShip_->GetHoldRange();
    // Every distance the HUD states is said one way (#427): Ui::Distance, as the overview.
    const std::string at = Ui::Distance(range);
    std::string       line =
        hm == HoldMode::Orbit  ? TextFormat("ORBITING %s  at %s", name.c_str(), at.c_str())
              : hm == HoldMode::Keep ? TextFormat("HOLDING %s FROM %s", at.c_str(), name.c_str())
                                     : TextFormat("FOLLOWING %s  at %s", name.c_str(), at.c_str());
    if (t != nullptr)
        line += "  (now " +
                Ui::Distance(Vector2Distance(t->GetPosition(), playerShip_->GetPosition())) + ")";
    return line;
}

// The detailed Status window keeps its gauges and individual module controls in space
// and in dock. Wide layouts put the ship and its systems side by side.
void Game::DrawStatusContent(const Ui::Frame& f)
{
    using Ui::Box;
    using Ui::Size;
    using Ui::TextStyle;
    const Ui::Theme& t = Ui::CurrentTheme();
    Ui::Layout&      L = statusLayout_;

    const Skills& sk = player_.GetSkills();
    const bool    stab = snapshot_.player.stabilizer;
    const bool    mine = snapshot_.player.mining;
    auto          condition = [&]
    {
        L.Column(Box().GrowX().Gap(t.metrics.gap),
                 [&]
                 {
                     DrawShipGauges(L);
                     L.Divider();
                     L.Field("Speed", TextFormat("%.0f", playerShip_->GetSpeed()), t.colors.text);
                     L.Field("Money", TextFormat("%.0f", player_.GetMoney()), t.colors.money);
                     // From the snapshot: the server collects ore into its own ship.
                     // The cargo line opens the inventory (#472).
                     L.Row(Box().Id("cargo").GrowX(),
                           [&]
                           {
                               L.Field("Hold",
                                       InventoryList::Room(snapshot_.player.cargoUsed,
                                                           snapshot_.player.cargoCap),
                                       L.Hovered("cargo") ? t.colors.accent : t.colors.text);
                           });
                     L.Tooltip("cargo", "Inventory  (" + bindings_.Label(KEY_I) +
                                            "): capacity is room (m3), goods are counted in units");
                     if (L.Clicked("cargo"))
                         desk_.Toggle(WIN_INVENTORY);
                 });
    };
    auto systems = [&]
    {
        L.Column(Box().GrowX().Gap(t.metrics.gap),
                 [&]
                 {
                     L.Field("Skills",
                             TextFormat("P%d  M%d  T%d", sk.GetLevel(SkillType::Piloting),
                                        sk.GetLevel(SkillType::Mining),
                                        sk.GetLevel(SkillType::Trading)),
                             t.colors.dim);
                     L.Row(Box().GrowX().Gap(t.metrics.rowGap),
                           [&]
                           {
                               L.Chip("STAB", stab, t.colors.accent);
                               L.Chip("MINE", mine, t.colors.accent);
                               L.Chip("WPN", weaponOn_, t.colors.accent);
                               L.Chip("AUTO", playerShip_->IsAutopilotOn(), t.colors.good);
                           });
                     DrawModuleBar(L);  // the WPN chip, grown up: one slot for each module
                 });
    };

    // Wide enough for two columns of fields that each still read as label ... value.
    const bool wide = f.Area().width >= Ui::Px(420.0f);
    L.Begin(f);
    L.Column(Box().Grow().ScrollY().Id("status").Gap(t.metrics.gap),
             [&]
             {
                 if (wide)
                     L.Row(Box().GrowX().Gap(t.metrics.padding * 2.0f),
                           [&]
                           {
                               condition();
                               systems();
                           });
                 else
                 {
                     condition();
                     L.Divider();
                     systems();
                 }
             });
    L.End();
    L.Draw();
}

// A scale bar, bottom right, and a reminder of how to get back when the camera has been
// taken off the ship. In a system a million units across (#159) a player cannot tell what
// they are looking at without the first, and cannot find their ship without the second.
void Game::DrawScaleBar()
{
    const Render::ScaleBar bar = Render::ScaleBarFor(camera_.zoom, 160.0f);
    if (bar.pixels <= 0.0f)
        return;
    const float x1 = (float)screenWidth_ - 28.0f, x0 = x1 - bar.pixels;
    const float y = (float)screenHeight_ - 30.0f;
    DrawLineEx({ x0, y }, { x1, y }, 2.0f, Ui::TEXT_DIM);
    DrawLineEx({ x0, y - 5.0f }, { x0, y + 5.0f }, 2.0f, Ui::TEXT_DIM);
    DrawLineEx({ x1, y - 5.0f }, { x1, y + 5.0f }, 2.0f, Ui::TEXT_DIM);

    const float w = bar.worldLength;
    const char* label = w >= 1000.0f ? TextFormat("%gk", w / 1000.0f) : TextFormat("%g", w);
    Ui::Text(label, (int)(x0 + (bar.pixels - Ui::TextWidth(label, 13)) * 0.5f), (int)y - 20, 13,
             Ui::TEXT_DIM);

    if (!rig_.Following())
    {
        const auto hint = "camera free  ·  [" + bindings_.Label(KEY_C) + "] back to ship";
        const int  left = std::min((int)x0 - 120, (int)x1 - Ui::TextWidth(hint.c_str(), 11));
        Ui::Text(hint.c_str(), left, (int)y + 8, 11, Ui::ACCENT);
    }
}

float Game::ShownSecurity(const std::string& id, float base) const
{
    for (const Proto::GalaxySystemStat& g : galaxyState_.systems)
        if (g.id == id)
            return g.security;
    return base;
}

double Game::MarketFeeHere() const
{
    for (const Proto::GalaxySystemStat& g : galaxyState_.systems)
        if (g.id == layout_.systemId)
            return g.FeeOr((float)Goods::Rules().fee);
    return Goods::Rules().fee;
}

// Where a HUD block of `want`'s size goes: `want` if the desk's open windows leave it free, else
// the nearest place that is (#660, #668). A screen that covers the view (map, sensor) is not an
// obstacle; the bar down the left edge is.
Rectangle Game::FreeHudSpot(Rectangle want, bool avoidTopBand, bool* fits) const
{
    const bool             quick = CompactMenu();
    std::vector<Rectangle> others;
    const Ui::DeskLayout&  lay = desk_.Layout();
    for (int h = 0; h < lay.Count(); h++)
        if (lay.Shown(h) && !lay.Spec(h).covers && !(quick && lay.Spec(h).id == WIN_MENUBAR))
            others.push_back(lay.Rect(h));
    if (!quick || desk_.IsOpen(WIN_FLYOUT))
        others.push_back({ 0.0f, 0.0f, MenuBarW(), (float)screenHeight_ });
    if (avoidTopBand && topBand_.width > 0.0f)
        others.push_back(topBand_);  // the system plate and NEXT, set first
    if (avoidTopBand && extraHint_.width > 0.0f)
        others.push_back(extraHint_);
    Rectangle  at = want;
    const bool found =
        Ui::FreeSpot(want, others, (float)screenWidth_, (float)screenHeight_, Ui::Px(8.0f), at);
    if (fits)
        *fits = found;
    if (!found)
        at = Ui::LeastCovering(want, others, (float)screenWidth_, (float)screenHeight_,
                               Ui::Px(8.0f));
    return at;
}

// Where the ship is, at the top of the screen: the system, how safe it is, and who wants the
// pilot. Reserve the shortcut row here so it moves with the system name.
void Game::DrawLocation(const Goal::Prompt& goal, bool hintPass)
{
    using Ui::Box;
    using Ui::TextStyle;
    if (!hintPass)
        quickBounds_ = {};
    const WorldLoader::SystemInfo* si = CurrentSystemInfo();
    if (si == nullptr && goal.text.empty())
        return;
    const Ui::Theme& t = Ui::CurrentTheme();
    std::string      wanted;
    for (FactionId f : Factions::All())
        if (player_.IsWanted(f))
            wanted += (wanted.empty() ? "" : ", ") + FactionName(f);

    // The plate and the hint are one column in two passes (#649): the plate under the windows,
    // the hint over them, so a window dragged across the screen can never hide what to do next.
    // The hint passes the plate's height by, and the plate is measured by the first pass.
    //
    // The block is set where the open windows leave room (#668, FreeHudSpot): measured whole
    // by the first pass, which keeps the offset that carries it there for both passes.
    static float   plateBottom = 0.0f;
    static Vector2 hintShift{};
    Vector2        shift = hintShift;
    const bool     flying = mode_ == GameMode::Flying;
    const bool     quick = CompactMenu();
    const float    inset = quick ? 26.0f : t.metrics.gap;
    Ui::Layout&    L = locationLayout_;
    auto           build = [&](Rectangle area, bool showPlate, bool showHint, float reserve)
    {
        L.Begin(area, Ui::Scale());
        L.Column(
            Box()
                .GrowX()
                .Pad(0.0f, 0.0f, inset + reserve / Ui::Scale(), t.metrics.gap)
                .Gap(t.metrics.rowGap)
                .Align(flying ? Ui::Align::Start : Ui::Align::Center, Ui::Align::Start),
            [&]
            {
                if (si != nullptr && showPlate)
                {
                    const float sec = ShownSecurity(si->id, si->security);
                    const char* tier = sec >= 0.7f   ? "High"
                                       : sec >= 0.4f ? "Mid"
                                       : sec >= 0.2f ? "Low"
                                                     : "Null";
                    const Color col = sec >= 0.7f   ? t.colors.good
                                      : sec >= 0.4f ? t.colors.accent
                                      : sec >= 0.2f ? t.colors.warn
                                                    : t.colors.bad;
                    L.Column(
                        Box()
                            .Id("plate")
                            .Pad(flying ? 0 : t.metrics.padding, flying ? 0 : t.metrics.rowGap)
                            .Align(flying ? Ui::Align::Start : Ui::Align::Center, Ui::Align::Start)
                            .Panel(t.colors.border, !flying),
                        [&]
                        {
                            L.Row(
                                Box()
                                    .Gap(flying ? t.metrics.gap * 1.8f : t.metrics.gap)
                                    .Align(Ui::Align::Start, Ui::Align::Center),
                                [&]
                                {
                                    const std::string security =
                                        TextFormat("%s security  %.1f", tier, sec);
                                    if (!flying)
                                    {
                                        L.Text(si->name, TextStyle::Strong());
                                        L.Text(security, TextStyle::Label().Tint(col));
                                        return;
                                    }
                                    const auto side = Ui::Size::Fixed(t.metrics.rowHeight * 2.45f);
                                    L.Row(Box().Id("system-mark").Width(side).Height(side), [] {});
                                    L.Column(Box(),
                                             [&]
                                             {
                                                 auto name = TextStyle::Strong();
                                                 name.size = t.fontSize.heading * 1.19f;
                                                 L.Text(si->name, name);
                                                 L.Text(security,
                                                        TextStyle::Body().Tint(
                                                            sec < 0.4f ? col : t.colors.dim));
                                             });
                                });
                            if (!wanted.empty())
                                L.Text("Wanted by " + wanted,
                                       TextStyle::Label().Tint(t.colors.bad));
                            // Under the law (#431 slice 10): the flag while it runs, and the
                            // pilot's own security status once it is anything but clean.
                            if (player_.IsCriminal())
                            {
                                const int left = (int)std::ceil(player_.CriminalLeft());
                                L.Text(TextFormat("CRIMINAL  %d:%02d  lawful docks refuse you",
                                                  left / 60, left % 60),
                                       TextStyle::Label().Tint(t.colors.bad));
                            }
                            const float status = player_.GetSecurityStatus();
                            if (status != 0.0f)
                                L.Text(TextFormat("Security status  %+.1f", status),
                                       TextStyle::Label().Tint(status < 0.0f ? t.colors.warn
                                                                             : t.colors.dim));
                            if (quick)
                            {
                                // The strip takes space from Cargo so a second click on Menu
                                // still closes it at the same point, even at fractional scales.
                                const float width =
                                    Ui::Px(265) - (desk_.IsOpen(WIN_FLYOUT) ? MenuBarW() : 0.0f);
                                L.Row(Box().Height(Ui::Size::Fixed(t.metrics.gap * 2)), [] {});
                                L.Row(Box()
                                          .Id("quick")
                                          .Width(Ui::Size::Fixed(width / Ui::Scale()))
                                          .Height(Ui::Size::Fixed(35)),
                                      [] {});
                            }
                        });
                }
                // What to do next (#364), under where the player is: a line, not a window, so
                // it asks for nothing and is gone once the loop is learned.
                if (!goal.text.empty() && showHint)
                    L.Row(Box()
                              .Id("hint")
                              .Pad(flying ? 0 : t.metrics.padding, t.metrics.rowGap)
                              .Gap(t.metrics.gap)
                              .Align(Ui::Align::Start, Ui::Align::Center)
                              .Panel(t.colors.accent, !flying),
                          [&]
                          {
                              L.Text("NEXT", TextStyle::Label().Tint(t.colors.dim));
                              L.Text(goal.text, TextStyle::Body().Wrap());
                          });
            });
        L.End();
    };
    const float left =
        quick ? Ui::Px(inset) + (desk_.IsOpen(WIN_FLYOUT) ? MenuBarW() : 0) : MenuBarW();
    const Rectangle full{ left, 0.0f, screenWidth_ - left, (float)screenHeight_ };
    if (!hintPass)
    {
        build(full, true, true, 0.0f);  // measure the whole block where it would stand
        const Rectangle plate = si != nullptr ? L.BoxOf("plate") : Rectangle{ 0, 0, 0, 0 };
        const Rectangle hint = goal.text.empty() ? Rectangle{ 0, 0, 0, 0 } : L.BoxOf("hint");
        plateBottom = 0.0f;
        shift = { 0.0f, 0.0f };
        topBand_ = { 0.0f, 0.0f, 0.0f, 0.0f };
        extraHint_ = {};
        const bool hasP = plate.width > 0.0f, hasH = hint.width > 0.0f;
        if (hasP || hasH)
        {
            const float x0 = std::min(hasP ? plate.x : 1e9f, hasH ? hint.x : 1e9f);
            const float y0 = std::min(hasP ? plate.y : 1e9f, hasH ? hint.y : 1e9f);
            const float x1 =
                std::max(hasP ? plate.x + plate.width : 0.0f, hasH ? hint.x + hint.width : 0.0f);
            const float y1 =
                std::max(hasP ? plate.y + plate.height : 0.0f, hasH ? hint.y + hint.height : 0.0f);
            const Rectangle want{ x0, y0, x1 - x0, y1 - y0 };
            bool            fits = false;
            const Rectangle at = FreeHudSpot(want, false, &fits);
            topBand_ = { at.x, at.y, want.width, want.height };
            shift = { at.x - want.x, at.y - want.y };
            hintShift = shift;
            // If only NEXT fits in a gap, moving the whole column there can push
            // the name and security off screen. Reserve space for each part.
            if (hasH && hasP && !fits)
            {
                topBand_ = FreeHudSpot(plate, false);
                shift = { topBand_.x - plate.x, topBand_.y - plate.y };
                extraHint_ = FreeHudSpot(
                    { hint.x + shift.x, hint.y + shift.y, hint.width, hint.height }, true);
                hintShift = { extraHint_.x - hint.x, extraHint_.y - hint.y };
            }
        }
        // Where the hint begins, from the plate as it will stand (shifted or not).
        if (hasP)
            plateBottom = plate.height + Ui::Px(t.metrics.rowGap);
    }
    build({ full.x + shift.x, full.y + shift.y, full.width, full.height }, !hintPass, hintPass,
          hintPass ? plateBottom : 0.0f);
    const bool overWorld = flying && t.style.panel == Ui::PanelStyle::Overlay;
    // At very high scale even the system name can be behind a window title.
    if (!hintPass && si && t.style.panel == Ui::PanelStyle::Overlay)
        desk_.CoverWindows(L.BoxOf("plate"));
    L.Draw(overWorld);
    if (flying && !hintPass && si)
    {
        const auto icon = overWorld ? Ui::DrawHudIcon : Ui::DrawIcon;
        icon(Ui::Icon::Station, L.BoxOf("system-mark"), t.colors.instrument);
        if (quick)
            quickBounds_ = L.BoxOf("quick");
    }
}

// The goal's pointer (#364): docked, a frame round the missions window it sends the player
// to; in space, a chevron beside the ship turned toward what it names, and a bracket on that
// thing when it is on the screen. In the accent colour: it is the interface speaking, not a
// standing (#117).
void Game::DrawGoalPointer(const Goal::Prompt& goal)
{
    const Ui::Theme& t = Ui::CurrentTheme();
    const float      thin = std::max(1.0f, Ui::Px(1.0f));
    const float      pulse = 0.6f + 0.4f * std::sin((float)GetTime() * 4.0f);
    const Color      col = Fade(t.colors.accent, pulse);
    if (goal.missionsWindow)
    {
        const int h = desk_.Layout().Find(WIN_MISSIONS);
        if (h != Ui::DeskLayout::NONE && desk_.Layout().Shown(h))
        {
            const Rectangle r = desk_.Layout().Rect(h);
            const float     m = Ui::Px(3.0f);
            DrawRectangleLinesEx({ r.x - m, r.y - m, r.width + 2.0f * m, r.height + 2.0f * m },
                                 2.0f * thin, col);
        }
        return;
    }
    const Entity* target = goal.pointAt != 0 ? FindEntityById(goal.pointAt) : nullptr;
    if (target == nullptr || mode_ != GameMode::Flying)
        return;
    const Vector2 ship = GetWorldToScreen2D(shipDrawPos_, camera_);
    const Vector2 at = GetWorldToScreen2D(target->GetPosition(), camera_);
    const Vector2 d{ at.x - ship.x, at.y - ship.y };
    const float   len = Vector2Length(d);
    const float   r = std::max(target->GetSize() * camera_.zoom + Ui::Px(8.0f), Ui::Px(14.0f));
    const bool    onScreen =
        at.x > -r && at.y > -r && at.x < screenWidth_ + r && at.y < screenHeight_ + r;
    if (onScreen)
    {
        // Keep the cue local to the destination even when a station fills the view.
        const float radius = std::min(r, Ui::Px(36.0f));
        for (int i = 0; i < 4; ++i)
            DrawRing(at, radius - thin, radius, i * 90.0f + 32, i * 90.0f + 58, 12, col);
    }
    // Beside the ship unless the target is right there with it.
    if (len < Ui::Px(60.0f))
        return;
    const Vector2 dir{ d.x / len, d.y / len };
    const Vector2 side{ -dir.y, dir.x };
    const float   at0 = Ui::Px(34.0f), size = Ui::Px(7.0f);
    const Vector2 tip{ ship.x + dir.x * (at0 + size), ship.y + dir.y * (at0 + size) };
    const Vector2 back{ ship.x + dir.x * at0, ship.y + dir.y * at0 };
    DrawLineEx(tip, { back.x + side.x * size, back.y + side.y * size }, 2.0f * thin, col);
    DrawLineEx(tip, { back.x - side.x * size, back.y - side.y * size }, 2.0f * thin, col);
}

namespace
{
// Four corner marks around a square `r` from its centre to each side: a bracket, which
// says "this one" without covering what it marks.
void CornerBracket(Vector2 c, float r, float arm, float thick, Color col)
{
    for (int sx = -1; sx <= 1; sx += 2)
        for (int sy = -1; sy <= 1; sy += 2)
        {
            const Vector2 k{ c.x + sx * r, c.y + sy * r };
            DrawLineEx(k, { k.x - sx * arm, k.y }, thick, col);
            DrawLineEx(k, { k.x, k.y - sy * arm }, thick, col);
        }
}

// 0 at or below `lo`, 1 at or above `hi`, smooth between, on a log scale: the zoom and the
// distances here run over three orders of magnitude.
float LogRamp(float v, float lo, float hi)
{
    if (v <= lo)
        return 0.0f;
    if (v >= hi)
        return 1.0f;
    const float t = std::log(v / lo) / std::log(hi / lo);
    return t * t * (3.0f - 2.0f * t);
}
}  // namespace

// The marker on the player's own ship and the standing brackets on the others (#361).
//
// The world view keeps objects in their art colours (#117), and that left a ship thirty
// pixels long in the colour of the station behind it, and no way to see from the picture
// which of the ships around it would shoot. Both are instrument readings, as in EVE: the
// bracket says whose a ship is *to this pilot*, in the theme's standing colours that the
// radar and the overview use, and nothing about the ship itself changes.
//
// The rules. Sizes are pixels through the interface's scale, so a bracket reads the same at
// every zoom: never smaller than a few pixels round the ship, never inside a ship drawn
// large. Your own ship is always marked. Another is bracketed while it is on screen;
// zoomed out to a whole system, and far from you, a bracket fades -- a hundred full-strength
// brackets over a system map would be the only thing on it -- except a hostile one, which
// keeps most of its strength and is drawn heavier, because it is the reason to look.
void Game::DrawSpaceBrackets()
{
    if (!Ui::BracketSetting() || !playerShip_)
        return;
    const Ui::Theme& t = Ui::CurrentTheme();
    const float      zoom = camera_.zoom;
    const float      thin = std::max(1.0f, Ui::Px(1.0f));

    const Sensor::Standing standing = ViewerStanding();
    const Vector2          own = playerShip_->GetPosition();
    const float            zoomFade = LogRamp(zoom, 0.002f, 0.03f);
    for (const auto& e : clientWorld_)
    {
        const EntityKind kind = e->GetKind();
        if (kind != EntityKind::Npc && kind != EntityKind::PlayerShip)
            continue;
        const Vector2 sp = GetWorldToScreen2D(e->GetPosition(), camera_);
        // Round what is drawn, which for a small ship is larger than the ship (#426).
        const float r = ShipBracketRadius(*e);
        if (sp.x < -r || sp.y < -r || sp.x > screenWidth_ + r || sp.y > screenHeight_ + r)
            continue;

        Proto::EntitySnapshot probe;  // all Classify reads is the kind and the side
        probe.kind =
            kind == EntityKind::Npc ? Proto::EntityKind::Npc : Proto::EntityKind::PlayerShip;
        if (kind == EntityKind::Npc)
            probe.faction = static_cast<const NpcShip&>(*e).GetFaction();
        const Sensor::Allegiance a = Sensor::Classify(probe, standing);
        const bool               hostile = a == Sensor::Allegiance::Hostile;

        // Subtle further than a fight is from you: full within a few weapon ranges, about
        // half by the time it is across a neighbourhood.
        const float dist = Vector2Distance(e->GetPosition(), own);
        const float nearFade = 1.0f - 0.55f * LogRamp(dist, 2000.0f, 30000.0f);
        float       alpha =
            hostile ? 0.95f * std::max(0.7f, std::min(nearFade, 1.0f)) * std::max(0.7f, zoomFade)
                          : 0.6f * nearFade * zoomFade;
        const bool aimed = e.get() == selected_;
        if (aimed)
        {
            DrawAimHint(true);
            alpha = std::max(alpha, 0.85f);
        }
        if (alpha < 0.03f)
            continue;
        CornerBracket(sp, r,
                      Ui::Px(aimed     ? 7.0f
                             : hostile ? 4.0f
                                       : 3.0f),
                      hostile || aimed ? 2.0f * thin : thin, Fade(Sensor::ColorOf(a), alpha));
        // A hostile bracket is notched (#362): its colour is not the only thing that says so.
        if (hostile)
            Ui::DrawNotch(sp, r, Ui::Px(4.0f), Fade(Sensor::ColorOf(a), alpha));
        // The pilot's own lock on it (#619): a ring that fills as the lock forms and is whole
        // once held, heavier and with a pip when the guns address it. These are the viewer's
        // marks, drawn from the viewer's state -- an instrument, not the object's colour (#117).
        if (const Proto::LockView* lk = MyLock(e->GetId()))
        {
            const float ring = r + Ui::Px(5.0f);
            const Color c = Fade(t.colors.accent, lk->held ? 0.95f : 0.7f);
            DrawRing(sp, ring - (lk->active ? 2.0f : 1.0f) * thin, ring, -90.0f,
                     -90.0f + 360.0f * std::clamp(lk->progress, 0.0f, 1.0f), 48, c);
            if (lk->active)
                DrawCircleV({ sp.x, sp.y - ring - Ui::Px(4.0f) }, Ui::Px(2.5f), c);
        }
        // ...and a ship locking this one: a pointer above its bracket, hollow while the lock
        // forms and solid once held. The one fact a pilot must be told that nobody can see.
        if (const Proto::LockedByView* by = LockingMe(e->GetId()))
        {
            const float   w = Ui::Px(5.0f), h = Ui::Px(7.0f);
            const Vector2 tip{ sp.x, sp.y - r - Ui::Px(2.0f) };
            const Color   c = Fade(t.standing.hostile, 0.95f);
            const Vector2 l{ tip.x - w, tip.y - h }, rr{ tip.x + w, tip.y - h };
            if (by->held)
                DrawTriangle(tip, rr, l, c);
            else
                DrawTriangleLines(tip, rr, l, c);
        }
    }

    // Your own ship, last, so it is on top: a bracket a little larger than the others, the
    // way the nose points, and the way the ship is actually going -- not the same thing in
    // a ship that turns faster than it changes course.
    const Vector2 sp = GetWorldToScreen2D(shipDrawPos_, camera_);
    const float   shown = Render::ShownSize(EntityKind::PlayerShip, playerShip_->GetSize(), zoom);
    const float   r = std::max(shown * zoom + Ui::Px(5.0f), Ui::Px(11.0f));
    const Color   col = t.standing.own;
    CornerBracket(sp, r, Ui::Px(4.0f), thin, Fade(col, 0.85f));
    const Vector2 nose{ std::cos(shipDrawHeading_), std::sin(shipDrawHeading_) };
    const float   tick0 = r * 1.15f, tick1 = tick0 + Ui::Px(7.0f);
    DrawLineEx({ sp.x + nose.x * tick0, sp.y + nose.y * tick0 },
               { sp.x + nose.x * tick1, sp.y + nose.y * tick1 }, 2.0f * thin, col);
    const Vector2 v = playerShip_->GetVelocity();
    const float   speed = Vector2Length(v);
    const float   top = std::max(playerShip_->GetStats().maxSpeed, 1.0f);
    if (speed > top * 0.02f)
    {
        // As long as the ship is fast, to a limit: in warp the line is simply at its longest.
        const Vector2 dir{ v.x / speed, v.y / speed };
        const float   len = Ui::Px(6.0f) + Ui::Px(22.0f) * std::min(1.0f, speed / top);
        const Vector2 a{ sp.x + dir.x * r, sp.y + dir.y * r };
        const Vector2 b{ sp.x + dir.x * (r + len), sp.y + dir.y * (r + len) };
        DrawLineEx(a, b, thin, Fade(col, 0.55f));
        DrawCircleV(b, 1.5f * thin, Fade(col, 0.8f));
    }
}

void Game::DrawHud()
{
    auto expanded = [&](const std::string& id)
    {
        const auto& layout = desk_.Layout();
        const int   h = layout.Find(id);
        return h != Ui::DeskLayout::NONE && layout.Shown(h) && !layout.Collapsed(h);
    };
    if (corpMembership_.IsPending() && (hudHidden_ || !expanded(WIN_CORP)))
        corpMembership_.Cancel();
    if (reviewLayout_ && (hudHidden_ || !expanded(WIN_SETTINGS)))
        reviewLayout_ = false;
    if (hudHidden_)
        return;
    // Docked, the windows stand in the station's hall: nothing here is about flying.
    const bool flying = mode_ == GameMode::Flying;
    if (flying && !desk_.IsOpen(WIN_SENSOR))
        DrawScaleBar();  // a scale for the world view; the sensor screen states its own
    // Under the windows: one dragged over it covers it, never mixes with it.
    // Let the pilot read what happened before suggesting another mission. The hint,
    // its reserved space and the pointer resume together when the report rolls up.
    const Goal::Prompt goal = expanded(WIN_LOSS) || EditingKey() ? Goal::Prompt{} : CurrentGoal();
    DrawLocation(goal, false);
    if (flying && !desk_.IsOpen(WIN_SENSOR) && !desk_.IsOpen(WIN_MAP))
        DrawSpaceBrackets();
    // The mission cue lies outside its frame. A window over the frame, such as a docked
    // chat, also covers the cue so it never crosses the text the pilot is reading.
    if ((flying || goal.missionsWindow) && !desk_.IsOpen(WIN_SENSOR) && !desk_.IsOpen(WIN_MAP))
        DrawGoalPointer(goal);
#ifndef NDEBUG
    // A development build's hint only (#341): the money is honoured by a server started with
    // --dev, and a player of a published build has no use for the line.
    Ui::Text("[debug] F1: +money   F11: fullscreen", (int)(MenuBarW() + Ui::Px(8.0f)),
             screenHeight_ - (int)Ui::Px(24.0f), 12, Ui::TEXT_DIM);
#endif
    desk_.Draw(Ui::Layer::Panels);

    // Over the windows: the map, and the sensor screen -- a screen of its own with its own
    // legend, which a window parked on top of it would hide. The flight keys still work
    // under it.
    desk_.Draw(Ui::Layer::Screen);

    // What to do next goes over the windows, never under one (#649); the map and the sensor
    // screen cover the world it is about, so it waits for them to close. Let a
    // membership review finish too. On a full desk the hint can cover Cancel.
    if (!desk_.IsOpen(WIN_SENSOR) && !desk_.IsOpen(WIN_MAP) && !corpMembership_.IsPending())
        DrawLocation(goal, true);

    desk_.Draw(Ui::Layer::Modal);  // the menu bar

    // Warp effect — simple and legible, in screen coordinates.
    WarpPhase wp = flying ? playerShip_->GetWarpPhase() : WarpPhase::None;
    if (wp == WarpPhase::Aligning)
    {
        // Label + spin-up progress bar.
        const char* w = "ALIGNING";
        Ui::Text(w, (screenWidth_ - Ui::TextWidth(w, 22)) / 2, 38, 22, Fade(SKYBLUE, 0.85f));
        int   bw = 240, bh = 8, bx = (screenWidth_ - bw) / 2, by = 66;
        float p = playerShip_->GetWarpAlignProgress();
        DrawRectangle(bx, by, bw, bh, Fade(GRAY, 0.4f));
        DrawRectangle(bx, by, (int)(bw * p), bh, SKYBLUE);
    }
    else if (wp == WarpPhase::Warping)
    {
        // Light vignette at the screen edges + a label — calm and readable.
        DrawRectangleGradientH(0, 0, 180, screenHeight_, Fade(BLACK, 0.45f), BLANK);
        DrawRectangleGradientH(screenWidth_ - 180, 0, 180, screenHeight_, BLANK,
                               Fade(BLACK, 0.45f));
        const char* w = "WARP";
        Ui::Text(w, (screenWidth_ - Ui::TextWidth(w, 22)) / 2, 38, 22, SKYBLUE);
    }

    desk_.Draw(Ui::Layer::Popup);  // the context menu, over the windows
    Ui::DrawTooltip();             // over everything the HUD draws

    // On leaving a station it is still within docking range. Don't ask a
    // pilot following a mission to immediately dock back at the departure.
    DrawCentreColumn(flying, goal.step == Goal::Step::DockNow || goal.step == Goal::Step::FlyTo);
}

// The bottom centre has one owner (#660): the dock prompt, the hold line and the flash are one
// column, stacked from the bottom up, and set where the desk's open windows leave room (never over
// a window, nor over each other). A window the player drags across the middle moves it.
void Game::DrawCentreColumn(bool flying, bool dockHintShown)
{
    constexpr int FONT = 18;
    struct Line
    {
        std::vector<std::string> text;
        int                      font;
        Color                    colour;
        bool                     plate;
    };
    std::vector<Line> items;  // bottom first

    // Docking prompt: a line about the world view, never on the sensor screen or the map,
    // which cover it (#427).
    if (flying && nearbyStation_ != nullptr && !dockHintShown && !BusyFlying() &&
        !desk_.IsOpen(WIN_MAP) && !desk_.IsOpen(WIN_SENSOR))
        items.push_back(
            { { "Press " + bindings_.Label(KEY_E) + " to dock at " + nearbyStation_->GetName() },
              20,
              Ui::ACCENT,
              false });

    // Keep the manoeuvre visible if the pilot put Flight away.
    const Ui::DeskLayout& layout = desk_.Layout();
    const int             flight = layout.Find(WIN_FLIGHT);
    if (flying && playerShip_->GetHoldMode() != HoldMode::None &&
        (flight == Ui::DeskLayout::NONE || !layout.Shown(flight) || layout.Collapsed(flight)))
        items.push_back({ { Manoeuvre() }, 16, Ui::ACCENT, false });

    // Short notification (saved/loaded, a criminal flag), on a plate of its own and wrapped to
    // the screen (#649): text laid straight over a window's text reads as both mixed together.
    const int pad = (int)Ui::Px(10.0f);
    if (flashTimer_ > 0.0f)
    {
        int maxW = std::max(160, std::min(760, screenWidth_ - 2 * pad - 2 * (int)MenuBarW()));
        if (!flying)
        {
            // Keep a long job receipt in the space beside the station stack.
            const int h = layout.Find(WIN_MISSIONS);
            if (h != Ui::DeskLayout::NONE && layout.Shown(h))
            {
                const Rectangle r = layout.Rect(h);
                const float     room = std::max(r.x - MenuBarW(), screenWidth_ - r.x - r.width);
                maxW = std::min(maxW, std::max(160, (int)room - 4 * pad));
            }
        }
        Line               l{ {}, FONT, Ui::CurrentTheme().colors.text, true };
        std::string        cur;
        std::istringstream words(flashMsg_);
        for (std::string w; words >> w;)
        {
            const std::string next = cur.empty() ? w : cur + " " + w;
            if (!cur.empty() && Ui::TextWidth(next.c_str(), FONT) > maxW)
            {
                l.text.push_back(cur);
                cur = w;
            }
            else
                cur = next;
        }
        if (!cur.empty())
            l.text.push_back(cur);
        items.push_back(l);
    }
    if (items.empty())
        return;

    // Measure the column.
    const int        gap = (int)Ui::Px(6.0f);
    int              colW = 0, colH = 0;
    std::vector<int> widths, heights;
    for (const Line& l : items)
    {
        int widest = 0;
        for (const std::string& s : l.text)
            widest = std::max(widest, Ui::TextWidth(s.c_str(), l.font));
        const int lineH = l.font + 4;
        const int w = widest + (l.plate ? 2 * pad : 0);
        const int h = (int)l.text.size() * lineH + (l.plate ? 2 * pad - 4 : 0);
        widths.push_back(w);
        heights.push_back(h);
        colW = std::max(colW, w);
        colH += h + (colH > 0 ? gap : 0);
    }

    // The free place, from what the desk shows: the bottom centre if it is free, else the
    // nearest place that is. A screen that covers the view (map, sensor) is not an obstacle;
    // the column is drawn over it as the flash always was. The station name lives in its window.
    const float     bottomMargin = Ui::Px(24.0f);
    const Rectangle want{ ((float)screenWidth_ - (float)colW) * 0.5f,
                          (float)screenHeight_ - bottomMargin - (float)colH, (float)colW,
                          (float)colH };
    const Rectangle at = FreeHudSpot(want, true);

    // Stack from the bottom up, each centred in the column.
    int y = (int)(at.y + at.height);
    for (size_t i = 0; i < items.size(); i++)
    {
        const Line& l = items[i];
        y -= heights[i];
        const int px = (int)(at.x + (at.width - (float)widths[i]) * 0.5f);
        const int lineH = l.font + 4;
        if (l.plate)
        {
            Ui::DrawPopup({ (float)px, (float)y, (float)widths[i], (float)heights[i] },
                          Fade(Ui::PANEL_BG, 0.96f), l.colour);
        }
        for (size_t k = 0; k < l.text.size(); k++)
        {
            const int tw = Ui::TextWidth(l.text[k].c_str(), l.font);
            const int tx = l.plate ? px + pad : px + (widths[i] - tw) / 2;
            Ui::Text(l.text[k].c_str(), tx, y + (l.plate ? pad - 2 : 0) + (int)k * lineH, l.font,
                     l.colour);
        }
        y -= gap;
    }
}

// The screen treatment's settings (#120): the shared panel, and look.json written when a
// change is let go of -- a slider being dragged would otherwise be sixty writes a second.
void Game::DrawTreatmentContent(const Ui::Frame& f)
{
    // F10 edits look.json directly. Keep the saved chain intact while Low bypasses it.
    if (Ui::LowGraphicsSetting())
    {
        Ui::Layout& L = lowGraphicsLayout_;
        L.Begin(f);
        L.Column(Ui::Box().Grow().Gap(Ui::CurrentTheme().metrics.gap),
                 [&]
                 {
                     L.Text("Low graphics turns off screen treatment. Restore your graphics "
                            "settings to tune the effects.",
                            Ui::TextStyle::Body().Wrap());
                     if (L.Button("restore", "Restore graphics settings"))
                         SetLowGraphics(false);
                 });
        L.End();
        L.Draw();
        return;
    }
    if (lookPanel_.Draw(f, treatment_, &materials_))
        lookDirty_ = true;
    if (lookDirty_ && !f.Down(MOUSE_BUTTON_LEFT))
    {
        SaveTreatment();
        lookDirty_ = false;
    }
}

void Game::LeaveSensor(bool revealTarget)
{
    // The map can still be open behind the grid. An explicit return to flight
    // must uncover the controls even then. Esc still closes only the top screen.
    desk_.SetOpen(WIN_SENSOR, false);
    if (desk_.IsOpen(WIN_MAP))
        desk_.SetOpen(WIN_MAP, false);
    if (revealTarget)
        desk_.Reveal(WIN_TARGET);
}

// The sensor screen (#123): the surroundings projected onto a fixed grid, centred on the
// ship. Sensor::Scan decides what lands in which cell and how it reads to this pilot; this
// lays the grid out on the screen and draws it.
void Game::DrawSensorScreen()
{
    using Ui::Box;
    using Ui::Size;
    using Ui::TextStyle;
    const Ui::Theme& t = Ui::CurrentTheme();
    const Rectangle  screen{ MenuBarW(), 0.0f, screenWidth_ - MenuBarW(), (float)screenHeight_ };
    // Opaque: a readout over a picture of the same place would be two answers at once.
    DrawRectangleRec(screen, t.colors.sensor);
    if (!SystemViewReady())
        return;

    // The grid fills the room the heading and the legend leave, as it was laid out last
    // frame: the picture is scanned before the legend that lists what is in it is declared.
    // Before the first layout, a guess at the same room.
    Rectangle area = sensorArea_;
    if (area.width <= 0.0f || area.height <= 0.0f)
        area = { screen.x + Ui::Px(24.0f), Ui::Px(80.0f),
                 screen.width - Ui::Px(48.0f + t.metrics.sidePanel),
                 screen.height - Ui::Px(104.0f) };
    const float cellPx =
        std::max(1.0f, std::min({ Ui::Px(16.0f), area.width / 9, area.height / 9 }));

    // Odd counts, so the ship has a cell of its own in the middle rather than a corner.
    int cols = std::max(9, (int)(area.width / cellPx));
    int rows = std::max(9, (int)(area.height / cellPx));
    if (cols % 2 == 0)
        cols--;
    if (rows % 2 == 0)
        rows--;

    // What this pilot makes of each thing in the snapshot. Allegiance is decided here, by
    // the one looking, and never read off the object (#117).
    const Sensor::Standing            me = ViewerStanding();
    std::map<int, Sensor::Allegiance> reads;
    for (const auto& e : snapshot_.entities)
        reads[e.id] = Sensor::Classify(e, me);

    std::vector<Render::Item>  scene;
    std::map<int, std::string> typeNames;  // for the legend to tell two planets' glyphs apart
    scene.reserve(clientWorld_.size());
    for (const auto& e : clientWorld_)
    {
        scene.push_back(e->Describe());
        // A belt reads as a belt; a field with a life says what it is in its legend (#617).
        if (e->GetArchetype() != nullptr &&
            (e->GetKind() != EntityKind::Field || !e->GetArchetype()->phase.empty()))
            typeNames[e->GetId()] = e->GetArchetype()->name;
    }
    Render::Item own = playerShip_->Describe();
    own.pos = shipDrawPos_;

    sensorCentre_ = own.pos;
    sensorPicture_ = Sensor::Scan(
        std::move(scene), own, cols, rows, sensorRange_,
        [&](int id)
        {
            auto it = reads.find(id);
            return it != reads.end() ? it->second : Sensor::Allegiance::Unowned;
        },
        [&](int id)
        {
            auto it = typeNames.find(id);
            return it != typeNames.end() ? it->second : std::string();
        });
    sensorCellPx_ = cellPx;
    sensorOrigin_ = { area.x + (area.width - cols * cellPx) * 0.5f,
                      area.y + (area.height - rows * cellPx) * 0.5f };

    const auto& m = t.metrics;
    const auto& c = t.colors;
    const float room = screen.width / Ui::Scale() - 6 * m.padding;
    const float side = std::min(m.sidePanel, std::max(148.0f, room * 0.46f));
    const auto* contact = SelectedContact();
    bool        flight = false, target = false;
    Ui::Layout& L = sensorLayout_;
    auto        selection = [&]
    {
        L.Text("Selected", TextStyle::Label());
        if (!contact)
        {
            L.Text("Pick a contact on the grid.", TextStyle::Body().Wrap());
            L.Text("Right-click for actions.", TextStyle::Small().Tint(c.dim).Wrap());
            return;
        }

        const auto  standing = reads.at(contact->id);
        const auto  distance = Ui::Distance(Vector2Distance(contact->pos, snapshot_.player.pos));
        const auto& cells = sensorPicture_.cells;
        const bool  visible =
            std::any_of(cells.begin(), cells.end(),
                        [&](const Sensor::Cell& entry) { return entry.id == contact->id; });
        L.Text(Overview::LabelOf(*contact), TextStyle::Title().Wrap());
        L.Row(Box().GrowX().Gap(m.gap).Align(Ui::Align::Start, Ui::Align::Center),
              [&]
              {
                  L.Row(
                      Box()
                          .Width(Size::Fixed(t.fontSize.body))
                          .Height(Size::Fixed(t.fontSize.body))
                          .Icon(ContactIcon(contact->kind, standing == Sensor::Allegiance::Hostile))
                          .Fill(Sensor::ColorOf(standing)),
                      [] {});
                  L.Text(distance + "  /  " + Sensor::Word(standing), TextStyle::Body().Wrap());
              });
        if (!visible)
            L.Text("Outside the current grid", TextStyle::Small().Tint(c.dim).Wrap());
        target = L.Button("target/" + std::to_string(contact->id),
                          "Open Target  [" + bindings_.Label(KEY_T) + "]", Ui::ButtonRole::Normal,
                          true, Ui::Icon::Target);
    };

    auto legend = [&]
    {
        L.Text("Allegiance", TextStyle::Label());
        for (Sensor::Allegiance a :
             { Sensor::Allegiance::Own, Sensor::Allegiance::Friendly, Sensor::Allegiance::Neutral,
               Sensor::Allegiance::Hostile, Sensor::Allegiance::Unowned })
            L.Row(Box().GrowX().Gap(t.metrics.gap).Align(Ui::Align::Start, Ui::Align::Center),
                  [&]
                  {
                      L.Row(Box()
                                // The radar's shape, at a size a
                                // shape can be told by (#366).
                                .Width(Size::Fixed(t.fontSize.label))
                                .Height(Size::Fixed(t.fontSize.label))
                                .Fill(Sensor::ColorOf(a))
                                .Mark(StandingMark(a)),
                            [] {});
                      L.Text(Sensor::Word(a), TextStyle::Body());
                  });
        L.Divider();
        L.Text("In view", TextStyle::Label());
        if (sensorPicture_.legend.empty())
            L.Text("Nothing within range.", TextStyle::Small().Tint(t.colors.dim));
        for (const Sensor::LegendEntry& l : sensorPicture_.legend)
            L.Row(Box().GrowX().Gap(t.metrics.gap),
                  [&]
                  {
                      L.Row(Box().Width(Size::Fixed(t.fontSize.body)),
                            [&] { L.Text(std::string(1, l.glyph), TextStyle::Strong()); });
                      L.Text(l.kind, TextStyle::Body().Wrap());
                  });
    };

    L.Begin(desk_.SurfaceFrame(WIN_SENSOR, screen));
    L.Column(Box().Grow().Pad(m.padding * 2).Gap(m.gap),
             [&]
             {
                 L.Row(Box().GrowX().Gap(m.padding).Align(Ui::Align::Start, Ui::Align::Center),
                       [&]
                       {
                           L.Text("Sensors", TextStyle::Title());
                           if (room >= 445)
                           {
                               std::string scale = Ui::Distance(sensorRange_) + " across  /  " +
                                                   Ui::Distance(sensorPicture_.UnitsPerCell()) +
                                                   " per cell";
                               if (room >= 600)
                                   scale += "  /  Wheel to zoom";
                               L.Text(scale, TextStyle::Small().Tint(c.dim));
                           }
                           L.Spacer();
                           L.Column(Box().Width(Size::Fixed(174)),
                                    [&]
                                    {
                                        flight = L.Button(
                                            "flight",
                                            "Back to flight  [" + bindings_.Label(KEY_V) + "]",
                                            Ui::ButtonRole::Normal, true, Ui::Icon::Flight);
                                    });
                       });
                 L.Row(Box().Grow().Gap(m.padding * 2),
                       [&]
                       {
                           L.Row(Box().Id("grid").Grow(), [] {});
                           const auto panel = Box()
                                                  .Width(Size::Fixed(side))
                                                  .Height(Size::Grow())
                                                  .Pad(m.padding)
                                                  .Gap(m.gap)
                                                  .Panel(c.border);
                           // Keep the selected contact in sight while scrolling the key.
                           // On a very short screen let everything scroll together.
                           if (screen.height >= L.U(360))
                               L.Column(panel,
                                        [&]
                                        {
                                            selection();
                                            L.Divider();
                                            L.Scroll(Box().Id("inview").Grow().Gap(m.gap), legend);
                                        });
                           else
                               L.Scroll(Box(panel).Id("readings"),
                                        [&]
                                        {
                                            selection();
                                            L.Divider();
                                            legend();
                                        });
                       });
             });
    L.End();
    sensorArea_ = L.BoxOf("grid");
    L.Draw();
    if (flight || target)
        LeaveSensor(target);

    // The frame, and a faint lattice every fourth cell from the ship, so a distance can be
    // counted off the screen.
    const Rectangle grid{ sensorOrigin_.x, sensorOrigin_.y, cols * cellPx, rows * cellPx };
    DrawRectangleLinesEx(grid, 1.0f, Fade(t.colors.border, 0.7f));
    // Each character set at its own size from the strong face, so it is as crisp as text.
    const float   glyphPx = (float)Ui::FontPx(cellPx * 1.15f);
    const int     cx = cols / 2, cy = rows / 2;
    const Vector2 mouse = GetMousePosition();
    const int     selId = selected_ != nullptr ? selected_->GetId() : 0;
    int           hoverId = 0;
    for (int y = 0; y < rows; y++)
        for (int x = 0; x < cols; x++)
        {
            const Sensor::Cell& c = sensorPicture_.At(x, y);
            const float         px = sensorOrigin_.x + x * cellPx;
            const float         py = sensorOrigin_.y + y * cellPx;
            const Vector2       mid = { px + cellPx * 0.5f, py + cellPx * 0.5f };
            if (c.glyph == ' ')
            {
                if ((x - cx) % 4 == 0 && (y - cy) % 4 == 0)
                    DrawRectangleV({ mid.x - 0.5f, mid.y - 0.5f }, { 1.0f, 1.0f },
                                   Fade(t.colors.dim, 0.45f));
                continue;
            }
            const std::string_view glyph(&c.glyph, 1);
            const Vector2          ext = Ui::MeasureString(Ui::Face::Strong, glyphPx, glyph);
            Ui::DrawString(Ui::Face::Strong, glyph, { mid.x - ext.x * 0.5f, mid.y - ext.y * 0.5f },
                           glyphPx, Sensor::ColorOf(c.allegiance));
            // A thing with a side carries its standing's shape as well as its colour, the
            // radar's and the overview's (#362), small in the cell's corner (#366).
            const Ui::Mark mark = StandingMark(c.allegiance);
            if (mark != Ui::Mark::None && c.allegiance != Sensor::Allegiance::Own)
                Ui::DrawMark({ px + cellPx - Ui::Px(2.5f), py + Ui::Px(2.5f) }, Ui::Px(2.5f), mark,
                             Sensor::ColorOf(c.allegiance));
            const Rectangle box{ px, py, cellPx, cellPx };
            if (c.id != 0 && c.id == selId)
                DrawRectangleLinesEx(box, 1.0f, t.colors.text);
            if (c.id != 0 && Ui::MouseOver(box))
                hoverId = c.id;
        }

    // What the cursor is on, by name and distance: a character says what class of thing it
    // is, and a pilot choosing between two of them needs to know which.
    if (hoverId != 0)
        for (const auto& e : snapshot_.entities)
            if (e.id == hoverId)
            {
                const auto dist = Ui::Distance(Vector2Distance(e.pos, snapshot_.player.pos));
                Ui::PostTooltip(Overview::LabelOf(e) + "  " + dist, mouse);
                break;
            }
}

bool Game::SensorPick(Vector2 screen, int& id, Vector2& world) const
{
    const Sensor::Picture& p = sensorPicture_;
    if (p.width == 0 || sensorCellPx_ <= 0.0f)
        return false;
    const int x = (int)std::floor((screen.x - sensorOrigin_.x) / sensorCellPx_);
    const int y = (int)std::floor((screen.y - sensorOrigin_.y) / sensorCellPx_);
    if (x < 0 || x >= p.width || y < 0 || y >= p.height)
        return false;
    id = p.At(x, y).id;
    const float u = p.UnitsPerCell();
    world = { sensorCentre_.x + (x - p.width / 2) * u, sensorCentre_.y + (y - p.height / 2) * u };
    return true;
}
