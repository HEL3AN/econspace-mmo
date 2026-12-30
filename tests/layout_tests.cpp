#include <doctest/doctest.h>

#include "ui/Layout.h"

#include <string>
#include <string_view>

// Ui::Layout (#297): rows and columns solved by Clay, held here without a window. Text is
// measured by a stand-in -- half the font size per character, the font size tall -- since
// a real font needs a GPU to load, and a CI runner has none.

using Ui::Align;
using Ui::Box;
using Ui::DrawCommand;
using Ui::Layout;
using Ui::Size;
using Ui::TextStyle;

namespace
{
void Monospaced(Layout& l)
{
    l.SetMeasure([](Ui::Face, float px, std::string_view text)
                 { return Vector2{ 0.5f * px * (float)text.size(), px }; });
}

int Count(const std::vector<DrawCommand>& cmds, DrawCommand::Kind kind)
{
    int n = 0;
    for (const DrawCommand& c : cmds)
        n += c.kind == kind ? 1 : 0;
    return n;
}

const Rectangle AREA{ 100.0f, 50.0f, 300.0f, 200.0f };
}  // namespace

TEST_CASE("long identifiers wrap intact without changing ordinary words or losing a code point")
{
    Layout l;
    Monospaced(l);
    TextStyle style;
    style.size = 16;
    for (float scale : { 1.0f, 1.5f, 2.5f })
    {
        l.Begin(AREA, scale);
        CHECK(l.BreakLongWords("one  four\ntwo", style, 32) == "one  four\ntwo");
        CHECK(l.BreakLongWords("to abcdefghij zz abcde", style, 32) ==
              "to abcd\nefgh\nij zz abcd\ne");
        CHECK(l.BreakLongWords("abcéx", style, 32) == "abc\néx");
        CHECK(l.BreakLongWords("abc", style, 1) == "a\nb\nc");
        CHECK(l.BreakLongWords("pilot", style, 0) == "pilot");
        l.End();
    }
}

TEST_CASE("growing siblings share what their row has left")
{
    Layout l;
    Monospaced(l);
    l.Begin(AREA, 1.0f);
    l.Row(Box().GrowX().Gap(10.0f),
          [&]
          {
              l.Open(Box().Id("fixed").Width(Size::Fixed(40.0f)).Height(Size::Fixed(20.0f)));
              l.Close();
              l.Open(Box().Id("a").GrowX().Height(Size::Fixed(20.0f)));
              l.Close();
              l.Open(Box().Id("b").GrowX().Height(Size::Fixed(20.0f)));
              l.Close();
          });
    l.End();
    CHECK_MESSAGE(l.LastError().empty(), l.LastError());

    const Rectangle f = l.BoxOf("fixed"), a = l.BoxOf("a"), b = l.BoxOf("b");
    // In screen coordinates: the layout starts at the area's corner.
    CHECK(f.x == doctest::Approx(100.0f));
    CHECK(f.y == doctest::Approx(50.0f));
    CHECK(f.width == doctest::Approx(40.0f));
    // 300 - 40 - two gaps of 10, halved.
    CHECK(a.width == doctest::Approx(120.0f));
    CHECK(b.width == doctest::Approx(120.0f));
    CHECK(b.x == doctest::Approx(100.0f + 40.0f + 10.0f + 120.0f + 10.0f));
}

TEST_CASE("sizes, padding and gaps are in units, and a unit is the scale in pixels")
{
    Layout l;
    Monospaced(l);
    l.Begin({ 0.0f, 0.0f, 600.0f, 400.0f }, 1.5f);
    l.Column(Box().Id("outer").Pad(10.0f).Gap(4.0f),
             [&]
             {
                 l.Open(Box().Id("one").Width(Size::Fixed(100.0f)).Height(Size::Fixed(20.0f)));
                 l.Close();
                 l.Open(Box().Id("two").Width(Size::Fixed(100.0f)).Height(Size::Fixed(20.0f)));
                 l.Close();
             });
    l.End();
    const Rectangle one = l.BoxOf("one"), two = l.BoxOf("two"), outer = l.BoxOf("outer");
    CHECK(one.x == doctest::Approx(15.0f));
    CHECK(one.width == doctest::Approx(150.0f));
    CHECK(two.y == doctest::Approx(15.0f + 30.0f + 6.0f));
    // The column fits what is in it: two rows, a gap, and the padding round them.
    CHECK(outer.height == doctest::Approx(15.0f + 30.0f + 6.0f + 30.0f + 15.0f));
}

