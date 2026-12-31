#include <doctest/doctest.h>

#include "sim/Overview.h"
#include "ui/Desk.h"
#include "ui/DeskLayout.h"
#include "ui/Focus.h"
#include "ui/Layout.h"
#include "ui/Units.h"

#include <string>
#include <string_view>
#include <vector>

// The widget library on Ui::Layout (#297): tables, tabs, scrolling, fields, sliders,
// tooltips, and the keyboard focus the desk routes. Held without a window -- text is measured
// by a stand-in, half the font size per character, since a real font needs a GPU.

using Ui::Box;
using Ui::Focus;
using Ui::KeyInput;
using Ui::Layout;
using Ui::Size;

namespace
{
void Monospaced(Layout& l)
{
    l.SetMeasure(
        [](Ui::Face, float px, std::string_view text) {
            return Vector2{ 0.5f * px * (float)text.size(), px };
        });
}

Vector2 Centre(Rectangle r)
{
    return { r.x + r.width * 0.5f, r.y + r.height * 0.5f };
}

Layout::Pointer At(Vector2 p, bool pressed = false, bool down = false)
{
    Layout::Pointer ptr;
    ptr.owned = true;
    ptr.pos = p;
    ptr.pressed = pressed;
    ptr.down = down || pressed;
    return ptr;
}

const Rectangle AREA{ 0.0f, 0.0f, 300.0f, 200.0f };

// A table of `n` rows, laid out once with the given pointer.
struct TableHarness
{
    Layout                   l;
    Ui::TableSort            sort;
    std::vector<std::string> names;
    bool                     reversible = false;
    Ui::TableEvents          last;
    std::vector<uint32_t>    keys;

    explicit TableHarness(int n)
    {
        Monospaced(l);
        for (int i = 0; i < n; i++)
            names.push_back("row " + std::to_string(i));
    }
    Ui::TableEvents Frame(const Layout::Pointer& p = Layout::Pointer())
    {
        Ui::TableSpec s;
        s.id = "t";
        s.columns = { { "name", Size::Grow(), Ui::Align::Start, true },
                      { "dist", Size::Fixed(60.0f), Ui::Align::End, true } };
        s.rows = (int)names.size();
        if (!keys.empty())
            s.rowKey = [&](int row) { return keys[row]; };
        s.cell = [&](int r, int c) {
            return Ui::Cell{ c == 0 ? names[r] : std::to_string(r * 10), WHITE };
        };
        s.sort = &sort;
        s.reversible = reversible;
        s.empty = "nothing here";
        l.Begin(AREA, 1.0f, p);
        last = l.Table(s);
        l.End();
        CHECK_MESSAGE(l.LastError().empty(), l.LastError());
        return last;
    }
};
}  // namespace

// --- The keyboard focus -------------------------------------------------------------------

TEST_CASE("Focus: one field holds the keyboard, and says why it lost it")
{
    Focus f;
    CHECK_FALSE(f.Taken());
    f.Take("map", "name");
    CHECK(f.Taken());
    CHECK(f.Holds("map", "name"));
    CHECK_FALSE(f.Holds("target", "name"));  // a field is known by its window as well

    f.Take("target", "range");  // another field takes it: the first one has lost it
    CHECK(f.TakeBlur("map", "name") == Focus::Blur::Elsewhere);
    CHECK(f.TakeBlur("map", "name") == Focus::Blur::None);  // said once

    f.Release(Focus::Blur::Cancel);  // Esc
    CHECK_FALSE(f.Taken());
    CHECK(f.TakeBlur("target", "range") == Focus::Blur::Cancel);
}

TEST_CASE("Focus: a field that stops being drawn lets the keyboard go")
{
    Focus f;
    f.Take("map", "name");
    f.EndFrame();  // taken this frame: as good as seen
    CHECK(f.Taken());
    f.Seen("map", "name");
    f.EndFrame();
    CHECK(f.Taken());
    f.EndFrame();  // not drawn: the map closed under it, or the system was named elsewhere
    CHECK_FALSE(f.Taken());
}

TEST_CASE("Focus: a press on the field that holds it is not a loss")
{
    Focus f;
    f.Take("target", "range");
    f.Release(Focus::Blur::Elsewhere);  // the desk: a press somewhere
    f.Take("target", "range");          // ...on the field itself
    CHECK(f.Holds("target", "range"));
    CHECK(f.TakeBlur("target", "range") == Focus::Blur::None);
}

TEST_CASE("Focus: closing a window lets go only if the field is in it")
{
    Focus f;
    f.Take("map", "name");
    f.ReleaseOwner("target", Focus::Blur::Elsewhere);
    CHECK(f.Taken());
    f.ReleaseOwner("map", Focus::Blur::Elsewhere);
    CHECK_FALSE(f.Taken());
}

