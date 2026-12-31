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
#include "core/PathUtil.h"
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
constexpr int                  NAVIGATION_FILE_VERSION = 1;
const std::vector<std::string> MAP_TABS{ "Route", "Favourites", "Legend", "Charts" };
const std::vector<std::string> ROUTE_TABS{ "Shortest", "Safer", "Less secure" };

const std::vector<std::string> SMALL_MAP_TABS{ "Route", "Saved", "Key", "Charts" };
const std::vector<std::string> SMALL_ROUTE_TABS{ "Short", "Safer", "Riskier" };

Color SecurityColor(float security)
{
    const auto& colors = Ui::CurrentTheme().colors;
    return security >= 0.7f ? colors.good : security >= 0.4f ? colors.warn : colors.bad;
}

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
    return "Unknown system";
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
        std::error_code ec;
        navigationWritable_ = !std::filesystem::exists(PathUtil::ToPath(NavigationPath()), ec);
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
    else
        SaveNavigation();
}

bool Game::PlotMapRoute(const std::string& system, Navigation::Action action)
{
    const Navigation::Result plan =
        navigation_.PlanRoute(action, system, universe_, snapshot_, NavigationMass());
    if (!plan.reason.empty())
    {
        mapNotice_ =
            (action == Navigation::Action::Travel ? "Cannot travel: " : "No route: ") + plan.reason;
        FlashMessage(mapNotice_);
        if (navigation_.State() == Navigation::Status::Blocked)
            SaveNavigation();
        return false;
    }
    if (!system.empty())
    {
        mapTab_ = 0;
        mapDetails_ = true;
        revealMapSelection_ = true;
    }
    if (plan.order)
    {
        if (mode_ == GameMode::Docked)
            Undock();  // sent now: the order below goes out after it
        cmd_.navMode = 0;
        cmd_.thrust = cmd_.brake = false;
        cmd_.turn = 0.0f;
        SendAction(Proto::Act::GiveOrder{ *plan.order });
        navigation_.Begin(snapshot_.player.orderId);
    }
    mapNotice_.clear();
    SaveNavigation();
    return true;
}

bool Game::AddMapWaypoint(const std::string& system)
{
    return PlotMapRoute(system, Navigation::Action::AddWaypoint);
}

void Game::StartMapRoute(const std::string& system)
{
    PlotMapRoute(system, Navigation::Action::Travel);
}

void Game::StopMapRoute()
{
    SendAction(Proto::Act::AbortOrder{});
    navigation_.Pause("Stopped. The route is kept: travel to go on.");
    SaveNavigation();
}

void Game::SelectMapSystem(const std::string& id)
{
    // The galaxy index can change between pressing a star and releasing it.
    if (std::none_of(universe_.systems.begin(), universe_.systems.end(),
                     [&](const auto& system) { return system.id == id; }))
        return;
    if (MapSelection() != id)
    {
        desk_.KeyboardFocus().ReleaseOwner(WIN_MAP, Ui::Focus::Blur::Cancel);
        if (navigationWritable_)  // keep the warning about an unreadable route file
            mapNotice_.clear();
    }
    mapSelected_ = id;
    revealMapSelection_ = true;
}

void Game::FocusMapSystem(const std::string& id)
{
    for (const auto& system : universe_.systems)
        if (system.id == id)
        {
            SelectMapSystem(id);
            mapDetails_ = false;
            galaxyCenter_ = system.mapPos;
            galaxyInit_ = true;
            galaxyFitSize_ = { 0.0f, 0.0f };
            galaxyPan_.Cancel();
            return;
        }
    mapNotice_ = MapSystemName(id) + " is not on the map now.";
}

