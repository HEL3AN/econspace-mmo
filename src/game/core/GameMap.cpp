// Game -- the galaxy map: the full-screen star map, and the routes planned on it (#432).
//
// The itinerary is planned here with the same Route::FindVia the server's route order uses,
// over the same index, and flown by that order: the map never moves the ship or uses a gate
// itself. It is kept per server and pilot in ui_navigation.json beside the executable -- a
// preference of this machine's, like ui_layout.json, never part of the account.
//
// Part of the Game class; see Game.cpp.

#include "core/Game.h"
#include "core/Archetype.h"
#include "core/ShipDesign.h"
#include "economy/Resource.h"
#include "sim/Names.h"
#include "sim/Observation.h"
#include "sim/Orders.h"
#include "sim/SaveFile.h"
#include "ui/Desk.h"
#include "ui/Input.h"
#include "ui/Paint.h"
#include "ui/UiTheme.h"
#include "ui/Units.h"
#include "raymath.h"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

// The menu bar's width, as GameHud.cpp has it: the map starts to its right.
static float MenuBarW()
{
    return Ui::Px(Ui::CurrentTheme().metrics.menuBar);
}

namespace
{
constexpr int NAVIGATION_FILE_VERSION = 1;

std::string NavigationPath()
{
    return std::string(GetApplicationDirectory()) + "ui_navigation.json";
}

// The file as this build writes it, or false: a file of another shape is left alone.
bool NavigationFileOk(const nlohmann::json& j)
{
    return j.is_object() && j.value("version", 0) == NAVIGATION_FILE_VERSION &&
           j.contains("pilots") && j["pilots"].is_object();
}
}  // namespace

std::string Game::MapSystemName(const std::string& id) const
{
    for (const auto& system : universe_.systems)
        if (system.id == id)
            return system.name;
    return id;
}

// What the ship weighs, for the mouths and holes a route crosses: the design it flies, as the
// server weighs it (Simulation::ShipMass). Worked out once per design -- deriving a design is
// costly -- and only when the index has a crossing that limits mass at all.
double Game::NavigationMass() const
{
    bool limited = false;
    for (const auto& l : universe_.links)
        limited = limited || l.maxMass > 0.0f;
    if (!limited)
        return 0.0;
    std::string              design = playerShip_->GetStats().design;
    const Proto::PlayerView& p = snapshot_.player;
    for (size_t i = 0; i < p.ownedShips.size() && i < p.shipDesigns.size(); ++i)
        if (p.ownedShips[i] == p.shipIndex)
            design = p.shipDesigns[i];
    if (design != navMassDesign_)
    {
        const Ships::Design* d = Archetypes::FindDesign(design);
        Ships::Stats         stats;
        std::string          why;
        navMass_ = d != nullptr && Ships::Derive(Archetypes::ShipCatalogue(), *d, stats, why)
                       ? stats.mass
                       : 0.0;
        navMassDesign_ = design;
    }
    return navMass_;
}

void Game::LoadNavigation(const std::string& server)
{
    navigationKey_ = server + "/" + pilotName_;
    std::ifstream file(NavigationPath());
    if (!file)
    {
        navigationWritable_ = !std::filesystem::exists(NavigationPath());
        return;
    }
    const nlohmann::json j = nlohmann::json::parse(file, nullptr, false);
    navigationWritable_ = NavigationFileOk(j);
    if (navigationWritable_ && j["pilots"].contains(navigationKey_))
        navigationWritable_ = navigation_.FromJson(j["pilots"][navigationKey_]);
    if (!navigationWritable_)
        mapNotice_ = "The saved route could not be read; that file is left as it is.";
}

void Game::SaveNavigation()
{
    if (!navigationWritable_ || navigationKey_.empty())
        return;
    nlohmann::json j = { { "version", NAVIGATION_FILE_VERSION },
                         { "pilots", nlohmann::json::object() } };
    {
        std::ifstream file(NavigationPath());
        if (file)
        {
            j = nlohmann::json::parse(file, nullptr, false);
            if (!NavigationFileOk(j))
            {
                navigationWritable_ = false;
                FlashMessage("The saved routes file changed shape; it is not overwritten.");
                return;
            }
        }
    }
    j["pilots"][navigationKey_] = navigation_.ToJson();
    if (!Save::WriteFileAtomic(NavigationPath(), j.dump(2) + "\n", 1))
        FlashMessage("Could not save the route.");
}

// A changed itinerary that the autopilot was flying is flown as changed: the order is sent
// again, which replaces the running one on the server.
void Game::MapRouteChanged(bool wasActive)
{
    mapNotice_.clear();
    if (wasActive)
        StartMapRoute();
    SaveNavigation();
}

bool Game::PlotMapRoute(const std::string& system)
{
    std::string why;
    const bool  active = navigation_.Active();
    if (!navigation_.SetDestination(universe_, snapshot_.systemId, system, NavigationMass(),
                                    snapshot_.time, why))
    {
        mapNotice_ = "No route: " + why;
        FlashMessage(mapNotice_);
        return false;
    }
    mapTab_ = 0;
    MapRouteChanged(active);
    return true;
}

bool Game::AddMapWaypoint(const std::string& system)
{
    std::string why;
    const bool  active = navigation_.Active();
    if (!navigation_.AddWaypoint(universe_, snapshot_.systemId, system, NavigationMass(),
                                 snapshot_.time, why))
    {
        mapNotice_ = "No route: " + why;
        FlashMessage(mapNotice_);
        return false;
    }
    mapTab_ = 0;
    MapRouteChanged(active);
    return true;
}

void Game::StartMapRoute()
{
    if (navigation_.Destination().empty())
        return;
    std::string why;
    if (!navigation_.Refresh(universe_, snapshot_.systemId, NavigationMass(), snapshot_.time, why))
    {
        mapNotice_ = "Cannot travel: " + why;
        FlashMessage(mapNotice_);
        SaveNavigation();
        return;
    }
    if (navigation_.Waypoints().empty() && snapshot_.systemId == navigation_.Destination())
    {
        FlashMessage("You are already there.");
        return;
    }
    if (mode_ == GameMode::Docked)
        Undock();  // sent now: the order below goes out after it
    // One order for the whole journey, sent as an action after the undock; the server plans each
    // hop again as it goes, by the same rule and over the same index.
    cmd_.navMode = 0;
    cmd_.thrust = cmd_.brake = false;
    cmd_.turn = 0.0f;
    Orders::Order order;
    order.kind = Orders::Kind::Route;
    order.destSystem = navigation_.Destination();
    order.waypoints = navigation_.Waypoints();
    order.preference = (int)navigation_.Preference();
    order.useWarp = true;
    SendAction(Proto::Act::GiveOrder{ order });
    navigation_.Begin(snapshot_.player.orderId);
    mapNotice_.clear();
    SaveNavigation();
}

void Game::StopMapRoute()
{
    SendAction(Proto::Act::AbortOrder{});
    navigation_.Pause("Stopped. The route is kept: travel to go on.");
    SaveNavigation();
}

