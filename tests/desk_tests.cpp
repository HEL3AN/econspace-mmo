#include <doctest/doctest.h>

#include "temp_dir.h"
#include "ui/Desk.h"
#include "ui/DeskLayout.h"
#include "ui/Drag.h"
#include "ui/Input.h"
#include "ui/Window.h"

#include <nlohmann/json.hpp>
#include <fstream>
#include <string>

// The window manager's rules (#297): which window is in front, who owns the mouse, what Esc
// closes, and where windows are found again after a restart. All of it is DeskLayout, which
// draws nothing, so it is held here; there is no GPU on a CI runner.

using Ui::Anchor;
using Ui::DeskLayout;
using Ui::EscRule;
using Ui::Layer;
using Ui::WindowSpec;

namespace
{
WindowSpec Panel(const char* id, Anchor anchor, Rectangle place)
{
    WindowSpec s;
    s.id = id;
    s.layer = Layer::Panels;
    s.anchor = anchor;
    s.place = place;
    s.persist = true;
    return s;
}

WindowSpec Flight()
{
    WindowSpec s = Panel("flight", Anchor::Bottom, { 0, 8, 740, 174 });
    s.context = "space";
    s.resizable = true;
    s.minSize = { 240, 160 };
    s.fitBottom = true;
    s.instrument = true;
    return s;
}

WindowSpec OverviewPanel()
{
    WindowSpec s = Panel("overview", Anchor::TopRight, { 26, 2, 245, 194 });
    s.context = "space";
    s.resizable = true;
    s.minSize = { 245, 160 };
    s.expandedSize = { 360, 350 };
    return s;
}

WindowSpec TargetPanel()
{
    WindowSpec s = Panel("target", Anchor::TopRight, { 26, 210, 366, 384 });
    s.context = "space";
    s.resizable = true;
    s.minSize = { 240, 160 };
    return s;
}

WindowSpec ScannerPanel()
{
    WindowSpec s = Panel("scanner", Anchor::TopLeft, { 26, 166, 240, 216 });
    s.context = "space";
    s.resizable = true;
    s.minSize = { 240, 180 };
    return s;
}

WindowSpec RadarPanel()
{
    WindowSpec s = Panel("radar", Anchor::TopLeft, { 26, 390, 240, 288 });
    s.context = "space";
    s.resizable = true;
    s.minSize = { 180, 180 };
    return s;
}

WindowSpec CargoPanel()
{
    WindowSpec s = Panel("inventory", Anchor::TopLeft, { 26, 166, 470, 406 });
    s.resizable = true;
    s.minSize = { 300, 220 };
    s.offsetContext = "docked";
    s.contextOffset = { 872, 96 };
    return s;
}

WindowSpec Surface(const char* id, Layer layer, EscRule esc = EscRule::Close)
{
    WindowSpec s;
    s.id = id;
    s.layer = layer;
    s.esc = esc;
    return s;
}

// The game's desk at 1280 x 720, as Game::SetupWindows builds it.
struct GameDesk
{
    DeskLayout d;
    int        status, target, overview, radar, map, sensor, station, bar, context, look;

    GameDesk()
    {
        status = d.Add(Panel("status", Anchor::TopLeft, { 56, 16, 264, 312 }), true);
        target = d.Add(Panel("target", Anchor::TopRight, { 16, 16, 264, 196 }), false);
        overview = d.Add(Panel("overview", Anchor::TopRight, { 16, 224, 264, 400 }), true);
        radar = d.Add(Panel("radar", Anchor::TopLeft, { 56, 344, 264, 288 }), false);
        map = d.Add(Surface("map", Layer::Screen), false);
        sensor = d.Add(Surface("sensor", Layer::Screen), false);
        station = d.Add(Surface("station", Layer::Screen, EscRule::Block), false);
        bar = d.Add(Surface("menubar", Layer::Modal, EscRule::Ignore), true);
        context = d.Add(Surface("context", Layer::Popup), false);
        look = d.Add(Surface("look", Layer::Overlay), false);
        d.SetRect(map, { 0, 0, 1280, 720 });
        d.SetRect(sensor, { 46, 0, 1234, 720 });
        d.SetRect(station, { 0, 0, 1280, 720 });
        d.SetRect(bar, { 0, 0, 46, 720 });
        d.SetRect(context, { 600, 300, 172, 104 });
        d.SetRect(look, { 944, 60, 320, 400 });
    }
};

bool Equal(Rectangle a, Rectangle b)
{
    return a.x == doctest::Approx(b.x) && a.y == doctest::Approx(b.y) &&
           a.width == doctest::Approx(b.width) && a.height == doctest::Approx(b.height);
}
}  // namespace

TEST_CASE("Desk: a window is placed from its anchor, and keeps to it at another size")
{
    GameDesk g;
    // The places the windows have always had at 1280 x 720.
    CHECK(Equal(g.d.Rect(g.status), { 56, 16, 264, 312 }));
    CHECK(Equal(g.d.Rect(g.target), { 1000, 16, 264, 196 }));
    CHECK(Equal(g.d.Rect(g.overview), { 1000, 224, 264, 400 }));

    g.d.SetScreen(1920, 1080);
    CHECK(Equal(g.d.Rect(g.status), { 56, 16, 264, 312 }));       // left stays left
    CHECK(Equal(g.d.Rect(g.overview), { 1640, 224, 264, 400 }));  // right stays right
}

TEST_CASE("Desk: z-order is by layer first, then by what was raised last")
{
    DeskLayout d;
    const int  a = d.Add(Panel("a", Anchor::TopLeft, { 0, 0, 100, 100 }), true);
    const int  b = d.Add(Panel("b", Anchor::TopLeft, { 50, 50, 100, 100 }), true);
    const int  pop = d.Add(Surface("pop", Layer::Popup), true);
    d.SetRect(pop, { 0, 0, 10, 10 });
    CHECK(d.Add(Panel("a", Anchor::TopLeft, { 0, 0, 1, 1 }), true) == DeskLayout::NONE);

    CHECK(d.Order() == std::vector<int>{ a, b, pop });
    d.Raise(a);
    CHECK(d.Order() == std::vector<int>{ b, a, pop });  // a window never rises above a popup
}

TEST_CASE("Desk: the mouse belongs to the window in front, and nothing behind it")
{
    DeskLayout d;
    const int  back = d.Add(Panel("back", Anchor::TopLeft, { 0, 0, 200, 200 }), true);
    const int  front = d.Add(Panel("front", Anchor::TopLeft, { 100, 100, 200, 200 }), true);

    // Where they overlap, only the front one is under the cursor -- the overview's rows
    // under another window used to take the click as well.
    CHECK(d.UpdateOwner({ 150, 150 }, false) == front);
    CHECK(d.UpdateOwner({ 50, 50 }, false) == back);
    CHECK(d.UpdateOwner({ 500, 500 }, false) == DeskLayout::NONE);  // the world

    d.Raise(back);
    CHECK(d.UpdateOwner({ 150, 150 }, false) == back);

    d.SetOpen(back, false);
    CHECK(d.UpdateOwner({ 150, 150 }, false) == front);  // a closed window is not there
}

TEST_CASE("Desk: a screen covers the windows, and the menu bar is above the screen")
{
    GameDesk g;
    CHECK(g.d.UpdateOwner({ 1100, 300 }, false) == g.overview);
    g.d.SetOpen(g.map, true);
    CHECK(g.d.UpdateOwner({ 1100, 300 }, false) == g.map);
    CHECK(g.d.UpdateOwner({ 20, 100 }, false) == g.bar);
    g.d.SetOpen(g.context, true);
    CHECK(g.d.UpdateOwner({ 650, 320 }, false) == g.context);
}

TEST_CASE("Desk: a press keeps the mouse until every button is up")
{
    DeskLayout d;
    const int  a = d.Add(Panel("a", Anchor::TopLeft, { 0, 0, 100, 100 }), true);
    const int  b = d.Add(Panel("b", Anchor::TopLeft, { 200, 0, 100, 100 }), true);

    CHECK(d.UpdateOwner({ 50, 50 }, true) == a);    // pressed in a
    CHECK(d.UpdateOwner({ 250, 50 }, true) == a);   // dragged over b: still a's
    CHECK(d.UpdateOwner({ 250, 50 }, false) == b);  // released

    // The world's drag (a pan) is the world's over a window too.
    CHECK(d.UpdateOwner({ 500, 500 }, true) == DeskLayout::NONE);
    CHECK(d.UpdateOwner({ 50, 50 }, true) == DeskLayout::NONE);
    CHECK(d.UpdateOwner({ 50, 50 }, false) == a);

    // An owner that goes away while held lets go.
    CHECK(d.UpdateOwner({ 50, 50 }, true) == a);
    d.SetOpen(a, false);
    CHECK(d.UpdateOwner({ 250, 50 }, true) == b);
}

TEST_CASE("Desk: Esc closes from the top layer down, and a station stops it")
{
    GameDesk g;
    g.d.SetOpen(g.target, true);
    g.d.SetOpen(g.map, true);
    g.d.SetOpen(g.context, true);
    g.d.SetOpen(g.look, true);

    CHECK(g.d.Escape() == g.look);      // F10's panel
    CHECK(g.d.Escape() == g.context);   // a popup
    CHECK(g.d.Escape() == g.map);       // the screen; the menu bar is passed over
    CHECK(g.d.Escape() == g.overview);  // the window in front: the last registered
    g.d.Raise(g.status);
    CHECK(g.d.Escape() == g.status);  // ...or the last raised
    CHECK(g.d.Escape() == g.target);
    CHECK(g.d.Escape() == DeskLayout::NONE);
    CHECK(g.d.IsOpen(g.bar));  // never closed by Esc

    // Docked: Esc reaches the station screen and stops there, and the windows behind it
    // stay open. Leaving a station is an order to the server.
    GameDesk h;
    h.d.SetOpen(h.station, true);
    CHECK(h.d.Escape() == DeskLayout::NONE);
    CHECK(h.d.IsOpen(h.overview));
    CHECK(h.d.IsOpen(h.station));
    h.d.SetOpen(h.look, true);
    CHECK(h.d.Escape() == h.look);  // above the station, F10's panel still closes
}