TEST_CASE("text is measured in the layout's font size and drawn at the scaled one")
{
    Layout l;
    Monospaced(l);
    l.Begin(AREA, 2.0f);
    l.Row(Box().Id("row"), [&] { l.Text("abcd", TextStyle::Body()); });
    const std::vector<DrawCommand>& cmds = l.End();
    REQUIRE(Count(cmds, DrawCommand::Kind::Text) == 1);
    for (const DrawCommand& c : cmds)
        if (c.kind == DrawCommand::Kind::Text)
        {
            const float px = Ui::CurrentTheme().fontSize.body * 2.0f;
            CHECK(c.px == doctest::Approx(px));
            CHECK(c.text == "abcd");
            CHECK(c.box.width == doctest::Approx(0.5f * px * 4.0f));
        }
}

TEST_CASE("wrapped text takes more lines in a narrower window")
{
    const std::string words = "the quick brown fox jumps over the lazy dog";
    auto              lines = [&](float width)
    {
        Layout l;
        Monospaced(l);
        l.Begin({ 0.0f, 0.0f, width, 400.0f }, 1.0f);
        l.Text(words, TextStyle::Body().Wrap());
        return Count(l.End(), DrawCommand::Kind::Text);
    };
    CHECK(lines(1000.0f) == 1);
    CHECK(lines(150.0f) > 1);
    CHECK(lines(80.0f) > lines(150.0f));
}

TEST_CASE("a field puts its value at the far end of the row")
{
    Layout l;
    Monospaced(l);
    l.Begin(AREA, 1.0f);
    l.Field("Speed", "120", WHITE);
    const std::vector<DrawCommand>& cmds = l.End();
    float                           valueRight = 0.0f, labelLeft = 1e9f;
    for (const DrawCommand& c : cmds)
    {
        if (c.kind != DrawCommand::Kind::Text)
            continue;
        if (c.text == "120")
            valueRight = c.box.x + c.box.width;
        if (c.text == "Speed")
            labelLeft = c.box.x;
    }
    CHECK(labelLeft == doctest::Approx(AREA.x));
    CHECK(valueRight == doctest::Approx(AREA.x + AREA.width));
}