void Game::FocusMapSystem(const std::string& id)
{
    for (const auto& system : universe_.systems)
        if (system.id == id)
        {
            galaxyCenter_ = system.mapPos;
            galaxyInit_ = true;
            galaxyFitSize_ = { 0.0f, 0.0f };
            galaxyDragging_ = false;
            return;
        }
    mapNotice_ = MapSystemName(id) + " is not on the map now.";
}

// A star's menu (#432), the same popup as the world's: what can be done about that system.
void Game::OpenMapMenu(const std::string& system, Vector2 at)
{
    std::vector<ContextMenu::Item> items;
    if (system != snapshot_.systemId)
    {
        items.push_back({ "Plot route", [this, system] { PlotMapRoute(system); } });
        items.push_back(
            { "Travel", [this, system]
              {
                  if ((navigation_.Destination() == system && navigation_.Waypoints().empty()) ||
                      PlotMapRoute(system))
                      StartMapRoute();
              } });
        if (!navigation_.Destination().empty() && navigation_.Destination() != system)
            items.push_back({ "Add waypoint", [this, system] { AddMapWaypoint(system); } });
    }
    // Docked at a faction's station that would pay for what you have of it (#431 slice 16).
    for (const Proto::GalaxySystemStat& g : galaxyState_.systems)
        if (galaxyState_.chartBuyer && g.id == system && g.chartPrice > 0)
            items.push_back({ TextFormat("Sell charts  %d cr", g.chartPrice),
                              [this, system] { SellChart(system); } });
    // Its discoverer may name it from anywhere (#513); anyone else is told why not.
    items.push_back(
        { "Name this system", [this, system] { BeginNaming(system); }, NamingRefusal(system) });
    items.push_back({ navigation_.Favorite(system) ? "Remove from favourites" : "Add to favourites",
                      [this, system]
                      {
                          navigation_.ToggleFavorite(system);
                          SaveNavigation();
                      } });
    contextMenu_.Open(at, std::move(items), MapSystemName(system));
}

// The star the map is about (#513): its name, who found it, and what can be done to name it.
// The button is always there for the one selected; where naming is refused it is dimmed and the
// line under it says why.
void Game::DrawMapSystemInfo(Ui::Layout& L)
{
    using Ui::Box;
    using Ui::TextStyle;
    const Ui::Theme&               t = Ui::CurrentTheme();
    const std::string              id = MapSelection();
    const WorldLoader::SystemInfo* si = nullptr;
    for (const WorldLoader::SystemInfo& s : universe_.systems)
        if (s.id == id)
            si = &s;
    if (si == nullptr)
        return;
    L.Text(si->name, TextStyle::Title().Wrap());
    if (!si->designation.empty())
        L.Text(si->designation, TextStyle::Small().Tint(t.colors.dim));
    const std::string charts = Obs::ChartsOf(*si);
    if (!charts.empty())
        L.Text(charts, TextStyle::Small().Tint(t.colors.dim).Wrap());

    if (desk_.KeyboardFocus().Holds(WIN_MAP, "name") && nameTarget_ == id)
    {
        // The rules a name must keep (#431 N3), checked as it is typed: the field says which
        // one it breaks, and a name that breaks one is not sent. The server checks again,
        // with its own word list, and says why in the journal.
        std::string problem;
        if (!nameBuf_.empty() && Names::AllowedSystemName(nameBuf_, {}, problem))
            for (const WorldLoader::SystemInfo& o : universe_.systems)
                if (Names::SameName(o.name, nameBuf_) || Names::SameName(o.id, nameBuf_) ||
                    Names::SameName(o.designation, nameBuf_))
                    problem = "there is already a system called " + o.name;
        Ui::TextFieldOptions o;
        o.maxLength = 24;
        o.placeholder = "a name for this system";
        const Ui::EditResult r = L.TextField("name", nameBuf_, o);
        if (r.submitted && !nameBuf_.empty() && problem.empty())
        {
            SendAction(Proto::Act::NameSystem{ nameBuf_, id });
        }
        if (!problem.empty())
            L.Text("Not a name here: " + problem, TextStyle::Small().Tint(t.colors.warn).Wrap());
        else
            L.Text("3-24 characters; letters, digits, spaces, ' and -; unique",
                   TextStyle::Small().Tint(t.colors.dim).Wrap());
        L.Text("[Enter] name it   [Esc] cancel", TextStyle::Small());
        return;
    }
    const std::string why = NamingRefusal(id);
    if (L.Button("nameSystem", "Name this system  [N]", false, why.empty()))
        BeginNaming(id);
    if (!why.empty())
        L.Text("Can't name it: " + why, TextStyle::Small().Tint(t.colors.dim).Wrap());
}