TEST_CASE("Desk: Esc can cancel a pinned review without bypassing higher layers (#714)")
{
    GameDesk g;
    g.d.SetPinned(g.overview, true);
    CHECK(g.d.EscapeTarget(g.overview) == g.overview);
    CHECK(g.d.IsOpen(g.overview));
    CHECK(g.d.EscapeTarget() == g.status);
    g.d.SetOpen(g.station, true);
    CHECK(g.d.EscapeTarget(g.overview) == DeskLayout::NONE);
    g.d.SetOpen(g.look, true);
    CHECK(g.d.EscapeTarget(g.overview) == g.look);
    CHECK(g.d.Escape() == g.look);
    CHECK(g.d.Pinned(g.overview));
    CHECK(g.d.IsOpen(g.overview));
}

TEST_CASE("Desk: the game menu is last to open and first to close (#432)")
{
    GameDesk  g;
    const int menu = g.d.Add(Surface("session", Layer::Session, EscRule::Fallback), false);
    g.d.SetRect(menu, { 0, 0, 1280, 720 });
    g.d.SetPinned(g.overview, true);
    g.d.SetOpen(g.station, true);
    CHECK(g.d.Escape() == DeskLayout::NONE);  // Block still stops the search
    g.d.SetOpen(g.station, false);
    g.d.SetOpen(g.context, true);
    CHECK(g.d.Escape() == g.context);
    CHECK(g.d.Escape() == g.status);
    CHECK_FALSE(g.d.IsOpen(menu));

    const Vector2 world{ 600, 340 };
    CHECK(g.d.UpdateOwner(world, true) == DeskLayout::NONE);
    CHECK(g.d.Escape() == menu);
    CHECK(g.d.IsOpen(menu));
    CHECK(g.d.Owner() == menu);  // takes the very frame of Esc
    CHECK(g.d.UpdateOwner(world, true) == menu);

    // A report arriving over the HUD must wait for the pilot to resume.
    g.d.SetOpen(g.look, true);
    g.d.Raise(g.look);
    CHECK(g.d.UpdateOwner({ 1100, 110 }, false) == menu);
    CHECK(g.d.Escape() == menu);
    CHECK_FALSE(g.d.IsOpen(menu));
    CHECK(g.d.IsOpen(g.overview));
    CHECK(g.d.Escape() == g.look);
}

TEST_CASE("Desk: text and cargo take Esc before the game menu (#432)")
{
    Ui::Desk          desk;
    Ui::Desk::Surface menu;
    int               closed = 0;
    menu.onClose = [&]() { ++closed; };
    desk.AddSurface(Surface("session", Layer::Session, EscRule::Fallback), false, menu);
    desk.KeyboardFocus().Take("chat", "line");
    CHECK(desk.Escape());
    CHECK_FALSE(desk.KeyboardTaken());
    CHECK_FALSE(desk.IsOpen("session"));

    Ui::Drag::Arm({}, { 20, 20 });
    Ui::Drag::Update({ 60, 60 }, true);
    CHECK(Ui::Drag::Active());
    CHECK(desk.Escape());
    CHECK_FALSE(Ui::Drag::Active());
    CHECK_FALSE(desk.IsOpen("session"));

    CHECK(desk.Escape());
    CHECK(desk.IsOpen("session"));
    CHECK(closed == 0);
    CHECK(desk.Escape());
    CHECK_FALSE(desk.IsOpen("session"));
    CHECK(closed == 1);
}

TEST_CASE("Desk: a new loss expands the saved report above Missions at its chosen place (#713)")
{
    const WindowSpec missions = Panel("missions", Anchor::TopLeft, { 300, 90, 520, 500 });
    WindowSpec       loss = Panel("loss", Anchor::Top, { 0, 120, 380, 300 });
    loss.layer = Layer::Overlay;
    loss.reopen = false;
    loss.resizable = true;

    DeskLayout      saved;
    const int       board = saved.Add(missions, true);
    const int       report = saved.Add(loss, true);
    const Rectangle custom{ 740, 180, 420, 270 };
    saved.SetRect(report, custom);
    saved.Settle(report);
    saved.SetCollapsed(report, true);
    nlohmann::json file;
    DeskLayout::WriteFile(file, "pilot", saved);
    TempDir           dir;
    const std::string path = dir.Path("layout.json");
    std::ofstream(path) << file.dump();

    Ui::Desk desk;
    desk.AddWindow(missions, "MISSIONS", true, {});
    desk.AddWindow(loss, "SHIP LOST", false, {});
    desk.UseLayoutFile(path, "pilot");
    const auto& layout = desk.Layout();
    REQUIRE_FALSE(layout.IsOpen(report));
    REQUIRE(layout.Collapsed(report));
    const Vector2 overlap{ 760, 300 };
    CHECK(layout.HitTest(overlap) == board);

    desk.Reveal("loss");
    desk.Raise("missions");  // docking brings the station's windows forward
    CHECK(layout.Shown(board));
    CHECK(layout.Shown(report));
    CHECK_FALSE(layout.Collapsed(report));
    CHECK(Equal(layout.Rect(report), custom));
    CHECK(layout.HitTest(overlap) == report);
    CHECK(desk.Escape());
    CHECK(layout.HitTest(overlap) == board);
}

TEST_CASE("Desk: a moved window is where it was left after a restart at another size")
{
    GameDesk before;
    // Dragged to the bottom right, then let go: it takes the bottom-right corner.
    before.d.SetRect(before.radar, { 1000, 400, 264, 288 });
    before.d.Settle(before.radar);
    before.d.SetOpen(before.radar, true);
    before.d.SetOpen(before.overview, false);
    CHECK(before.d.TakeChanged());
    CHECK_FALSE(before.d.TakeChanged());

    nlohmann::json file;
    DeskLayout::WriteFile(file, "pilot", before.d);
    CHECK(file["version"] == DeskLayout::VERSION);
    CHECK(file["accounts"]["pilot"]["radar"]["anchor"] == "bottom_right");

    // Through text, as the file is.
    const nlohmann::json reread = nlohmann::json::parse(file.dump());

    GameDesk    after;
    std::string error;
    REQUIRE(DeskLayout::ReadFile(reread, "pilot", after.d, error));
    CHECK(Equal(after.d.Rect(after.radar), { 1000, 400, 264, 288 }));
    CHECK(after.d.IsOpen(after.radar));
    CHECK_FALSE(after.d.IsOpen(after.overview));

    // A bigger screen: still 16 from the right and 32 from the bottom.
    after.d.SetScreen(1920, 1080);
    CHECK(Equal(after.d.Rect(after.radar), { 1640, 760, 264, 288 }));

    // Another account on the same machine has a layout of its own.
    GameDesk other;
    REQUIRE(DeskLayout::ReadFile(reread, "someone_else", other.d, error));
    CHECK(Equal(other.d.Rect(other.radar), { 56, 344, 264, 288 }));

    // Kept per server since #427: a key of the new shape with nothing saved starts from the
    // bare name's, and one with a layout of its own reads only that.
    GameDesk moved;
    REQUIRE(DeskLayout::ReadFile(reread, "pilot@host:1", moved.d, error, "pilot"));
    CHECK(Equal(moved.d.Rect(moved.radar), { 1000, 400, 264, 288 }));
    nlohmann::json both = reread;
    DeskLayout::WriteFile(both, "pilot@host:2", other.d);
    GameDesk own;
    REQUIRE(DeskLayout::ReadFile(both, "pilot@host:2", own.d, error, "pilot"));
    CHECK(Equal(own.d.Rect(own.radar), { 56, 344, 264, 288 }));
}

TEST_CASE("Desk: a saved place that is off the screen comes back reachable")
{
    GameDesk             g;
    const nlohmann::json windows = {
        { "status", { { "anchor", "top_left" }, { "offset", { 5000, -300 } } } },
        { "overview", { { "anchor", "nowhere" }, { "offset", "wrong" }, { "open", 3 } } },
        { "unknown_window", { { "open", true } } },
    };
    g.d.Load(windows);
    const Rectangle s = g.d.Rect(g.status);
    CHECK(s.x <= 1280 - 60);  // enough of it on the screen to drag back
    CHECK(s.y >= 0);
    // Fields of the wrong type are ignored, not guessed at.
    CHECK(Equal(g.d.Rect(g.overview), { 1000, 224, 264, 400 }));
    CHECK(g.d.IsOpen(g.overview));

    // Reset puts everything back.
    g.d.Reset();
    CHECK(Equal(g.d.Rect(g.status), { 56, 16, 264, 312 }));
}

TEST_CASE("Desk: a layout kept at another screen is fitted to this one, and finds room (#649)")
{
    // Kept on a big screen: the radar far out to the right and low, as a pilot left it.
    DeskLayout big;
    big.SetScreen(1920, 1080);
    const int radar = big.Add(Panel("radar", Anchor::TopLeft, { 56, 344, 264, 288 }), true);
    big.SetRect(radar, { 1700, 900, 264, 288 });
    big.Settle(radar);
    const nlohmann::json saved = big.Save();
    CHECK(saved.contains("_screen"));

    // The same account on a 1280 x 720 screen: every window is wholly on it.
    DeskLayout small;
    small.SetScreen(1280, 720);
    const int r2 = small.Add(Panel("radar", Anchor::TopLeft, { 56, 344, 264, 288 }), true);
    small.Load(saved);
    const Rectangle r = small.Rect(r2);
    CHECK(r.x >= 0.0f);
    CHECK(r.y >= 0.0f);
    CHECK(r.x + r.width <= 1280.0f);
    CHECK(r.y + r.height <= 720.0f);

    // A window larger than the screen is cut to it, not left running off.
    DeskLayout tiny;
    tiny.SetScreen(600, 400);
    WindowSpec wide = Panel("wide", Anchor::TopLeft, { 10, 10, 900, 700 });
    wide.resizable = true;
    wide.minSize = { 100, 100 };
    const int       w = tiny.Add(wide, true);
    const Rectangle wr = tiny.Rect(w);
    CHECK(wr.width <= 600.0f);
    CHECK(wr.height <= 400.0f);
    CHECK(wr.x + wr.width <= 600.0f);
    CHECK(wr.y + wr.height <= 400.0f);

    // Two windows at their default places at scale 1, kept; the same layout at scale 1.6 would
    // overlap, and on the first Arrange after the load, they find room instead.
    DeskLayout one;
    one.SetScreen(1280, 720);
    const int a1 = one.Add(Panel("a", Anchor::TopLeft, { 72, 8, 264, 300 }), true);
    const int b1 = one.Add(Panel("b", Anchor::TopLeft, { 344, 8, 264, 300 }), true);
    (void)a1;
    (void)b1;
    const nlohmann::json kept = one.Save();
    DeskLayout           two;
    two.SetScreen(1280, 720);
    const int a2 = two.Add(Panel("a", Anchor::TopLeft, { 72, 8, 264, 300 }), true);
    const int b2 = two.Add(Panel("b", Anchor::TopLeft, { 344, 8, 264, 300 }), true);
    two.Load(kept);
    two.SetUnit(1.6f);
    two.Arrange();
    const Rectangle ra = two.Rect(a2), rb = two.Rect(b2);
    const bool      apart = ra.x + ra.width <= rb.x + 0.5f || rb.x + rb.width <= ra.x + 0.5f ||
                            ra.y + ra.height <= rb.y + 0.5f || rb.y + rb.height <= ra.y + 0.5f;
    CHECK(apart);
    CHECK(rb.x + rb.width <= 1280.0f);
    CHECK(rb.y + rb.height <= 720.0f);

    // At the same screen and scale nothing is moved: what a pilot arranged stays.
    DeskLayout same;
    same.SetScreen(1280, 720);
    const int a3 = same.Add(Panel("a", Anchor::TopLeft, { 72, 8, 264, 300 }), true);
    same.Add(Panel("b", Anchor::TopLeft, { 100, 40, 264, 300 }), true);
    same.Load(kept);
    same.Arrange();
    CHECK(Equal(same.Rect(a3), { 72, 8, 264, 300 }));
}