TEST_CASE("a primary action, a selection and a disabled command have distinct surfaces")
{
    Layout l;
    Monospaced(l);
    const Ui::Theme& t = Ui::CurrentTheme();
    const auto       same = [](Color a, Color b)
    { return a.r == b.r && a.g == b.g && a.b == b.b && a.a == b.a; };
    auto frame = [&](Layout::Pointer pointer)
    {
        l.Begin(AREA, 1.0f, pointer);
        l.Column(Box().Grow(),
                 [&]
                 {
                     l.Button("keep", "Hold", true);
                     l.Button("apply", "Apply", Ui::ButtonRole::Primary);
                     CHECK_FALSE(l.Button("buy", "Buy", Ui::ButtonRole::Primary, false));
                 });
        return l.End();
    };
    const auto cmds = frame({});
    int        actions = 0, selections = 0, labels = 0;
    for (const DrawCommand& c : cmds)
    {
        if (c.kind == DrawCommand::Kind::Rect)
        {
            if (same(c.color, Ui::CommandFill(t, false, true)))
            {
                if (c.paint & Ui::PAINT_MARK)
                    actions++;
                else
                    selections++;
            }
        }
        if (c.kind == DrawCommand::Kind::Text && c.text == "Apply")
        {
            CHECK(same(c.color, t.colors.titleText));
            labels++;
        }
    }
    CHECK(actions == 1);
    CHECK(selections == 1);
    CHECK(labels == 1);
    const Rectangle b = l.BoxOf("buy");
    frame({ true, { b.x + b.width * 0.5f, b.y + b.height * 0.5f }, true, true });

    // Switching the theme keeps a conventional primary button's contrast pair.
    const auto saved = t.style.panel;
    Ui::MutableTheme().style.panel = Ui::PanelStyle::Flat;
    const auto solid = frame({});
    Ui::MutableTheme().style.panel = saved;
    actions = selections = labels = 0;
    for (const DrawCommand& c : solid)
    {
        if (c.kind == DrawCommand::Kind::Rect)
        {
            CHECK((c.paint & Ui::PAINT_MARK) == 0);
            actions += same(c.color, t.colors.accent);
            selections += same(c.color, t.colors.selected);
        }
        if (c.kind == DrawCommand::Kind::Text && c.text == "Apply")
        {
            CHECK(same(c.color, t.colors.onAccent));
            labels++;
        }
    }
    CHECK(actions == 1);
    CHECK(selections == 1);
    CHECK(labels == 1);
}

TEST_CASE("a command icon follows the label's state and the click belongs to its target")
{
    Layout l;
    Monospaced(l);
    const auto& colors = Ui::CurrentTheme().colors;
    Rectangle   icon{};
    Color       ink{};
    auto frame = [&](std::string_view id, Ui::ButtonRole role, bool enabled, Layout::Pointer p)
    {
        l.Begin(AREA, 1.5f, p);
        const bool  clicked = l.Button(id, "Lock", role, enabled, Ui::Icon::Lock);
        const auto& cmds = l.End();
        REQUIRE(Count(cmds, DrawCommand::Kind::Text) == 1);
        int   icons = 0;
        Color label{};
        for (const DrawCommand& c : cmds)
        {
            if (c.icon)
            {
                CHECK(*c.icon == Ui::Icon::Lock);
                icon = c.box;
                ink = c.color;
                icons++;
            }
            if (c.kind == DrawCommand::Kind::Text)
                label = c.color;
        }
        REQUIRE(icons == 1);
        CHECK(ColorIsEqual(ink, label));
        return clicked;
    };
    using Ui::ButtonRole;
    CHECK_FALSE(frame("lock-1", ButtonRole::Normal, true, {}));
    CHECK(ColorIsEqual(ink, colors.text));
    Layout::Pointer p{ true, { icon.x + icon.width / 2, icon.y + icon.height / 2 }, false, false };
    CHECK_FALSE(frame("lock-1", ButtonRole::Normal, true, p));
    CHECK(ColorIsEqual(ink, colors.accent));
    p.pressed = p.down = true;
    CHECK(frame("lock-1", ButtonRole::Primary, true, p));
    CHECK(ColorIsEqual(ink, colors.titleText));
    CHECK_FALSE(frame("lock-2", ButtonRole::Primary, true, p));  // same slot, new ship
    CHECK(frame("lock-2", ButtonRole::Primary, true, p));
    CHECK_FALSE(frame("lock-2", ButtonRole::Primary, false, p));
    CHECK(ink.a < colors.dim.a);
}