// The map's sidebar: the route, the favourites, and the legend with the news.
void Game::DrawMapSidebar(Ui::Layout& L)
{
    using Ui::Box;
    using Ui::TextStyle;
    const Ui::Theme& t = Ui::CurrentTheme();
    const TextStyle  note = TextStyle::Small().Wrap();
    DrawMapSystemInfo(L);
    L.Divider();
    L.Tabs("mapTabs", { "Route", "Favourites", "Legend", "Charts" }, mapTab_);
    if (!mapNotice_.empty())
        L.Text(mapNotice_, TextStyle::Small().Tint(t.colors.warn).Wrap());

    if (mapTab_ == 0)
    {
        // How the hops are weighed, as EVE has it; a route already plotted is planned again.
        int pref = (int)navigation_.Preference();
        if (L.Tabs("routePref", { "Shortest", "Safer", "Less secure" }, pref))
        {
            std::string why;
            const bool  active = navigation_.Active();
            if (navigation_.SetPreference(universe_, snapshot_.systemId, (Route::Preference)pref,
                                          NavigationMass(), snapshot_.time, why))
                MapRouteChanged(active);
            else
                mapNotice_ = "No route: " + why;
        }
        if (navigation_.Destination().empty())
        {
            L.Text("No destination", TextStyle::Title());
            L.Text("Right-click a star: plot a route to it, or travel there at once. Add "
                   "waypoints the same way to pass through other systems on the way.",
                   TextStyle::Body().Wrap());
            L.Text("Routes keep to the gates you know: charted systems and the ones a gate "
                   "from them leads to.",
                   note);
            return;
        }
        const std::vector<std::string>& path = navigation_.Path();
        const size_t                    at = navigation_.Reached();
        const size_t                    left = path.size() > at + 1 ? path.size() - 1 - at : 0;
        L.Text(MapSystemName(navigation_.Destination()), TextStyle::Title().Wrap());
        L.Field("Status", navigation_.Label(),
                navigation_.State() == Navigation::Status::Blocked ? t.colors.warn
                                                                   : t.colors.accent);
        L.Field("Jumps left", std::to_string(left), t.colors.text);
        if (!navigation_.Detail().empty())
            L.Text(navigation_.Detail(), note);
        L.Row(Box().GrowX().Gap(t.metrics.rowGap),
              [&]
              {
                  if (navigation_.Active())
                  {
                      if (L.Button("stopRoute", "Stop"))
                          StopMapRoute();
                  }
                  else if (L.Button("startRoute", "Travel", true, left > 0))
                      StartMapRoute();
                  if (L.Button("clearRoute", "Clear"))
                  {
                      if (navigation_.Active())
                          StopMapRoute();
                      navigation_.Clear();
                      SaveNavigation();
                  }
              });
        if (!navigation_.Waypoints().empty())
        {
            L.Text("WAYPOINTS", TextStyle::Label());
            const std::vector<std::string> waypoints = navigation_.Waypoints();
            for (size_t i = 0; i < waypoints.size(); ++i)
                L.Row(
                    Box().GrowX().Gap(t.metrics.rowGap).Align(Ui::Align::Start, Ui::Align::Center),
                    [&]
                    {
                        L.Column(Box().GrowX(),
                                 [&]
                                 {
                                     L.Text(std::to_string(i + 1) + ".  " +
                                                MapSystemName(waypoints[i]),
                                            TextStyle::Body().Wrap());
                                 });
                        if (L.Button("dropWaypoint" + std::to_string(i), "Remove"))
                        {
                            std::string why;
                            const bool  active = navigation_.Active();
                            if (navigation_.RemoveWaypoint(universe_, snapshot_.systemId, i,
                                                           NavigationMass(), snapshot_.time, why))
                                MapRouteChanged(active);
                            else
                                mapNotice_ = "No route: " + why;
                        }
                    });
        }
        L.Divider();
        L.Scroll(Box().Grow().Id("routeStops").Gap(t.metrics.gap),
                 [&]
                 {
                     for (size_t i = 0; i < path.size(); ++i)
                     {
                         const std::string mark = i < at    ? "passed  "
                                                  : i == at ? "here  "
                                                            : std::to_string(i - at) + ".  ";
                         L.Text(mark + MapSystemName(path[i]), TextStyle::Body()
                                                                   .Tint(i == at  ? t.colors.accent
                                                                         : i < at ? t.colors.dim
                                                                                  : t.colors.text)
                                                                   .Wrap());
                     }
                 });
    }
    else if (mapTab_ == 1)
    {
        L.Text("Favourites", TextStyle::Title());
        const std::vector<std::string> favourites = navigation_.Favorites();
        L.Scroll(Box().Grow().Id("favourites").Gap(t.metrics.rowGap),
                 [&]
                 {
                     if (favourites.empty())
                         L.Text("Right-click a star and add it to your favourites.",
                                TextStyle::Body().Wrap());
                     for (size_t i = 0; i < favourites.size(); ++i)
                     {
                         const std::string& id = favourites[i];
                         L.Row(Box()
                                   .GrowX()
                                   .Gap(t.metrics.rowGap)
                                   .Align(Ui::Align::Start, Ui::Align::Center),
                               [&]
                               {
                                   L.Column(
                                       Box().GrowX(), [&]
                                       { L.Text(MapSystemName(id), TextStyle::Body().Wrap()); });
                                   if (L.Button("showFav" + std::to_string(i), "Show"))
                                       FocusMapSystem(id);
                                   if (L.Button("plotFav" + std::to_string(i), "Plot", false,
                                                id != snapshot_.systemId))
                                       PlotMapRoute(id);
                               });
                     }
                 });
    }
    else if (mapTab_ == 3)
        DrawMapCharts(L);
    else
    {
        L.Text("LEGEND", TextStyle::Label());
        // Scrolled, as the news is (#427): laid out with the news under it in a column that
        // could not hold both, the wrapped lines were squeezed onto each other.
        L.Scroll(
            Box().GrowX().Height(Ui::Size::Percent(0.6f)).Id("legend").Gap(t.metrics.gap),
            [&]
            {
                L.Text(
                    "Filled: charted. A ring alone: uncharted -- a gate leads there, and nothing "
                    "more is known.",
                    note);
                L.Text("Charted: the public charts, and what you and your corporation have found. "
                       "Your finds are nobody else's.",
                       note);
                L.Text(
                    "Who holds a system and how safe it is are live. What stands there is as you "
                    "or your corporation last saw it, dimmed, with how long ago -- live only where "
                    "you, a member or a structure of yours is.",
                    note);
                L.Text("Faint: its region drifted away. You keep its charts, and there is no way "
                       "there "
                       "until it comes back -- renamed, and what stood there to be seen again.",
                       note);
                L.Text("The ring's colour is who holds the system; a triangle over it, that they "
                       "would shoot you.",
                       note);
                L.Text(
                    "A second, outer ring: your corporation's front is open there -- another "
                    "side holds it, and you or nobody hold a system next door, so a claim may be "
                    "laid or a structure besieged. Behind the line nobody may, until a border "
                    "falls. "
                    "Guns are never bound by it; a wormhole you found opens no front.",
                    note);
                L.Text("sec, pir, econ: security, pirates, prosperity.", note);
                L.Text(
                    "A dashed line: a wormhole your scans found. Only you see it, and it closes.",
                    note);
                L.Text(
                    "Your route: bright ahead, dim behind. A ring round the destination, a number "
                    "over each waypoint, a diamond on a favourite.",
                    note);
            });
        L.Divider();
        // Galactic news (system captures, reconquests) from the server's galaxy snapshot,
        // newest first, wrapped and scrolled.
        const std::vector<std::string>& news = galaxyState_.events;
        L.Text("GALACTIC NEWS", TextStyle::Label());
        L.Scroll(Box().Grow().Id("news").Gap(t.metrics.gap),
                 [&]
                 {
                     if (news.empty())
                         L.Text("Nothing has changed hands yet.",
                                TextStyle::Small().Tint(t.colors.dim).Wrap());
                     for (size_t i = news.size(); i-- > 0;)
                         L.Text(news[i], TextStyle::Small().Wrap());
                 });
    }
}

void Game::SellChart(const std::string& system)
{
    SendAction(Proto::Act::SellChart{ system });
}