TEST_CASE("EditText: typing, a limit, backspace, a filter, and Enter")
{
    std::string s;
    KeyInput    k;
    k.chars = "Alpha";
    CHECK(Ui::EditText(s, k, 24).changed);
    CHECK(s == "Alpha");

    k.chars = "beta";
    Ui::EditText(s, k, 7);
    CHECK(s == "Alphabe");  // no further than the limit

    KeyInput back;
    back.backspace = 2;
    Ui::EditText(s, back, 24);
    CHECK(s == "Alpha");

    std::string n;
    KeyInput    mixed;
    mixed.chars = "1a2.5";
    Ui::EditText(n, mixed, 24, [](char c) { return (c >= '0' && c <= '9') || c == '.'; });
    CHECK(n == "12.5");

    KeyInput enter;
    enter.enter = true;
    const Ui::EditResult r = Ui::EditText(n, enter, 24);
    CHECK(r.submitted);
    CHECK_FALSE(r.changed);
}

TEST_CASE("EditText: Cyrillic is opt-in and never bypasses a character filter")
{
    const KeyInput mixed{ u8"A\u042F\u0451?1" };
    std::string    text;
    CHECK(Ui::EditText(text, mixed, 12).rejected);
    CHECK(text == "A?1");
    text.clear();
    CHECK_FALSE(Ui::EditText(text, mixed, 5, nullptr, true).rejected);
    CHECK(text == mixed.chars);
    CHECK(Ui::EditText(text, KeyInput{ "x" }, 5, nullptr, true).rejected);
    CHECK(text == mixed.chars);
    text.clear();
    Ui::EditText(
        text, mixed, 12, [](char c) { return c >= '0' && c <= '9'; }, true);
    CHECK(text == "1");

    // A direction override, zero-width space, overlong slash and truncated letter.
    const KeyInput invalid{ "\xE2\x80\xAE\xE2\x80\x8B\xC0\xAF\xD0" };
    CHECK_FALSE(Ui::EditText(text, invalid, 12, nullptr, true).changed);
    CHECK(text == "1");
}

// --- Table, scrolling and tabs -------------------------------------------------------------

TEST_CASE("Table: a click on a heading sorts by it, and again turns it round only if allowed")
{
    TableHarness t(3);
    t.sort.column = 1;
    t.Frame();
    const Rectangle name = t.l.BoxOf("t~h", 0);
    REQUIRE(name.width > 0.0f);

    CHECK(t.Frame(At(Centre(name), true)).sorted);
    CHECK(t.sort.column == 0);
    CHECK_FALSE(t.sort.descending);

    // Again, on a table whose model always has the same order (the overview: hostiles first).
    CHECK_FALSE(t.Frame(At(Centre(name), true)).sorted);
    CHECK_FALSE(t.sort.descending);

    t.reversible = true;
    CHECK(t.Frame(At(Centre(name), true)).sorted);
    CHECK(t.sort.descending);
}

TEST_CASE("Picker: cycles in both directions and drops the arrows with one item")
{
    Layout l;
    Monospaced(l);
    int  selected = 0;
    auto draw = [&](int count, Layout::Pointer p = {})
    {
        l.Begin(AREA, 1.0f, p);
        selected = l.Picker("source", selected, count, [](int i) { return std::to_string(i); });
        int         arrows = 0;
        std::string label;
        for (const auto& cmd : l.End())
            if (cmd.kind == Ui::DrawCommand::Kind::Text)
            {
                if (cmd.text == "<" || cmd.text == ">")
                    ++arrows;
                else
                    label = cmd.text;
            }
        CHECK(arrows == (count > 1 ? 2 : 0));
        CHECK(label == (count ? std::to_string(selected) : "None"));
        CHECK(l.LastError().empty());
    };
    draw(3);
    const auto next = Centre(l.BoxOf("source/next"));
    draw(3, At(Centre(l.BoxOf("source/prev")), true));
    CHECK(selected == 2);
    draw(3, At(next, true));
    CHECK(selected == 0);
    draw(1, At(next, true));
    CHECK(selected == 0);
    draw(0);
    CHECK(selected == -1);
}

TEST_CASE("Table: selection and context menus follow the contact drawn before a range change")
{
    for (bool right : { false, true })
    {
        CAPTURE(right);
        auto pilot = [](int id, float range)
        {
            Proto::EntitySnapshot ship;
            ship.id = id;
            ship.kind = Proto::EntityKind::PlayerShip;
            ship.name = "Pilot " + std::to_string(id);
            ship.pos.x = range;
            return ship;
        };
        std::vector<Proto::EntitySnapshot> ships{ pilot(12, 50), pilot(45, 80), pilot(99, 100) };
        TableHarness                       t(0);
        auto                               frame = [&](Layout::Pointer pointer)
        {
            const auto rows = Overview::Build(ships, { 0, 0 }, Overview::Filter::Ships,
                                              Overview::Sort::Distance, {});
            t.names.clear();
            t.keys.clear();
            for (const auto& row : rows)
            {
                t.names.push_back(row.name);
                t.keys.push_back((uint32_t)row.entity->id);
            }
            return t.Frame(pointer);
        };
        frame({});
        const Rectangle contact = t.l.BoxOf("t~r", 45);
        REQUIRE(contact.height > 0);
        auto press = At(Centre(contact), !right);
        press.rightPressed = right;

        // Pilot 12 falls behind both others. The original press still belongs to 45.
        ships[0].pos.x = 150;
        const auto moved = frame(press);
        REQUIRE(t.keys == std::vector<uint32_t>{ 45, 99, 12 });
        CHECK(moved.clicked == (right ? -1 : 0));
        CHECK(moved.rightClicked == (right ? 0 : -1));

        // The row under the same point now shows 99, who leaves before the next press.
        ships[2] = pilot(61, 110);
        const auto gone = frame(press);
        REQUIRE(t.keys == std::vector<uint32_t>{ 45, 61, 12 });
        CHECK(gone.clicked == -1);
        CHECK(gone.rightClicked == -1);
        CHECK(gone.hovered == -1);
        const auto fresh = frame(press);
        CHECK((right ? fresh.rightClicked : fresh.clicked) == 1);
    }
}