TEST_CASE("a narrow command wraps its label beside the icon")
{
    Layout l;
    Monospaced(l);
    for (float scale : { 1.0f, 1.5f })
    {
        const Rectangle area{ AREA.x, AREA.y, 76 * scale, AREA.height };
        l.Begin(area, scale);
        l.Button("hold", "Hold range", Ui::ButtonRole::Normal, true, Ui::Icon::Hold);
        const auto& cmds = l.End();
        CHECK_MESSAGE(l.LastError().empty(), l.LastError());
        const Rectangle button = l.BoxOf("hold");
        CHECK(button.width <= area.width);
        Rectangle icon{};
        for (const DrawCommand& c : cmds)
            if (c.icon == Ui::Icon::Hold)
                icon = c.box;
        REQUIRE(icon.width > 0);
        CHECK(icon.width == doctest::Approx(icon.height));
        CHECK(icon.x >= button.x);
        REQUIRE(Count(cmds, DrawCommand::Kind::Text) > 1);
        for (const DrawCommand& c : cmds)
            if (c.kind == DrawCommand::Kind::Text)
            {
                CHECK(c.box.x >= icon.x + icon.width);
                CHECK(c.box.x + c.box.width <= button.x + button.width + 0.5f);
                CHECK(c.box.y + c.box.height <= button.y + button.height + 0.5f);
            }
    }
}

TEST_CASE("a segmented bar keeps ten fixed cells and fills a fraction of the last one")
{
    Layout           l;
    const Ui::Theme& t = Ui::CurrentTheme();
    REQUIRE(t.style.bar == Ui::BarStyle::Segmented);
    for (float scale : { 1.0f, 1.5f })
    {
        std::vector<Rectangle> empty;
        for (float fraction : { 0.0f, 0.375f, 1.0f })
        {
            CAPTURE(scale);
            CAPTURE(fraction);
            l.Begin(AREA, scale);
            l.Bar(fraction, t.colors.good);
            std::vector<Rectangle> cells, fills;
            for (const DrawCommand& c : l.End())
                if (c.kind == DrawCommand::Kind::Rect)
                {
                    if (ColorIsEqual(c.color, t.colors.track))
                        cells.push_back(c.box);
                    if (ColorIsEqual(c.color, t.colors.good))
                        fills.push_back(c.box);
                }
            REQUIRE(cells.size() == 10);
            REQUIRE(fills.size() == (fraction == 0 ? 0u : fraction == 1 ? 10u : 4u));
            if (fraction == 0)
                empty = cells;
            for (size_t i = 0; i < cells.size(); ++i)
            {
                CHECK(cells[i].x == doctest::Approx(empty[i].x));
                CHECK(cells[i].width == doctest::Approx(empty.front().width));
                if (i > 0)
                    CHECK(cells[i].x > cells[i - 1].x + cells[i - 1].width);
                if (i < fills.size())
                {
                    const float part = fraction == 0.375f && i == 3 ? 0.75f : 1.0f;
                    CHECK(fills[i].x == doctest::Approx(cells[i].x));
                    CHECK(fills[i].width == doctest::Approx(part * cells[i].width));
                }
            }
        }
    }
}

TEST_CASE("instrument labels reflow and a gauge keeps tabular digits at either scale")
{
    Layout l;
    Monospaced(l);
    for (float scale : { 1.0f, 1.5f })
    {
        l.Begin({ 0, 0, 155 * scale, 400 * scale }, scale);
        l.Column(Box().Grow(),
                 [&]
                 {
                     l.Subject("Sola Deep Space Shipyard", "Trade hub");
                     l.Gauge("Shields", 0.375f, WHITE, "waits 5s");
                     l.Gauge("Hull", 1.1f, WHITE);
                 });
        int  readings = 0;
        bool note = false;
        for (const DrawCommand& c : l.End())
        {
            if (c.kind != DrawCommand::Kind::Text)
                continue;
            CHECK(c.box.x + c.box.width <= 155 * scale + 1);
            if (c.text == "38%" || c.text == "100%")
            {
                CHECK(c.face == Ui::Face::Numbers);
                readings++;
            }
            note = note || c.text == "waits 5s";
        }
        CHECK(note);
        CHECK(readings == 2);
        CHECK(l.LastError().empty());
    }
}