TEST_CASE("Desk: a resizable window keeps its corner, its minimum, and its size after a restart")
{
    DeskLayout d;
    WindowSpec spec = Panel("status", Anchor::TopLeft, { 56, 16, 264, 312 });
    spec.resizable = true;
    spec.minSize = { 200, 150 };
    const int fixed = d.Add(Panel("fixed", Anchor::TopLeft, { 400, 16, 200, 200 }), true);
    const int h = d.Add(spec, true);

    d.Resize(h, 480, 360);
    CHECK(Equal(d.Rect(h), { 56, 16, 480, 360 }));
    d.Resize(h, 10, 10);  // never below its minimum
    CHECK(Equal(d.Rect(h), { 56, 16, 200, 150 }));
    d.Resize(h, 5000, 5000);  // never above the screen
    CHECK(d.Rect(h).width <= 1280.0f);
    CHECK(d.Rect(h).height <= 720.0f);
    d.Resize(fixed, 500, 500);  // a window that is not resizable is not
    CHECK(Equal(d.Rect(fixed), { 400, 16, 200, 200 }));

    d.Resize(h, 480, 360);
    d.Settle(h);
    nlohmann::json file;
    DeskLayout::WriteFile(file, "pilot", d);

    DeskLayout after;
    after.Add(Panel("fixed", Anchor::TopLeft, { 400, 16, 200, 200 }), true);
    const int   h2 = after.Add(spec, true);
    std::string error;
    REQUIRE(DeskLayout::ReadFile(nlohmann::json::parse(file.dump()), "pilot", after, error));
    CHECK(Equal(after.Rect(h2), { 56, 16, 480, 360 }));
}

TEST_CASE("Desk: the default overview leaves room for the selection above it (#688)")
{
    DeskLayout d;
    d.SetScreen(1440, 900);
    d.SetUnit(1.5f);
    WindowSpec lower = Panel("overview", Anchor::TopRight, { 8, 316, 300, 396 });
    lower.resizable = true;
    lower.minSize = { 260, 160 };
    const int overview = d.Add(lower, true);
    const int target = d.Add(Panel("target", Anchor::TopRight, { 8, 8, 300, 300 }), false);
    d.Arrange();
    d.SetOpen(target, true);
    d.Arrange();
    CHECK(Equal(d.Rect(target), { 978, 12, 450, 450 }));
    CHECK(Equal(d.Rect(overview), { 978, 474, 450, 414 }));
    CHECK_FALSE(Ui::Overlapping(d.Rect(target), d.Rect(overview)));

    // The full height returns on a taller screen. A pilot's own size is kept.
    d.SetScreen(1920, 1080);
    CHECK(Equal(d.Rect(overview), { 1458, 474, 450, 594 }));
    d.Resize(overview, 420, 510);
    d.Settle(overview);
    d.SetScreen(1440, 900);
    CHECK(d.Rect(overview).height == 510);
    d.SetScreen(1440, 600);
    CHECK(d.Rect(overview).height == 510);
}

TEST_CASE("Desk: the flight panel fits last without moving an existing account's windows (#700)")
{
    const WindowSpec overview = Panel("overview", Anchor::TopRight, { 8, 316, 300, 396 });
    const WindowSpec chat = Panel("chat", Anchor::BottomLeft, { 72, 8, 440, 210 });
    DeskLayout       old;
    old.Add(overview, true);
    old.Add(chat, true);
    const auto saved = old.Save();

    // The original instrument added to an account with no saved Flight window.
    WindowSpec legacy = Flight();
    legacy.place = { -122, 8, 408, 146 };
    legacy.minSize = { 240, 100 };
    DeskLayout d;
    const int  flight = d.Add(legacy, true);
    d.Add(overview, true);
    const int left = d.Add(chat, true);
    d.Load(saved);
    d.SetContext("space", true);
    const auto initial = d.Save();
    d.Arrange();
    CHECK(d.Shown(flight));
    CHECK(Equal(d.Rect(flight), { 520, 566, 408, 146 }));
    CHECK(d.Save() == initial);
    CHECK_FALSE(d.TakeChanged());

    d.SetOpen(left, false);
    d.Arrange();
    CHECK(Equal(d.Rect(flight), { 314, 566, 408, 146 }));
    d.SetOpen(left, true);
    d.Arrange();
    CHECK(Equal(d.Rect(flight), { 520, 566, 408, 146 }));
    CHECK(d.Save() == initial);
    d.SetContext("space", false);
    CHECK_FALSE(d.Shown(flight));
    CHECK(d.Save() == initial);
}

TEST_CASE("Desk: widening the default Flight panel keeps an older saved size and offset (#700)")
{
    DeskLayout old;
    WindowSpec former = Flight();
    former.place = { -122, 8, 464, 174 };
    old.Add(former, true);
    const auto saved = old.Save();

    DeskLayout d;
    const int  flight = d.Add(Flight(), true);
    d.Load(saved);
    d.SetContext("space", true);
    d.Arrange();
    CHECK(Equal(d.Rect(flight), { 286, 538, 464, 174 }));
    CHECK(d.Save() == saved);
    CHECK_FALSE(d.TakeChanged());
}

TEST_CASE("Desk: the menu distinguishes a background tab from a closed one")
{
    Ui::Desk   desk;
    WindowSpec market = Panel("market", Anchor::TopLeft, { 8, 8, 320, 220 });
    market.menuLabel = "Market";
    desk.AddWindow(market, "MARKET", true, {});
    WindowSpec hangar = Panel("hangar", Anchor::TopLeft, market.place);
    hangar.menuLabel = "Hangar";
    hangar.tabOf = market.id;
    desk.AddWindow(hangar, "HANGAR", true, {});
    auto slots = desk.MenuSlots();
    REQUIRE(slots.size() == 2);
    CHECK(slots[0].open);
    CHECK_FALSE(slots[0].shown);
    CHECK(slots[1].shown);
    desk.Reveal("market");
    CHECK(desk.MenuSlots()[0].shown);
    desk.Reveal("hangar");
    CHECK(desk.MenuSlots()[1].shown);
    desk.Toggle("market");  // bring the background tab forward
    slots = desk.MenuSlots();
    CHECK(slots[0].shown);
    CHECK(slots[1].open);
    CHECK_FALSE(slots[1].shown);
    desk.Toggle("market");  // close the visible tab
    slots = desk.MenuSlots();
    CHECK_FALSE(slots[0].open);
    CHECK_FALSE(slots[0].shown);
    CHECK(slots[1].shown);
}

TEST_CASE("Desk: the active Flight tab survives docking and login (#700)")
{
    WindowSpec overview = Panel("overview", Anchor::TopRight, { 8, 316, 300, 396 });
    overview.context = "space";
    DeskLayout d;
    const int  flight = d.Add(Flight(), true);
    const int  list = d.Add(overview, true);
    d.SetContext("space", true);
    REQUIRE(d.Stack(flight, list));
    REQUIRE(d.Shown(flight));
    REQUIRE(d.TakeChanged());
    d.SetContext("space", false);
    const auto saved = d.Save();
    d.SetContext("space", true);
    CHECK(d.Shown(flight));
    CHECK_FALSE(d.Shown(list));

    DeskLayout again;
    const int  restored = again.Add(Flight(), true);
    const int  other = again.Add(overview, true);
    again.Load(saved);
    again.SetContext("space", true);
    CHECK(again.Shown(restored));
    CHECK_FALSE(again.Shown(other));
    CHECK_FALSE(again.TakeChanged());
    again.SelectTab(other);
    REQUIRE(again.TakeChanged());
    CHECK(again.Shown(other));
    again.SelectTab(other);
    CHECK_FALSE(again.TakeChanged());
    again.SetContext("space", false);
    again.SelectTab(restored);  // not open in this context
    again.SetContext("space", true);
    CHECK(again.Shown(other));
    CHECK_FALSE(again.TakeChanged());

    d.Load(again.Save());
    CHECK(d.Shown(list));
    CHECK_FALSE(d.TakeChanged());
}

TEST_CASE("Desk: default Cargo fits beside Market and returns to its flight position")
{
    DeskLayout d;
    d.SetScreen(1920, 1080);
    d.SetGap(7);
    const int  cargo = d.Add(CargoPanel(), true);
    WindowSpec market = Panel("market", Anchor::TopLeft, { 344, 96, 520, 500 });
    market.context = "docked";
    const int shop = d.Add(market, true);
    d.Arrange();
    const auto saved = d.Save();
    CHECK(Equal(d.Rect(cargo), CargoPanel().place));
    d.SetContext("docked", true);
    d.Arrange();
    CHECK(d.Shown(cargo));
    CHECK(Equal(d.Rect(cargo), { 872, 96, 470, 406 }));
    CHECK(d.Save() == saved);

    d.SetScreen(1280, 720);
    d.Arrange();
    CHECK(Equal(d.Rect(cargo), { 872, 96, 401, 406 }));
    CHECK_FALSE(Ui::Overlapping(d.Rect(cargo), d.Rect(shop)));
    CHECK(d.Save()["inventory"] == saved["inventory"]);
    d.SetContext("docked", false);
    d.Arrange();
    CHECK(Equal(d.Rect(cargo), CargoPanel().place));
    CHECK_FALSE(d.TakeChanged());
}

