#include "ui/Window.h"
#include "ui/Layout.h"  // Ellipsize
#include "ui/Paint.h"
#include "ui/UiTheme.h"

#include <algorithm>
#include <cmath>

Window::Window(std::string title, Content content)
    : title_(std::move(title)), content_(std::move(content))
{
}

Rectangle Window::TitleBar(Rectangle b)
{
    return { b.x, b.y, b.width, Ui::Px(Ui::CurrentTheme().metrics.titleHeight) };
}

Rectangle Window::CloseButton(Rectangle b)
{
    const float s = Ui::Px(Ui::CurrentTheme().metrics.titleHeight);
    return { b.x + b.width - s, b.y, s, s };
}

Rectangle Window::CollapseButton(Rectangle b)
{
    Rectangle r = CloseButton(b);
    r.x -= r.width;
    return r;
}

Rectangle Window::PinButton(Rectangle b)
{
    Rectangle r = CollapseButton(b);
    r.x -= r.width;
    return r;
}

Rectangle Window::ContentArea(Rectangle b, bool instrument)
{
    const float p = instrument ? 0.0f : Ui::Px(Ui::CurrentTheme().metrics.padding);
    const float t = Ui::Px(Ui::CurrentTheme().metrics.titleHeight);
    return { b.x + p, b.y + t + p, b.width - 2 * p, b.height - t - 2 * p };
}

Rectangle Window::ResizeGrip(Rectangle b)
{
    const float s = Ui::Px(Ui::CurrentTheme().metrics.resizeGrip);
    return { b.x + b.width - s, b.y + b.height - s, s, s };
}

Rectangle Window::TabRect(Rectangle b, int i, int n)
{
    const float room = std::max(PinButton(b).x - b.x, 0.0f);
    const float w =
        std::min(Ui::Px(Ui::CurrentTheme().metrics.tabWidth), room / (float)std::max(n, 1));
    return { b.x + w * (float)i, b.y, w, Ui::Px(Ui::CurrentTheme().metrics.titleHeight) };
}