TEST_CASE("three defensive layers fit in a narrow target window")
{
    Layout l;
    l.SetMeasure([](Ui::Face, float px, std::string_view text)
                 { return Vector2{ 0.7f * px * (float)text.size(), px }; });
    for (float scale : { 1.0f, 1.5f })
    {
        l.Begin({ 0, 0, 205 * scale, 120 * scale }, scale);
        l.Row(Box().GrowX().Gap(8),
              [&]
              {
                  for (const char* label : { "Shield", "Armour", "Hull" })
                      l.Gauge(label, 1, WHITE, {}, true);
              });
        int readings = 0;
        for (const DrawCommand& c : l.End())
        {
            CHECK(c.box.x + c.box.width <= 205 * scale + 1);
            if (c.kind == DrawCommand::Kind::Text && c.text == "100%")
                readings++;
        }
        CHECK(readings == 3);
    }
}

TEST_CASE("a scaled window switch keeps its icon and label in the allotted slot")
{
    Layout l;
    Monospaced(l);
    for (float scale : { 1.0f, 1.5f, 2.0f })
        for (float height : { 40.0f, 24.0f, 10.0f })
        {
            l.Begin(AREA, scale);
            l.WindowSwitch("board", "Contracts", true, true, { 64, height }, "Board");
            const auto& cmds = l.End();
            CHECK(l.LastError().empty());
            const Rectangle slot = l.BoxOf("board"), icon = l.BoxOf("board", 1);
            CHECK(slot.width == doctest::Approx(64 * scale));
            CHECK(slot.height == doctest::Approx(height * scale));
            REQUIRE(icon.width > 0);
            CHECK(icon.width == doctest::Approx(icon.height));
            CHECK(icon.x >= slot.x);
            CHECK(icon.y >= slot.y);
            CHECK(icon.y + icon.height <= slot.y + slot.height);
            CHECK(Count(cmds, DrawCommand::Kind::Text) == (height == 10 ? 0 : 1));
            for (const DrawCommand& c : cmds)
                if (c.kind == DrawCommand::Kind::Text)
                {
                    CHECK(c.box.x + c.box.width <= slot.x + slot.width);
                    if (height == 40)
                    {
                        CHECK(c.text == "Contracts");
                        CHECK(c.box.y >= icon.y + icon.height);
                    }
                    else
                    {
                        CHECK(c.text == "Board");
                        CHECK(c.box.x >= icon.x + icon.width);
                    }
                }
        }
}

TEST_CASE("a flat menu keeps a tab's mark but drops its fill behind another window")
{
    auto&      panel = Ui::MutableTheme().style.panel;
    const auto saved = panel;
    panel = Ui::PanelStyle::Flat;
    Layout l;
    Monospaced(l);
    for (bool shown : { false, true })
    {
        l.Begin(AREA, 1.5f);
        l.WindowSwitch("market", "Market", true, shown, { 64, 40 });
        const auto& cmds = l.End();
        CHECK(Count(cmds, DrawCommand::Kind::Text) == 1);
        CHECK(Count(cmds, DrawCommand::Kind::Rect) == (shown ? 2 : 1));
    }
    panel = saved;
}

TEST_CASE("an overlay menu marks an open window without a plate, even under the pointer")
{
    auto&      panel = Ui::MutableTheme().style.panel;
    const auto saved = panel;
    panel = Ui::PanelStyle::Overlay;
    Layout l;
    Monospaced(l);
    auto frame = [&](bool open, bool shown, bool hover)
    {
        l.Begin(AREA, 1.5f, { hover, { AREA.x + 10, AREA.y + 10 } });
        CHECK(l.Hovered("settings") == hover);
        l.WindowSwitch("settings", "Settings", open, shown, { 64, 40 });
        const auto& cmds = l.End();
        CHECK(Count(cmds, DrawCommand::Kind::Text) == 1);
        CHECK(Count(cmds, DrawCommand::Kind::Border) == 0);
        CHECK(Count(cmds, DrawCommand::Kind::Rect) == (open ? 1 : 0));
        int alpha = 0;
        for (const auto& c : cmds)
            if (c.kind == DrawCommand::Kind::Rect)
            {
                CHECK(c.box.x == doctest::Approx(AREA.x));
                CHECK(c.box.width == doctest::Approx(l.U(Ui::CurrentTheme().metrics.tabMark)));
                alpha = c.color.a;
            }
        return alpha;
    };
    for (bool hover : { false, true })
    {
        CHECK(frame(false, false, hover) == 0);
        const int behind = frame(true, false, hover);
        CHECK(behind > 0);
        CHECK(frame(true, true, hover) > behind);
    }
    panel = saved;
}