TEST_CASE("Desk: displacement beside another docked window does not replace Cargo's default")
{
    DeskLayout d;
    d.SetScreen(1920, 1080);
    const int  cargo = d.Add(CargoPanel(), true);
    WindowSpec chat = Panel("chat", Anchor::TopLeft, { 872, 96, 400, 320 });
    chat.context = "docked";
    const int other = d.Add(chat, true);
    d.SetPinned(other, true);
    d.TakeChanged();
    d.Arrange();
    const auto saved = d.Save();
    d.SetContext("docked", true);
    d.Arrange();
    CHECK_FALSE(Ui::Overlapping(d.Rect(cargo), d.Rect(other)));
    CHECK(d.Save() == saved);
    d.SetContext("docked", false);
    d.Arrange();
    CHECK(Equal(d.Rect(cargo), CargoPanel().place));
    CHECK_FALSE(d.TakeChanged());
}

TEST_CASE("Desk: the player's arrangement of Cargo survives a context change and login")
{
    DeskLayout d;
    d.SetContext("docked", true);
    const int  cargo = d.Add(CargoPanel(), true);
    WindowSpec panel = Panel("target", Anchor::TopLeft, { 80, 80, 240, 200 });
    panel.resizable = true;
    panel.minSize = { 240, 160 };
    const int other = d.Add(panel, true);
    d.Arrange();
    const Rectangle dock = d.Rect(cargo);
    REQUIRE(Equal(dock, { 872, 96, 400, 406 }));
    SUBCASE("drag")
    {
        REQUIRE(d.BeginMove(cargo, false));
        d.MoveTo({ 440, 188 });
        d.EndMove({ 455, 198 });
        CHECK(Equal(d.Rect(cargo), { 440, 188, 400, 406 }));
    }
    SUBCASE("resize")
    {
        d.Resize(cargo, 320, 280);
        d.Settle(cargo);
        CHECK(Equal(d.Rect(cargo), { 872, 96, 320, 280 }));
    }
    SUBCASE("pin")
    {
        d.SetPinned(cargo, true);
    }
    SUBCASE("collapse")
    {
        d.SetCollapsed(cargo, true);
        CHECK(d.Rect(cargo).x == dock.x);
        CHECK(d.Rect(cargo).y == dock.y);
    }
    SUBCASE("stack")
    {
        REQUIRE(d.Stack(other, cargo));
    }
    SUBCASE("group")
    {
        REQUIRE(d.BeginMove(other, false));
        d.MoveTo({ dock.x - panel.place.width, dock.y });
        d.EndMove({ dock.x - 100, dock.y + 10 });
        REQUIRE(d.Group(cargo).size() == 2);
    }
    const Rectangle placed = d.Rect(cargo);
    const auto      saved = d.Save();
    d.SetContext("docked", false);
    d.Arrange();
    CHECK(Equal(d.Rect(cargo), placed));
    DeskLayout restored;
    const int  again = restored.Add(CargoPanel(), false);
    restored.Add(panel, true);
    restored.Load(saved);
    restored.Arrange();
    CHECK(Equal(restored.Rect(again), placed));
    restored.SetContext("docked", true);
    restored.Arrange();
    CHECK(Equal(restored.Rect(again), placed));
}

TEST_CASE("Desk: Cargo leaves a working Flight panel when it moves beside Overview (#700)")
{
    for (Rectangle place :
         { Rectangle{ -122, 8, 408, 166 }, Rectangle{ -122, 8, 464, 174 }, Flight().place })
    {
        DeskLayout d;
        d.SetScreen(1440, 900);
        d.SetUnit(1.5f);
        d.SetGap(7.0f);
        d.SetContext("space", true);
        WindowSpec menu = Surface("menu", Layer::Modal);
        menu.snapTarget = true;
        d.SetRect(d.Add(menu, true), { 0, 0, 96, 900 });
        WindowSpec panel = Flight();
        panel.place = place;
        const int  flight = d.Add(panel, true);
        const int  target = d.Add(Panel("target", Anchor::TopRight, { 8, 8, 300, 300 }), true);
        WindowSpec list = Panel("overview", Anchor::TopRight, { 8, 316, 300, 396 });
        list.resizable = true;
        list.minSize = { 260, 160 };
        const int  overview = d.Add(list, true);
        WindowSpec hold = Panel("inventory", Anchor::BottomRight, { 8, 8, 520, 340 });
        hold.resizable = true;
        hold.minSize = { 300, 220 };
        const int cargo = d.Add(hold, false);
        d.Arrange();
        const Rectangle before = d.Rect(flight);
        const Rectangle upper = d.Rect(target), lower = d.Rect(overview);
        d.SetOpen(cargo, true);
        d.Arrange();
        CHECK(d.Rect(cargo).y + d.Rect(cargo).height <= before.y);
        CHECK_FALSE(Ui::Overlapping(upper, d.Rect(cargo)));
        CHECK_FALSE(Ui::Overlapping(lower, d.Rect(cargo)));
        CHECK(Equal(before, d.Rect(flight)));
        CHECK(Equal(upper, d.Rect(target)));
        CHECK(Equal(lower, d.Rect(overview)));

        // A move by hand stays put, even if it leaves no room for Flight.
        const Rectangle chosen{ 180, 378, 780, 510 };
        d.SetRect(cargo, chosen);
        d.Settle(cargo);
        d.SetOpen(cargo, false);
        d.SetOpen(cargo, true);
        d.Arrange();
        CHECK(Equal(chosen, d.Rect(cargo)));
    }
}

TEST_CASE("Desk: a short screen still fits cargo over the default flight controls (#700)")
{
    DeskLayout d;
    d.SetScreen(960, 600);
    d.SetUnit(1.5f);
    d.SetGap(7.0f);
    d.SetContext("space", true);
    WindowSpec menu = Surface("menu", Layer::Modal);
    menu.snapTarget = true;
    d.SetRect(d.Add(menu, true), { 0, 0, 96, 600 });
    const int  flight = d.Add(Flight(), true);
    WindowSpec list = Panel("overview", Anchor::TopRight, { 8, 316, 300, 396 });
    list.resizable = true;
    list.minSize = { 260, 160 };
    const int  overview = d.Add(list, true);
    WindowSpec hold = Panel("inventory", Anchor::BottomRight, { 8, 8, 520, 340 });
    hold.resizable = true;
    hold.minSize = { 300, 220 };
    const int cargo = d.Add(hold, false);
    d.Arrange();
    const Rectangle before = d.Rect(flight);
    d.SetOpen(cargo, true);
    d.Arrange();
    CHECK_FALSE(Ui::Overlapping(d.Rect(overview), d.Rect(cargo)));
    CHECK_FALSE(Ui::Overlapping(d.Rect(overview), d.Rect(flight)));
    CHECK_FALSE(Ui::Overlapping(d.Rect(cargo), d.Rect(flight)));
    CHECK(d.Rect(flight).height >= 160 * 1.5f);
    CHECK(d.Rect(cargo).height >= 220 * 1.5f);
    d.SetOpen(cargo, false);
    d.Arrange();
    CHECK(Equal(d.Rect(flight), before));
}

TEST_CASE("Desk: only the shortcuts take clicks before opening the flight menu")
{
    DeskLayout d;
    d.SetScreen(960, 600);
    d.SetUnit(1.5f);
    d.SetContext("space", true);
    d.Add(Flight(), true);
    d.Add(OverviewPanel(), true);
    const int quick = d.Add(Surface("menu", Layer::Modal, EscRule::Ignore), true);
    const int flyout = d.Add(Surface("flyout", Layer::Modal), false);
    d.SetRect(quick, { 39, 138, 398, 53 });
    d.SetRect(flyout, { 0, 0, 96, 600 });
    d.Arrange();
    CHECK(d.HitTest({ 30, 104 }) == DeskLayout::NONE);
    CHECK(d.HitTest({ 395, 157 }) == quick);
    d.SetOpen(flyout, true);
    d.SetRect(quick, { 135, 138, 302, 53 });
    d.Arrange();
    CHECK(d.HitTest({ 30, 104 }) == flyout);
    CHECK(d.HitTest({ 395, 157 }) == quick);
    CHECK(d.Escape() == flyout);
    CHECK(d.IsOpen(quick));
}

TEST_CASE("Desk: Scanner and Radar leave room for Overview, Target and Flight (#706)")
{
    struct View
    {
        float width, height, scale;
        bool  login = false;
    };
    for (View v : { View{ 1920, 1080, 1 }, View{ 1280, 720, 1 }, View{ 1280, 720, 1.25f },
                    View{ 1440, 900, 1.5f }, View{ 1440, 900, 1.5f, true } })
    {
        CAPTURE(v.width);
        CAPTURE(v.scale);
        CAPTURE(v.login);
        DeskLayout d;
        d.SetScreen(v.width, v.height);
        d.SetUnit(v.scale);
        d.SetGap(7);
        d.SetTitleHeight(32);
        d.SetContext("space", true);
        const int  flight = d.Add(Flight(), true);
        const int  target = d.Add(TargetPanel(), false);
        const int  overview = d.Add(OverviewPanel(), true);
        const int  radar = d.Add(RadarPanel(), false);
        const int  scanner = d.Add(ScannerPanel(), false);
        WindowSpec quick = Surface("menu", Layer::Modal, EscRule::Ignore);
        quick.snapTarget = true;
        const int shortcuts = d.Add(quick, true);
        // Before the first system arrives the full menu strip is still visible.
        const Rectangle buttons{ 26 * v.scale, 92 * v.scale, 265 * v.scale, 35 * v.scale };
        d.SetRect(shortcuts, v.login ? Rectangle{ 0, 0, 64 * v.scale, v.height } : buttons);
        d.Arrange();
        // A signature opens Target with the two instruments already on screen.
        for (int h : { scanner, radar, target })
        {
            if (h == target)
                d.SetRect(shortcuts, buttons);
            d.Raise(h);
            d.SetOpen(h, true);
            d.Arrange();
        }
        for (int h : { flight, target, overview, radar, scanner })
        {
            CAPTURE(d.Spec(h).id);
            const Rectangle r = d.Rect(h);
            CHECK(d.Shown(h));
            CHECK(r.width >= d.Spec(h).minSize.x * v.scale);
            CHECK(r.height >= d.Spec(h).minSize.y * v.scale);
            CHECK(r.x >= 0);
            CHECK(r.y >= 0);
            CHECK(r.x + r.width <= v.width);
            CHECK(r.y + r.height <= v.height);
            for (int other = h + 1; other < d.Count(); ++other)
                CHECK_MESSAGE(!Ui::Overlapping(r, d.Rect(other)), d.Spec(other).id);
        }
        CHECK(d.Rect(flight).y + d.Rect(flight).height == doctest::Approx(v.height - 8 * v.scale));
    }
}