TEST_CASE("Table: a row takes a left and a right click, and the columns line up")
{
    TableHarness t(5);
    t.Frame();
    const Rectangle row2 = t.l.BoxOf("t~r", 2);
    REQUIRE(row2.height > 0.0f);

    const Ui::TableEvents hover = t.Frame(At(Centre(row2)));
    CHECK(hover.hovered == 2);
    CHECK(hover.clicked == -1);

    CHECK(t.Frame(At(Centre(row2), true)).clicked == 2);

    Layout::Pointer right = At(Centre(row2));
    right.rightPressed = true;
    CHECK(t.Frame(right).rightClicked == 2);

    // The headings sit over their columns: the indicator's room is kept beside both.
    const Rectangle head = t.l.BoxOf("t~h", 1);
    CHECK(head.x + head.width <= AREA.width - t.l.ScrollGutter() + 0.5f);
}

TEST_CASE("Table: new cargo actions take back space even after the body filled the window")
{
    Layout l;
    Monospaced(l);
    Ui::TableSpec s;
    s.id = "goods";
    s.columns = { { "Goods", Size::Grow() } };
    s.rows = 20;
    s.rowHeight = 44.0f;
    s.cell = [](int, int) { return Ui::Cell{ "Iron", WHITE }; };
    auto frame = [&](float height, bool selected)
    {
        l.Begin({ 0, 0, 320, height }, 1.0f);
        l.Table(s);
        if (selected)
            l.Row(Box().Id("actions").GrowX().Height(Size::Fixed(80)), [] {});
        l.End();
        CHECK_MESSAGE(l.LastError().empty(), l.LastError());
        if (selected)
        {
            const Rectangle footer = l.BoxOf("actions");
            CHECK(footer.height == 80);
            CHECK(footer.y + footer.height <= height);
            const Rectangle body = l.BoxOf("goods~b");
            CHECK(body.y + body.height <= footer.y + 0.01f);
        }
    };
    frame(380, false);
    frame(380, false);
    frame(380, true);
    frame(230, true);
    frame(230, true);
    CHECK(l.BoxOf("goods~b").height == 2 * s.rowHeight);
    frame(380, true);
    frame(380, true);
    CHECK(l.BoxOf("goods~b").height == 6 * s.rowHeight);
}

TEST_CASE("Table: large contact icons scroll and take clicks in whole rows")
{
    Layout l;
    Monospaced(l);
    Ui::TableSpec s;
    s.id = "contacts";
    s.columns = { { "Object", Size::Grow(), Ui::Align::Start, false, true, 19.0f },
                  { "Range", Size::Fit(), Ui::Align::End } };
    s.rows = 20;
    s.rowHeight = 33.0f;
    s.cell = [](int r, int c)
    {
        if (c == 1)
            return Ui::Cell{ "1.25M", WHITE };
        Ui::Cell cell{ "Contact " + std::to_string(r), WHITE };
        cell.chip = WHITE;
        cell.chipIcon = r == 0 ? Ui::Icon::Ship : Ui::Icon::Station;
        return cell;
    };
    s.rowFill = [](int r) { return r == 0 ? GRAY : BLANK; };
    s.rowMark = [](int) { return RED; };
    auto frame = [&](Layout::Pointer pointer = {})
    {
        l.Begin({ 0, 0, 282, 145 }, 1.15f, pointer);
        const auto ev = l.Table(s);
        l.End();
        CHECK_MESSAGE(l.LastError().empty(), l.LastError());
        return ev;
    };
    frame();
    frame();
    const Rectangle first = l.BoxOf("contacts~r", 0);
    const Rectangle body = l.BoxOf("contacts~b");
    CHECK(first.height == 38);
    CHECK(body.height == 3 * first.height);
    bool icon = false, stripe = false;
    for (const Ui::DrawCommand& cmd : l.End())
    {
        if (cmd.icon == Ui::Icon::Ship)
        {
            icon = true;
            CHECK(cmd.box.height == 22);
            CHECK(cmd.box.y >= first.y);
            CHECK(cmd.box.y + cmd.box.height <= first.y + first.height);
        }
        if (cmd.kind == Ui::DrawCommand::Kind::Rect && cmd.color.r == RED.r &&
            cmd.color.g == RED.g && cmd.color.b == RED.b)
            stripe = true;
    }
    CHECK(icon);
    CHECK(stripe);
    CHECK(frame(At(Centre(first), true)).clicked == 0);
    Layout::Pointer wheel = At(Centre(body));
    wheel.wheel = -2.0f;
    frame(wheel);
    frame(At(Centre(body)));
    CHECK(l.BoxOf("contacts~r", 0).y < first.y);
    CHECK(frame(At(Centre(first), true)).clicked > 0);
}