// Charts sold to a faction (#346, #431 slice 16): docked at its station, what it would pay for
// each system on your own charts -- by what it lacks, so what it knows is not on the list.
void Game::DrawMapCharts(Ui::Layout& L)
{
    using Ui::Box;
    using Ui::TextStyle;
    const Ui::Theme& t = Ui::CurrentTheme();
    const TextStyle  note = TextStyle::Small().Tint(t.colors.dim).Wrap();
    if (!galaxyState_.chartBuyer)
    {
        L.Text("Charts", TextStyle::Title());
        L.Text("Dock at a faction's station to sell it what you have charted: the systems you "
               "went to yourself, what you saw standing there, and what your scans found.",
               TextStyle::Body().Wrap());
        L.Text("A faction pays by what it lacks. What it knows already is worth nothing to it; "
               "a system it never saw, a station built since its last look, a hidden base or a "
               "wormhole is worth something -- most when fresh, and when few others know it.",
               note);
        return;
    }
    L.Text(FactionName(galaxyState_.chartFaction) + " buys charts", TextStyle::Title().Wrap());
    L.Field("Treasury", TextFormat("%.0f cr", galaxyState_.chartTreasury), t.colors.text);
    std::vector<const Proto::GalaxySystemStat*> offers;
    int                                         total = 0;
    for (const Proto::GalaxySystemStat& g : galaxyState_.systems)
        if (g.chartPrice > 0)
        {
            offers.push_back(&g);
            total += g.chartPrice;
        }
    std::stable_sort(offers.begin(), offers.end(),
                     [](const Proto::GalaxySystemStat* a, const Proto::GalaxySystemStat* b)
                     { return a->chartPrice > b->chartPrice; });
    if (offers.empty())
    {
        L.Text("It knows everything you have charted. Go and look again -- or further.",
               TextStyle::Body().Wrap());
        return;
    }
    if (L.Button("sellAllCharts", TextFormat("Sell all  %d cr", total)))
        SellChart("*");
    L.Tooltip("sellAllCharts", "Every system below, the dearest first, while its treasury pays. "
                               "Once sold, it is on its charts -- and on everybody's.");
    L.Divider();
    L.Scroll(
        Box().Grow().Id("chartOffers").Gap(t.metrics.rowGap),
        [&]
        {
            for (size_t i = 0; i < offers.size(); ++i)
            {
                const Proto::GalaxySystemStat& g = *offers[i];
                L.Row(
                    Box().GrowX().Gap(t.metrics.rowGap).Align(Ui::Align::Start, Ui::Align::Center),
                    [&]
                    {
                        L.Column(Box().GrowX(),
                                 [&]
                                 {
                                     L.Text(MapSystemName(g.id), TextStyle::Body().Wrap());
                                     L.Text(g.chartWhat, note);
                                 });
                        if (L.Button("showChart" + std::to_string(i), "Show"))
                            FocusMapSystem(g.id);
                        if (L.Button("sellChart" + std::to_string(i),
                                     TextFormat("%d cr", g.chartPrice)))
                            SellChart(g.id);
                    });
            }
        });
    L.Text("Fresh and rare is worth most: an old look pays less, and so does a system other "
           "factions know.",
           note);
}