TEST_CASE("a switch click belongs to its window, even when docking replaces the same slot")
{
    Layout l;
    Monospaced(l);
    auto frame = [&](bool flying, Layout::Pointer p)
    {
        l.Begin(AREA, 1.5f, p);
        CHECK_FALSE(l.WindowSwitch("status", "Status", false, false, { 64, 24 }));
        const bool clicked = flying
                                 ? l.WindowSwitch("flight", "Flight", true, true, { 64, 24 })
                                 : l.WindowSwitch("station", "Station", false, false, { 64, 24 });
        l.End();
        return clicked;
    };
    CHECK_FALSE(frame(true, {}));
    const Rectangle icon = l.BoxOf("flight", 1);
    Layout::Pointer p{ true, { icon.x + icon.width / 2, icon.y + icon.height / 2 }, true, true };
    CHECK(frame(true, p));
    CHECK_FALSE(frame(false, p));  // the click was over Flight, not Station
    CHECK(frame(false, p));
    p.owned = false;
    CHECK_FALSE(frame(false, p));
}

TEST_CASE("a click lands on what the previous frame put under the mouse, and only if owned")
{
    Layout l;
    Monospaced(l);
    auto frame = [&](Layout::Pointer p)
    {
        l.Begin(AREA, 1.0f, p);
        const bool clicked = l.Button("ok", "OK");
        l.End();
        return clicked;
    };
    Layout::Pointer none;
    CHECK_FALSE(frame(none));  // the first frame places the button
    const Rectangle b = l.BoxOf("ok");
    REQUIRE(b.width > 0.0f);

    Layout::Pointer p;
    p.owned = true;
    p.pos = { b.x + b.width * 0.5f, b.y + b.height * 0.5f };
    p.pressed = true;
    p.down = true;
    CHECK(frame(p));

    p.owned = false;  // another window is in front
    CHECK_FALSE(frame(p));

    p.owned = true;
    p.pos = { b.x - 5.0f, b.y };  // beside it
    CHECK_FALSE(frame(p));
}

TEST_CASE("content taller than its scrolling box is clipped, not spilled")
{
    Layout l;
    Monospaced(l);
    l.Begin({ 0.0f, 0.0f, 200.0f, 100.0f }, 1.0f);
    l.Column(Box().Id("list").Grow().ScrollY(),
             [&]
             {
                 for (int i = 0; i < 20; i++)
                     l.Text("row", TextStyle::Body());
             });
    const std::vector<DrawCommand>& cmds = l.End();
    CHECK(Count(cmds, DrawCommand::Kind::ClipBegin) == 1);
    CHECK(Count(cmds, DrawCommand::Kind::ClipEnd) == 1);
    CHECK(l.BoxOf("list").height == doctest::Approx(100.0f));
}