TEST_CASE("Table: more rows than fit scroll with the wheel, and the indicator drags")
{
    TableHarness t(40);  // 40 rows of 20 units in a 200-unit window
    t.Frame();
    t.Frame();  // the second frame knows how tall the content is
    const Rectangle bar = t.l.BoxOf("t~b~bar");
    REQUIRE(bar.height > 0.0f);
    const float first = t.l.BoxOf("t~r", 0).y;

    // The wheel, over the rows.
    Layout::Pointer wheel = At(Centre(t.l.BoxOf("t~b")));
    wheel.wheel = -2.0f;
    t.Frame(wheel);
    t.Frame(At(Centre(t.l.BoxOf("t~b"))));
    CHECK(t.l.BoxOf("t~r", 0).y < first);

    // Dragging the indicator to the bottom shows the last row.
    t.Frame(At({ bar.x + bar.width * 0.5f, bar.y + 4.0f }, true));
    t.Frame(At({ bar.x + bar.width * 0.5f, bar.y + bar.height + 50.0f }, false, true));
    t.Frame(At({ bar.x + bar.width * 0.5f, bar.y + bar.height + 50.0f }, false, true));
    const Rectangle body = t.l.BoxOf("t~b");
    const Rectangle last = t.l.BoxOf("t~r", 39);
    CHECK(last.y + last.height <= body.y + body.height + 0.5f);
    CHECK(last.y >= body.y);
}

TEST_CASE("Table: a row scrolled out of sight does not take a click meant for the headings")
{
    TableHarness t(40);
    t.Frame();
    t.Frame();
    Layout::Pointer wheel = At(Centre(t.l.BoxOf("t~b")));
    wheel.wheel = -3.0f;
    t.Frame(wheel);
    t.Frame();
    const Rectangle       head = t.l.BoxOf("t~h", 1);
    const Ui::TableEvents ev = t.Frame(At(Centre(head), true));
    CHECK(ev.clicked == -1);
    CHECK(ev.sorted);
}

TEST_CASE("Table: a cell too long for its column is cut short with ..")
{
    TableHarness t(1);
    t.names[0] = std::string(200, 'x');
    t.Frame();
    t.Frame();  // the second frame knows how wide the column is
    bool found = false;
    for (const Ui::DrawCommand& c : t.l.End())  // the commands of the frame just laid out
    {
        if (c.kind == Ui::DrawCommand::Kind::Text && c.text.size() > 2 &&
            c.text.substr(c.text.size() - 2) == "..")
        {
            found = true;
            const float room = t.l.BoxOf("t~h", 0).width;
            CHECK(0.5f * c.px * (float)c.text.size() <= room);
        }
    }
    CHECK(found);
}

TEST_CASE("Table: a Fit column is as wide as its widest cell, on every row (#259)")
{
    Layout l;
    Monospaced(l);
    std::vector<std::string> dist = { "9", "12.5k", "480" };
    auto                     frame = [&]
    {
        Ui::TableSpec s;
        s.id = "t";
        s.columns = { { "name", Size::Grow(), Ui::Align::Start, true },
                      { "d", Size::Fit(), Ui::Align::End, true } };
        s.rows = (int)dist.size();
        s.cell = [&](int r, int c) { return Ui::Cell{ c == 0 ? "row" : dist[r], WHITE }; };
        l.Begin(AREA, 1.0f, Layout::Pointer());
        l.Table(s);
        const std::vector<Ui::DrawCommand> out = l.End();
        CHECK_MESSAGE(l.LastError().empty(), l.LastError());
        return out;
    };
    frame();
    for (const Ui::DrawCommand& c : frame())
        if (c.kind == Ui::DrawCommand::Kind::Text)
            CHECK(c.text.find("..") == std::string::npos);  // nothing cut short
    const float narrow = l.BoxOf("t~h", 1).width;
    CHECK(narrow > 0.0f);

    dist[1] = "12345.6k";  // a wider value widens the whole column, heading included
    frame();
    const float wide = l.BoxOf("t~h", 1).width;
    CHECK(wide > narrow);
    CHECK(wide < AREA.width / 2.0f);
}

TEST_CASE("Distance: exact to 9999, then three figures with k or M (#259)")
{
    CHECK(Ui::Distance(0.0f) == "0");
    CHECK(Ui::Distance(9599.0f) == "9599");
    CHECK(Ui::Distance(12500.0f) == "12.5k");
    CHECK(Ui::Distance(99960.0f) == "100k");  // decided on the printed value, not "100.0k"
    CHECK(Ui::Distance(480000.0f) == "480k");
    CHECK(Ui::Distance(999600.0f) == "1.00M");
    CHECK(Ui::Distance(1250000.0f) == "1.25M");
    CHECK(Ui::Distance(25000000.0f) == "25.0M");
    for (float d = 1.0f; d < 1e9f; d *= 1.37f)
        CHECK(Ui::Distance(d).size() <= 5);
}