TEST_CASE("Desk: leaving Sensors reveals a saved collapsed Target tab in place (#706)")
{
    DeskLayout saved;
    saved.SetContext("space", true);
    const int       target = saved.Add(TargetPanel(), true);
    const int       scanner = saved.Add(ScannerPanel(), true);
    const int       radar = saved.Add(RadarPanel(), true);
    const Rectangle stack{ 640, 90, 350, 320 }, scope{ 140, 180, 340, 250 };
    saved.SetRect(scanner, stack);
    saved.Settle(scanner);
    saved.SetRect(radar, scope);
    saved.Settle(radar);
    REQUIRE(saved.Stack(target, scanner));
    saved.SelectTab(scanner);
    saved.SetCollapsed(scanner, true);

    nlohmann::json file;
    DeskLayout::WriteFile(file, "pilot", saved);
    TempDir           dir;
    const std::string path = dir.Path("layout.json");
    std::ofstream(path) << file.dump();

    Ui::Desk desk;
    desk.SetContext("space", true);
    desk.AddWindow(TargetPanel(), "TARGET", false, {});
    desk.AddWindow(ScannerPanel(), "SCANNER", false, {});
    desk.AddWindow(RadarPanel(), "RADAR", false, {});
    desk.UseLayoutFile(path, "pilot");
    const auto& layout = desk.Layout();
    REQUIRE(layout.Shown(scanner));
    REQUIRE(layout.Collapsed(target));
    REQUIRE_FALSE(layout.Shown(target));
    CHECK(Equal(layout.Rect(radar), scope));

    WindowSpec sensor = Surface("sensor", Layer::Screen);
    sensor.covers = true;
    desk.AddSurface(sensor, true, {});
    REQUIRE(layout.Covered(target));
    desk.SetOpen("sensor", false);
    desk.Reveal("target");
    CHECK(layout.Shown(target));
    CHECK_FALSE(layout.Shown(scanner));
    CHECK_FALSE(layout.Collapsed(target));
    CHECK(Equal(layout.Rect(target), stack));

    // Esc cancels a typed range before it can close the revealed tab.
    desk.KeyboardFocus().Take("target", "range/45");
    REQUIRE(desk.KeyboardTaken());
    CHECK(desk.Escape());
    CHECK_FALSE(desk.KeyboardTaken());
    CHECK(desk.KeyboardFocus().TakeBlur("target", "range/45") == Ui::Focus::Blur::Cancel);
    CHECK(layout.Shown(target));
    desk.SetOpen("target", false);
    REQUIRE(layout.Shown(scanner));
    desk.Reveal("target");
    CHECK(layout.Shown(target));
    CHECK(Equal(layout.Rect(target), stack));
}

TEST_CASE("Desk: the compact overview expands beside Selected and returns to its corner")
{
    DeskLayout d;
    d.SetScreen(1366, 768);
    d.SetUnit(1.15f);
    d.SetGap(7.0f);
    d.SetContext("space", true);
    const int flight = d.Add(Flight(), true);
    const int target = d.Add(Panel("selected", Anchor::TopRight, { 8, 8, 300, 300 }), false);
    const int list = d.Add(OverviewPanel(), true);
    d.Arrange();
    const Rectangle compact = d.Rect(list);
    CHECK(Equal(compact, { 1366 - 271 * 1.15f, 2 * 1.15f, 245 * 1.15f, 194 * 1.15f }));
    REQUIRE(d.Instrument(list));
    REQUIRE(d.CanToggleSize(list));
    d.SetOpen(target, true);
    d.Arrange();
    const Rectangle selection = d.Rect(target);
    CHECK_FALSE(Ui::Overlapping(compact, selection));
    d.TakeChanged();

    d.ToggleSize(list);
    d.Arrange();
    CHECK(d.TakeChanged());
    CHECK_FALSE(d.Instrument(list));
    CHECK(d.Rect(list).width == doctest::Approx(360 * 1.15f));
    CHECK_FALSE(Ui::Overlapping(d.Rect(list), selection));
    CHECK_FALSE(Ui::Overlapping(d.Rect(list), d.Rect(flight)));
    CHECK(Equal(selection, d.Rect(target)));
    const auto full = d.Save();
    d.ToggleSize(list);
    d.Arrange();
    CHECK(d.Instrument(list));
    CHECK(Equal(compact, d.Rect(list)));
    d.Load(full);
    d.Arrange();
    CHECK_FALSE(d.Instrument(list));
    CHECK_FALSE(Ui::Overlapping(d.Rect(list), d.Rect(target)));
    d.ToggleSize(list);
    d.Arrange();
    CHECK(Equal(compact, d.Rect(list)));
}

TEST_CASE("Desk: the overview respects a saved size, a move, a pin and a stack")
{
    DeskLayout d;
    d.SetContext("space", true);
    const int list = d.Add(OverviewPanel(), true);
    const int other = d.Add(Panel("other", Anchor::TopLeft, { 8, 8, 320, 300 }), true);
    d.Load(
        { { "overview",
            { { "anchor", "top_right" }, { "offset", { 32, 80 } }, { "size", { 410, 290 } } } } });
    d.Arrange();
    CHECK_FALSE(d.Instrument(list));
    CHECK(Equal(d.Rect(list), { 838, 80, 410, 290 }));
    d.ToggleSize(list);
    d.Arrange();
    CHECK(d.Instrument(list));
    CHECK(Equal(d.Rect(list), { 1003, 80, 245, 194 }));
    d.SetRect(list, { 950, 30, 245, 194 });
    d.Settle(list);
    d.SetPinned(list, true);
    CHECK_FALSE(d.CanToggleSize(list));
    d.ToggleSize(list);
    CHECK(d.Instrument(list));
    d.SetPinned(list, false);
    d.SetCollapsed(list, true);
    CHECK_FALSE(d.Instrument(list));
    CHECK_FALSE(d.CanToggleSize(list));
    d.SetCollapsed(list, false);
    REQUIRE(d.Instrument(list));
    d.ToggleSize(list);
    d.Arrange();
    CHECK(Equal(d.Rect(list), { 785, 30, 410, 290 }));
    d.ToggleSize(list);
    REQUIRE(d.Stack(list, other));
    CHECK_FALSE(d.Instrument(list));
    CHECK_FALSE(d.CanToggleSize(list));
    d.ToggleSize(list);
    CHECK(Equal(d.Rect(list), d.Rect(other)));
}

TEST_CASE("Desk: an instrument keeps its drag strip and uses normal chrome in a stack (#700)")
{
    DeskLayout d;
    d.SetContext("space", true);
    const int flight = d.Add(Flight(), true);
    const int other = d.Add(Panel("other", Anchor::TopLeft, { 20, 20, 400, 180 }), true);
    d.Arrange();
    const Rectangle r = d.Rect(flight);
    const Rectangle bar = Window::TitleBar(r);
    REQUIRE(d.Instrument(flight));
    CHECK_FALSE(d.Instrument(other));
    CHECK(Equal(Window::ContentArea(r, true),
                { r.x, r.y + bar.height, r.width, r.height - bar.height }));
    for (Rectangle button : { Window::PinButton(r), Window::CollapseButton(r),
                              Window::CloseButton(r), Window::ResizeGrip(r) })
        CHECK(d.HitTest({ button.x + button.width * 0.5f, button.y + button.height * 0.5f }) ==
              flight);

    Window::Chrome chrome;
    CHECK(chrome.ShowControls(false));
    CHECK_FALSE(chrome.ShowControls(true));
    chrome.pinned = true;
    CHECK(chrome.ShowControls(true));
    chrome.pinned = false;
    chrome.collapsed = true;
    CHECK(chrome.ShowControls(true));
    chrome.collapsed = false;
    chrome.instrument = true;
    CHECK_FALSE(chrome.ShowControls(false));
    CHECK_FALSE(chrome.ShowControls(true));
    chrome.owner = true;
    CHECK(chrome.ShowControls(false));
    CHECK(chrome.ShowControls(true));
    chrome.owner = false;
    chrome.dragging = true;
    CHECK(chrome.ShowControls(false));
    CHECK(chrome.ShowControls(true));
    chrome.dragging = false;
    chrome.dropTarget = true;
    CHECK(chrome.ShowControls(false));
    CHECK(chrome.ShowControls(true));

    d.SetCollapsed(flight, true);
    CHECK_FALSE(d.Instrument(flight));
    d.SetCollapsed(flight, false);
    CHECK(d.Instrument(flight));
    REQUIRE(d.Stack(flight, other));
    CHECK_FALSE(d.Instrument(flight));
    d.Unstack(flight);
    CHECK(d.Instrument(flight));
}

TEST_CASE("Desk: a narrow bottom gap shrinks the flight panel but never lifts it (#700)")
{
    DeskLayout d;
    d.SetScreen(960, 600);
    d.SetContext("space", true);
    WindowSpec menu = Surface("menu", Layer::Modal);
    menu.snapTarget = true;
    const int bar = d.Add(menu, true);
    d.Add(Panel("overview", Anchor::BottomRight, { 8, 8, 300, 160 }), true);
    const int  flight = d.Add(Flight(), true);
    const auto initial = d.Save()["flight"];
    auto       scale = [&](float unit)
    {
        d.SetUnit(unit);
        d.SetRect(bar, { 0, 0, 64 * unit, 600 });
        d.Arrange();
        CHECK(d.Save()["flight"] == initial);
    };
    scale(1.5f);
    CHECK(Equal(d.Rect(flight), { 108, 327, 378, 261 }));
    scale(2.5f);  // not even the minimum fits beside the overview
    CHECK(Equal(d.Rect(flight), { 180, 145, 600, 435 }));
    scale(1.0f);
    CHECK(Equal(d.Rect(flight), { 72, 418, 572, 174 }));
}