TEST_CASE("returning to the top of an overflowing list moves only the requested view (#708)")
{
    Layout l;
    Monospaced(l);
    const Rectangle area{ 0.0f, 0.0f, 200.0f, 160.0f };
    auto            lists = [&]
    {
        for (uint32_t i = 0; i < 2; ++i)
            l.Scroll(Box().Id("view", i).Grow(),
                     [&]
                     {
                         l.Open(Box().Id("rows", i).GrowX().Height(Size::Fixed(240.0f)));
                         l.Close();
                     });
        l.End();
    };
    l.Begin(area, 1.0f);
    lists();
    l.Begin(area, 1.0f);
    REQUIRE_FALSE(l.ScrollAtEnd("view"));
    REQUIRE_FALSE(l.ScrollAtEnd("view", 1));
    l.ScrollToEnd("view");
    l.ScrollToEnd("view", 1);
    lists();
    l.Begin(area, 1.0f);
    lists();  // the indicators now have their measured extents
    REQUIRE(l.BoxOf("rows", 1).y < l.BoxOf("view", 1).y);

    l.Begin(area, 1.0f);
    REQUIRE(l.ScrollAtEnd("view", 1));
    l.ScrollToStart("view", 1);
    CHECK_FALSE(l.ScrollAtEnd("view", 1));
    CHECK(l.ScrollAtEnd("view"));
    lists();
    CHECK(l.BoxOf("rows", 1).y == doctest::Approx(l.BoxOf("view", 1).y));
    CHECK(l.BoxOf("rows").y < l.BoxOf("view").y);
    CHECK_MESSAGE(l.LastError().empty(), l.LastError());
}

TEST_CASE("what scrolls is laid out as wide as its view, and no wider")
{
    // A scrolling box clips sideways as well, and a clipped axis lets children be as wide as
    // they like: the selected-item window's rows ran off its right edge once it had to
    // scroll. Its children now go in a column the width of the view, so a row of them fits,
    // and wrapped text wraps there. Both kinds: a bare ScrollY box, and Scroll with its
    // indicator beside the view.
    auto frame = [](Layout& l, bool indicator)
    {
        l.Begin({ 0.0f, 0.0f, 200.0f, 100.0f }, 1.0f);
        auto rows = [&]
        {
            for (int i = 0; i < 12; i++)
                l.Row(Box().Id("row", (uint32_t)i).GrowX(),
                      [&]
                      {
                          l.Text("a line long enough to have to wrap inside the window",
                                 TextStyle::Body().Wrap());
                      });
        };
        if (indicator)
            l.Scroll(Box().Id("view").Grow().Pad(6.0f, 0.0f), rows);
        else
            l.Column(Box().Id("view").Grow().ScrollY().Pad(6.0f, 0.0f), rows);
        l.End();
    };
    for (bool indicator : { false, true })
    {
        CAPTURE(indicator);
        Layout l;
        Monospaced(l);
        frame(l, indicator);  // the first frame has no view to measure
        frame(l, indicator);
        CHECK_MESSAGE(l.LastError().empty(), l.LastError());
        const Rectangle view = l.BoxOf("view");
        CHECK(view.width <= 200.0f + 0.5f);
        if (indicator)
            CHECK(view.width < 200.0f - 0.5f);  // the indicator's room is beside it
        const Rectangle row = l.BoxOf("row", 0);
        CHECK(row.width == doctest::Approx(view.width - 12.0f));
        CHECK(row.x + row.width <= view.x + view.width + 0.5f);
    }
}

TEST_CASE("a button whose label does not fit wraps it rather than run past its row")
{
    Layout l;
    Monospaced(l);
    for (int pass = 0; pass < 2; pass++)
    {
        l.Begin({ 0.0f, 0.0f, 160.0f, 200.0f }, 1.0f);
        l.Row(Box().Id("buttons").GrowX(),
              [&]
              {
                  l.Button("a", "Everyone not on the list");
                  l.Button("b", "Hold");
              });
        l.End();
    }
    const Rectangle a = l.BoxOf("a"), b = l.BoxOf("b");
    CHECK(b.x + b.width <= 160.0f + 0.5f);
    CHECK(a.height > b.height - 0.5f);
}

TEST_CASE("two elements with one id are reported, not silently merged")
{
    Layout l;
    Monospaced(l);
    l.Begin(AREA, 1.0f);
    l.Open(Box().Id("same"));
    l.Close();
    l.Open(Box().Id("same"));
    l.Close();
    l.End();
    CHECK_FALSE(l.LastError().empty());
}