TEST_CASE("Ellipsize: a short text is left alone, a long one ends in ..")
{
    auto width = [](std::string_view s) { return 7.0f * (float)s.size(); };
    CHECK(Ui::Ellipsize("Alpha", 100.0f, width) == "Alpha");
    const std::string cut = Ui::Ellipsize("Alpha Centauri Station", 70.0f, width);
    CHECK(cut == "Alpha Ce..");  // ten characters' room, the dots included
    CHECK(Ui::Ellipsize("Alpha Centauri", 56.0f, width) == "Alpha..");  // no space before them
    CHECK(width(cut) <= 70.0f);
    CHECK(Ui::Ellipsize("Alpha", 0.0f, width) == "Alpha");  // not laid out yet: nothing to cut to
}

TEST_CASE("Ellipsize: the cut is found by halving, at the same place as letter by letter")
{
    int  calls = 0;
    auto width = [&calls](std::string_view s)
    {
        calls++;
        return 7.0f * (float)s.size();
    };
    const std::string name(200, 'x');
    for (float room : { 7.0f, 20.0f, 70.0f, 700.0f, 1399.0f })
    {
        calls = 0;
        const std::string cut = Ui::Ellipsize(name, room, width);
        // The longest run that fits with its dots, or none at all.
        const size_t keep = room >= 14.0f ? (size_t)(room / 7.0f) - 2 : 0;
        CHECK(cut == std::string(keep, 'x') + "..");
        CHECK(calls <= 10);  // was one measure per letter lost: up to two hundred
    }
    // Never inside a letter: "é" is two bytes, and half of it is not a letter.
    auto              bytes = [](size_t n) { return [n](size_t k) { return k <= n; }; };
    const std::string word = "ab\xC3\xA9"
                             "cd";
    CHECK(Ui::CutPoint(word, bytes(3)) == 2);
    CHECK(Ui::CutPoint(word, bytes(4)) == 4);
    CHECK(Ui::CutPoint(word, bytes(0)) == 0);
    CHECK(Ui::CutPoint(word, bytes(99)) == word.size());
}

TEST_CASE("MeasureCache: a text measured once is not measured again")
{
    Ui::MeasureCache                cache;
    int                             calls = 0;
    const Ui::MeasureCache::Measure measure = [&calls](Ui::Face, float px, std::string_view t)
    {
        calls++;
        return Vector2{ 0.5f * px * (float)t.size(), px };
    };
    CHECK(cache.Get(Ui::Face::Regular, 14.0f, "Jita", measure).x == doctest::Approx(28.0f));
    CHECK(cache.Get(Ui::Face::Regular, 14.0f, "Jita", measure).x == doctest::Approx(28.0f));
    CHECK(calls == 1);
    // Another face, size or text is another measure.
    cache.Get(Ui::Face::Numbers, 14.0f, "Jita", measure);
    cache.Get(Ui::Face::Regular, 16.0f, "Jita", measure);
    cache.Get(Ui::Face::Regular, 14.0f, "Jita IV", measure);
    CHECK(calls == 4);
    CHECK(cache.Size() == 4);
    cache.Clear();
    cache.Get(Ui::Face::Regular, 14.0f, "Jita", measure);
    CHECK(calls == 5);
}

TEST_CASE("Table: its columns are measured once, and again when a row or the fonts change")
{
    Layout l;
    int    calls = 0;
    float  perChar = 0.5f;
    l.SetMeasure(
        [&](Ui::Face, float px, std::string_view text)
        {
            calls++;
            return Vector2{ perChar * px * (float)text.size(), px };
        });
    std::vector<std::string> names{ "Alpha", "Beta", "Gamma" };
    auto                     frame = [&]
    {
        Ui::TableSpec s;
        s.id = "t";
        s.columns = { { "name", Size::Fit(), Ui::Align::Start, false },
                      { "dist", Size::Grow(), Ui::Align::End, false } };
        s.rows = (int)names.size();
        s.cell = [&](int r, int c) { return Ui::Cell{ c == 0 ? names[r] : "1 km", WHITE }; };
        l.Begin(AREA, 1.0f);
        l.Table(s);
        l.End();
        return l.BoxOf("t~h", 0).width;
    };
    const float first = frame();
    frame();
    calls = 0;
    CHECK(frame() == doctest::Approx(first));
    CHECK(calls == 0);  // nothing changed: every measure kept

    names[1] = "Betelgeuse";  // a wider row: the column fits it
    const float wider = frame();
    CHECK(wider > first);

    // A theme switch brings other fonts: what the old ones measured is forgotten.
    perChar = 1.0f;
    CHECK(frame() == doctest::Approx(wider));  // the same fonts as far as the layout knows
    Ui::LoadFonts(Ui::FontFiles{});
    Ui::UnloadFonts();
    calls = 0;
    frame();
    CHECK(calls > 0);
    CHECK(frame() > wider);
}