TEST_CASE("Desk: dragging, pinning and placing a flight panel take precedence over fitting (#700)")
{
    DeskLayout d;
    d.SetContext("space", true);
    const int  flight = d.Add(Flight(), true);
    WindowSpec panel = Panel("chat", Anchor::BottomLeft, { 72, 8, 440, 210 });
    panel.resizable = true;
    const int chat = d.Add(panel, true);
    d.Arrange();
    const Rectangle fitted = d.Rect(flight);
    REQUIRE(d.BeginMove(chat, true));
    d.MoveTo({ 72, 40 });
    d.Arrange();
    CHECK(Equal(d.Rect(flight), fitted));
    d.EndMove({ 72, 40 });
    d.Arrange();
    CHECK(Equal(d.Rect(flight), { 270, 538, 740, 174 }));

    d.Reset();
    d.Arrange();
    d.UpdateOwner({ 510, 710 }, true);  // the chat's resize grip has the mouse
    d.Resize(chat, 180, 210);
    d.Arrange();
    CHECK(Equal(d.Rect(flight), fitted));
    d.UpdateOwner({ 250, 710 }, false);
    d.Settle(chat);
    d.Arrange();
    CHECK(Equal(d.Rect(flight), { 270, 538, 740, 174 }));

    d.Reset();
    d.Arrange();
    d.SetPinned(flight, true);
    d.SetOpen(chat, false);
    d.SetScreen(1280, 721);
    d.Arrange();
    CHECK(Equal(d.Rect(flight), { fitted.x, fitted.y + 1, fitted.width, fitted.height }));
    d.SetPinned(flight, false);
    d.SetRect(flight, { 110, 40, 390, 160 });
    d.Settle(flight);
    d.SetOpen(chat, true);
    d.Arrange();
    CHECK(Equal(d.Rect(flight), { 110, 40, 390, 160 }));

    d.Reset();
    d.Arrange();
    REQUIRE(d.Stack(chat, flight));
    d.SetScreen(1280, 720);
    d.Arrange();
    CHECK(Equal(d.Rect(chat), fitted));
    CHECK(Equal(d.Rect(flight), fitted));
}

TEST_CASE("Desk: at a larger UI scale the windows are larger, and the layout is kept in units")
{
    GameDesk g;
    g.d.SetUnit(1.5f);
    CHECK(Equal(g.d.Rect(g.status), { 84, 24, 396, 468 }));
    // Right stays right: 16 units from the edge is 24 pixels.
    CHECK(Equal(g.d.Rect(g.target), { 1280 - 24 - 396, 24, 396, 294 }));

    // A drag at 1.5 is saved in units, so the same layout comes back at 1.
    g.d.SetRect(g.radar, { 150, 60, 396, 432 });
    g.d.Settle(g.radar);
    nlohmann::json file;
    DeskLayout::WriteFile(file, "pilot", g.d);
    GameDesk    after;
    std::string error;
    REQUIRE(DeskLayout::ReadFile(nlohmann::json::parse(file.dump()), "pilot", after.d, error));
    CHECK(Equal(after.d.Rect(after.radar), { 100, 40, 264, 288 }));
}

TEST_CASE("Desk: a layout file from a newer build is refused, and other accounts survive a write")
{
    GameDesk             g;
    std::string          error;
    const nlohmann::json future = { { "version", DeskLayout::VERSION + 1 },
                                    { "accounts", nlohmann::json::object() } };
    CHECK_FALSE(DeskLayout::ReadFile(future, "pilot", g.d, error));
    CHECK(error.find("newer") != std::string::npos);
    CHECK(DeskLayout::ReadFile(nlohmann::json::object(), "pilot", g.d, error));  // nothing yet

    nlohmann::json file = {
        { "version", 1 }, { "accounts", { { "bob", { { "status", { { "open", false } } } } } } }
    };
    DeskLayout::WriteFile(file, "pilot", g.d);
    CHECK(file["accounts"].contains("bob"));
    CHECK(file["accounts"].contains("pilot"));
    // Only what a player arranges is kept: screens and popups are not.
    CHECK_FALSE(file["accounts"]["pilot"].contains("map"));
}

TEST_CASE("Desk: a widget under a window that does not own the mouse sees no hover and no click")
{
    // Without a window raylib reports the cursor at the origin, so a rectangle around the
    // origin is "under the cursor". Outside any scope the mouse is everyone's -- the editor
    // has no desk.
    const Rectangle r{ -10, -10, 20, 20 };
    CHECK(Ui::MouseOver(r));
    {
        Ui::MouseScope behind(false);
        CHECK_FALSE(Ui::MouseOver(r));
        CHECK_FALSE(Ui::MouseOwned());
        {
            Ui::MouseScope front(true);
            CHECK(Ui::MouseOver(r));
        }
        CHECK_FALSE(Ui::MouseOver(r));  // scopes nest
    }
    CHECK(Ui::MouseOver(r));

    // A window's content gets the same answer through its frame.
    CHECK(Ui::Frame(r, true).Hovered(r));
    CHECK_FALSE(Ui::Frame(r, false).Hovered(r));

    // And the owner is decided by the layout: the front window's frame owns the point, the
    // one behind it does not.
    DeskLayout d;
    const int  back = d.Add(Panel("back", Anchor::TopLeft, { -50, -50, 100, 100 }), true);
    const int  front = d.Add(Panel("front", Anchor::TopLeft, { -20, -20, 100, 100 }), true);
    const int  owner = d.UpdateOwner({ 0, 0 }, false);
    CHECK_FALSE(Ui::Frame(d.Rect(back), owner == back).Hovered(r));
    CHECK(Ui::Frame(d.Rect(front), owner == front).Hovered(r));
}

// --- Window behaviour (#297): snapping, groups, stacks, pinning, collapsing ---------------

TEST_CASE("Desk: a dragged edge snaps to the screen and to another window, not from afar")
{
    const std::vector<Rectangle> other{ { 100, 100, 200, 200 } };
    // 6 right of the other's right edge and 5 below its top: beside it, in line with it.
    Vector2 d = Ui::SnapOffset({ { 306, 105, 200, 200 } }, other, 1280, 720, 12);
    CHECK(d.x == doctest::Approx(-6));
    CHECK(d.y == doctest::Approx(-5));
    // Out of reach on both axes: nothing.
    d = Ui::SnapOffset({ { 330, 160, 200, 200 } }, other, 1280, 720, 12);
    CHECK(d.x == doctest::Approx(0));
    CHECK(d.y == doctest::Approx(0));
    // Into a corner of the screen.
    d = Ui::SnapOffset({ { 1075, 515, 200, 200 } }, {}, 1280, 720, 12);
    CHECK(d.x == doctest::Approx(5));
    CHECK(d.y == doctest::Approx(5));
    // A window far below is not an edge to snap beside, however near its x.
    d = Ui::SnapOffset({ { 304, 600, 100, 50 } }, other, 1280, 720, 12);
    CHECK(d.x == doctest::Approx(0));

    CHECK(Ui::Touching({ 100, 100, 200, 200 }, { 300, 150, 100, 100 }));  // side by side
    CHECK(Ui::Touching({ 100, 100, 200, 200 }, { 150, 300, 100, 100 }));  // one above the other
    CHECK_FALSE(Ui::Touching({ 100, 100, 200, 200 }, { 300, 300, 100, 100 }));  // corners only
    CHECK_FALSE(Ui::Touching({ 100, 100, 200, 200 }, { 304, 100, 100, 100 }));  // a gap
}

TEST_CASE("Desk: a window snapped to another joins it, they move together, and Shift parts them")
{
    DeskLayout d;
    const int  a = d.Add(Panel("a", Anchor::TopLeft, { 100, 100, 200, 200 }), true);
    const int  b = d.Add(Panel("b", Anchor::TopLeft, { 500, 100, 200, 200 }), true);
    CHECK(d.Group(a) == std::vector<int>{ a });

    REQUIRE(d.BeginMove(b, false));
    d.MoveTo({ 306, 105 });  // let go near a: it snaps flush
    CHECK(Equal(d.Rect(b), { 300, 100, 200, 200 }));
    CHECK(d.EndMove({ 350, 110 }) == DeskLayout::NONE);  // not onto a title: not stacked
    CHECK(d.Group(a) == std::vector<int>{ a, b });

    // Either one drags both.
    REQUIRE(d.BeginMove(a, false));
    d.MoveTo({ 150, 300 });
    d.EndMove({ 160, 310 });
    CHECK(Equal(d.Rect(a), { 150, 300, 200, 200 }));
    CHECK(Equal(d.Rect(b), { 350, 300, 200, 200 }));
    // Raising one brings its group forward.
    const int c = d.Add(Panel("c", Anchor::TopLeft, { 0, 0, 900, 700 }), true);
    d.Raise(a);
    CHECK(d.Order() == std::vector<int>{ c, b, a });

    // Shift: b goes alone, and the group of one left behind is no group.
    REQUIRE(d.BeginMove(b, true));
    CHECK(d.Group(a) == std::vector<int>{ a });
    d.MoveTo({ 800, 300 });
    d.EndMove({ 810, 310 });
    CHECK(Equal(d.Rect(a), { 150, 300, 200, 200 }));
    CHECK(d.Group(b) == std::vector<int>{ b });
}