void Game::HandleMapKeys()
{
    if (IsKeyPressed(bindings_.Key(KEY_G)))
        desk_.Toggle(WIN_MAP);
    const int nameKey = bindings_.Key(KEY_N);
    if (!IsKeyPressed(nameKey) || !desk_.IsOpen(WIN_MAP) ||
        !desk_.Layout().Shown(desk_.Layout().Find(WIN_MAP)))
        return;
    const auto id = MapSelection();
    if (!NamingRefusal(id).empty())
        return;
    BeginNaming(id);
    // Drop just the printable shortcut. A function key produces no character,
    // and the player may already have typed the first letter of the name.
    if ((nameKey >= KEY_SPACE && nameKey <= KEY_Z) || nameKey == KEY_KP_ADD)
        (void)GetCharPressed();
}

void Game::ToggleMapFavorite(const std::string& system)
{
    navigation_.ToggleFavorite(system);
    SaveNavigation();
}

// A star's menu (#432), the same popup as the world's: what can be done about that system.
void Game::OpenMapMenu(const std::string& system, Vector2 at)
{
    std::vector<ContextMenu::Item> items;
    if (system != snapshot_.systemId)
    {
        if (navigation_.Destination() != system)
            items.push_back({ navigation_.Active() ? "Reroute here" : "Plot route",
                              [this, system] { PlotMapRoute(system); } });
        items.push_back({ "Travel", [this, system] { StartMapRoute(system); } });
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
                      [this, system] { ToggleMapFavorite(system); } });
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
    const bool here = id == snapshot_.systemId;
    const bool destination = id == navigation_.Destination();
    L.Subject(si->name, here ? "Current system" : destination ? "Destination" : "Selected system");
    if (!si->charted || si->drifted)
        L.Text(si->drifted ? "Region out of reach" : "Uncharted",
               TextStyle::Body().Tint(t.colors.dim));
    else
        for (const auto& g : galaxyState_.systems)
            if (g.id == id)
            {
                L.Row(Box().GrowX().Gap(t.metrics.padding),
                      [&]
                      {
                          L.Text(TextFormat("Security %.1f", g.security),
                                 TextStyle::Body().Tint(SecurityColor(g.security)).Wrap());
                          L.Text(TextFormat("Pirates %d", g.pirates), TextStyle::Body().Wrap());
                      });
                break;
            }
    if (!si->designation.empty())
        L.Text(si->designation, TextStyle::Small().Tint(t.colors.dim).Wrap());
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
    if (!here && !destination)
        L.Row(Box().GrowX().Gap(t.metrics.rowGap),
              [&]
              {
                  const bool waypoint = !navigation_.Destination().empty();
                  if (L.Button("plot/" + id, navigation_.Active() ? "Reroute here" : "Plot route",
                               Ui::ButtonRole::Primary, true, Ui::Icon::Map))
                      PlotMapRoute(id);
                  if (waypoint && L.Button("via/" + id, "Add waypoint", Ui::ButtonRole::Normal,
                                           true, Ui::Icon::Gate))
                      AddMapWaypoint(id);
              });
    L.Row(Box().GrowX().Gap(t.metrics.rowGap),
          [&]
          {
              const bool saved = navigation_.Favorite(id);
              if (L.Button("save/" + id, saved ? "Unsave" : "Favourite",
                           saved ? Ui::ButtonRole::Selected : Ui::ButtonRole::Normal, true,
                           Ui::Icon::Pin))
                  ToggleMapFavorite(id);
              if (L.Button("nameSystem/" + id, "Name  [" + bindings_.Label(KEY_N) + "]", false,
                           why.empty()))
                  BeginNaming(id);
          });
    if (!why.empty())
        L.Text("Can't name it: " + why, TextStyle::Small().Tint(t.colors.dim).Wrap());
}