TEST_CASE("Tabs: a click on a tab selects it")
{
    Layout l;
    Monospaced(l);
    const std::vector<std::string> tabs{ "All", "Ships", "Hostile" };
    int                            sel = 0;
    auto                           frame = [&](const Layout::Pointer& p)
    {
        l.Begin(AREA, 1.0f, p);
        const bool changed = l.Tabs("tabs", tabs, sel);
        l.End();
        return changed;
    };
    frame(Layout::Pointer());
    const Rectangle hostile = l.BoxOf("tabs", 2);
    REQUIRE(hostile.width > 0.0f);
    CHECK(frame(At(Centre(hostile), true)));
    CHECK(sel == 2);
    CHECK_FALSE(frame(At(Centre(hostile), true)));  // already selected: nothing changed
}

// --- Fields and sliders --------------------------------------------------------------------

TEST_CASE("TextField: a click takes the keyboard, Enter submits and lets it go")
{
    Layout l;
    Monospaced(l);
    Focus focus;
    l.UseFocus(&focus, "map");
    std::string    name;
    Ui::EditResult r;
    auto           frame = [&](const Layout::Pointer& p, const KeyInput* keys)
    {
        l.Begin(AREA, 1.0f, p);
        if (keys)
            l.FeedKeys(*keys);
        r = l.TextField("name", name);
        l.End();
    };
    frame(Layout::Pointer(), nullptr);
    const Rectangle box = l.BoxOf("name");
    REQUIRE(box.width > 0.0f);

    KeyInput typed;
    typed.chars = "Vela";
    frame(Layout::Pointer(), &typed);
    CHECK(name.empty());  // without the keyboard, typing goes nowhere

    frame(At(Centre(box), true), nullptr);
    CHECK(focus.Holds("map", "name"));
    frame(Layout::Pointer(), &typed);
    CHECK(name == "Vela");
    CHECK(r.changed);

    KeyInput enter;
    enter.enter = true;
    frame(Layout::Pointer(), &enter);
    CHECK(r.submitted);
    CHECK_FALSE(focus.Taken());
}

TEST_CASE("A field takes the first letter before shortcuts run, only in its own window")
{
    Layout l;
    Monospaced(l);
    Focus focus;
    l.UseFocus(&focus, "cargo");
    const Rectangle area{ 74, 91, 320, 150 };
    std::string     filter;
    float           qty = 4;
    auto            draw = [&](Layout::Pointer pointer, KeyInput keys)
    {
        l.Begin(area, 1.5f, pointer);
        l.FeedKeys(keys);
        l.TextField("filter", filter);
        l.WholeField("qty", qty, 0, 100);
        l.End();
    };
    draw({}, {});
    focus.EndFrame();
    const Vector2 text = Centre(l.BoxOf("filter"));
    const Vector2 number = Centre(l.BoxOf("qty"));
    focus.PressField("settings", text.x, text.y);
    focus.PressField("cargo", area.x - 1, text.y);
    CHECK_FALSE(focus.Taken());
    focus.PressField("cargo", text.x, text.y);
    REQUIRE(focus.Holds("cargo", "filter"));
    KeyInput input;
    input.chars = "F";
    draw(At(text, true), input);
    CHECK(filter == "F");
    focus.EndFrame();
    focus.Release(Focus::Blur::Elsewhere);
    focus.PressField("cargo", text.x, text.y);
    CHECK(focus.TakeBlur("cargo", "filter") == Focus::Blur::None);
    focus.Release(Focus::Blur::Elsewhere);
    focus.PressField("cargo", number.x, number.y);
    CHECK(focus.Holds("cargo", "qty"));
    // The window goes away before its next draw.
    focus.EndFrame();
    focus.PressField("cargo", number.x, number.y);
    CHECK_FALSE(focus.Taken());
}

TEST_CASE("Clicking outside the scrolling view cannot focus a clipped field")
{
    Layout l;
    Monospaced(l);
    Focus focus;
    l.UseFocus(&focus, "corp");
    std::string name;
    l.Begin(AREA, 1.0f);
    l.Scroll(Box().Id("policy").GrowX().Height(Size::Fixed(36)),
             [&]
             {
                 l.Row(Box().GrowX().Height(Size::Fixed(26)), [] {});
                 l.TextField("name", name);
             });
    l.End();
    focus.EndFrame();
    const Rectangle field = l.BoxOf("name");
    REQUIRE(field.y < 36);
    REQUIRE(field.y + field.height > 36);
    focus.PressField("corp", Centre(field).x, 38);
    CHECK_FALSE(focus.Taken());
    focus.PressField("corp", Centre(field).x, 30);
    CHECK(focus.Holds("corp", "name"));
}

TEST_CASE("TextField: a field under another window cannot be clicked into")
{
    Layout l;
    Monospaced(l);
    Focus focus;
    l.UseFocus(&focus, "map");
    std::string name;
    l.Begin(AREA, 1.0f);
    l.TextField("name", name);
    l.End();
    Layout::Pointer p = At(Centre(l.BoxOf("name")), true);
    p.owned = false;
    l.Begin(AREA, 1.0f, p);
    l.TextField("name", name);
    l.End();
    CHECK_FALSE(focus.Taken());
}