// Full-screen galaxy star map (EVE-style): dimmed background, systems as nodes by mapPos,
// gate links as lines, the current system highlighted. The map itself is a picture drawn by
// hand; around it, the heading, the legend and the news are laid out (#297), and the
// picture takes whatever room they leave.
void Game::DrawGalaxyMap()
{
    using Ui::Box;
    using Ui::Size;
    using Ui::TextStyle;
    const Ui::Theme& t = Ui::CurrentTheme();
    // Opaque, as the sensor screen is (#366): the shade alone let a bright ship sprite show
    // through the middle of the map, a second picture of a different place.
    Color ground = t.colors.shade;
    ground.a = 255;
    DrawRectangle(0, 0, screenWidth_, screenHeight_, ground);

    Ui::Layout& L = mapLayout_;
    L.Begin(desk_.SurfaceFrame(
        WIN_MAP, { MenuBarW(), 0.0f, screenWidth_ - MenuBarW(), (float)screenHeight_ }));
    L.Column(
        Box().Grow().Pad(t.metrics.padding * 2.0f).Gap(t.metrics.gap),
        [&]
        {
            L.Row(Box().GrowX().Gap(t.metrics.padding).Align(Ui::Align::Start, Ui::Align::Center),
                  [&]
                  {
                      L.Text("GALAXY MAP", TextStyle::Heading().Tint(t.colors.accent));
                      L.Text("right-click a star  ·  drag to pan  ·  wheel to zoom  ·  [G] / "
                             "[Esc] close",
                             TextStyle::Small().Tint(t.colors.dim));
                  });
            L.Row(Box().Grow().Gap(t.metrics.padding * 2.0f),
                  [&]
                  {
                      L.Row(Box().Id("graph").Grow(), [] {});
                      L.Column(Box()
                                   .Width(Size::Fixed(std::max(280.0f, t.metrics.sidePanel)))
                                   .Height(Size::Grow())
                                   .Pad(t.metrics.padding)
                                   .Gap(t.metrics.gap)
                                   .Fill(t.colors.panel)
                                   .Border(t.colors.border, t.metrics.border)
                                   .ThemeCorners(),
                               [&] { DrawMapSidebar(L); });
                  });
        });
    L.End();
    // The picture's room; the furniture around it is drawn over the shade.
    const Rectangle area = L.BoxOf("graph");
    L.Draw();

    // The picture's own text, at the theme's sizes and the player's scale like every window
    // (#366): a system's name a step above body text, what is known about it at the label
    // size, the naming hint at body size. Hand-placed pixel sizes stayed at 16 and 12 on a
    // screen where everything else had grown, and read as specks. Every offset around a
    // node is in the same units, so the lines under a name move apart as the text grows.
    const float k = Ui::Scale();
    auto        u = [k](float units) { return units * k; };
    const int   namePx = (int)Ui::Px(t.fontSize.body + 3.0f);
    const int   notePx = (int)Ui::Px(t.fontSize.label + 1.0f);
    const float line = (float)notePx + u(3.0f);  // one line of notes under the name

    const std::vector<WorldLoader::SystemInfo>& systems = universe_.systems;
    if (systems.empty() || area.width <= 0.0f || area.height <= 0.0f)
    {
        const char* none = "No galaxy data";
        Ui::Text(none, (int)(area.x + (area.width - Ui::TextWidth(none, namePx)) * 0.5f),
                 (int)(area.y + area.height * 0.5f), namePx, t.colors.dim);
        return;
    }

    // Extents in mapPos.
    float minX = 1e9f, minY = 1e9f, maxX = -1e9f, maxY = -1e9f;
    for (const auto& s : systems)
    {
        minX = fminf(minX, s.mapPos.x);
        minY = fminf(minY, s.mapPos.y);
        maxX = fmaxf(maxX, s.mapPos.x);
        maxY = fmaxf(maxY, s.mapPos.y);
    }
    float spanX = fmaxf(1.0f, maxX - minX), spanY = fmaxf(1.0f, maxY - minY);
    float pad = u(80.0f);
    float baseScale = fminf((area.width - 2 * pad) / spanX, (area.height - 2 * pad) / spanY);

    // On first display: where you are, close enough to read your own civilisation and the
    // frontier beside it (#342 S2). The whole galaxy -- several centres thousands of map
    // units apart -- is a wheel away.
    constexpr float NEAR_SPAN = 1800.0f, MAX_ZOOM = 40.0f;
    const bool      resized = galaxyFitSize_.x > 0.0f &&
                              (galaxyFitSize_.x != area.width || galaxyFitSize_.y != area.height);
    if (!galaxyInit_ || resized)
    {
        galaxyFitSize_ = { area.width, area.height };
        galaxyCenter_ = { (minX + maxX) / 2.0f, (minY + maxY) / 2.0f };
        galaxyZoom_ = 1.0f;
        for (const auto& s : systems)
            if (s.id == snapshot_.systemId)
            {
                galaxyCenter_ = s.mapPos;
                galaxyZoom_ = Clamp(fmaxf(spanX, spanY) / NEAR_SPAN, 1.0f, MAX_ZOOM);
                // Better: everything within two jumps fills the picture, with room beside the
                // outermost nodes for their names (#366). A fixed span left the neighbourhood
                // a knot in the middle of an empty screen.
                std::vector<std::string> near = { s.id };
                for (int hop = 0; hop < 2; hop++)
                {
                    const size_t known = near.size();
                    for (const auto& l : universe_.links)
                        for (size_t i = 0; i < known; i++)
                        {
                            if (l.a == near[i] &&
                                std::find(near.begin(), near.end(), l.b) == near.end())
                                near.push_back(l.b);
                            else if (l.b == near[i] &&
                                     std::find(near.begin(), near.end(), l.a) == near.end())
                                near.push_back(l.a);
                        }
                }
                // ...centred on the neighbourhood, not on the system you are in (#427): a
                // neighbourhood that lies to one side of you filled that half of the picture
                // to its edge and left the other half empty.
                float nx0 = s.mapPos.x, ny0 = s.mapPos.y, nx1 = s.mapPos.x, ny1 = s.mapPos.y;
                for (const auto& o : systems)
                    if (std::find(near.begin(), near.end(), o.id) != near.end())
                    {
                        nx0 = fminf(nx0, o.mapPos.x);
                        ny0 = fminf(ny0, o.mapPos.y);
                        nx1 = fmaxf(nx1, o.mapPos.x);
                        ny1 = fmaxf(ny1, o.mapPos.y);
                    }
                galaxyCenter_ = { (nx0 + nx1) * 0.5f, (ny0 + ny1) * 0.5f };
                // Room for a name beside the outermost nodes, and for the lines under one.
                const float roomX = area.width - u(260.0f);
                const float roomY = area.height - u(120.0f);
                const float reachX = nx1 - nx0, reachY = ny1 - ny0;
                if (reachX + reachY > 0.0f && roomX > 0.0f && roomY > 0.0f && baseScale > 0.0f)
                {
                    const float fit = fminf(reachX > 0.0f ? roomX / reachX : 1e9f,
                                            reachY > 0.0f ? roomY / reachY : 1e9f);
                    galaxyZoom_ = Clamp(fit / baseScale, 1.0f, MAX_ZOOM);
                }
            }
        galaxyInit_ = true;
    }

    // Input: wheel zoom and drag-to-pan — like the radar. Drawn by the desk, which says
    // whether the map owns the mouse (#297).
    Vector2 m = GetMousePosition();
    bool    over = Ui::MouseOver(area);
    if (over)
    {
        float wheel = Ui::MouseWheel();
        if (wheel != 0.0f)
        {
            galaxyZoom_ = Clamp(galaxyZoom_ * (1.0f + wheel * 0.12f), 0.3f, MAX_ZOOM);
            galaxyFitSize_ = { 0.0f, 0.0f };
        }
    }

    float scale = baseScale * galaxyZoom_;

    if (over && Ui::MousePressed(MOUSE_BUTTON_LEFT))
    {
        galaxyDragging_ = true;
        galaxyFitSize_ = { 0.0f, 0.0f };  // the player has the view now
        galaxyDragLast_ = m;
    }
    if (galaxyDragging_)
    {
        if (IsMouseButtonDown(MOUSE_BUTTON_LEFT))
        {
            galaxyCenter_.x -= (m.x - galaxyDragLast_.x) / scale;
            galaxyCenter_.y -= (m.y - galaxyDragLast_.y) / scale;
            galaxyDragLast_ = m;
        }
        else
        {
            galaxyDragging_ = false;
        }
    }

    Vector2 c{ area.x + area.width / 2.0f, area.y + area.height / 2.0f };
    auto    toScreen = [&](Vector2 mp) -> Vector2
    { return { c.x + (mp.x - galaxyCenter_.x) * scale, c.y + (mp.y - galaxyCenter_.y) * scale }; };
    auto posById = [&](const std::string& id, Vector2& out) -> bool
    {
        for (const auto& s : systems)
            if (s.id == id)
            {
                out = toScreen(s.mapPos);
                return true;
            }
        return false;
    };

    BeginScissorMode((int)area.x, (int)area.y, (int)area.width, (int)area.height);

    // Gate links.
    for (const auto& l : universe_.links)
    {
        Vector2 a, b;
        if (!posById(l.a, a) || !posById(l.b, b))
            continue;
        if (l.kind != "hole")
        {
            DrawLineEx(a, b, 1.5f, Fade(Ui::PANEL_BORDER, 0.9f));
            continue;
        }
        // A roaming hole this pilot found (#342 S9): dashed, in the hole's own colour, and
        // only theirs -- nobody else's map has it.
        const float dx = b.x - a.x, dy = b.y - a.y;
        const float len = sqrtf(dx * dx + dy * dy);
        const int   dashes = std::max(1, (int)(len / u(10.0f)));
        for (int k = 0; k < dashes; k += 2)
        {
            const float t0 = (float)k / dashes, t1 = (float)(k + 1) / dashes;
            DrawLineEx({ a.x + dx * t0, a.y + dy * t0 }, { a.x + dx * t1, a.y + dy * t1 }, 2.0f,
                       Color{ 120, 220, 190, 230 });
        }
    }

    // The itinerary (#432): bright ahead, dim where the ship has been, an arrow on each hop
    // to say which way it is flown.
    const std::vector<std::string>& route = navigation_.Path();
    for (size_t i = 1; i < route.size(); ++i)
    {
        Vector2 a, b;
        if (!posById(route[i - 1], a) || !posById(route[i], b))
            continue;
        const Color col =
            i <= navigation_.Reached() ? Fade(t.colors.accent, 0.3f) : t.colors.accent;
        const Vector2 dir = Vector2Normalize(Vector2Subtract(b, a));
        const Vector2 tip = Vector2Lerp(a, b, 0.6f);
        const Vector2 tail = Vector2Subtract(tip, Vector2Scale(dir, u(8.0f)));
        const Vector2 wing{ -dir.y * u(4.0f), dir.x * u(4.0f) };
        DrawLineEx(a, b, u(2.5f), col);
        DrawLineEx(tip, Vector2Add(tail, wing), u(2.0f), col);
        DrawLineEx(tip, Vector2Subtract(tail, wing), u(2.0f), col);
    }

    // A right click on a star opens its menu (#432): the nearest within reach of the cursor.
    std::string clickedSystem;
    // Either click selects it (#513): the sidebar is about the star last clicked.
    if (over && (Ui::MousePressed(MOUSE_BUTTON_RIGHT) || Ui::MousePressed(MOUSE_BUTTON_LEFT)))
    {
        float       nearest = u(14.0f);
        std::string picked;
        for (const auto& s : systems)
        {
            const float d = Vector2Distance(m, toScreen(s.mapPos));
            if (d <= nearest)
            {
                nearest = d;
                picked = s.id;
            }
        }
        if (!picked.empty())
        {
            mapSelected_ = picked;
            if (Ui::MousePressed(MOUSE_BUTTON_RIGHT))
                clickedSystem = picked;
        }
    }

    // Which system the player is in, according to the server. The client has no
    // simulation of its own to ask (#3).
    std::string activeSys = snapshot_.systemId;

    // How close each system's nearest neighbour is on screen. With a region beyond the
    // wormhole (#140) the map holds twenty systems, and three lines of text under each one
    // is a smear: a crowded system shows its details only while it is the one you are in
    // or the one under the cursor, and the wheel brings the rest back.
    auto nearestOnScreen = [&](const WorldLoader::SystemInfo& s)
    {
        float best = 1e9f;
        for (const auto& o : systems)
            if (&o != &s)
            {
                const float dx = (o.mapPos.x - s.mapPos.x) * scale;
                const float dy = (o.mapPos.y - s.mapPos.y) * scale;
                best = fminf(best, sqrtf(dx * dx + dy * dy));
            }
        return best;
    };

    // Labels are placed, not just drawn (#259, #313): the system you are in and the one under
    // the cursor claim their text first, and any other label that would land on a claimed
    // one gives up its details, then its name. Spacing alone did not keep a neighbour's name
    // off the five lines the current system says about itself.
    std::vector<const WorldLoader::SystemInfo*> order;
    for (const auto& s : systems)
        order.push_back(&s);
    auto priority = [&](const WorldLoader::SystemInfo* s)
    {
        if (s->id == activeSys)
            return 0;
        return CheckCollisionPointCircle(m, toScreen(s->mapPos), u(12.0f)) ? 1
               : s->id == MapSelection()                                   ? 1
                                                                           : 2;
    };
    std::stable_sort(order.begin(), order.end(),
                     [&](const WorldLoader::SystemInfo* a, const WorldLoader::SystemInfo* b)
                     { return priority(a) < priority(b); });
    std::vector<Rectangle> claimed;
    auto                   unclaimed = [&](Rectangle r)
    {
        for (const Rectangle& c : claimed)
            if (CheckCollisionRecs(r, c))
                return false;
        return true;
    };
    // Every node first: a label never runs across another system's disc (#366). A label
    // starts clear of its own node, so this costs it nothing.
    for (const auto& s : systems)
    {
        const Vector2 q = toScreen(s.mapPos);
        const float   r = u(11.0f);
        claimed.push_back({ q.x - r, q.y - r, 2.0f * r, 2.0f * r });
    }

    // Where every other star's name and short line will stand, so that a full block placed
    // first does not take their place (#671).
    struct Reserved
    {
        std::string id;
        Rectangle   box;
    };
    std::vector<Reserved> reserved;
    for (const auto& s : systems)
        if (nearestOnScreen(s) >= u(45.0f))
        {
            const Vector2 q = toScreen(s.mapPos);
            const float   w = (float)Ui::TextWidth(s.name.c_str(), namePx) + u(100.0f);
            reserved.push_back({ s.id,
                                 { q.x + u(14.0f), q.y - (float)namePx * 0.5f, w,
                                   (float)namePx + u(2.0f) + (s.charted ? line : 0.0f) } });
        }

    // What building in a system takes (#509), as its detail says it: whose leave and what it
    // costs a week; `kind` 1 for one the recipient's corporation holds, 2 for one anyone builds
    // in. Bought where it is granted, so the map only states the terms.
    // What its region's NPCs fly, as this pilot's charts know it (#464 slice 7), in brief.
    auto fitsOf = [&](const std::string& id) -> std::string
    {
        for (const Proto::GalaxySystemStat& g : galaxyState_.systems)
            if (g.id == id && !g.fits.empty())
            {
                // The families, and the leading hull line: the rest is the observe's.
                const size_t semi = g.fits.find(';');
                const size_t cut = semi == std::string::npos ? semi : g.fits.find(',', semi);
                return "  fits " + g.fits.substr(0, cut);
            }
        return std::string();
    };
    auto buildTerms = [&](const std::string& id, int& kind) -> std::string
    {
        kind = 0;
        for (const Proto::GalaxySystemStat& g : galaxyState_.systems)
            if (g.id == id)
            {
                if (!g.holder.empty() && g.holder == corpView_.id)
                {
                    kind = 1;
                    return "Licence: none, your corporation's";
                }
                if (!g.licenceBy.empty())
                    return TextFormat("Licence: %s, %.0f cr a week", g.licenceBy.c_str(),
                                      g.licenceRent);
                kind = 2;
                return "Licence: none needed";
            }
        return std::string();
    };

    // System nodes.
    for (const WorldLoader::SystemInfo* sp : order)
    {
        const WorldLoader::SystemInfo& s = *sp;
        int                            termsKind = 0;
        const std::string              terms = buildTerms(s.id, termsKind);
        const std::string              fits = fitsOf(s.id);
        Vector2                        p = toScreen(s.mapPos);
        bool                           cur = (s.id == activeSys);
        const bool                     hovered = CheckCollisionPointCircle(m, p, u(12.0f));
        const float                    room = nearestOnScreen(s);
        // The full block is for the pilot's own system, the one under the cursor and the one
        // the sidebar is about (#671); every other star is a name and one short line.
        const bool full = cur || hovered || s.id == MapSelection();
        bool       detail = full;
        bool       named = full || room >= u(45.0f);
        bool       showShort = false;
        // The itinerary's marks (#432): a ring round the destination, a waypoint's number, and
        // a diamond for a favourite.
        if (s.id == navigation_.Destination())
            DrawCircleLines((int)p.x, (int)p.y, u(19.0f), t.colors.accent);
        for (size_t w = 0; w < navigation_.Waypoints().size(); ++w)
            if (navigation_.Waypoints()[w] == s.id)
            {
                DrawCircleLines((int)p.x, (int)p.y, u(19.0f), Fade(t.colors.accent, 0.7f));
                Ui::Text(std::to_string(w + 1).c_str(), (int)(p.x - u(4.0f)),
                         (int)(p.y - u(19.0f) - (float)notePx), notePx, t.colors.accent);
            }
        if (navigation_.Favorite(s.id))
            Ui::DrawMark({ p.x - u(12.0f), p.y - u(12.0f) }, u(3.5f), Ui::Mark::Diamond,
                         t.colors.accent);
        // Live summary: security/pirates/economy/controller, from the server's galaxy
        // snapshot (galaxyState_).
        bool                           haveStats = false;
        float                          security = 0.0f, prosperity = 0.0f;
        int                            pirates = 0;
        FactionId                      controller = Factions::Unaffiliated();
        const Proto::GalaxySystemStat* held = nullptr;  // a corporation's (#431 slice 5)
        bool                           front = false;   // your corporation's front (#431 D3)
        for (const Proto::GalaxySystemStat& g : galaxyState_.systems)
            if (g.id == s.id)
            {
                haveStats = true;
                security = g.security;
                pirates = g.pirates;
                prosperity = g.prosperity;
                controller = g.controller;
                held = g.holder.empty() ? nullptr : &g;
                front = g.front;
                break;
            }
        // What the card says, measured (#649): its width was a guess from the name and the
        // terms line, and a longer line -- the holder with its tax, what stands there, whose
        // charts -- ran out of the card and off the panel's edge.
        float cardW = 0.0f;
        if (s.charted)
        {
            std::vector<std::string> said;
            if (haveStats)
            {
                said.push_back(TextFormat("sec %.1f  pir %d  econ %.0f%%", security, pirates,
                                          prosperity * 100.0f));
                said.push_back(held != nullptr
                                   ? std::string(TextFormat(
                                         "held by %s [%s]  tax %.1f%%", held->holderName.c_str(),
                                         held->holderTicker.c_str(),
                                         held->FeeOr((float)Goods::Rules().fee) * 100.0f)) +
                                         (front ? "  front open" : "")
                                   : FactionName(controller) + (front ? "  front open" : ""));
            }
            said.push_back(Obs::DescribeObserved(s, snapshot_.time));
            said.push_back(Obs::ChartsOf(s) + (s.drifted ? ", " + Obs::DriftOf(s) : std::string()) +
                           (s.knownBy == "own"    ? "  -- your charts only"
                            : s.knownBy == "corp" ? "  -- your corporation's charts"
                                                  : ""));
            for (const std::string& l : said)
                cardW = fmaxf(cardW, (float)Ui::TextWidth(l.c_str(), notePx));
        }
        const float gapX = u(14.0f);  // from the node to its labels
        float       blockW = 0.0f;    // what a full block is wide, for what fits on a line
        float       lx = p.x + gapX;  // where its labels start
        // The name is centred on the node; line `i` of what is known sits under it.
        float nameY = p.y - (float)namePx * 0.5f;
        auto  lineY = [&](int i)
        { return (int)(nameY + (float)namePx + u(2.0f) + (float)(i - 1) * line); };
        {
            // What its labels would cover: the name line, and the lines under it.
            float nameW = (float)Ui::TextWidth(s.name.c_str(), namePx);
            if (!s.designation.empty())
                nameW += u(8.0f) + (float)Ui::TextWidth(s.designation.c_str(), notePx);
            const float termsW = s.charted ? (float)Ui::TextWidth(terms.c_str(), notePx) : 0.0f;
            const float detailW =
                fmaxf(fmaxf(fmaxf(nameW, termsW), cardW), u(s.charted ? 190.0f : 80.0f));
            blockW = detailW;
            const int       lines = !s.charted ? 1
                                    : cur      ? 6
                                               : (Obs::ChartsOf(s).empty() && !s.drifted ? 4 : 5);
            const float     bottom = (float)lineY(lines) + line - nameY;
            const Rectangle nameBox{ p.x + gapX, nameY, nameW, (float)namePx + u(2.0f) };
            const Rectangle leftBox{ p.x - gapX - nameW, nameY, nameW, (float)namePx + u(2.0f) };
            const Rectangle detailBox{ p.x + gapX, nameY, detailW, bottom };
            // In order: everything to the right, the name to the right, the name to the left
            // of the node. A label that fits nowhere is left to the cursor.
            if (full)
            {
                // Always shown in full, so it chooses where instead (#427): "you are here"
                // was written across a neighbour's disc. Beside the node to the right, then
                // the left; then raised or lowered a line at a time, then a little further
                // out -- the first place that covers no other system, or else the one that
                // covers fewest. Off the picture counts as covering everything.
                auto covered = [&](Rectangle r)
                {
                    // The width is the longest line's, measured (#649).
                    if (r.x < area.x || r.y < area.y || r.x + r.width > area.x + area.width ||
                        r.y + r.height > area.y + area.height)
                        return 1000;
                    int n = 0;
                    for (const Rectangle& c : claimed)
                        n += CheckCollisionRecs(r, c) ? 1 : 0;
                    for (const Reserved& rv : reserved)
                        n += rv.id != s.id && CheckCollisionRecs(r, rv.box) ? 1 : 0;
                    return n;
                };
                std::vector<Rectangle> places;
                const float raise[] = { 0.0f, 1.0f, -1.0f, 2.0f, -2.0f, 3.0f, -3.0f, 4.0f };
                for (float away : { 0.0f, u(24.0f), u(60.0f) })
                    for (float step : raise)
                        for (bool right : { true, false })
                            places.push_back(
                                { right ? p.x + gapX + away : p.x - gapX - away - detailW,
                                  nameY - step * line, detailW, bottom });
                // Then anywhere in the picture, nearest to the node first (#671): a start's
                // neighbours stand close, and the free ground may be a screen's width away.
                {
                    std::vector<Rectangle> sweep;
                    for (float y = area.y; y + bottom <= area.y + area.height; y += line)
                        for (float x = area.x; x + detailW <= area.x + area.width; x += u(24.0f))
                            sweep.push_back({ x, y, detailW, bottom });
                    const auto dist = [&](const Rectangle& r)
                    {
                        const float cx = fminf(fmaxf(p.x, r.x), r.x + r.width);
                        const float cy = fminf(fmaxf(p.y, r.y), r.y + r.height);
                        return (cx - p.x) * (cx - p.x) + (cy - p.y) * (cy - p.y);
                    };
                    std::stable_sort(sweep.begin(), sweep.end(),
                                     [&](const Rectangle& a, const Rectangle& b)
                                     { return dist(a) < dist(b); });
                    places.insert(places.end(), sweep.begin(), sweep.end());
                }
                Rectangle best = detailBox;
                int       fewest = covered(best);
                for (const Rectangle& r : places)
                    if (fewest > 0 && covered(r) < fewest)
                    {
                        best = r;
                        fewest = covered(r);
                    }
                lx = best.x;
                nameY = best.y;
                claimed.push_back(best);
                // Over the lines of the map, so that they do not run through the text.
                DrawRectangleRec({ best.x - u(3.0f), best.y - u(1.0f), best.width + u(6.0f),
                                   best.height + u(2.0f) },
                                 Fade(Ui::PANEL_BG, 0.85f));
                // Moved off its node: a faint line says whose it is.
                if (best.x != detailBox.x || best.y != detailBox.y)
                {
                    const bool    right = best.x > p.x;
                    const Vector2 to{ right ? best.x - u(3.0f) : best.x + nameW + u(3.0f),
                                      nameY + (float)namePx * 0.5f };
                    DrawLineEx(p, to, 1.0f, Fade(Ui::ACCENT, 0.35f));
                }
            }
            else
            {
                // A label that would run off the panel is not shown (#649), as one that would
                // cover another system's is not: name and a short line where there is room,
                // the name alone, the name on the other side, else the cursor brings it (#671).
                const auto within = [&](Rectangle r)
                {
                    return r.x >= area.x && r.x + r.width <= area.x + area.width && r.y >= area.y &&
                           r.y + r.height <= area.y + area.height;
                };
                const auto ok = [&](Rectangle r) { return unclaimed(r) && within(r); };
                detail = false;
                const bool        canShort = s.charted && haveStats;
                const std::string shortText =
                    canShort
                        ? std::string(TextFormat("sec %.1f \xC2\xB7 pir %d", security, pirates))
                        : std::string();
                const float shortW =
                    fmaxf(nameW, canShort ? (float)Ui::TextWidth(shortText.c_str(), notePx) : 0.0f);
                const float     twoH = (float)namePx + u(2.0f) + line;
                const Rectangle rShort{ p.x + gapX, nameY, shortW, twoH };
                const Rectangle lShort{ p.x - gapX - shortW, nameY, shortW, twoH };
                if (!named)
                    ;
                else if (canShort && ok(rShort))
                {
                    showShort = true;
                    claimed.push_back(rShort);
                }
                else if (ok(nameBox))
                    claimed.push_back(nameBox);
                else if (canShort && ok(lShort))
                {
                    showShort = true;
                    lx = lShort.x;
                    claimed.push_back(lShort);
                }
                else if (ok(leftBox))
                {
                    lx = leftBox.x;
                    claimed.push_back(leftBox);
                }
                else
                    named = false;
            }
        }
        // Uncharted (#144): a gate from somewhere known leads there, and that is all anyone
        // knows -- an empty ring and a designation, no numbers.
        if (!s.charted)
        {
            DrawCircleLines((int)p.x, (int)p.y, u(7.0f), Ui::TEXT_DIM);
            if (named)
            {
                Ui::Text(s.name.c_str(), (int)lx, (int)nameY, namePx, Ui::TEXT_DIM);
                if (detail)
                    Ui::Text("uncharted", (int)lx, lineY(1), notePx, Ui::TEXT_DIM);
            }
            continue;
        }
        // A drifted region's (#431 slice 15): kept on the charts, faint, no way there.
        DrawCircleV(p, u(cur ? 10.0f : 7.0f),
                    cur         ? Ui::ACCENT
                    : s.drifted ? Fade(Ui::TEXT_DIM, 0.35f)
                                : Ui::TEXT_DIM);
        if (cur)
            DrawCircleLines((int)p.x, (int)p.y, u(16.0f), Fade(Ui::ACCENT, 0.6f));
        if (s.id == MapSelection())  // the star the sidebar is about (#513)
            DrawCircleLines((int)p.x, (int)p.y, u(13.0f), Fade(Ui::TEXT, 0.8f));
        if (named)
        {
            Ui::Text(s.name.c_str(), (int)lx, (int)nameY, namePx, cur ? Ui::ACCENT : Ui::TEXT);
            // A named system keeps its designation beside the name (#145), on its baseline.
            if (!s.designation.empty())
                Ui::Text(s.designation.c_str(),
                         (int)(lx + u(8.0f)) + Ui::TextWidth(s.name.c_str(), namePx),
                         (int)(nameY + (float)(namePx - notePx) * 0.75f), notePx, Ui::TEXT_DIM);
        }

        const float ring = u(cur ? 13.0f : 10.0f);
        // A system held by a faction that would shoot this pilot says so by shape as well as
        // by the ring's colour (#362): the hostile triangle over the ring, as on the radar.
        const bool hostileHeld = haveStats && HostileToPlayerFaction(controller);
        if (hostileHeld)
            Ui::DrawMark({ p.x, p.y - ring - u(6.0f) }, u(4.5f), Ui::Mark::Triangle,
                         t.standing.hostile);
        // Where your corporation's front is open (#431 D3) -- another side holds it, and you
        // hold, or nobody holds, a system next door -- a second ring outside the holder's: a
        // claim may be laid or a structure besieged there. Behind the line, none.
        if (front)
            DrawCircleLines((int)p.x, (int)p.y, ring + u(4.0f), Fade(t.colors.warn, 0.8f));
        if (haveStats && !detail)
        {
            // The controller as the ring's colour, and one short line under the name (#671).
            DrawCircleLines((int)p.x, (int)p.y, ring, Fade(FactionColor(controller), 0.7f));
            if (showShort)
                Ui::Text(TextFormat("sec %.1f \xC2\xB7 pir %d", security, pirates), (int)lx,
                         lineY(1), notePx,
                         security >= 0.7f   ? Color{ 120, 210, 130, 255 }
                         : security >= 0.4f ? GOLD
                                            : Color{ 230, 120, 60, 255 });
        }
        else if (haveStats)
        {
            Color secCol = security >= 0.7f   ? Color{ 120, 210, 130, 255 }
                           : security >= 0.4f ? GOLD
                                              : Color{ 230, 120, 60, 255 };
            Ui::Text(
                TextFormat("sec %.1f  pir %d  econ %.0f%%", security, pirates, prosperity * 100.0f),
                (int)lx, lineY(1), notePx, secCol);
            // Territory controller (L3) — in the faction's color; or the corporation that holds
            // it, with the tax its markets take (#431 slice 5).
            const std::string holder =
                held != nullptr ? TextFormat("held by %s [%s]  tax %.1f%%",
                                             held->holderName.c_str(), held->holderTicker.c_str(),
                                             held->FeeOr((float)Goods::Rules().fee) * 100.0f)
                                : FactionName(controller);
            if (held != nullptr)
                Ui::Text(holder.c_str(), (int)lx, lineY(2), notePx,
                         held->holder == corpView_.id ? t.standing.friendly : Ui::TEXT);
            else
                Ui::Text(holder.c_str(), (int)lx, lineY(2), notePx, FactionColor(controller));
            if (front)
                Ui::Text("  front open", (int)lx + Ui::TextWidth(holder.c_str(), notePx), lineY(2),
                         notePx, t.colors.warn);
            // What building here takes (#509).
            Ui::Text(terms.c_str(), (int)lx, lineY(3), notePx,
                     termsKind == 1   ? t.standing.friendly
                     : termsKind == 2 ? Ui::TEXT_DIM
                                      : Ui::TEXT);
            // What its NPCs fly goes on the line only where the block has room for it (#671).
            if (!fits.empty() &&
                (float)lx + (float)Ui::TextWidth((terms + fits).c_str(), notePx) <= lx + blockW)
                Ui::Text(fits.c_str(), (int)lx + Ui::TextWidth(terms.c_str(), notePx), lineY(3),
                         notePx, Ui::TEXT_DIM);
            // The node ring is tinted with the controller's color.
            DrawCircleLines((int)p.x, (int)p.y, ring, Fade(FactionColor(controller), 0.7f));
        }
        // What stands there (#431 slice 14): live where this pilot, a corporation mate or a
        // structure of theirs is; elsewhere as last seen, dimmed, with how long ago.
        if (detail)
            Ui::Text(Obs::DescribeObserved(s, snapshot_.time).c_str(), (int)lx, lineY(4), notePx,
                     s.observedLive ? Ui::TEXT : Fade(Ui::TEXT_DIM, 0.75f));
        if (cur)
            Ui::Text("you are here", (int)lx, lineY(5), notePx, Ui::TEXT_DIM);
        // ...and whose charts it is on, when they are not the public ones (#431).
        const char* whose = s.knownBy == "own"    ? "  -- your charts only"
                            : s.knownBy == "corp" ? "  -- your corporation's charts"
                                                  : "";
        // Whose charts made it public, and who got here first: "charted by Syndicate".
        std::string charts = detail ? Obs::ChartsOf(s) : std::string();
        if (detail && s.drifted)  // ...and that its region drifted away (#431 slice 15)
            charts += (charts.empty() ? "" : ", ") + Obs::DriftOf(s);
        if (!charts.empty())
            Ui::Text(TextFormat("%s%s", charts.c_str(), whose), (int)lx, lineY(cur ? 6 : 5), notePx,
                     s.drifted ? t.colors.warn : Ui::TEXT_DIM);
    }

    EndScissorMode();

    if (!clickedSystem.empty())
        OpenMapMenu(clickedSystem, m);
}