void Window::DrawPanel(Rectangle bounds, const Chrome& chrome) const
{
    const Ui::Theme& t = Ui::CurrentTheme();
    const bool       owner = chrome.owner;
    const Vector2    mouse = GetMousePosition();
    // The frame's shape, from the theme's tokens (style.*): its corners, its shadow, how its
    // title bar is filled, whether it is glass.
    const Ui::Corner corner = t.style.corner;
    const float      wr = corner == Ui::Corner::Square ? 0.0f : Ui::Px(t.metrics.windowRadius);
    const float      cut = corner == Ui::Corner::Chamfer ? wr : 0.0f;
    const float      line = std::max(1.0f, std::floor(t.metrics.border * Ui::Scale()));
    const bool       glass = t.style.panel == Ui::PanelStyle::Glass;
    const bool       overlay = t.style.panel == Ui::PanelStyle::Overlay;
    const Color      glow = Ui::Faded(t.colors.accent, t.style.glow);

    Ui::DrawShadow(bounds, corner, wr, t.style.shadow, Ui::Scale());
    // The body. Over the blurred world when there is one and the theme is made for it: the
    // blur is opaque, so the window behind never shows through, only the world.
    const Ui::Backdrop& backdrop = Ui::CurrentBackdrop();
    if (t.style.blurs && backdrop.texture != nullptr)
    {
        Ui::FillShapeFromScreen(bounds, corner, wr, *backdrop.texture, backdrop.screen, WHITE);
        Ui::FillShape(bounds, corner, wr, t.style.blurPanel);
    }
    else if (overlay)
        Ui::DrawSurface(bounds);
    else
        Ui::FillShape(bounds, corner, wr, t.colors.panel);
    if (glass)  // a sheen from the top, as light on a pane
        Ui::FillTopBand({ bounds.x, bounds.y, bounds.width, bounds.height * 0.4f }, cut,
                        Color{ 255, 255, 255, 16 }, Color{ 255, 255, 255, 3 }, false);

    const Rectangle bar = TitleBar(bounds);
    switch (t.style.titleBar)
    {
        case Ui::TitleBar::Solid:
            if (corner == Ui::Corner::Rounded && wr > 0.0f)
            {
                // Rounded on top only: a rounded bar, its lower half squared off.
                Ui::FillShape(bar, corner, wr, t.colors.title);
                DrawRectangleRec({ bar.x, bar.y + bar.height * 0.5f, bar.width, bar.height * 0.5f },
                                 t.colors.title);
            }
            else
                Ui::FillTopBand(bar, cut, t.colors.title, t.colors.title, true);
            if (!chrome.collapsed && corner == Ui::Corner::Square)
                DrawRectangleRec({ bar.x, bar.y + bar.height - line, bar.width, line },
                                 t.colors.border);
            break;
        case Ui::TitleBar::Fade:
            Ui::FillTopBand(bar, cut, t.colors.title, Ui::Faded(t.colors.title, 0.0f), true);
            break;
        case Ui::TitleBar::Clear:
            if (!chrome.collapsed)
            {
                const float inset = overlay ? Ui::Px(t.metrics.padding) : 0.0f;
                DrawRectangleRec(
                    { bar.x + inset, bar.y + bar.height - line, bar.width - 2 * inset, line },
                    t.colors.border);
            }
            break;
    }
    if (t.metrics.titleMark > 0.0f)  // the theme marks a title bar with a stripe down its left
        DrawRectangleRec(
            { bar.x, bar.y + cut, std::max(1.0f, Ui::Px(t.metrics.titleMark)), bar.height - cut },
            t.colors.accent);

    const float px = Ui::Px(t.fontSize.title);
    const float pad = Ui::Px(t.metrics.padding);
    auto width = [px](std::string_view s) { return Ui::MeasureString(Ui::Face::Heading, px, s).x; };
    if (chrome.tabs.size() >= 2)
    {
        // A stack: one tab per window, the one in front joined to the body below it.
        const int n = (int)chrome.tabs.size();
        for (int i = 0; i < n; i++)
        {
            const Rectangle tr = TabRect(bounds, i, n);
            const bool      front = i == chrome.activeTab;
            const bool      over = owner && CheckCollisionPointRec(mouse, tr);
            Color           ink = front ? t.colors.titleText : t.colors.dim;
            if (front)
                switch (t.style.tabs)
                {
                    case Ui::TabStyle::Filled:
                        DrawRectangleRec(tr, t.colors.accent);
                        ink = t.colors.onAccent;
                        break;
                    case Ui::TabStyle::Segmented:
                    {
                        // A raised plate in the bar, as the tabs inside a window are.
                        const float     in = Ui::Px(3.0f);
                        const Rectangle plate{ tr.x + in, tr.y + in, tr.width - 2.0f * in,
                                               tr.height - 2.0f * in };
                        Ui::FillShape({ plate.x, plate.y + 1.0f, plate.width, plate.height },
                                      Ui::Corner::Rounded, Ui::Px(t.metrics.radius),
                                      Color{ 0, 0, 0, 100 });
                        Ui::FillShape(plate, Ui::Corner::Rounded, Ui::Px(t.metrics.radius),
                                      t.colors.title);
                        break;
                    }
                    default:
                        if (!overlay)
                            DrawRectangleRec(tr, t.colors.panel);
                        break;
                }
            else if (over)
                DrawRectangleRec(tr, t.colors.hover);
            if (i > 0 && !overlay)
                DrawLineEx({ tr.x, tr.y + 3.0f }, { tr.x, tr.y + tr.height - 3.0f }, 1.0f,
                           t.colors.border);
            const float inner = pad * 0.5f;
            const float space = tr.width - 2.0f * inner;
            if (space >= width(".."))
                Ui::DrawGlowString(
                    Ui::Face::Heading, Ui::Ellipsize(chrome.tabs[i], space, width),
                    { tr.x + inner, Ui::CentredTop(Ui::Face::Heading, px, tr.y, tr.height) }, px,
                    ink, front ? glow : Color{ 0, 0, 0, 0 });
            if (front &&
                (t.style.tabs == Ui::TabStyle::Underline || t.style.tabs == Ui::TabStyle::Boxed))
            {
                const float mark = overlay ? Ui::Px(t.metrics.tabMark) : 2.0f;
                const float y = overlay ? tr.y + tr.height - mark : tr.y;
                DrawRectangleRec({ tr.x, y, tr.width, mark }, t.colors.accent);
            }
        }
    }
    else
    {
        const std::string& title = chrome.tabs.size() == 1 ? chrome.tabs[0] : title_;
        float              x = bounds.x + pad;
        const float        right = PinButton(bounds).x;
        const float        side = std::clamp(bar.height - Ui::Px(t.metrics.padding), px, px * 1.4f);
        if (chrome.icon && x + side <= right)
        {
            Ui::DrawIcon(*chrome.icon, { x, bar.y + (bar.height - side) * 0.5f, side, side },
                         t.colors.titleText);
            x += side + Ui::Px(t.metrics.gap);
        }
        const float space = right - x;
        if (space >= width(".."))
            Ui::DrawGlowString(Ui::Face::Heading, Ui::Ellipsize(title, space, width),
                               { x, Ui::CentredTop(Ui::Face::Heading, px, bar.y, bar.height) }, px,
                               t.colors.titleText, glow);
    }
    if (!overlay)
        Ui::OutlineShape(bounds, corner, wr, line, t.colors.border);
    if (glass && cut > 0.0f)
    {
        // The cut corners drawn in the accent: what makes the plate read as one.
        DrawLineEx({ bounds.x, bounds.y + cut }, { bounds.x + cut, bounds.y }, line,
                   t.colors.accent);
        DrawLineEx({ bounds.x + bounds.width - cut, bounds.y + bounds.height },
                   { bounds.x + bounds.width, bounds.y + bounds.height - cut }, line,
                   t.colors.accent);
    }
}