TEST_CASE("Chat: revealing the field takes the keyboard before its first draw (#710)")
{
    Ui::Desk       desk;
    Ui::WindowSpec chat;
    chat.place = AREA;
    SUBCASE("closed in flight")
    {
        chat.id = "chat";
        chat.context = "space";
        desk.SetContext(chat.context, true);
        desk.AddWindow(chat, "CHAT", false, {});
    }
    SUBCASE("behind a station tab")
    {
        chat.id = "chat_docked";
        chat.context = "docked";
        desk.SetContext(chat.context, true);
        Ui::WindowSpec market;
        market.id = "market";
        market.place = AREA;
        desk.AddWindow(market, "MARKET", true, {});
        chat.tabOf = market.id;
        desk.AddWindow(chat, "CHAT", true, {});
        desk.Raise(market.id);
        REQUIRE(desk.IsOpen(chat.id));
    }

    const auto& windows = desk.Layout();
    const int   h = windows.Find(chat.id);
    REQUIRE(h != Ui::DeskLayout::NONE);
    REQUIRE_FALSE(windows.Shown(h));
    desk.Reveal(chat.id);
    desk.KeyboardFocus().Take(chat.id, "line");
    REQUIRE(windows.Shown(h));
    REQUIRE(desk.KeyboardTaken());  // before HandleInput checks the flight keys

    Layout field;
    Monospaced(field);
    field.UseFocus(&desk.KeyboardFocus(), chat.id);
    std::string          draft = "saved ";
    Ui::TextFieldOptions opt;
    opt.cyrillic = true;
    opt.maxLength = 10;
    auto draw = [&](const KeyInput& keys)
    {
        field.Begin(AREA, 1.0f);
        field.FeedKeys(keys);
        const auto result = field.TextField("line", draft, opt);
        field.End();
        desk.KeyboardFocus().EndFrame();
        return result.submitted;
    };
    // The opening Enter was consumed. A letter arriving alongside it is still text.
    CHECK_FALSE(draw({ "f", 0, false }));
    CHECK(draft == "saved f");
    CHECK(desk.KeyboardFocus().Holds(chat.id, "line"));
    CHECK_FALSE(draw({ "ire", 0, false }));
    CHECK(draft == "saved fire");
    // Both the limit and backspace count a Cyrillic letter as one character.
    CHECK_FALSE(draw({ u8"\u0401\u043B\u043A\u0430!", 4, false }));
    CHECK(draft == u8"saved \u0401\u043B\u043A\u0430");
    CHECK_FALSE(draw({ u8"\u0438!", 1, false }));
    CHECK(draft == u8"saved \u0401\u043B\u043A\u0438");
    CHECK(draw({ "", 0, true }));
    CHECK_FALSE(desk.KeyboardTaken());
    CHECK_FALSE(draw({ "", 0, true }));  // a field without focus cannot submit again
}

TEST_CASE("NumberField: changing targets discards the old draft, including when reselected")
{
    Layout l;
    Monospaced(l);
    Focus focus;
    l.UseFocus(&focus, "target");
    float value = 200.0f;
    auto  frame = [&](std::string_view id, const KeyInput& keys)
    {
        l.Begin(AREA, 1.0f);
        l.FeedKeys(keys);
        l.NumberField(id, value, 30.0f, 60000.0f);
        l.End();
        focus.EndFrame();
    };
    focus.Take("target", "range/11");
    KeyInput typed;
    typed.chars = "999";
    frame("range/11", typed);
    focus.Release(Focus::Blur::Elsewhere);
    frame("range/22", {});
    CHECK(value == 200.0f);
    focus.Take("target", "range/11");
    typed.chars = "50";
    typed.enter = true;
    frame("range/11", typed);
    CHECK(value == 50.0f);
}

TEST_CASE("WholeField commits and displays the same whole units on Enter and on blur")
{
    Layout l;
    Monospaced(l);
    Focus focus;
    l.UseFocus(&focus, "trade");
    float value = 0;
    auto  frame = [&](const KeyInput& keys, bool changed)
    {
        l.Begin(AREA, 1.0f);
        l.FeedKeys(keys);
        CHECK(l.WholeField("units", value, 0, 100) == changed);
        std::string shown;
        for (const auto& cmd : l.End())
            if (cmd.kind == Ui::DrawCommand::Kind::Text)
                shown += cmd.text;
        return shown;
    };
    focus.Take("trade", "units");
    KeyInput typed;
    typed.chars = "1.9";
    CHECK(frame(typed, false) == "1.9|");
    CHECK(value == 0);
    KeyInput enter;
    enter.enter = true;
    CHECK(frame(enter, true) == "1");
    CHECK(value == 1);

    value = 10;
    focus.Take("trade", "units");
    typed.chars = "1.5";
    CHECK(frame(typed, false) == "1.5|");
    focus.Release(Focus::Blur::Elsewhere);
    CHECK(frame({}, true) == "1");
    CHECK(value == 1);
}