TEST_CASE("Desk: a group keeps together after a restart, at another screen size and UI scale")
{
    auto build = [](DeskLayout& d, int& a, int& b)
    {
        a = d.Add(Panel("a", Anchor::TopRight, { 16, 16, 264, 200 }), true);
        b = d.Add(Panel("b", Anchor::TopLeft, { 100, 400, 264, 200 }), true);
    };
    DeskLayout before;
    int        a = 0, b = 0;
    build(before, a, b);
    REQUIRE(before.BeginMove(b, false));
    before.MoveTo({ 1003, 220 });  // under a, on the right
    before.EndMove({ 1100, 230 });
    CHECK(Equal(before.Rect(b), { 1000, 216, 264, 200 }));
    REQUIRE(before.Group(a).size() == 2);
    // One anchor for the group, from where the group is: b came from the left, and on a
    // wider screen would otherwise be left behind there.
    nlohmann::json file;
    DeskLayout::WriteFile(file, "pilot", before);
    CHECK(file["accounts"]["pilot"]["b"]["anchor"] == "top_right");
    CHECK(file["accounts"]["pilot"]["b"]["group"] == "a");

    DeskLayout  after;
    std::string error;
    build(after, a, b);
    REQUIRE(DeskLayout::ReadFile(nlohmann::json::parse(file.dump()), "pilot", after, error));
    CHECK(after.Group(b) == std::vector<int>{ a, b });
    after.SetScreen(1920, 1080);
    CHECK(Equal(after.Rect(b), { 1640, 216, 264, 200 }));
    CHECK(Ui::Touching(after.Rect(a), after.Rect(b)));
    after.SetUnit(1.5f);
    CHECK(Ui::Touching(after.Rect(a), after.Rect(b)));
}

TEST_CASE("Desk: a pinned window is not moved, resized or closed by Esc, and anchors its group")
{
    DeskLayout d;
    WindowSpec spec = Panel("a", Anchor::TopLeft, { 100, 100, 200, 200 });
    spec.resizable = true;
    const int a = d.Add(spec, true);
    const int b = d.Add(Panel("b", Anchor::TopLeft, { 500, 100, 200, 200 }), true);
    REQUIRE(d.BeginMove(b, false));
    d.MoveTo({ 300, 100 });
    d.EndMove({ 350, 110 });
    REQUIRE(d.Group(a).size() == 2);

    d.SetPinned(a, true);
    CHECK_FALSE(d.BeginMove(a, false));
    d.Resize(a, 400, 400);
    CHECK(Equal(d.Rect(a), { 100, 100, 200, 200 }));
    // Esc passes over it to the window behind.
    d.Raise(a);
    CHECK(d.Escape() == b);
    CHECK(d.IsOpen(a));
    d.SetOpen(b, true);

    // Dragging the other one takes it out of the group; the pinned one stays.
    REQUIRE(d.BeginMove(b, false));
    d.MoveTo({ 700, 400 });
    d.EndMove({ 710, 410 });
    CHECK(Equal(d.Rect(a), { 100, 100, 200, 200 }));
    CHECK(Equal(d.Rect(b), { 700, 400, 200, 200 }));
    CHECK(d.Group(a) == std::vector<int>{ a });

    nlohmann::json file;
    DeskLayout::WriteFile(file, "pilot", d);
    DeskLayout after;
    after.Add(spec, true);
    std::string error;
    REQUIRE(DeskLayout::ReadFile(nlohmann::json::parse(file.dump()), "pilot", after, error));
    CHECK(after.Pinned(0));
}

TEST_CASE("Desk: a collapsed window is its title bar, and opens out to the size it had")
{
    DeskLayout d;
    WindowSpec top = Panel("top", Anchor::TopLeft, { 100, 100, 200, 300 });
    top.resizable = true;
    const int t = d.Add(top, true);
    const int low = d.Add(Panel("low", Anchor::BottomLeft, { 400, 16, 200, 300 }), true);

    d.SetCollapsed(t, true);
    CHECK(Equal(d.Rect(t), { 100, 100, 200, 26 }));
    d.Resize(t, 500, 500);  // no grip while collapsed
    CHECK(Equal(d.Rect(t), { 100, 100, 200, 26 }));
    // Moved while collapsed, it opens out where it was moved to.
    REQUIRE(d.BeginMove(t, false));
    d.MoveTo({ 150, 200 });
    d.EndMove({ 160, 210 });
    d.SetCollapsed(t, false);
    CHECK(Equal(d.Rect(t), { 150, 200, 200, 300 }));

    // From the bottom too, the title stays where the top of the window was.
    d.SetCollapsed(low, true);
    CHECK(Equal(d.Rect(low), { 400, 404, 200, 26 }));
    // Under the cursor only where it is drawn.
    CHECK(d.HitTest({ 450, 500 }) == DeskLayout::NONE);

    nlohmann::json file;
    DeskLayout::WriteFile(file, "pilot", d);
    DeskLayout after;
    after.Add(top, true);
    const int   low2 = after.Add(Panel("low", Anchor::BottomLeft, { 400, 16, 200, 300 }), true);
    std::string error;
    REQUIRE(DeskLayout::ReadFile(nlohmann::json::parse(file.dump()), "pilot", after, error));
    CHECK(after.Collapsed(low2));
    CHECK(Equal(after.Rect(low2), { 400, 404, 200, 26 }));
    after.SetCollapsed(low2, false);
    CHECK(Equal(after.Rect(low2), { 400, 404, 200, 300 }));
}

TEST_CASE("Desk: a window let go on another's title becomes a tab of it, and comes out again")
{
    DeskLayout d;
    const int  one = d.Add(Panel("one", Anchor::TopLeft, { 100, 100, 250, 300 }), true);
    const int  two = d.Add(Panel("two", Anchor::TopLeft, { 500, 100, 250, 300 }), true);
    const int  three = d.Add(Panel("three", Anchor::TopLeft, { 800, 400, 200, 200 }), true);

    REQUIRE(d.BeginMove(two, false));
    d.MoveTo({ 150, 108 });
    CHECK(d.DropTarget({ 160, 115 }) == one);               // over one's title bar
    CHECK(d.DropTarget({ 160, 200 }) == DeskLayout::NONE);  // over its body
    CHECK(d.EndMove({ 160, 115 }) == one);

    CHECK(d.FrameOf(one) == std::vector<int>{ one, two });
    CHECK(Equal(d.Rect(two), d.Rect(one)));
    CHECK(d.ActiveTab(one) == two);  // what was dropped is in front
    CHECK_FALSE(d.Shown(one));
    CHECK(d.HitTest({ 200, 200 }) == two);

    d.Raise(one);  // its tab clicked
    CHECK(d.Shown(one));
    CHECK_FALSE(d.Shown(two));
    // Closing the tab in front shows the next; a closed tab is not in the strip.
    CHECK(d.Escape() == one);
    CHECK(d.Shown(two));
    CHECK(d.Tabs(one) == std::vector<int>{ two });
    d.SetOpen(one, true);
    d.Raise(one);

    // The stack moves, pins and collapses as one.
    REQUIRE(d.BeginMove(two, false));
    d.MoveTo({ 300, 300 });
    d.EndMove({ 310, 310 });
    CHECK(Equal(d.Rect(one), { 300, 300, 250, 300 }));
    d.SetPinned(two, true);
    CHECK(d.Pinned(one));
    d.SetPinned(one, false);
    d.SetCollapsed(one, true);
    CHECK(d.Collapsed(two));
    d.SetCollapsed(two, false);

    // Saved and read back: the same stack, the same tab in front.
    nlohmann::json file;
    DeskLayout::WriteFile(file, "pilot", d);
    {
        DeskLayout  after;
        std::string error;
        const int   o = after.Add(Panel("one", Anchor::TopLeft, { 100, 100, 250, 300 }), true);
        const int   t = after.Add(Panel("two", Anchor::TopLeft, { 500, 100, 250, 300 }), true);
        after.Add(Panel("three", Anchor::TopLeft, { 800, 400, 200, 200 }), true);
        REQUIRE(DeskLayout::ReadFile(nlohmann::json::parse(file.dump()), "pilot", after, error));
        CHECK(after.FrameOf(t) == std::vector<int>{ o, t });
        CHECK(after.ActiveTab(t) == o);
        CHECK(Equal(after.Rect(t), { 300, 300, 250, 300 }));
    }

    // Pulled out, it is a window of its own where it was.
    d.Unstack(two);
    CHECK(d.FrameOf(one) == std::vector<int>{ one });
    CHECK(d.Shown(one));
    CHECK(d.Shown(two));

    // A group is not stacked onto anything: only one frame can become tabs.
    REQUIRE(d.BeginMove(two, false));
    d.MoveTo({ 700, 50 });  // out of the way
    d.EndMove({ 710, 60 });
    REQUIRE(d.BeginMove(three, false));
    d.MoveTo({ 550, 400 });  // beside one
    d.EndMove({ 560, 410 });
    REQUIRE(d.Group(three).size() == 2);
    REQUIRE(d.BeginMove(three, false));
    d.MoveTo({ 150, 108 });
    CHECK(d.DropTarget({ 160, 115 }) == DeskLayout::NONE);
    d.EndMove({ 160, 115 });
    CHECK(d.FrameOf(one) == std::vector<int>{ one });
}

TEST_CASE("Desk: a stack or a group that comes back with one window in it is forgotten")
{
    GameDesk             g;
    const nlohmann::json windows = {
        { "status", { { "stack", "status" }, { "tab", 1 }, { "front", true } } },
        { "overview", { { "group", "nothing_else" } } },
    };
    g.d.Load(windows);
    CHECK(g.d.FrameOf(g.status) == std::vector<int>{ g.status });
    CHECK(g.d.Group(g.overview) == std::vector<int>{ g.overview });
    CHECK(g.d.Shown(g.status));
}

TEST_CASE("Desk: a dragged window snaps against the menu bar, and is not grouped with it")
{
    WindowSpec bar = Surface("menubar", Layer::Modal, EscRule::Ignore);
    bar.snapTarget = true;
    DeskLayout d;
    const int  menu = d.Add(bar, true);
    d.SetRect(menu, { 0, 0, 46, 720 });
    const int w = d.Add(Panel("w", Anchor::TopLeft, { 300, 300, 200, 200 }), true);
    REQUIRE(d.BeginMove(w, false));
    d.MoveTo({ 52, 300 });
    d.EndMove({ 60, 310 });
    CHECK(d.Rect(w).x == doctest::Approx(46));
    CHECK(d.Group(w) == std::vector<int>{ w });  // an edge, not a group
}