TEST_CASE("two layouts keep their own state")
{
    Layout a, b;
    Monospaced(a);
    Monospaced(b);
    a.Begin(AREA, 1.0f);
    a.Open(Box().Id("x").Width(Size::Fixed(10.0f)).Height(Size::Fixed(10.0f)));
    a.Close();
    a.End();
    b.Begin(AREA, 1.0f);
    b.Open(Box().Id("x").Width(Size::Fixed(50.0f)).Height(Size::Fixed(10.0f)));
    b.Close();
    b.End();
    CHECK(a.BoxOf("x").width == doctest::Approx(10.0f));
    CHECK(b.BoxOf("x").width == doctest::Approx(50.0f));
}

TEST_CASE("a layout measures its text again once the fonts have changed")
{
    // Clay keeps what each word measured. After a theme switch the same face at the same size
    // is another font, and a width kept from the old one cut values short (#297).
    Layout l;
    float  perChar = 0.5f;
    l.SetMeasure([&perChar](Ui::Face, float px, std::string_view text)
                 { return Vector2{ perChar * px * (float)text.size(), px }; });
    auto width = [&]
    {
        l.Begin(AREA, 1.0f);
        l.Row(Box().Id("row"), [&] { l.Text("abcd", TextStyle::Body()); });
        l.End();
        return l.BoxOf("row").width;
    };
    const float before = width();
    perChar = 1.0f;
    CHECK(width() == doctest::Approx(before));  // the same fonts: the kept measure stands
    Ui::LoadFonts(Ui::FontFiles{});  // no files: nothing is read, but the fonts are new ones
    Ui::UnloadFonts();
    CHECK(width() == doctest::Approx(2.0f * before));
}

TEST_CASE("a sidebar sized to its tabs keeps the last tab inside at fractional scales")
{
    Layout l;
    Monospaced(l);
    const std::vector<std::string> labels{ "Route", "Favourites", "Legend", "Charts" };
    int                            selected = 0;
    for (float scale : { 1.0f, 1.25f, 1.5f, 2.0f })
    {
        l.Begin({ 0, 0, 1200, 300 }, scale);
        const float width = l.TabsWidth(labels);
        l.Column(Box().Id("panel").Width(Size::Fixed(width)),
                 [&] { l.Tabs("tabs", labels, selected); });
        l.End();
        const Rectangle panel = l.BoxOf("panel"), last = l.BoxOf("tabs", 3);
        CHECK(last.width > 0);
        CHECK(last.x + last.width <= panel.x + panel.width);
        CHECK(panel.x + panel.width - (last.x + last.width) < (float)labels.size() + 1);
    }
}

TEST_CASE("a theme's renderer tokens reach the draw commands")
{
    Ui::Theme&      t = Ui::MutableTheme();
    const Ui::Theme saved = t;
    t.style.corner = Ui::Corner::Chamfer;
    t.metrics.radius = 6.0f;
    t.style.divider = Ui::LineStyle::Dashed;
    t.style.bar = Ui::BarStyle::Striped;
    t.style.glow = 0.5f;

    Layout l;
    Monospaced(l);
    l.Begin(AREA, 1.0f);
    l.Column(Box().Grow(),
             [&]
             {
                 l.Button("b", "Go", true);
                 l.Divider();
                 l.Bar(0.5f, t.colors.good);
             });
    bool chamferedButton = false, dashed = false, striped = false, glowing = false;
    for (const DrawCommand& c : l.End())
    {
        if (c.kind != DrawCommand::Kind::Rect)
            continue;
        chamferedButton = chamferedButton || ((c.paint & Ui::PAINT_CHAMFER) && c.radius == 6.0f);
        dashed = dashed || (c.paint & Ui::PAINT_DASHED);
        striped = striped || (c.paint & Ui::PAINT_STRIPED);
        // The lit button glows in the accent, not in its own dark fill.
        glowing = glowing || ((c.paint & Ui::PAINT_GLOW) && c.glow.r == t.colors.accent.r &&
                              c.glow.a == t.colors.accent.a);
    }
    t = saved;
    CHECK(chamferedButton);
    CHECK(dashed);
    CHECK(striped);
    CHECK(glowing);
}