TEST_CASE("NumberField: Enter or a click elsewhere takes the number, clamped; Esc does not")
{
    Layout l;
    Monospaced(l);
    Focus focus;
    l.UseFocus(&focus, "target");
    float value = 500.0f;
    bool  changed = false;
    auto  frame = [&](const KeyInput* keys)
    {
        l.Begin(AREA, 1.0f);
        if (keys)
            l.FeedKeys(*keys);
        changed = l.NumberField("range", value, 30.0f, 60000.0f);
        l.End();
    };
    frame(nullptr);

    // Enter.
    KeyInput typed;
    typed.chars = "1250";
    focus.Take("target", "range");
    frame(&typed);
    CHECK(value == 500.0f);  // still being typed
    KeyInput enter;
    enter.enter = true;
    frame(&enter);
    CHECK(changed);
    CHECK(value == doctest::Approx(1250.0f));
    CHECK_FALSE(focus.Taken());

    // Esc puts the old value back.
    focus.Take("target", "range");
    typed.chars = "9";
    frame(&typed);
    focus.Release(Focus::Blur::Cancel);
    frame(nullptr);
    CHECK_FALSE(changed);
    CHECK(value == doctest::Approx(1250.0f));

    // A click elsewhere takes it, and a number out of range is brought into it.
    focus.Take("target", "range");
    typed.chars = "999999";
    frame(&typed);
    focus.Release(Focus::Blur::Elsewhere);
    frame(nullptr);
    CHECK(changed);
    CHECK(value == doctest::Approx(60000.0f));

    // Nothing typed: nothing changes.
    focus.Take("target", "range");
    frame(nullptr);
    focus.Release(Focus::Blur::Elsewhere);
    frame(nullptr);
    CHECK_FALSE(changed);
    CHECK(value == doctest::Approx(60000.0f));
}

TEST_CASE("Slider: dragged along its track, linear or by ratio")
{
    Layout l;
    Monospaced(l);
    float v = 0.0f;
    auto  frame = [&](const Layout::Pointer& p, bool log, float lo, float hi)
    {
        l.Begin(AREA, 1.0f, p);
        const bool changed = l.Slider("s", v, lo, hi, log);
        l.End();
        return changed;
    };
    frame(Layout::Pointer(), false, 0.0f, 100.0f);
    const Rectangle track = l.BoxOf("s");
    REQUIRE(track.width > 0.0f);
    const float y = track.y + track.height * 0.5f;

    CHECK(frame(At({ track.x + track.width * 0.75f, y }, true), false, 0.0f, 100.0f));
    CHECK(v == doctest::Approx(75.0f));
    // Held, it follows the cursor -- even past the end, where it stops.
    frame(At({ track.x + track.width * 2.0f, y }, false, true), false, 0.0f, 100.0f);
    CHECK(v == doctest::Approx(100.0f));
    // Released, it does not.
    CHECK_FALSE(frame(At({ track.x, y }), false, 0.0f, 100.0f));
    CHECK(v == doctest::Approx(100.0f));

    // By ratio: halfway between 100 and 10 000 is 1 000.
    frame(At({ track.x + track.width * 0.5f, y }, true), true, 100.0f, 10000.0f);
    CHECK(v == doctest::Approx(1000.0f).epsilon(0.01));
}

TEST_CASE("Tooltip: shown once the cursor has rested, and only then")
{
    Layout l;
    Monospaced(l);
    auto frame = [&](const Layout::Pointer& p)
    {
        Ui::ClearTooltip();
        l.Begin(AREA, 1.0f, p);
        l.Button("b", "Orbit");
        l.Tooltip("b", "Circle it at this range");
        l.End();
    };
    frame(Layout::Pointer());
    Layout::Pointer p = At(Centre(l.BoxOf("b")));
    p.dt = 0.1f;
    frame(p);
    CHECK(Ui::PendingTooltip().empty());
    for (int i = 0; i < 6; i++)
        frame(p);
    CHECK(Ui::PendingTooltip() == "Circle it at this range");

    frame(Layout::Pointer());  // away
    p.dt = 0.1f;
    frame(p);
    CHECK(Ui::PendingTooltip().empty());  // and back: it waits again
    Ui::ClearTooltip();
}

// --- What a screen covers --------------------------------------------------------------------

TEST_CASE("Desk: a screen that covers the view hides the windows under it")
{
    Ui::DeskLayout d;
    Ui::WindowSpec panel;
    panel.id = "overview";
    panel.layer = Ui::Layer::Panels;
    panel.place = { 16, 16, 300, 300 };
    Ui::WindowSpec map;
    map.id = "map";
    map.layer = Ui::Layer::Screen;
    map.covers = true;
    Ui::WindowSpec bar;
    bar.id = "menubar";
    bar.layer = Ui::Layer::Modal;
    const int p = d.Add(panel, true);
    const int m = d.Add(map, false);
    const int b = d.Add(bar, true);
    d.SetRect(m, { 0, 0, 1280, 720 });
    d.SetRect(b, { 0, 0, 46, 720 });

    CHECK_FALSE(d.Covered(p));
    d.SetOpen(m, true);
    CHECK(d.Covered(p));        // the map: the overview is not drawn through it
    CHECK_FALSE(d.Covered(b));  // the menu bar is above the screens
    CHECK_FALSE(d.Covered(m));
    d.SetOpen(m, false);
    CHECK_FALSE(d.Covered(p));
}