TEST_CASE("Desk: a window in a context is there only while it is on, and opens as it was left")
{
    DeskLayout d;
    WindowSpec market = Panel("market", Anchor::TopRight, { 16, 16, 300, 320 });
    market.context = "docked";
    WindowSpec hangar = Panel("hangar", Anchor::TopRight, { 16, 344, 300, 300 });
    hangar.context = "docked";
    WindowSpec overview = Panel("overview", Anchor::TopRight, { 16, 16, 300, 376 });
    overview.context = "space";
    const int m = d.Add(market, true);
    const int h = d.Add(hangar, false);
    const int o = d.Add(overview, true);
    const int s = d.Add(Panel("status", Anchor::TopLeft, { 56, 16, 264, 312 }), true);

    // Every context starts off: nothing in one is open yet, and the rest are as they were.
    CHECK_FALSE(d.IsOpen(m));
    CHECK_FALSE(d.IsOpen(o));
    CHECK(d.IsOpen(s));
    CHECK(d.HitTest({ 1100, 100 }) == DeskLayout::NONE);

    // Flying: the overview is there; the market is not, and opening it only promises.
    d.SetContext("space", true);
    CHECK(d.IsOpen(o));
    d.SetOpen(h, true);
    CHECK_FALSE(d.IsOpen(h));
    CHECK(d.TakeChanged());

    // Docked: the station's windows open -- the one opened in space too -- and the
    // overview goes, remembered.
    d.SetContext("space", false);
    d.SetContext("docked", true);
    CHECK(d.IsOpen(m));
    CHECK(d.IsOpen(h));
    CHECK_FALSE(d.IsOpen(o));
    CHECK(d.HitTest({ 1100, 100 }) == m);
    // Nothing the player arranged changed: where they are is not a layout.
    CHECK_FALSE(d.TakeChanged());

    // Saved while docked, the overview is still open in the file; read back while flying,
    // the market waits for the next dock.
    d.SetOpen(m, false);
    const nlohmann::json saved = d.Save();
    CHECK(saved["overview"]["open"] == true);
    CHECK(saved["hangar"]["open"] == true);
    CHECK(saved["market"]["open"] == false);

    DeskLayout again;
    const int  m2 = again.Add(market, true);
    const int  h2 = again.Add(hangar, false);
    const int  o2 = again.Add(overview, false);
    again.Load(saved);
    again.SetContext("space", true);
    CHECK(again.IsOpen(o2));
    CHECK_FALSE(again.IsOpen(h2));
    again.SetContext("space", false);
    again.SetContext("docked", true);
    CHECK(again.IsOpen(h2));
    CHECK_FALSE(again.IsOpen(m2));
    CHECK_FALSE(again.IsOpen(o2));
}

TEST_CASE("Desk: a free place is the one asked for, or the nearest beside what is there")
{
    const std::vector<Rectangle> others = { { 0, 0, 400, 300 } };
    Rectangle                    out{};
    // Free already: kept.
    REQUIRE(Ui::FreeSpot({ 500, 0, 200, 200 }, others, 1280, 720, 8, out));
    CHECK(out.x == 500);
    CHECK(out.y == 0);
    // On top of the other: beside it, the gap away, rather than somewhere far.
    REQUIRE(Ui::FreeSpot({ 100, 50, 200, 200 }, others, 1280, 720, 8, out));
    CHECK_FALSE(Ui::Overlapping(out, others[0]));
    CHECK(((out.x == 408 && out.y == 50) || (out.x == 100 && out.y == 308)));
    // No room on the screen at all: false, and the place asked for.
    CHECK_FALSE(Ui::FreeSpot({ 0, 0, 300, 300 }, { { 0, 0, 400, 400 } }, 400, 400, 8, out));
    // ...where LeastCovering still finds the place that hides least.
    const Rectangle least =
        Ui::LeastCovering({ 100, 100, 300, 300 }, { { 0, 0, 300, 400 } }, 500, 400, 8);
    CHECK(least.x == 200);
}

TEST_CASE("Desk: a window that opens over another finds room; one the player placed stays")
{
    DeskLayout d;
    d.SetScreen(1280, 720);
    const int a = d.Add(Panel("a", Anchor::TopLeft, { 100, 100, 300, 300 }), true);
    const int b = d.Add(Panel("b", Anchor::TopLeft, { 200, 150, 300, 300 }), false);
    d.Arrange();
    CHECK(d.Rect(a).x == 100);  // first open: its own place

    d.SetOpen(b, true);
    d.Raise(b);
    d.Arrange();
    CHECK_FALSE(Ui::Overlapping(d.Rect(a), d.Rect(b)));
    CHECK(d.TakeChanged());  // where it went is kept, like a move

    // Closed and opened again where the player put it -- over a -- it stays there.
    d.SetRect(b, { 150, 120, 300, 300 });
    d.Settle(b);
    d.SetOpen(b, false);
    d.SetOpen(b, true);
    d.Arrange();
    CHECK(d.Rect(b).x == 150);
    CHECK(d.Rect(b).y == 120);
}

TEST_CASE("Desk: chat opens clear of the menu in a crowded dock at 150% (#710)")
{
    DeskLayout d;
    d.SetScreen(1280, 720);
    d.SetUnit(1.5f);
    d.SetGap(7.0f);
    d.SetContext("docked", true);
    WindowSpec menu = Surface("menu", Layer::Modal, EscRule::Ignore);
    menu.snapTarget = true;
    const int bar = d.Add(menu, true);
    d.SetRect(bar, { 0, 0, 96, 720 });
    WindowSpec chat = Panel("chat_docked", Anchor::TopRight, { 8, 96, 400, 320 });
    chat.context = "docked";
    chat.resizable = true;
    chat.minSize = { 280, 130 };
    const int h = d.Add(chat, false);

    SUBCASE("the station and its market stack leave no free place")
    {
        // The visible station and stack already occupy the lower left and the right column.
        const int station = d.Add(Panel("station", Anchor::BottomLeft, { 64, 0, 264, 200 }), true);
        const int market = d.Add(Panel("market", Anchor::TopRight, { 0, 0, 520, 480 }), true);
        d.Arrange();
        const Rectangle a = d.Rect(station), b = d.Rect(market);
        d.SetOpen(h, true);
        d.Raise(h);
        d.Arrange();
        const Rectangle r = d.Rect(h);
        CHECK(r.x >= 96 + 7 * 1.5f);
        CHECK(r.width == 400 * 1.5f);
        CHECK(r.x + r.width <= 1280);
        CHECK(d.HitTest({ r.x + 2, r.y + 2 }) == h);
        CHECK(Equal(a, d.Rect(station)));
        CHECK(Equal(b, d.Rect(market)));
        CHECK(d.Save()["chat_docked"]["anchor"] == "top_right");

        // Only automatic placement avoids the strip. The player's choice still wins.
        const Rectangle chosen{ 48, 16, 600, 480 };
        d.SetRect(h, chosen);
        d.Settle(h);
        d.SetOpen(h, false);
        d.SetOpen(h, true);
        d.Arrange();
        CHECK(Equal(chosen, d.Rect(h)));
    }

    SUBCASE("a narrower screen can fit the minimum width beside the menu")
    {
        d.SetScreen(520, 720);
        d.SetOpen(h, true);
        d.Arrange();
        const Rectangle r = d.Rect(h);
        CHECK(r.x >= 96);
        CHECK(r.width >= 280 * 1.5f);
        CHECK(r.x + r.width <= 520);
    }
}

TEST_CASE("Desk: a resizable window placed for a smaller interface is made to fit the screen")
{
    DeskLayout d;
    d.SetScreen(1280, 720);
    d.SetUnit(1.25f);
    WindowSpec tall = Panel("tall", Anchor::TopLeft, { 72, 328, 264, 288 });
    tall.resizable = true;
    tall.minSize = { 180, 180 };
    const int h = d.Add(tall, true);
    d.Arrange();
    const Rectangle r = d.Rect(h);
    CHECK(r.y + r.height <= 720.0f);
    CHECK(r.height >= 180.0f * 1.25f);
}

TEST_CASE("Desk: a settings window keeps its place across sessions but is never found open")
{
    // #364: Settings came back open at every login, in front of the game.
    WindowSpec settings = Panel("settings", Anchor::Top, { 0, 100, 360, 330 });
    settings.reopen = false;
    const WindowSpec radar = Panel("radar", Anchor::TopLeft, { 56, 344, 264, 288 });
    DeskLayout       before;
    const int        s = before.Add(settings, false);
    const int        r = before.Add(radar, false);
    before.SetOpen(s, true);
    before.SetOpen(r, true);
    before.SetRect(s, { 100, 200, 360, 330 });
    before.Settle(s);

    DeskLayout after;
    const int  s2 = after.Add(settings, false);
    const int  r2 = after.Add(radar, false);
    after.Load(before.Save());
    CHECK_FALSE(after.IsOpen(s2));
    CHECK(after.IsOpen(r2));  // an ordinary window is found as it was left
    CHECK(Equal(after.Rect(s2), before.Rect(s)));
}

TEST_CASE("Desk: windows named as tabs of another start in its stack, whichever came first")
{
    // #364: docking put the market, the hangar and the missions on top of each other; by
    // default they are one stack at the market's place.
    WindowSpec missions = Panel("missions", Anchor::TopRight, { 316, 40, 300, 320 });
    missions.tabOf = "market";
    WindowSpec hangar = Panel("hangar", Anchor::TopRight, { 8, 368, 608, 300 });
    hangar.tabOf = "market";
    const WindowSpec market = Panel("market", Anchor::TopLeft, { 344, 96, 520, 500 });

    DeskLayout d;
    const int  m = d.Add(missions, true);  // before the window it is a tab of
    const int  k = d.Add(market, true);
    const int  h = d.Add(hangar, true);  // after it
    CHECK(d.FrameOf(k).size() == 3);
    CHECK(d.FrameOf(m) == d.FrameOf(h));
    CHECK(Equal(d.Rect(m), { 344, 96, 520, 500 }));
    CHECK(Equal(d.Rect(h), { 344, 96, 520, 500 }));
    CHECK_FALSE(d.TakeChanged());  // a default, not something the player arranged

    // Pulled out, it stays out until the layout is reset.
    d.Unstack(h);
    CHECK(d.FrameOf(h) == std::vector<int>{ h });
    d.Reset();
    CHECK(d.FrameOf(k).size() == 3);

    // A saved layout that names the windows is the truth about them.
    d.Unstack(h);
    DeskLayout after;
    after.Add(missions, true);
    after.Add(market, true);
    const int h2 = after.Add(hangar, true);
    after.Load(d.Save());
    CHECK(after.FrameOf(h2) == std::vector<int>{ h2 });
}
