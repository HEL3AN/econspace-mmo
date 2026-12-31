#include "core/EntryMenu.h"

#include "ui/Input.h"
#include "ui/Paint.h"
#include "ui/Theme.h"

#include <algorithm>
#include <cmath>

namespace Entry
{
namespace
{
// A three-berth ring and a nine-letter stencil. Draw at display resolution, in the
// selected theme's instrument and title inks, including in the in-flight menu.
void Mark(float x, float y, float unit)
{
    const auto&   ink = Ui::CurrentTheme().colors;
    const Vector2 centre{ x + 1.32f * unit, y };
    for (int i = 0; i < 3; i++)
    {
        const float   a = -90.0f + 120 * i;
        const Vector2 v{ cosf(a * DEG2RAD) * unit, sinf(a * DEG2RAD) * unit };
        DrawRing(centre, unit, 1.32f * unit, a - 55, a + 55, 28, ink.instrument);
        DrawLineEx({ centre.x + .55f * v.x, centre.y + .55f * v.y },
                   { centre.x + 1.12f * v.x, centre.y + 1.12f * v.y }, .25f * unit, ink.instrument);
    }
    DrawPoly(centre, 6, .39f * unit, 0, ink.instrument);
    // Each pair is a point in a 6x6 letter. A space lifts the pen.
    const char* strokes[] = { "0060 0353 0666", "601001051666",         "105061655616050110",
                              "06006660",       "60100102135364655606", "06005061625303",
                              "063066 1555",    "601001051666",         "0060 0353 0666" };
    const float d = unit * .165f;
    x += 4 * unit;
    for (const char* pen : strokes)
    {
        bool    down = false;
        Vector2 prev{};
        while (*pen)
        {
            if (*pen == ' ')
            {
                down = false;
                ++pen;
                continue;
            }
            const Vector2 p{ x + (pen[0] - '0') * d, y + (pen[1] - '3') * d };
            if (down)
                DrawLineEx(prev, p, d, ink.titleText);
            DrawRectangleRec({ p.x - d * .5f, p.y - d * .5f, d, d }, ink.titleText);
            prev = p;
            down = true;
            pen += 2;
        }
        x += 9.7f * d;
    }
}

bool Enter()
{
    return IsKeyPressed(KEY_ENTER) || IsKeyPressed(KEY_KP_ENTER);
}
}  // namespace

Page::Page()
{
    w = static_cast<float>(GetScreenWidth());
    h = static_cast<float>(GetScreenHeight());
    const float base = std::clamp(std::min(w * .0125f, h * .0196f), 14.0f, 23.0f);
    unit = base;
    if (Ui::UserScaleChosen())
        unit = std::clamp(16 * Ui::Scale(), 13.0f, std::max(13.0f, std::min(w / 62, h / 43)));
    left = roundf(.0835f * w);
    width = std::min(26 * unit, w * .36f);
}

void Page::Text(float x, float centre, float em, const std::string& text, Color color,
                Ui::Face face, float maxWidth) const
{
    const float     px = std::max(12.f, roundf(unit * em));
    const Rectangle clip{ x, 0, maxWidth, h };
    Ui::DrawString(face, text, { roundf(x), Ui::CentredTop(face, px, centre, 0) }, px, color,
                   maxWidth > 0 ? &clip : nullptr);
}

void Page::Paragraph(float centre, const std::string& text, Color color) const
{
    const float px = std::max(12.f, roundf(unit * .88f));
    size_t      start = 0;
    while (start < text.size() && centre < h - 3 * unit)
    {
        size_t end = text.size();
        while (end > start &&
               Ui::MeasureString(Ui::Face::Regular, px, text.substr(start, end - start)).x > width)
        {
            const size_t space = text.rfind(' ', end - 1);
            if (space == std::string::npos || space <= start)
                break;
            end = space;
        }
        Text(left, centre, .88f, text.substr(start, end - start), color, Ui::Face::Regular, width);
        centre += 1.24f * unit;
        start = end + 1;
    }
}

void Page::Header(const std::string& footer, bool list) const
{
    const auto& c = Ui::CurrentTheme().colors;
    Mark(left, h * (list ? .11f : .08f), unit * (list ? 1 : .78f));
    const float y = h - 2.25f * unit;
    Text(left, y, .76f, footer, c.dim, Ui::Face::Numbers, w * .5f);
    const std::string keys = list ? "Up / Down    Navigate       Enter    Select"
                                  : "Tab    Next       Enter    Select       Esc    Back";
    const float       measure =
        Ui::MeasureString(Ui::Face::Regular, std::max(12.f, roundf(unit * .78f)), keys).x;
    Text(w - left - measure, y, .78f, keys, c.accent);
}

void Page::Icon(Symbol symbol, float x, float y, float s, Color ink) const
{
    const Rectangle box{ x, y - s * .5f, s, s };
    if (symbol == Symbol::Settings)
    {
        Ui::DrawIcon(Ui::Icon::Settings, box, ink);
        return;
    }
    const auto line = [&](float a, float b, float c, float d)
    {
        DrawLineEx({ x + a * s / 24, box.y + b * s / 24 }, { x + c * s / 24, box.y + d * s / 24 },
                   std::max(1.3f, s * .067f), ink);
    };
    const auto rect = [&](float a, float b, float c, float d)
    {
        DrawRectangleLinesEx({ x + a * s / 24, box.y + b * s / 24, c * s / 24, d * s / 24 },
                             std::max(1.3f, s * .067f), ink);
    };
    switch (symbol)
    {
        case Symbol::Check:
            line(6, 12, 10, 16);
            line(10, 16, 18, 8);
            [[fallthrough]];
        case Symbol::Uncheck: rect(2, 2, 20, 20); break;
        case Symbol::More: line(12, 3, 12, 21); [[fallthrough]];
        case Symbol::Less: line(3, 12, 21, 12); break;
        case Symbol::Servers:
            for (int i : { 4, 14 })
            {
                rect(2, i, 20, 7);
                line(5, i + 3.5f, 7, i + 3.5f);
                line(14, i + 3.5f, 19, i + 3.5f);
            }
            break;
        case Symbol::Local:
            rect(2, 3, 20, 14);
            line(12, 17, 12, 21);
            line(7, 21, 17, 21);
            line(6, 10, 9, 10);
            line(9, 10, 11, 7);
            line(11, 7, 13, 13);
            line(13, 13, 15, 10);
            line(15, 10, 18, 10);
            break;
        case Symbol::Disconnect:
            line(3, 3, 21, 21);
            line(3, 20, 7, 16);
            line(7, 16, 5, 13);
            line(5, 13, 8, 10);
            line(7, 16, 10, 19);
            line(10, 19, 13, 16);
            line(15, 9, 21, 3);
            line(12, 6, 18, 12);
            break;
        case Symbol::Edit:
            line(3, 16, 16, 3);
            line(3, 16, 3, 21);
            line(3, 21, 8, 21);
            line(8, 21, 21, 8);
            line(16, 3, 21, 8);
            line(13, 6, 18, 11);
            break;
        case Symbol::Back:
            line(2, 12, 21, 12);
            line(2, 12, 9, 5);
            line(2, 12, 9, 19);
            break;
        case Symbol::Quit:
            line(10, 4, 4, 4);
            line(4, 4, 4, 20);
            line(4, 20, 10, 20);
            [[fallthrough]];
        case Symbol::Next:
            line(symbol == Symbol::Next ? 3 : 9, 12, 21, 12);
            line(21, 12, 15, 6);
            line(21, 12, 15, 18);
            break;
        case Symbol::Settings: break;
    }
}

int Menu(int& selected, const std::vector<Row>& rows, const std::string& subtitle,
         const std::string& tip, const std::string& footer)
{
    if (rows.empty())
        return -1;
    const Page  p;
    const auto& c = Ui::CurrentTheme().colors;
    p.Header(footer, true);
    const int  count = static_cast<int>(rows.size());
    const bool down = IsKeyPressed(KEY_DOWN) || IsKeyPressed(KEY_TAB);
    const bool up = IsKeyPressed(KEY_UP);
    selected = (std::clamp(selected, 0, count - 1) + count + (up ? -1 : down ? 1 : 0)) % count;
    const float u = p.unit, left = p.left;
    const float top =
        p.h * .52f - (5.65f + (count - 1) * 2.9f + (tip.empty() ? 0 : 2.8f)) * u * .5f;
    const float   width = std::min(21 * u, p.width);
    const Vector2 delta = GetMouseDelta();
    int           activated = -1;
    for (int i = 0; i < count; ++i)
    {
        const auto& row = rows[i];
        const float y =
            top +
            u * (i == 0 ? 1.32f : 6.63f + (i - 1) * 2.9f + (row.icon == Symbol::Quit ? .65f : 0));
        const Rectangle box{ left - u, y - u * 1.35f, width + u, i ? 2.75f * u : 4.7f * u };
        if (Ui::MouseOver(box))
        {
            const bool click = Ui::MousePressed(MOUSE_BUTTON_LEFT);
            if (click || delta.x != 0 || delta.y != 0)
                selected = i;
            if (click)
                activated = i;
        }
        const Color ink = i == selected || i == 0 ? c.text : c.dim;
        if (!i)
        {
            p.Text(left, y, 2.18f, row.label, ink, Ui::Face::Strong, width - 2 * u);
            p.Icon(Symbol::Next, left + width - 1.3f * u, y, 1.2f * u, c.accent);
            p.Text(left, y + 2.42f * u, .92f, subtitle, c.accent, Ui::Face::Regular, p.width);
            DrawRectangleRec({ left, top + 5.25f * u, width, 1 }, c.border);
        }
        else
        {
            p.Icon(row.icon, left, y, 1.26f * u, c.accent);
            p.Text(left + 2.12f * u, y, 1.28f, row.label, ink, Ui::Face::Regular,
                   width - 2.12f * u);
        }
        if (i == selected)
        {
            const float   size = (i ? .29f : .39f) * u;
            const Vector2 hit{ left - 1.07f * u, y };
            DrawLineEx({ hit.x - size, y - size }, hit, 2, c.instrument);
            DrawLineEx(hit, { hit.x - size, y + size }, 2, c.instrument);
        }
    }
    if (!tip.empty())
        p.Paragraph(top + (6.6f + (count - 1) * 2.9f) * u, tip, c.accent);
    return Enter() ? selected : activated;
}
}  // namespace Entry