void Game::DrawMapRoute(Ui::Layout& L, bool compact)
{
    using Ui::Box;
    using Ui::TextStyle;
    const auto& t = Ui::CurrentTheme();
    const auto  note = TextStyle::Small().Tint(t.colors.dim).Wrap();
    int         pref = (int)navigation_.Preference();
    if (L.Tabs("routePref", compact ? SMALL_ROUTE_TABS : ROUTE_TABS, pref))
    {
        std::string why;
        const bool  active = navigation_.Active();
        if (navigation_.SetPreference(universe_, snapshot_.systemId, (Route::Preference)pref,
                                      NavigationMass(), snapshot_.time, why))
            MapRouteChanged(active);
        else
            mapNotice_ = "No route: " + why;
    }
    const auto& dest = navigation_.Destination();
    if (dest.empty())
    {
        L.Text("Plan a trip", TextStyle::Title());
        L.Text("Select a star and plot a route through known gates. Travel starts the autopilot.",
               TextStyle::Body().Wrap());
        L.Text("Right-click a star for direct travel and more actions.", note);
        return;
    }
    const auto&  path = navigation_.Path();
    const size_t at = navigation_.Reached();
    const size_t left = path.size() > at + 1 ? path.size() - 1 - at : 0;
    const bool   blocked = navigation_.State() == Navigation::Status::Blocked;
    L.Text("Route to " + MapSystemName(dest), TextStyle::Title().Wrap());
    L.Row(Box().GrowX().Gap(t.metrics.rowGap),
          [&]
          {
              L.Text(navigation_.Label(),
                     TextStyle::Body().Tint(blocked ? t.colors.warn : t.colors.accent).Wrap());
              L.Spacer();
              if (!blocked)
                  L.Text(std::to_string(left) + (left == 1 ? " jump left" : " jumps left"),
                         TextStyle::Body().Wrap());
          });
    if (!navigation_.Detail().empty())
        L.Text(navigation_.Detail(), note);
    L.Row(Box().GrowX().Gap(t.metrics.rowGap),
          [&]
          {
              if (navigation_.Active())
              {
                  if (L.Button("stopRoute", "Stop", Ui::ButtonRole::Normal, true, Ui::Icon::Stop))
                      StopMapRoute();
              }
              else
              {
                  const char* travel = mode_ == GameMode::Docked ? "Undock and travel"
                                       : navigation_.State() == Navigation::Status::Paused
                                           ? "Resume"
                                           : "Travel";
                  if (L.Button("startRoute/" + dest, travel, Ui::ButtonRole::Primary,
                               left > 0 || blocked, Ui::Icon::Flight))
                      StartMapRoute();
              }
              if (L.Button("clearRoute/" + dest, "Clear", Ui::ButtonRole::Normal, true,
                           Ui::Icon::Close))
              {
                  if (navigation_.Active())
                      StopMapRoute();
                  navigation_.Clear();
                  if (navigationWritable_)
                      mapNotice_.clear();
                  SaveNavigation();
              }
          });
    if (dest.empty())
        return;
    if (!navigation_.Waypoints().empty())
    {
        L.Text("WAYPOINTS", TextStyle::Label());
        const std::vector<std::string> waypoints = navigation_.Waypoints();
        for (size_t i = 0; i < waypoints.size(); ++i)
            L.Row(Box().GrowX().Gap(t.metrics.rowGap).Align(Ui::Align::Start, Ui::Align::Center),
                  [&]
                  {
                      L.Column(Box().GrowX(),
                               [&]
                               {
                                   L.Text(std::to_string(i + 1) + ".  " +
                                              MapSystemName(waypoints[i]),
                                          TextStyle::Body().Wrap());
                               });
                      if (L.Button("dropWaypoint/" + std::to_string(i) + "/" + waypoints[i],
                                   "Remove"))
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

    if (navigation_.State() == Navigation::Status::Blocked)
        return;
    for (size_t i = 0; i < path.size(); ++i)
    {
        const auto        reached = navigation_.Reached();
        const std::string mark = i < reached        ? "Passed  "
                                 : i == reached     ? "Here  "
                                 : i == reached + 1 ? "Next  "
                                                    : std::to_string(i - reached) + ".  ";
        L.Text(mark + MapSystemName(path[i]), TextStyle::Body()
                                                  .Tint(i == reached  ? t.colors.accent
                                                        : i < reached ? t.colors.dim
                                                                      : t.colors.text)
                                                  .Wrap());
    }
}

// One scroll per tab. A long itinerary or a wrapped name must never hide the controls.
void Game::DrawMapSidebar(Ui::Layout& L, bool compact)
{
    using Ui::Box;
    using Ui::TextStyle;
    const auto& t = Ui::CurrentTheme();
    const auto  note = TextStyle::Small().Wrap();
    L.Tabs("mapTabs", compact ? SMALL_MAP_TABS : MAP_TABS, mapTab_);
    if (revealMapSelection_)
    {
        L.ScrollToStart("mapBody", mapTab_);
        revealMapSelection_ = false;
    }
    L.Scroll(
        Box().Grow().Id("mapBody", mapTab_).Gap(t.metrics.gap),
        [&]
        {
            DrawMapSystemInfo(L);
            if (!mapNotice_.empty())
                L.Text(mapNotice_, TextStyle::Small().Tint(t.colors.warn).Wrap());
            L.Divider();
            if (mapTab_ == 0)
                DrawMapRoute(L, compact);
            else if (mapTab_ == 1)
            {
                const auto& favourites = navigation_.Favorites();
                if (favourites.empty())
                    L.Text("Select a star and choose Favourite to save it here.",
                           TextStyle::Body().Wrap());
                for (const auto& id : favourites)
                    L.Row(Box()
                              .GrowX()
                              .Gap(t.metrics.rowGap)
                              .Align(Ui::Align::Start, Ui::Align::Center),
                          [&]
                          {
                              L.Column(Box().GrowX(), [&]
                                       { L.Text(MapSystemName(id), TextStyle::Body().Wrap()); });
                              if (L.Button("showFav/" + id, "Show"))
                                  FocusMapSystem(id);
                              if (L.Button("plotFav/" + id,
                                           navigation_.Active() ? "Reroute" : "Plot", false,
                                           id != snapshot_.systemId &&
                                               id != navigation_.Destination()))
                                  PlotMapRoute(id);
                          });
            }
            else if (mapTab_ == 3)
                DrawMapCharts(L);
            else
            {
                L.Text("Reading the map", TextStyle::Title());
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

                L.Divider();
                const std::vector<std::string>& news = galaxyState_.events;
                L.Text("GALACTIC NEWS", TextStyle::Label());
                if (news.empty())
                    L.Text("Nothing has changed hands yet.",
                           TextStyle::Small().Tint(t.colors.dim).Wrap());
                for (size_t i = news.size(); i-- > 0;)
                    L.Text(news[i], TextStyle::Small().Wrap());
            }
        });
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
    for (size_t i = 0; i < offers.size(); ++i)
    {
        const Proto::GalaxySystemStat& g = *offers[i];
        L.Row(Box().GrowX().Gap(t.metrics.rowGap).Align(Ui::Align::Start, Ui::Align::Center),
              [&]
              {
                  L.Column(Box().GrowX(),
                           [&]
                           {
                               L.Text(MapSystemName(g.id), TextStyle::Body().Wrap());
                               L.Text(g.chartWhat, note);
                           });
                  if (L.Button("showChart/" + g.id, "Show"))
                      FocusMapSystem(g.id);
                  if (L.Button("sellChart/" + g.id + "/" + std::to_string(g.chartPrice),
                               TextFormat("%d cr", g.chartPrice)))
                      SellChart(g.id);
              });
    }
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
    const auto& metrics = t.metrics;
    const float room = (screenWidth_ - MenuBarW()) / L.ScaleFactor();
    const bool  compact = room < 650.0f;
    const float margin = metrics.padding * (compact ? 1.0f : 2.0f);
    const float tabs =
        std::max(L.TabsWidth(compact ? SMALL_MAP_TABS : MAP_TABS),
                 L.TabsWidth(compact ? SMALL_ROUTE_TABS : ROUTE_TABS) + L.ScrollGutter());
    const float sidebar = std::max(compact ? 0.0f : std::max(320.0f, metrics.sidePanel),
                                   tabs + 2 * L.U(metrics.padding) / L.ScaleFactor());
    const bool  single = room - sidebar - 3 * margin < 240.0f;
    bool        graph = true;
    const bool  station = mode_ == GameMode::Docked;
    const bool  sensors = desk_.IsOpen(WIN_SENSOR) && !station;
    bool        back = false;
    L.Column(
        Box().Grow().Pad(margin).Gap(metrics.gap),
        [&]
        {
            L.Row(Box().GrowX().Gap(metrics.padding).Align(Ui::Align::Start, Ui::Align::Center),
                  [&]
                  {
                      if (single)
                      {
                          if (L.Button("details", mapDetails_ ? "Map" : "Details"))
                              mapDetails_ = !mapDetails_;
                      }
                      else
                          L.Text(compact ? "Map" : "Galaxy map", TextStyle::Title());
                      if (room >= 820.0f)
                          L.Text("Drag to pan   /   Wheel to zoom",
                                 TextStyle::Small().Tint(t.colors.dim));
                      if (!single)
                          L.Spacer();
                      L.Column(Box().Width(Size::Fixed(compact ? 94 : 144)),
                               [&]
                               {
                                   if (L.Button("locate", compact ? "Locate" : "Locate ship",
                                                Ui::ButtonRole::Normal,
                                                CurrentSystemInfo() != nullptr, Ui::Icon::Target))
                                       FocusMapSystem(snapshot_.systemId);
                               });
                      L.Column(Box().Width(Size::Fixed(compact ? 108 : 184)),
                               [&]
                               {
                                   const std::string label = compact   ? "Back"
                                                             : station ? "Back to station"
                                                             : sensors ? "Back to sensors"
                                                                       : "Back to flight";
                                   back = L.Button("back",
                                                   label + "  [" + bindings_.Label(KEY_G) + "]",
                                                   Ui::ButtonRole::Normal, true,
                                                   station   ? Ui::Icon::Station
                                                   : sensors ? Ui::Icon::Sensor
                                                             : Ui::Icon::Flight);
                               });
                  });
            L.Row(Box().Grow().Gap(margin),
                  [&]
                  {
                      graph = !single || !mapDetails_;
                      if (graph)
                          L.Row(Box().Id("graph").Grow(), [] {});
                      if (single && graph)
                          return;
                      L.Column(Box()
                                   .Width(single ? Size::Grow() : Size::Fixed(sidebar))
                                   .Height(Size::Grow())
                                   .Pad(metrics.padding)
                                   .Gap(metrics.gap)
                                   .Panel(t.colors.border),
                               [&] { DrawMapSidebar(L, compact); });
                  });
        });
    L.End();
    L.Draw();
    if (back)
        desk_.SetOpen(WIN_MAP, false);
    if (!graph)
        return;
    const Rectangle area = L.BoxOf("graph");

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
    float       spanX = fmaxf(1.0f, maxX - minX), spanY = fmaxf(1.0f, maxY - minY);
    const float pad = fminf(u(80.0f), 0.2f * fminf(area.width, area.height));
    float       baseScale = fminf((area.width - 2 * pad) / spanX, (area.height - 2 * pad) / spanY);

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
                const float roomX = fmaxf(area.width - u(260.0f), area.width * 0.65f);
                const float roomY = fmaxf(area.height - u(120.0f), area.height * 0.65f);
                const float reachX = nx1 - nx0, reachY = ny1 - ny0;
                if (reachX + reachY > 0.0f && roomX > 0.0f && roomY > 0.0f && baseScale > 0.0f)
                {
                    const float fit = fminf(reachX > 0.0f ? roomX / reachX : 1e9f,
                                            reachY > 0.0f ? roomY / reachY : 1e9f);
                    galaxyZoom_ = Clamp(fit / baseScale, 1.0f, MAX_ZOOM);
                }
            }
        // The galaxy index can arrive before the first snapshot on login.
        galaxyInit_ = CurrentSystemInfo() != nullptr;
    }

    // A held button can keep capture even after another screen covers the map.
    const Vector2 m = GetMousePosition();
    const auto&   desk = desk_.Layout();
    const bool    over = Ui::MouseOver(area) && desk.HitTest(m) == desk.Owner();
    const float   wheel = over ? Ui::MouseWheel() : 0.0f;
    if (wheel != 0.0f)
    {
        galaxyZoom_ = Clamp(galaxyZoom_ * (1.0f + wheel * 0.12f), 0.3f, MAX_ZOOM);
        galaxyFitSize_ = { 0.0f, 0.0f };
    }

    const float   scale = baseScale * galaxyZoom_;
    const Vector2 c{ area.x + area.width / 2.0f, area.y + area.height / 2.0f };
    auto          toScreen = [&](Vector2 mp) -> Vector2
    { return { c.x + (mp.x - galaxyCenter_.x) * scale, c.y + (mp.y - galaxyCenter_.y) * scale }; };

    // Right-click opens the menu immediately. A left press can still become a pan.
    std::string clickedSystem;
    const bool  menu = over && Ui::MousePressed(MOUSE_BUTTON_RIGHT);
    if (menu || (over && Ui::MousePressed(MOUSE_BUTTON_LEFT)))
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
        if (menu)
        {
            galaxyPan_.Cancel();
            if (!picked.empty())
            {
                SelectMapSystem(picked);
                clickedSystem = picked;
            }
        }
        else
            galaxyPan_.Press(frameIndex_, m, picked);
    }
    else if (wheel != 0.0f || resized)
        galaxyPan_.Cancel();
    else
    {
        const auto step = galaxyPan_.Update(frameIndex_, m, over, Ui::MouseDown(MOUSE_BUTTON_LEFT),
                                            u(Ui::Drag::THRESHOLD));
        if (!step.clicked.empty())
        {
            SelectMapSystem(step.clicked);
            mapDetails_ = true;
        }
        if (step.pan.x != 0.0f || step.pan.y != 0.0f)
        {
            galaxyFitSize_ = { 0.0f, 0.0f };
            galaxyCenter_.x -= step.pan.x / scale;
            galaxyCenter_.y -= step.pan.y / scale;
        }
    }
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

    // Which system the player is in, according to the server. The client has no
    // simulation of its own to ask (#3).
    const auto& activeSys = snapshot_.systemId;
    const auto  selected = MapSelection();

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
        return s->id == selected ||
                       (over && CheckCollisionPointCircle(m, toScreen(s->mapPos), u(12.0f)))
                   ? 1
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
    // Reserve the outer ring too. Otherwise it runs through the first letter of a stop.
    const auto& stops = navigation_.Waypoints();
    const auto  waypoint = [&](const std::string& id)
    { return std::find(stops.begin(), stops.end(), id) != stops.end(); };
    const auto radius = [&](const std::string& id)
    {
        if (id == navigation_.Destination() || waypoint(id))
            return u(19.0f);
        return u(id == activeSys ? 16.0f : id == selected ? 13.0f : 11.0f);
    };
    for (const auto& s : systems)
    {
        const Vector2 q = toScreen(s.mapPos);
        const float   r = radius(s.id);
        claimed.push_back({ q.x - r, q.y - r, 2.0f * r, 2.0f * r });
        if (waypoint(s.id))
            claimed.push_back({ q.x - u(6.0f), q.y - r - line, u(18.0f), line });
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

    // The hovered star's full block, drawn last next to the cursor (#671).
    struct TipLine
    {
        std::string text;
        Color       colour;
    };
    std::vector<TipLine> tip;

    // System nodes.
    for (const WorldLoader::SystemInfo* sp : order)
    {
        const WorldLoader::SystemInfo& s = *sp;
        Vector2                        p = toScreen(s.mapPos);
        bool                           cur = (s.id == activeSys);
        const bool hovered = over && tip.empty() && CheckCollisionPointCircle(m, p, u(12.0f));
        // Every star has its name and, where it fits, one short line (#671); the full block is
        // a tooltip for the one under the cursor, and the sidebar says the rest of a selection.
        bool named = false;
        bool showShort = false;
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
        // The hovered star's block (#671): all there is to say, set out when the loop is done.
        if (hovered)
        {
            const Color secCol = SecurityColor(security);
            tip.push_back({ s.name + (s.designation.empty() ? "" : "  " + s.designation),
                            cur ? Ui::ACCENT : Ui::TEXT });
            if (!s.charted)
                tip.push_back({ "uncharted", Ui::TEXT_DIM });
            else
            {
                if (haveStats)
                {
                    tip.push_back({ TextFormat("sec %.1f  pir %d  econ %.0f%%", security, pirates,
                                               prosperity * 100.0f),
                                    secCol });
                    tip.push_back(
                        { held != nullptr
                              ? std::string(
                                    TextFormat("held by %s [%s]  tax %.1f%%",
                                               held->holderName.c_str(), held->holderTicker.c_str(),
                                               held->FeeOr((float)Goods::Rules().fee) * 100.0f)) +
                                    (front ? "  front open" : "")
                              : FactionName(controller) + (front ? "  front open" : ""),
                          held != nullptr
                              ? (held->holder == corpView_.id ? t.standing.friendly : Ui::TEXT)
                              : FactionColor(controller) });
                }
                int        termsKind = 0;
                const auto terms = buildTerms(s.id, termsKind);
                const auto fits = fitsOf(s.id);
                tip.push_back({ terms, termsKind == 1   ? t.standing.friendly
                                       : termsKind == 2 ? Ui::TEXT_DIM
                                                        : Ui::TEXT });
                if (!fits.empty())
                    tip.push_back({ fits.substr(2), Ui::TEXT_DIM });
                tip.push_back({ Obs::DescribeObserved(s, snapshot_.time),
                                s.observedLive ? Ui::TEXT : Fade(Ui::TEXT_DIM, 0.75f) });
                std::string charts = Obs::ChartsOf(s);
                if (s.drifted)
                    charts += (charts.empty() ? "" : ", ") + Obs::DriftOf(s);
                const char* whose = s.knownBy == "own"    ? "  -- your charts only"
                                    : s.knownBy == "corp" ? "  -- your corporation's charts"
                                                          : "";
                if (!charts.empty())
                    tip.push_back({ charts + whose, s.drifted ? t.colors.warn : Ui::TEXT_DIM });
                if (cur)
                    tip.push_back({ "you are here", Ui::ACCENT });
            }
        }
        // Where its label goes (#427, #671): to the right of the node, then the left, each
        // first with the short line and then the name alone, then above and below. The short
        // line is dropped before the name is; a label is skipped only where nothing fits.
        const float gapX = radius(s.id) + u(3.0f);
        float       lx = p.x + gapX;
        float       nameY = p.y - (float)namePx * 0.5f;
        auto        lineY = [&](int i)
        { return (int)(nameY + (float)namePx + u(2.0f) + (float)(i - 1) * line); };
        const std::string shortText =
            s.charted && haveStats ? std::string(cur ? "you are here \xC2\xB7 " : "") +
                                         TextFormat("sec %.1f \xC2\xB7 pir %d", security, pirates)
                                   : std::string();
        {
            float nameW = (float)Ui::TextWidth(s.name.c_str(), namePx);
            if (!s.designation.empty())
                nameW += u(8.0f) + (float)Ui::TextWidth(s.designation.c_str(), notePx);
            const float shortW = fmaxf(
                nameW, shortText.empty() ? 0.0f : (float)Ui::TextWidth(shortText.c_str(), notePx));
            const float nameH = (float)namePx + u(2.0f);
            const float twoH = nameH + line;
            const auto  ok = [&](Rectangle r)
            {
                return unclaimed(r) && r.x >= area.x && r.x + r.width <= area.x + area.width &&
                       r.y >= area.y && r.y + r.height <= area.y + area.height;
            };
            struct Place
            {
                Rectangle box;
                bool      shortLine;
            };
            std::vector<Place> places;
            if (!shortText.empty())
            {
                places.push_back({ { p.x + gapX, nameY, shortW, twoH }, true });
                places.push_back({ { p.x - gapX - shortW, nameY, shortW, twoH }, true });
            }
            places.push_back({ { p.x + gapX, nameY, nameW, nameH }, false });
            places.push_back({ { p.x - gapX - nameW, nameY, nameW, nameH }, false });
            places.push_back({ { p.x - nameW * 0.5f, p.y - gapX - nameH, nameW, nameH }, false });
            places.push_back({ { p.x - nameW * 0.5f, p.y + gapX, nameW, nameH }, false });
            for (const Place& pl : places)
                if (ok(pl.box))
                {
                    named = true;
                    showShort = pl.shortLine;
                    lx = pl.box.x;
                    nameY = pl.box.y;
                    claimed.push_back(pl.box);
                    break;
                }
        }
        if (s.id == selected)
            DrawCircleLines((int)p.x, (int)p.y, u(13.0f), Fade(Ui::TEXT, 0.8f));
        // Uncharted (#144): a gate from somewhere known leads there, and that is all anyone
        // knows -- an empty ring and a designation, no numbers.
        if (!s.charted)
        {
            DrawCircleLines((int)p.x, (int)p.y, u(7.0f), Ui::TEXT_DIM);
            if (named)
                Ui::Text(s.name.c_str(), (int)lx, (int)nameY, namePx, Ui::TEXT_DIM);
            continue;
        }
        // A drifted region's (#431 slice 15): kept on the charts, faint, no way there.
        DrawCircleV(p, u(cur ? 10.0f : 7.0f),
                    cur         ? Ui::ACCENT
                    : s.drifted ? Fade(Ui::TEXT_DIM, 0.35f)
                                : Ui::TEXT_DIM);
        if (cur)
            DrawCircleLines((int)p.x, (int)p.y, u(16.0f), Fade(Ui::ACCENT, 0.6f));
        if (named)
        {
            Ui::Text(s.name.c_str(), (int)lx, (int)nameY, namePx, cur ? Ui::ACCENT : Ui::TEXT);
            if (cur)  // bolder: the star you are at
                Ui::Text(s.name.c_str(), (int)lx + 1, (int)nameY, namePx, Ui::ACCENT);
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
        if (haveStats)
        {
            // The controller as the ring's colour, and one short line under the name.
            DrawCircleLines((int)p.x, (int)p.y, ring, Fade(FactionColor(controller), 0.7f));
            if (showShort)
                Ui::Text(shortText.c_str(), (int)lx, lineY(1), notePx, SecurityColor(security));
        }
    }

    // The hovered star's block, last, over everything and inside the map (#671).
    if (!tip.empty())
    {
        float       w = 0.0f;
        const float pad = u(6.0f);
        auto        width = [notePx](std::string_view text)
        { return (float)Ui::TextWidth(std::string(text).c_str(), notePx); };
        for (TipLine& l : tip)
        {
            l.text = Ui::Ellipsize(l.text, area.width - 2 * pad, width);
            w = fmaxf(w, width(l.text));
        }
        w += 2.0f * pad;
        const float h = (float)tip.size() * line + 2.0f * pad;
        float       x = m.x + u(18.0f);
        float       y = m.y + u(14.0f);
        if (x + w > area.x + area.width)
            x = m.x - u(18.0f) - w;
        if (y + h > area.y + area.height)
            y = m.y - u(14.0f) - h;
        x = fmaxf(area.x, fminf(x, area.x + area.width - w));
        y = fmaxf(area.y, fminf(y, area.y + area.height - h));
        Ui::DrawPopup({ x, y, w, h }, Fade(Ui::PANEL_BG, 0.96f), Fade(Ui::ACCENT, 0.5f));
        for (size_t i = 0; i < tip.size(); ++i)
            Ui::Text(tip[i].text.c_str(), (int)(x + pad), (int)(y + pad + (float)i * line), notePx,
                     tip[i].colour);
    }

    EndScissorMode();

    if (!clickedSystem.empty())
        OpenMapMenu(clickedSystem, m);
}