void Window::DrawButtons(Rectangle bounds, const Chrome& chrome) const
{
    const Ui::Theme& t = Ui::CurrentTheme();
    const Vector2    mouse = GetMousePosition();
    auto             button = [&](Rectangle r, Ui::Icon icon, bool lit = false)
    {
        const bool hot = chrome.owner && CheckCollisionPointRec(mouse, r);
        const bool overlay = t.style.panel == Ui::PanelStyle::Overlay;
        if (overlay)
        {
            if ((hot || lit) && !chrome.instrument)
                DrawRectangleRec(r, Ui::CommandFill(t, hot, lit));
        }
        else if (hot || lit || chrome.instrument)
            DrawRectangleRec(r, hot ? t.colors.border : lit ? t.colors.selected : t.colors.shade);
        const float side = std::min(r.height, Ui::Px(t.fontSize.title));
        const auto  draw = overlay && chrome.instrument ? Ui::DrawHudIcon : Ui::DrawIcon;
        draw(icon, { r.x + (r.width - side) * 0.5f, r.y + (r.height - side) * 0.5f, side, side },
             hot || lit ? t.colors.accent : t.colors.dim);
    };
    button(CloseButton(bounds), Ui::Icon::Close);
    button(CollapseButton(bounds), chrome.collapsed ? Ui::Icon::Expand : Ui::Icon::Collapse);
    button(PinButton(bounds), Ui::Icon::Pin, chrome.pinned);
}

void Window::Draw(Rectangle bounds, const Chrome& chrome, Ui::Focus* focus,
                  std::string_view id) const
{
    const Ui::Theme& t = Ui::CurrentTheme();
    const Rectangle  bar = TitleBar(bounds);
    const bool       overlay = t.style.panel == Ui::PanelStyle::Overlay;
    const bool       controls = chrome.ShowControls(overlay);
    if (chrome.instrument && controls)
    {
        // The strip still takes a drag while the grip is hidden.
        const float w = std::min(Ui::Px(36.0f), bar.width * 0.25f);
        const float h = std::max(1.0f, Ui::Px(t.metrics.border));
        DrawRectangleRec({ bar.x + (bar.width - w) * 0.5f, bar.y + (bar.height - h) * 0.5f, w, h },
                         t.colors.dim);
    }
    else if (!chrome.instrument)
        DrawPanel(bounds, chrome);
    if (chrome.dropTarget)  // let go here and it becomes a tab of this
        DrawRectangleLinesEx(bar, Ui::Px(2.0f), t.colors.accent);
    if (controls)
        DrawButtons(bounds, chrome);
    if (chrome.collapsed)
        return;

    const bool      resize = controls && chrome.resizable && !chrome.pinned;
    const Rectangle g = ResizeGrip(bounds);
    const bool      over = resize && chrome.owner && CheckCollisionPointRec(GetMousePosition(), g);
    if (content_)
    {
        // The instrument's controls reach right to the corner. A press on the resize
        // grip belongs to the desk alone, even if a button is underneath it.
        const bool     owner = chrome.owner && !chrome.dragging && !over;
        Ui::MouseScope scope(owner);
        Ui::Frame      frame(ContentArea(bounds, chrome.instrument), owner, focus, id);
        content_(frame);
    }

    if (resize)
    {
        // Three short diagonals in the corner, the grip every desktop draws.
        const Color gc = over                ? t.colors.accent
                         : chrome.instrument ? t.colors.dim
                                             : t.colors.border;
        const float x1 = g.x + g.width - 3.0f, y1 = g.y + g.height - 3.0f;
        for (int i = 1; i <= 3; i++)
        {
            const float d = g.width * 0.25f * (float)i;
            DrawLineEx({ x1 - d, y1 }, { x1, y1 - d }, 1.0f, gc);
        }
    }
}
