#include "ui/Paint.h"

#include "rlgl.h"

#include <algorithm>
#include <cmath>
#include <initializer_list>

namespace Ui
{

namespace
{
Backdrop g_backdrop;

// The soft shadow: a dark square blurred out to nothing, SHADOW_EDGE pixels each side of it,
// made the first time a window casts one.
constexpr int SHADOW_EDGE = 24;
Texture2D     g_shadow{};

const Texture2D& ShadowTexture()
{
    if (g_shadow.id == 0)
    {
        const int size = SHADOW_EDGE * 4;
        Image     image = GenImageColor(size, size, BLANK);
        ImageDrawRectangle(&image, SHADOW_EDGE, SHADOW_EDGE, size - 2 * SHADOW_EDGE,
                           size - 2 * SHADOW_EDGE, Color{ 0, 0, 0, 110 });
        ImageBlurGaussian(&image, SHADOW_EDGE / 2);
        g_shadow = LoadTextureFromImage(image);
        SetTextureFilter(g_shadow, TEXTURE_FILTER_BILINEAR);
        UnloadImage(image);
    }
    return g_shadow;
}

// The outline of a cut rectangle, counter-clockwise on the screen as raylib wants a fan:
// the top-left and bottom-right corners cut by `c`.
int ChamferPoints(Rectangle r, float c, Vector2 out[6])
{
    const float x0 = r.x, y0 = r.y, x1 = r.x + r.width, y1 = r.y + r.height;
    out[0] = { x0 + c, y0 };
    out[1] = { x0, y0 + c };
    out[2] = { x0, y1 };
    out[3] = { x1 - c, y1 };
    out[4] = { x1, y1 - c };
    out[5] = { x1, y0 };
    return 6;
}

float Clamp(Rectangle r, float radius)
{
    return std::max(0.0f, std::min(radius, 0.5f * std::min(r.width, r.height)));
}

Rectangle Grow(Rectangle r, float d)
{
    return { r.x - d, r.y - d, r.width + 2.0f * d, r.height + 2.0f * d };
}

// A convex outline as triangles from its first point, each sent as a quad with its last
// corner twice, as raylib's own fans are: a change of rlBegin's mode resets the batch's
// texture, so triangles would lose the one set for them.
template <typename V> void Fan(const Vector2* p, int n, unsigned int texture, V&& vertex)
{
    rlSetTexture(texture);
    rlBegin(RL_QUADS);
    for (int i = 1; i + 1 < n; i++)
    {
        vertex(p[0]);
        vertex(p[i]);
        vertex(p[i + 1]);
        vertex(p[i + 1]);
    }
    rlEnd();
    rlSetTexture(0);
}

void Fan(const Vector2* p, int n, Color color)
{
    const Texture2D white = GetShapesTexture();
    const Rectangle at = GetShapesTextureRectangle();
    Fan(p, n, white.id,
        [&](Vector2 v)
        {
            rlColor4ub(color.r, color.g, color.b, color.a);
            rlTexCoord2f(at.x / (float)white.width, at.y / (float)white.height);
            rlVertex2f(v.x, v.y);
        });
}
}  // namespace

Color Faded(Color c, float alpha)
{
    c.a = (unsigned char)std::clamp((float)c.a * alpha, 0.0f, 255.0f);
    return c;
}

void DrawIcon(Icon icon, Rectangle bounds, Color color)
{
    const float side = std::min(bounds.width, bounds.height);
    if (side < 2.0f || color.a == 0)
        return;

    // Draw on a 16 by 16 grid. Snap the edges of straight strokes to whole pixels,
    // including the half-pixel offset when the stroke is an odd number of pixels wide.
    const float unit = side / 16.0f;
    const float pen = std::max(1.0f, std::round(1.25f * unit));
    const float half = pen * 0.5f;
    const auto  point = [&](Vector2 p)
    {
        const float x = bounds.x + bounds.width * 0.5f + (p.x - 8.0f) * unit;
        const float y = bounds.y + bounds.height * 0.5f + (p.y - 8.0f) * unit;
        return Vector2{ std::round(x - half) + half, std::round(y - half) + half };
    };
    const auto path = [&](std::initializer_list<Vector2> points)
    {
        auto    it = points.begin();
        Vector2 a = point(*it++);
        for (; it != points.end(); ++it)
        {
            const Vector2 b = point(*it);
            // Square caps close the corners even on a one-pixel stroke.
            const float dx = b.x - a.x, dy = b.y - a.y;
            const float d = std::sqrt(dx * dx + dy * dy);
            if (d > 0.0f)
            {
                const Vector2 cap{ half * dx / d, half * dy / d };
                DrawLineEx({ a.x - cap.x, a.y - cap.y }, { b.x + cap.x, b.y + cap.y }, pen, color);
            }
            a = b;
        }
    };
    const auto arc = [&](Vector2 centre, float r, float start = 0.0f, float end = 360.0f)
    { DrawRing(point(centre), r * unit - half, r * unit + half, start, end, 24, color); };
    const auto dot = [&](Vector2 p) { DrawCircleV(point(p), 1.5f * unit, color); };

    switch (icon)
    {
        case Icon::Ship:
            path({ { 8, 1 }, { 14, 13 }, { 8, 10 }, { 2, 13 }, { 8, 1 } });
            path({ { 8, 13 }, { 8, 15 } });
            break;
        case Icon::Flight:  // artificial horizon
            arc({ 8, 8 }, 6, 205, 335);
            arc({ 8, 8 }, 6, 25, 155);
            path({ { 1, 8 }, { 5, 8 }, { 8, 11 }, { 11, 8 }, { 15, 8 } });
            break;
        case Icon::Target:
            arc({ 8, 8 }, 5);
            path({ { 1, 8 }, { 5, 8 } });
            path({ { 11, 8 }, { 15, 8 } });
            path({ { 8, 1 }, { 8, 5 } });
            path({ { 8, 11 }, { 8, 15 } });
            break;
        case Icon::Overview:
            for (float y : { 3.0f, 8.0f, 13.0f })
            {
                dot({ 3, y });
                path({ { 7, y }, { 14, y } });
            }
            break;
        case Icon::Radar:
            arc({ 8, 8 }, 6);
            path({ { 8, 8 }, { 12, 4 } });
            dot({ 5, 7 });
            dot({ 10, 10 });
            break;
        case Icon::Scanner:  // dish, feed and tripod
            arc({ 8, 6 }, 5.5f, 45, 225);
            path({ { 4, 2 }, { 12, 10 } });
            path({ { 7, 7 }, { 12, 2 } });
            dot({ 12, 2 });
            path({ { 5, 11 }, { 2, 15 }, { 9, 15 }, { 7, 11 } });
            break;
        case Icon::Map:
            path({ { 2, 4 },
                   { 6, 2 },
                   { 10, 4 },
                   { 14, 2 },
                   { 14, 12 },
                   { 10, 14 },
                   { 6, 12 },
                   { 2, 14 },
                   { 2, 4 } });
            path({ { 6, 2 }, { 6, 12 } });
            path({ { 10, 4 }, { 10, 14 } });
            break;
        case Icon::Sensor:
            path({ { 1, 8 }, { 5, 4 }, { 11, 4 }, { 15, 8 }, { 11, 12 }, { 5, 12 }, { 1, 8 } });
            dot({ 8, 8 });
            break;
        case Icon::Missions:
            path({ { 3, 14 }, { 3, 2 }, { 14, 2 }, { 11, 6 }, { 14, 9 }, { 3, 9 } });
            break;
        case Icon::Chat:
            path({ { 2, 3 },
                   { 14, 3 },
                   { 14, 11 },
                   { 8, 11 },
                   { 4, 14 },
                   { 4, 11 },
                   { 2, 11 },
                   { 2, 3 } });
            path({ { 6, 7 }, { 10, 7 } });
            break;
        case Icon::Corp:
            path({ { 3, 13 }, { 3, 8 }, { 13, 8 }, { 13, 13 } });
            path({ { 8, 3 }, { 8, 8 } });
            dot({ 8, 3 });
            dot({ 3, 13 });
            dot({ 13, 13 });
            break;
        case Icon::Contracts:
            path({ { 3, 2 }, { 10, 2 }, { 13, 5 }, { 13, 14 }, { 3, 14 }, { 3, 2 } });
            path({ { 6, 8 }, { 8, 10 }, { 10, 7 } });
            break;
        case Icon::Cargo:
            path({ { 2, 5 },
                   { 8, 2 },
                   { 14, 5 },
                   { 14, 11 },
                   { 8, 14 },
                   { 2, 11 },
                   { 2, 5 },
                   { 8, 8 },
                   { 14, 5 } });
            path({ { 8, 8 }, { 8, 14 } });
            break;
        case Icon::Settings:
            path({ { 2, 5 }, { 14, 5 } });
            path({ { 2, 11 }, { 14, 11 } });
            dot({ 5, 5 });
            dot({ 11, 11 });
            break;
        case Icon::Station:  // the trade hub's hexagon, three berths and outer ring
        {
            const Vector2 centre = point({ 8, 8 });
            const float   scale = side / 50.0f;
            DrawRing(centre, 15 * scale, 20 * scale, 0, 360, 48, color);
            DrawPoly(centre, 6, 6 * scale, 0, color);
            for (Vector2 dir :
                 { Vector2{ 0, -1 }, Vector2{ 0.8660254f, 0.5f }, Vector2{ -0.8660254f, 0.5f } })
            {
                const auto at = [&](float r)
                { return Vector2{ centre.x + dir.x * r * scale, centre.y + dir.y * r * scale }; };
                DrawLineEx(at(8), at(15), 4 * scale, color);
            }
            break;
        }
        case Icon::Market:
            path({ { 2, 3 }, { 2, 14 }, { 14, 14 } });
            path({ { 5, 10 }, { 8, 7 }, { 10, 9 }, { 14, 4 } });
            path({ { 10, 4 }, { 14, 4 }, { 14, 8 } });
            break;
        case Icon::Hangar:
            path({ { 2, 13 },
                   { 2, 6 },
                   { 8, 2 },
                   { 14, 6 },
                   { 14, 13 },
                   { 11, 13 },
                   { 11, 8 },
                   { 5, 8 },
                   { 5, 13 },
                   { 2, 13 } });
            break;
        case Icon::Trade:
            path({ { 2, 5 }, { 14, 5 }, { 11, 2 } });
            path({ { 14, 11 }, { 2, 11 }, { 5, 14 } });
            break;

        case Icon::Shield:
            path({ { 8, 1 }, { 14, 4 }, { 13, 10 }, { 8, 15 }, { 3, 10 }, { 2, 4 }, { 8, 1 } });
            break;
        case Icon::Armor:  // overlapping plates
            path({ { 2, 3 }, { 14, 3 }, { 14, 7 }, { 8, 10 }, { 2, 7 }, { 2, 3 } });
            path({ { 2, 11 }, { 8, 14 }, { 14, 11 } });
            break;
        case Icon::Hull:
            path({ { 2, 6 }, { 8, 3 }, { 14, 6 }, { 11, 13 }, { 5, 13 }, { 2, 6 } });
            path({ { 2, 6 }, { 14, 6 } });
            path({ { 8, 6 }, { 8, 13 } });
            break;
        case Icon::Capacitor:
            path({ { 10, 1 }, { 3, 9 }, { 7, 9 }, { 6, 15 }, { 13, 7 }, { 9, 7 }, { 10, 1 } });
            break;
        case Icon::Speed:
            arc({ 8, 9 }, 6, 150, 390);
            path({ { 8, 9 }, { 12, 5 } });
            dot({ 8, 9 });
            break;
        case Icon::Next:
            path({ { 3, 3 }, { 8, 8 }, { 3, 13 } });
            path({ { 9, 3 }, { 14, 8 }, { 9, 13 } });
            break;
        case Icon::Lock:
        case Icon::Unlock:
            path({ { 3, 7 }, { 13, 7 }, { 13, 14 }, { 3, 14 }, { 3, 7 } });
            if (icon == Icon::Lock)
                path({ { 5, 7 }, { 5, 4 }, { 7, 2 }, { 9, 2 }, { 11, 4 }, { 11, 7 } });
            else
                path({ { 9, 7 }, { 9, 4 }, { 11, 2 }, { 13, 2 }, { 15, 4 } });
            dot({ 8, 10 });
            break;
        case Icon::Fire:
            path({ { 8, 1 },
                   { 13, 8 },
                   { 13, 11 },
                   { 10, 14 },
                   { 6, 14 },
                   { 3, 11 },
                   { 3, 6 },
                   { 6, 8 },
                   { 8, 1 } });
            path({ { 7, 14 }, { 8, 10 }, { 10, 14 } });
            break;
        case Icon::Stop:
        {
            const float edge = std::round(9.0f * unit);
            DrawRectangleRec({ std::round(bounds.x + (bounds.width - edge) * 0.5f),
                               std::round(bounds.y + (bounds.height - edge) * 0.5f), edge, edge },
                             color);
            break;
        }
        case Icon::Release:  // break out of orbit
            arc({ 7, 9 }, 5, 0, 270);
            path({ { 7, 9 }, { 14, 2 } });
            path({ { 9, 2 }, { 14, 2 }, { 14, 7 } });
            break;
        case Icon::Weapon:
            arc({ 8, 8 }, 5);
            arc({ 8, 8 }, 4);
            path({ { 8, 1 }, { 8, 6 } });
            path({ { 8, 10 }, { 8, 15 } });
            break;
        case Icon::Tractor:
            arc({ 6, 6 }, 4, 135, 315);
            path({ { 3.2f, 8.8f }, { 6, 11 } });
            path({ { 8.8f, 3.2f }, { 11, 6 } });
            arc({ 6, 6 }, 7, 18, 72);
            arc({ 6, 6 }, 10, 28, 62);
            break;
        case Icon::Repair:
            path({ { 14, 6 },
                   { 14, 8 },
                   { 11, 10 },
                   { 9, 10 },
                   { 5, 14 },
                   { 2, 11 },
                   { 6, 7 },
                   { 6, 5 },
                   { 8, 2 },
                   { 10, 2 },
                   { 9, 5 },
                   { 11, 7 },
                   { 14, 6 } });
            break;
        case Icon::Stabiliser:
            arc({ 8, 4 }, 2);
            path({ { 8, 6 }, { 8, 14 } });
            path({ { 4, 8 }, { 12, 8 } });
            path({ { 2, 10 }, { 4, 13 }, { 8, 14 }, { 12, 13 }, { 14, 10 } });
            break;
        case Icon::Module:
            path({ { 4, 4 }, { 12, 4 }, { 12, 12 }, { 4, 12 }, { 4, 4 } });
            for (float i : { 6.0f, 10.0f })
            {
                path({ { i, 2 }, { i, 4 } });
                path({ { i, 12 }, { i, 14 } });
                path({ { 2, i }, { 4, i } });
                path({ { 12, i }, { 14, i } });
            }
            break;

        case Icon::Pin:
            path({ { 5, 2 }, { 11, 2 }, { 11, 7 }, { 13, 10 }, { 3, 10 }, { 5, 7 }, { 5, 2 } });
            path({ { 8, 10 }, { 8, 15 } });
            break;
        case Icon::Close:
            path({ { 3, 3 }, { 13, 13 } });
            path({ { 13, 3 }, { 3, 13 } });
            break;
        case Icon::Collapse: path({ { 3, 11 }, { 13, 11 } }); break;
        case Icon::Expand: path({ { 3, 3 }, { 13, 3 }, { 13, 13 }, { 3, 13 }, { 3, 3 } }); break;
    }
}

void DrawMark(Vector2 centre, float radius, Mark mark, Color color)
{
    if (color.a == 0 || radius <= 0.0f)
        return;
    switch (mark)
    {
        case Mark::None: break;
        case Mark::Ring:
            DrawCircleV(centre, radius * 0.45f, color);
            DrawRing(centre, radius * 0.8f, radius, 0.0f, 360.0f, 24, color);
            break;
        case Mark::Circle: DrawCircleV(centre, radius * 0.85f, color); break;
        // A diamond and a triangle have less area than a circle the same size across; a
        // little larger, they read as the same weight.
        case Mark::Diamond: DrawPoly(centre, 4, radius, 0.0f, color); break;
        case Mark::Triangle:
            DrawPoly({ centre.x, centre.y + radius * 0.15f }, 3, radius * 1.1f, -90.0f, color);
            break;
        case Mark::Square:
        {
            const float h = radius * 0.75f;
            DrawRectangleV({ centre.x - h, centre.y - h }, { 2.0f * h, 2.0f * h }, color);
            break;
        }
    }
}

void DrawNotch(Vector2 centre, float r, float size, Color color)
{
    if (color.a == 0 || size <= 0.0f)
        return;
    // Its base on the bracket's top edge, its point into the bracket: counter-clockwise, as
    // raylib wants a triangle, with y down.
    const float y = centre.y - r;
    DrawTriangle({ centre.x - size, y }, { centre.x, y + size }, { centre.x + size, y }, color);
}

void FillShape(Rectangle r, Corner corner, float radius, Color color)
{
    if (color.a == 0 || r.width <= 0.0f || r.height <= 0.0f)
        return;
    const float c = Clamp(r, radius);
    if (corner == Corner::Square || c <= 0.0f)
        DrawRectangleRec(r, color);
    else if (corner == Corner::Rounded)
        DrawRectangleRounded(r, std::min(1.0f, 2.0f * c / std::min(r.width, r.height)), 6, color);
    else
    {
        Vector2 p[6];
        Fan(p, ChamferPoints(r, c, p), color);
    }
}

void OutlineShape(Rectangle r, Corner corner, float radius, float width, Color color)
{
    if (color.a == 0 || r.width <= 0.0f || r.height <= 0.0f)
        return;
    const float c = Clamp(r, radius);
    if (corner == Corner::Square || c <= 0.0f)
        DrawRectangleLinesEx(r, width, color);
    else if (corner == Corner::Rounded)
    {
        // raylib draws a rounded outline outside its rectangle; inset, it stays inside.
        const Rectangle in = Grow(r, -width);
        const float     s = std::max(1.0f, std::min(in.width, in.height));
        DrawRectangleRoundedLinesEx(in, std::min(1.0f, 2.0f * c / s), 6, width, color);
    }
    else
    {
        // Each side as a band inside the shape: the straight ones as rectangles, the cuts as
        // quads along the diagonal, so the corners meet without gaps or overlaps.
        Vector2 p[6];
        ChamferPoints(r, c, p);
        const float d = width * 0.41421356f;  // how far a 45-degree band's inner edge moves along
        // Top, right, bottom, left, in from the cut to the far corner.
        DrawRectangleRec({ r.x + c, r.y, r.width - c, width }, color);
        DrawRectangleRec({ r.x + r.width - width, r.y + width, width, r.height - c - width },
                         color);
        DrawRectangleRec({ r.x, r.y + r.height - width, r.width - c, width }, color);
        DrawRectangleRec({ r.x, r.y + c, width, r.height - c - width }, color);
        // The two cuts: the outer diagonal and the same one moved in by the width.
        const Vector2 tl[4] = {
            p[0], p[1], { p[1].x + width, p[1].y + d }, { p[0].x + d, p[0].y + width }
        };
        const Vector2 br[4] = {
            p[3], p[4], { p[4].x - width, p[4].y - d }, { p[3].x - d, p[3].y - width }
        };
        Fan(tl, 4, color);
        Fan(br, 4, color);
    }
}

void FillShapeFromScreen(Rectangle r, Corner corner, float radius, const Texture2D& texture,
                         Vector2 screen, Color tint)
{
    if (texture.id == 0 || r.width <= 0.0f || r.height <= 0.0f || screen.x <= 0.0f ||
        screen.y <= 0.0f)
        return;
    const float c = corner == Corner::Chamfer ? Clamp(r, radius) : 0.0f;
    Vector2     p[6];
    int         n = 0;
    if (c > 0.0f)
        n = ChamferPoints(r, c, p);
    else
    {
        // Rounded corners are left square here: the panel drawn over it is rounded, and the
        // few pixels of blur in each corner are the world's own colours, blurred.
        p[0] = { r.x, r.y };
        p[1] = { r.x, r.y + r.height };
        p[2] = { r.x + r.width, r.y + r.height };
        p[3] = { r.x + r.width, r.y };
        n = 4;
    }
    auto uv = [&](Vector2 v)
    {
        // A render texture is stored upside down.
        rlColor4ub(tint.r, tint.g, tint.b, tint.a);
        rlTexCoord2f(v.x / screen.x, 1.0f - v.y / screen.y);
        rlVertex2f(v.x, v.y);
    };
    Fan(p, n, texture.id, uv);
}

void FillTopBand(Rectangle r, float cut, Color from, Color to, bool across)
{
    if ((from.a == 0 && to.a == 0) || r.width <= 0.0f || r.height <= 0.0f)
        return;
    const float     c = Clamp(r, cut);
    const Vector2   p[5] = { { r.x + c, r.y },
                             { r.x, r.y + c },
                             { r.x, r.y + r.height },
                             { r.x + r.width, r.y + r.height },
                             { r.x + r.width, r.y } };
    const Texture2D shapes = GetShapesTexture();
    const Rectangle white = GetShapesTextureRectangle();
    auto            vertex = [&](Vector2 v)
    {
        // A linear shade is exact across a fan: each triangle interpolates it as it should.
        const float f = across ? (v.x - r.x) / r.width : (v.y - r.y) / r.height;
        auto        mix = [f](unsigned char a, unsigned char b)
        { return (unsigned char)std::lround((float)a + ((float)b - (float)a) * f); };
        rlColor4ub(mix(from.r, to.r), mix(from.g, to.g), mix(from.b, to.b), mix(from.a, to.a));
        rlTexCoord2f(white.x / (float)shapes.width, white.y / (float)shapes.height);
        rlVertex2f(v.x, v.y);
    };
    Fan(p, 5, GetShapesTexture().id, vertex);
}

void FillFadeRight(Rectangle r, Color color)
{
    DrawRectangleGradientH((int)r.x, (int)r.y, (int)r.width, (int)r.height, color,
                           Faded(color, 0.0f));
}

void FillFadeUp(Rectangle r, Color color)
{
    DrawRectangleGradientV((int)r.x, (int)r.y, (int)r.width, (int)r.height, Faded(color, 0.0f),
                           color);
}

void DrawGlow(Rectangle r, Corner corner, float radius, Color color, float spread)
{
    if (color.a == 0 || spread < 1.0f)
        return;
    // Rings of the shape, wider and fainter outwards; laid over each other they fall off
    // smoothly enough at the few pixels a glow is wide.
    constexpr int RINGS = 4;
    for (int i = RINGS; i >= 1; i--)
    {
        const float f = (float)i / (float)RINGS;
        FillShape(Grow(r, spread * f), corner, radius + spread * f,
                  Faded(color, 0.35f * (1.0f - f) + 0.08f));
    }
}

void DrawShadow(Rectangle r, Corner corner, float radius, Shadow shadow, float scale)
{
    if (shadow == Shadow::None)
        return;
    if (shadow == Shadow::Offset)
    {
        // A hard copy of the window, down and to the right: a plate standing off the screen.
        const float d = std::round(4.0f * scale);
        FillShape({ r.x + d, r.y + d, r.width, r.height }, corner, radius, Color{ 0, 0, 0, 128 });
        return;
    }
    // Soft: wide, faint and low, as light from above would cast it. One blurred square,
    // stretched by its middle: drawn as layers of the window's own shape, it was six fills the
    // size of the window, which a laptop's GPU paid two milliseconds a frame for at 1080p.
    const Texture2D& t = ShadowTexture();
    const float      spread = (float)SHADOW_EDGE * scale, drop = 8.0f * scale;
    const NPatchInfo n{ { 0.0f, 0.0f, (float)t.width, (float)t.height },
                        SHADOW_EDGE * 3 / 2,
                        SHADOW_EDGE * 3 / 2,
                        SHADOW_EDGE * 3 / 2,
                        SHADOW_EDGE * 3 / 2,
                        NPATCH_NINE_PATCH };
    (void)radius;  // a blur this wide hides the corner it came from
    DrawTextureNPatch(t, n, Grow({ r.x, r.y + drop, r.width, r.height }, spread), { 0.0f, 0.0f },
                      0.0f, WHITE);
}

void UnloadPaint()
{
    if (g_shadow.id != 0)
        UnloadTexture(g_shadow);
    g_shadow = {};
}

void DrawDashes(Rectangle r, Color color, float dash, float gap)
{
    if (color.a == 0 || dash < 1.0f)
        return;
    const bool  across = r.width >= r.height;
    const float length = across ? r.width : r.height;
    for (float at = 0.0f; at < length; at += dash + gap)
    {
        const float n = std::min(dash, length - at);
        DrawRectangleRec(across ? Rectangle{ r.x + at, r.y, n, r.height }
                                : Rectangle{ r.x, r.y + at, r.width, n },
                         color);
    }
}

void DrawStripes(Rectangle r, Color color, float on, float off)
{
    if (color.a == 0 || on < 1.0f)
        return;
    for (float at = 0.0f; at < r.width; at += on + off)
        DrawRectangleRec({ r.x + at, r.y, std::min(on, r.width - at), r.height }, color);
}

void DrawGlowString(Face face, std::string_view text, Vector2 pos, float px, Color color,
                    Color glow)
{
    if (glow.a > 0)
    {
        // The text itself, faint, a pixel or two out in eight directions: a halo the shape of
        // its letters, which a blurred rectangle would not be.
        const Color   halo = Faded(glow, 0.3f);
        const float   d = std::max(1.0f, std::round(px / 9.0f));
        const Vector2 at[8] = { { -d, 0 },  { d, 0 }, { 0, -d }, { 0, d },
                                { -d, -d }, { d, d }, { -d, d }, { d, -d } };
        for (const Vector2& o : at)
            DrawString(face, text, { pos.x + o.x, pos.y + o.y }, px, halo);
    }
    DrawString(face, text, pos, px, color);
}

void SetBackdrop(const Backdrop& b)
{
    g_backdrop = b;
}

const Backdrop& CurrentBackdrop()
{
    return g_backdrop;
}

}  // namespace Ui
