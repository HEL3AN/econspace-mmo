// The instruments between the ship and the pilot. Clay owns the hit boxes and tooltips,
// just as it does for the list views. Only the instrument faces are painted by hand.
#include "core/Game.h"
#include "entities/Station.h"
#include "sim/Observation.h"
#include "ui/Paint.h"
#include "ui/Units.h"
#include "raymath.h"

#include <array>
#include <cmath>
#include <optional>

namespace
{
using Ui::Face;
using Ui::Icon;
using Ui::Px;

// Status and the flight deck read precisely the same layers and thresholds.
template <class Add> void ReadLayers(const Ship& ship, const Proto::PlayerView& pv, Add add)
{
    const auto& t = Ui::CurrentTheme();
    const auto& c = t.colors;
    if (ship.GetMaxShields() > 0)
        add(Icon::Shield, "Shields", ship.GetShields() / ship.GetMaxShields(), t.standing.own);
    if (ship.GetMaxArmour() > 0)
        add(Icon::Armor, "Armour", ship.GetArmour() / ship.GetMaxArmour(), c.warn);
    const float hull = ship.GetHull() / std::max(1.0f, ship.GetMaxHull());
    add(Icon::Hull, "Hull", hull, hull > 0.3f ? c.titleText : c.bad);
    if (pv.maxEnergy > 0)
    {
        const float energy = pv.energy / pv.maxEnergy;
        add(Icon::Capacitor, "Capacitor", energy, energy > 0.2f ? c.instrument : c.bad);
    }
}

Icon ModuleIcon(const Proto::ModuleView& m)
{
    switch ((Ships::ModuleKind)m.kind)
    {
        case Ships::ModuleKind::Weapon: return Icon::Weapon;
        case Ships::ModuleKind::Repair: return Icon::Repair;
        case Ships::ModuleKind::Hardener: return Icon::Armor;
        case Ships::ModuleKind::Sensor: return Icon::Radar;
        case Ships::ModuleKind::Utility:
            return m.id == "weapons.tractor" ? Icon::Tractor : Icon::Module;
    }
    return Icon::Module;
}

// The tape and gauges cast a shadow per mark, leaving the space between them open.
void Mark(Rectangle r, Color ink, float gap = -1.0f)
{
    const auto& t = Ui::CurrentTheme();
    if (t.style.panel == Ui::PanelStyle::Overlay)
    {
        const float d = Ui::HudShadowWidth();
        const float dx = gap < 0 ? d : std::min(d, gap * 0.5f);
        DrawRectangleRec({ r.x - dx, r.y - d, r.width + 2 * dx, r.height + 2 * d },
                         Ui::HudShadowColor(t));
    }
    DrawRectangleRec(r, ink);
}

// A caption and optional symbol centred together. Shorten names, never the number next
// to one. All geometry is relative to the cell, so a tab or a resized instrument works too.
void Caption(Rectangle r, std::string_view text, Color ink, Face face, float size,
             std::optional<Icon> icon = {})
{
    const auto& t = Ui::CurrentTheme();
    const float px = Px(size);
    const auto  width = [&](std::string_view s) { return Ui::MeasureString(face, px, s).x; };
    const float side = std::min(r.height * 0.76f, Px(t.fontSize.title));
    const float offset = icon ? side + Px(t.metrics.rowGap) : 0;
    const auto  label = Ui::Ellipsize(text, std::max(0.0f, r.width - offset), width);
    const float x = r.x + (r.width - offset - width(label)) * 0.5f;
    const bool  overlay = t.style.panel == Ui::PanelStyle::Overlay;
    if (icon)
    {
        const auto draw = overlay ? Ui::DrawHudIcon : Ui::DrawIcon;
        draw(*icon, { x, r.y + (r.height - side) * 0.5f, side, side }, ink);
    }
    const Vector2 pos{ x + offset, Ui::CentredTop(face, px, r.y, r.height) };
    if (overlay)
        Ui::DrawHudText(face, label, pos, px, ink, &r);
    else
    {
        Ui::DrawString(face, label, { pos.x, pos.y + Px(1) }, px, t.colors.backdrop, &r);
        Ui::DrawString(face, label, pos, px, ink, &r);
    }
}

// The tape is relative to rated speed. The small pointer beside the reading is
// the ship's nose, the dot is the course. They can diverge during a turn.
void Speed(Rectangle r, const Ship& ship, std::string_view status, bool hot,
           std::string_view shortcut)
{
    const auto& t = Ui::CurrentTheme();
    const auto& c = t.colors;
    const float speed = ship.GetSpeed();
    const float fraction = std::clamp(speed / std::max(ship.GetStats().maxSpeed, 1.0f), 0.0f, 1.0f);
    const float gap = Px(t.metrics.rowGap);
    const float width = std::min(r.width, Px(t.metrics.buttonHeight * 6));
    const float height = std::min(r.height, Px(t.metrics.buttonHeight * 4));
    if (width <= 0 || height <= 0)
        return;
    const float x = r.x + (r.width - width) * 0.5f;
    const float y = r.y + (r.height - height) * 0.5f;
    const float mid = x + width * 0.5f;
    const float top = y + height * 0.56f;
    const float h = height * 0.1f;
    const float side = std::min(height * 0.23f, width * 0.32f);
    const float baseline = top + h + (y + height - top - h) * 0.5f;
    const float label = Px(t.fontSize.body);
    std::string withKey;
    if (!shortcut.empty())
    {
        withKey = std::string(status) + " [" + std::string(shortcut) + "]";
        if (Ui::MeasureString(Face::Regular, label, withKey).x + side + 2 * gap <= width)
            status = withKey;
    }
    const float   tw = std::min(std::max(0.0f, width - side - gap),
                                Ui::MeasureString(Face::Regular, label, status).x + gap);
    const Vector2 p{ mid - (tw + gap) * 0.5f, baseline };
    const auto    bearing = [&](float angle, float k)
    { return Vector2{ p.x + std::cos(angle) * side * k, p.y + std::sin(angle) * side * k }; };
    const float nose = ship.GetHeading();
    const float line = std::max(1.0f, Px(t.metrics.border) * 1.5f);
    const bool  overlay = t.style.panel == Ui::PanelStyle::Overlay;
    if (overlay)
        for (float a : { -1.0f, 1.0f })
            DrawLineEx(bearing(nose + a * 2.4f, 0.31f), bearing(nose, 0.31f),
                       line + 2 * Ui::HudShadowWidth(), c.backdrop);
    for (float a : { -1.0f, 1.0f })
        DrawLineEx(bearing(nose + a * 2.4f, 0.31f), bearing(nose, 0.31f), line, c.dim);
    if (speed > 0.1f)
    {
        const Vector2 v = ship.GetVelocity();
        const Vector2 dot = bearing(std::atan2(v.y, v.x), 0.49f);
        if (overlay)
            DrawCircleV(dot, side * 0.09f + Ui::HudShadowWidth(), c.backdrop);
        DrawCircleV(dot, side * 0.09f, c.instrument);
    }
    Caption({ p.x + side * 0.5f + gap, top + h, tw, y + height - top - h }, status,
            hot ? c.titleText : c.dim, Face::Regular, t.fontSize.body);

    const float       units = Ui::MeasureString(Face::Regular, label, "u/s").x;
    const bool        showUnits = width > units * 4;
    const float       space = width - (showUnits ? units + gap : 0);
    const std::string value = TextFormat("%.0f", speed);
    float             font = std::min(Px(t.fontSize.heading * 2.15f), height * 0.51f);
    font *= std::min(1.0f, space / std::max(1.0f, Ui::MeasureString(Face::Strong, font, value).x));
    const float measured = Ui::MeasureString(Face::Strong, font, value).x;
    const float left = x + (space - measured) * 0.5f;
    const float textY = Ui::CentredTop(Face::Strong, font, y, top - y - gap);
    const auto  text = overlay ? Ui::DrawHudText : Ui::DrawString;
    if (!overlay)
        Ui::DrawString(Face::Strong, value, { left + line, textY + line }, font, c.backdrop, &r);
    text(Face::Strong, value, { left, textY }, font, c.titleText, &r);
    if (showUnits)
    {
        const float unitY = textY + Ui::MetricsAt(Face::Strong, font).baseline -
                            Ui::MetricsAt(Face::Regular, label).baseline;
        text(Face::Regular, "u/s", { left + measured + gap, unitY }, label, c.dim, &r);
    }
    Mark({ x, top - gap, width, Px(t.metrics.border) }, Ui::Faded(c.text, 0.42f));
    const int ticks = std::clamp((int)(width / Px(5.0f)), 8, 32);
    for (int i = 0; i < ticks; ++i)
    {
        const float tx = std::round(x + width * i / ticks);
        const float tick = std::max(1.0f, std::floor(width / ticks * 0.48f));
        Mark({ tx, top, tick, h }, i < fraction * ticks ? c.instrument : Ui::Faded(c.dim, 0.6f),
             std::max(0.0f, std::floor(width / ticks) - tick));
    }
}

void Gauge(Rectangle r, Icon icon, const char* name, float ratio, Color ink)
{
    const auto& t = Ui::CurrentTheme();
    const float gap = Px(t.metrics.gap);
    const float side = std::min(r.height, Px(t.metrics.rowHeight));
    const float mid = r.y + r.height * 0.5f;
    const bool  overlay = t.style.panel == Ui::PanelStyle::Overlay;
    const auto  draw = overlay ? Ui::DrawHudIcon : Ui::DrawIcon;
    const auto  text = overlay ? Ui::DrawHudText : Ui::DrawString;
    draw(icon, { r.x, mid - side * 0.5f, side, side }, ink);
    const float num = Ui::MeasureString(Face::Numbers, Px(t.fontSize.title), "100%").x + gap;
    const float caption =
        std::max(Ui::MeasureString(Face::Regular, Px(t.fontSize.title), "Armour").x,
                 Ui::MeasureString(Face::Regular, Px(t.fontSize.title), "Shields").x) +
        gap;
    const bool  wide = r.width > side + caption + num + gap * 2 + Px(t.metrics.buttonHeight * 2);
    const float label = wide ? caption : 0.0f;
    if (wide)
        text(Face::Regular, icon == Icon::Capacitor ? "Charge" : name,
             { r.x + side + gap,
               Ui::CentredTop(Face::Regular, Px(t.fontSize.title), r.y, r.height) },
             Px(t.fontSize.title), t.colors.text, &r);
    const float x = r.x + side + gap + label;
    const float w = r.x + r.width - num - gap - x;
    const float h = std::min(Px(t.metrics.barHeight * 2), r.height * 0.4f);
    if (w > 0)
    {
        const int   steps = wide ? 10 : 6;
        const float unit = w / steps;
        for (int i = 0; i < steps; ++i)
        {
            const float     start = unit * i;
            const Rectangle cell{ x + start, mid - h * 0.5f, unit * 0.85f, h };
            Mark(cell, Ui::Faded(t.colors.text, 0.16f), unit - cell.width);
            DrawRectangleRec({ cell.x, cell.y, std::clamp(w * ratio - start, 0.0f, cell.width), h },
                             ink);
        }
    }
    Caption({ r.x + r.width - num, r.y, num, r.height }, TextFormat("%.0f%%", ratio * 100),
            ratio <= 0.2f ? ink : t.colors.text, Face::Numbers, t.fontSize.title);
}

// The cycle continues after switching a module off. Show that independently of its switch.
void Slot(Rectangle r, const Proto::ModuleView* module, std::string_view key, bool hot,
          bool scanning)
{
    const auto& t = Ui::CurrentTheme();
    const auto& c = t.colors;
    // The scanner is a shortcut, never an extra fitted module.
    const bool        waiting = module && module->on && !module->why.empty();
    const bool        on = module ? module->on : scanning;
    const std::string name = module ? Obs::ModuleName(module->id) : "Scanner";
    const Color       ink = waiting ? c.warn : on ? c.instrument : c.titleText;
    const float       pad = Px(t.metrics.rowGap);
    const float       line = Px(t.fontSize.small * 1.25f);
    const float       rule = std::max(1.0f, std::round(Px(t.metrics.border) * 2));
    const bool        wide = r.width >= Px(t.metrics.tabWidth) && r.width >= r.height * 1.6f;
    const bool        label = !wide && r.height >= line * 3 && r.width >= line * 3;
    const bool        overlay = t.style.panel == Ui::PanelStyle::Overlay;
    const float       inset =
        overlay && label ? std::min(Px(t.metrics.gap), (r.height - 3 * line) * 0.5f) : 0;
    const float margin = std::max(pad, inset);
    // Keep multi-character keys whole. A very small slot still has the full tooltip.
    const float keySize = overlay ? t.fontSize.label : t.fontSize.small;
    const float keyWidth =
        std::max(line, std::ceil(Ui::MeasureString(Face::Numbers, Px(keySize), key).x));
    const bool badge = r.width >= keyWidth + (label ? 2 * margin + 3 * rule : line);
    const bool showOn =
        overlay && label && on && !waiting && r.width >= keyWidth + 2 * line + 2 * margin;
    if (overlay)
    {
        if (hot)
            Mark({ r.x + r.width * 0.25f, r.y, r.width * 0.5f, rule }, on ? ink : c.accent);
        // Retain a shape for active modules even when there is no room for the state.
        if (on && !wide && !showOn && !(label && waiting))
        {
            const Vector2 dot{ r.x + r.width - 2 * rule, r.y + 2 * rule };
            DrawCircleV(dot, rule + Ui::HudShadowWidth(), Ui::HudShadowColor(t));
            DrawCircleV(dot, rule, ink);
        }
    }
    else
    {
        DrawRectangleGradientEx(r, c.title, c.panel, c.panel, c.title);
        if (hot)
            DrawRectangleRec(r, c.hover);
        DrawRectangleRec({ r.x, r.y, r.width, rule }, on || hot ? ink : Ui::Faded(c.dim, 0.65f));
    }
    if (module && module->left > 0 && module->cycle > 0)
    {
        const float done = std::clamp(1.0f - module->left / module->cycle, 0.0f, 1.0f);
        Mark({ r.x, r.y + r.height - rule, r.width, rule }, c.track);
        DrawRectangleRec({ r.x, r.y + r.height - rule, r.width * done, rule }, c.instrument);
    }
    // Keep the key and caption clear of the icon as the rack shrinks to two rows.
    const float left = badge && !label ? keyWidth : 0;
    const float top = badge && label ? line + inset : rule;
    const float bottom = label ? line + std::max(pad, inset) : rule;
    const float iconSize =
        overlay ? Px(t.metrics.rowHeight + t.metrics.gap) : Px(t.metrics.buttonHeight * 1.8f);
    const float side =
        std::min({ iconSize, r.height - top - bottom - pad, r.width - left - 2 * pad });
    if (badge)
    {
        const float y = r.y + std::max(rule, inset);
        Caption({ r.x + margin, y, keyWidth, line }, key, on ? ink : c.dim, Face::Numbers, keySize);
        if (showOn)
            Caption({ r.x + r.width - margin - 2 * line, y, 2 * line, line }, "On", ink,
                    Face::Regular, t.fontSize.label);
    }
    if (side > 0)
    {
        const float x = r.x + left + (wide ? pad : (r.width - left - side) * 0.5f);
        const float y = r.y + top + (r.height - top - bottom - side) * 0.5f;
        const auto  draw = overlay ? Ui::DrawHudIcon : Ui::DrawIcon;
        draw(module ? ModuleIcon(*module) : Icon::Scanner, { x, y, side, side }, ink);
    }
    if (wide)
    {
        const float x = r.x + left + std::max(0.0f, side) + 2 * pad;
        const float width = r.x + r.width - x - pad;
        Caption({ x, r.y, width, r.height * 0.5f }, name, c.titleText, Face::Strong,
                t.fontSize.body);
        std::string state = waiting                      ? module->why
                            : on                         ? "On"
                            : module && module->left > 0 ? "Finishing"
                                                         : "Off";
        if (module && module->ammo >= 0)
            state += TextFormat("   %d left", module->ammo);
        Caption({ x, r.y + r.height * 0.5f, width, r.height * 0.5f }, state, ink, Face::Regular,
                t.fontSize.label);
    }
    else if (label)
        Caption({ r.x + pad, r.y + r.height - bottom, r.width - 2 * pad, line },
                waiting                                     ? module->why
                : module && module->id == "weapons.tractor" ? "Tractor"
                                                            : name,
                on ? ink : c.text, Face::Regular, t.fontSize.body);
}

struct Control
{
    std::string id;
    Icon        icon;
    const char* text;
    std::string hint;
    bool        enabled = true;
    bool        lit = false;
};

void Key(const Control& key, Rectangle r, bool hot)
{
    const auto& t = Ui::CurrentTheme();
    const auto& c = t.colors;
    const bool  on = key.enabled && key.lit;
    const Color light = key.icon == Icon::Stop ? c.warn : c.accent;
    const Color ink = !key.enabled ? Ui::Faded(c.dim, 0.65f)
                      : hot        ? c.titleText
                      : on         ? light
                                   : c.dim;
    if (hot && key.enabled)
        Mark({ r.x, r.y + r.height - Px(t.metrics.border), r.width, Px(t.metrics.border) }, light);
    const Face  face = Face::Strong;
    const float size = t.fontSize.label;
    // Keep an intelligible verb on compact panels. The icon is the first thing to give.
    const bool fits = r.width > Ui::MeasureString(face, Px(size), key.text).x +
                                    Px(t.fontSize.title + t.metrics.gap);
    Caption(r, key.text, ink, face, size, fits ? std::optional<Icon>(key.icon) : std::nullopt);
}
}  // namespace

std::string Game::ModuleHint(const Proto::ModuleView& m, int slot) const
{
    std::string text = Obs::ModuleName(m.id) + (m.on ? " on" : " off");
    if (m.kind == (int)Ships::ModuleKind::Weapon)
        text += ", group " + std::to_string(m.group);
    if (m.energy > 0)
        text += TextFormat(", %.1f energy a shot", m.energy);
    if (m.ammo >= 0)
        text += ", " + std::to_string(m.ammo) + " rounds left";
    if (!m.why.empty())
        text += " -- " + m.why;
    return text + "  (slot " + std::to_string(slot) + ", key " +
           bindings_.Label(KEY_ONE + slot - 1) + ")";
}

void Game::DrawShipGauges(Ui::Layout& L)
{
    const auto& pv = snapshot_.player;
    ReadLayers(*playerShip_, pv,
               [&](Icon icon, const char* name, float ratio, Color ink)
               {
                   const std::string delay =
                       icon == Icon::Shield && pv.shieldWait > 0.05f && ratio < 0.999f
                           ? TextFormat("waits %.0fs", std::ceil(pv.shieldWait))
                           : "";
                   L.Gauge(name, ratio, ink, delay);
               });
}

// Selection probes the same space the readout will occupy. If all sides are
// blocked, the pilot gets the full target window instead.
bool Game::DrawAimHint(bool paint) const
{
    if (!selected_ || !playerShip_ || mode_ != GameMode::Flying || hudHidden_ ||
        !Ui::BracketSetting() || desk_.IsOpen(WIN_MAP) || desk_.IsOpen(WIN_SENSOR) ||
        (selected_->GetKind() != EntityKind::Npc && selected_->GetKind() != EntityKind::PlayerShip))
        return false;
    const auto& layout = desk_.Layout();
    const int   flight = layout.Find(WIN_FLIGHT);
    if (flight == Ui::DeskLayout::NONE || !layout.Shown(flight) || layout.Collapsed(flight))
        return false;

    const Vector2 centre = GetWorldToScreen2D(selected_->GetPosition(), camera_);
    if (centre.x < 0 || centre.x > screenWidth_ || centre.y < 0 || centre.y > screenHeight_)
        return false;
    const auto it = std::find_if(snapshot_.entities.begin(), snapshot_.entities.end(),
                                 [&](const auto& e) { return e.id == selected_->GetId(); });
    if (it == snapshot_.entities.end() || playerShip_->GetGuns().empty())
        return false;

    const auto& t = Ui::CurrentTheme();
    const auto& c = t.colors;
    const float dist = Vector2Distance(it->pos, snapshot_.player.pos);
    const auto  aim = Obs::EstimateVolley(playerShip_->GetGuns(), dist,
                                          Obs::AngularVelocityOf(snapshot_.player, *it), it->size);
    const bool  orbit =
        playerShip_->GetHoldMode() == HoldMode::Orbit && playerShip_->GetHoldTargetId() == it->id;
    const std::string warning = aim.trackingLimited    ? "Tracking limit"
                                : aim.quality == 0     ? "Out of reach"
                                : aim.quality <= 0.33f ? "Move closer"
                                                       : "";
    const std::string reading =
        warning.empty() ? "Est. volley " + aim.percent : warning + "   " + aim.percent;
    const float lo = std::max(it->size * 1.1f, 30.0f);
    const bool  suggest = orbit && aim.trackingLimited && aim.holdRange >= lo;
    const int   target = layout.Find(WIN_TARGET);
    const bool  prompt =
        !desk_.KeyboardTaken() &&
        (target == Ui::DeskLayout::NONE || !layout.Shown(target) || layout.Collapsed(target));
    const std::string controls =
        suggest ? "Controls / Hold " +
                      Ui::Distance(std::min(aim.holdRange, std::max(60000.0f, lo * 4.0f)))
                : "Orbit / Hold";

    const float       gap = Px(t.metrics.gap), line = Px(t.metrics.rowHeight * 1.3f);
    const float       title = Px(t.fontSize.title * 1.3f), body = Px(t.fontSize.title);
    const float       key = Px(t.metrics.rowHeight);
    const std::string shortcut = bindings_.Label(KEY_T);
    const float       keySize = Px(t.fontSize.small);
    const float       keyText = Ui::MeasureString(Face::Strong, keySize, shortcut).x;
    const float       keyWidth = std::max(key, keyText + 2 * Px(t.metrics.rowGap));
    const auto        measure = [&](std::string_view s)
    { return Ui::MeasureString(Face::Strong, title, s).x; };
    const auto  name = Ui::Ellipsize(Overview::LabelOf(*it), Px(t.metrics.tabWidth), measure);
    const auto  distance = Ui::Distance(dist) + " u";
    const float offset = measure(name) + gap;
    const float mark = warning.empty() ? 0.0f : key + gap;
    const float width = std::max(
        { offset + Ui::MeasureString(Face::Numbers, body, distance).x,
          mark + Ui::MeasureString(Face::Regular, body, reading).x,
          prompt ? keyWidth + gap + Ui::MeasureString(Face::Strong, body, controls).x : 0.0f });
    const float   height = line * (prompt ? 3 : 2);
    const float   edge = ShipBracketRadius(*selected_) + gap;
    const Vector2 own = GetWorldToScreen2D(shipDrawPos_, camera_);
    const float   ownRadius = ShipBracketRadius(*playerShip_) + gap;
    // At knife range the text may clear our ship while its leader crosses
    // the hull. Prefer the side facing away from us in that case.
    const float firstSide =
        centre.x < own.x && std::abs(own.y - centre.y) <= ownRadius ? -1.0f : 1.0f;
    for (float dy : { 1.0f, -1.0f })
        for (float dx : { firstSide, -firstSide })
        {
            const float     lead = edge + gap * 8;
            const float     x = centre.x + dx * lead - (dx < 0 ? width : 0);
            const float     y = centre.y - line * 0.5f - (dy < 0 ? height - line : 0);
            const Rectangle r{ x, y, width, height };
            if (r.x < 0 || r.x + width > screenWidth_ || r.y < 0 ||
                r.y + r.height > screenHeight_ || CheckCollisionCircleRec(own, ownRadius, r) ||
                Ui::Overlapping(topBand_, r))
                continue;
            bool blocked = false;
            for (int i = 0; i < layout.Count(); ++i)
            {
                // Choosing Target or Attack closes the menu before the desk's next frame.
                if (!layout.Shown(i) || layout.Spec(i).layer == Ui::Layer::World ||
                    (layout.Spec(i).id == WIN_CONTEXT && !contextMenu_.IsOpen()))
                    continue;
                if (Ui::Overlapping(layout.Rect(i), r) ||
                    CheckCollisionPointRec(centre, layout.Rect(i)))
                {
                    blocked = true;
                    break;
                }
            }
            if (blocked)
                continue;
            if (!paint)
                return true;

            const float thin = std::max(1.0f, Px(t.metrics.border));
            const Color tint = Sensor::ColorOf(Sensor::Classify(*it, ViewerStanding()));
            DrawLineEx({ centre.x + dx * edge, centre.y },
                       { centre.x + dx * (lead - gap), centre.y }, thin, Ui::Faded(tint, 0.8f));
            auto text =
                [&](float left, float top, std::string_view s, Face face, float px, Color ink)
            {
                const Vector2 at{ left, Ui::CentredTop(face, px, top, line) };
                Ui::DrawString(face, s, { at.x + thin, at.y + thin }, px, c.backdrop);
                Ui::DrawString(face, s, at, px, ink);
            };
            text(x, y, name, Face::Strong, title, tint);
            text(x + offset, y, distance, Face::Numbers, body, c.titleText);
            if (!warning.empty())
            {
                const float mid = y + line * 1.5f;
                DrawTriangleLines({ x + key * 0.5f, mid - key * 0.45f }, { x, mid + key * 0.42f },
                                  { x + key, mid + key * 0.42f }, c.warn);
                const float px = key * 0.62f;
                text(x + (key - Ui::MeasureString(Face::Strong, px, "!").x) * 0.5f, y + line + thin,
                     "!", Face::Strong, px, c.warn);
            }
            text(x + mark, y + line, reading, Face::Regular, body, c.text);
            if (prompt)
            {
                const float top = y + line * 2;
                DrawRectangleLinesEx({ x, top + (line - key) * 0.5f, keyWidth, key }, thin,
                                     c.instrument);
                text(x + (keyWidth - keyText) * 0.5f, top, shortcut, Face::Strong, keySize,
                     c.instrument);
                text(x + keyWidth + gap, top, controls, Face::Strong, body, c.instrument);
            }
            return true;
        }
    return false;
}

void Game::DrawFlightContent(const Ui::Frame& f)
{
    using Actions::Verb;
    using Ui::Box;
    using Ui::Size;
    if (mode_ != GameMode::Flying || !playerShip_ || f.Area().height <= 0 || f.Area().width <= 0)
        return;

    const auto&            t = Ui::CurrentTheme();
    const auto&            c = t.colors;
    const auto&            pv = snapshot_.player;
    const Proto::LockView* active = nullptr;
    for (const auto& lock : pv.locks)
        if (lock.active)
            active = &lock;
    Entity*    aimed = active ? FindEntityById(active->id) : nullptr;
    const int  chosen = selected_ ? selected_->GetId() : 0;
    const auto action = selected_ ? Actions::CombatAction(Actions::For(ActionTarget(*selected_),
                                                                       playerShip_->GetPosition()))
                                  : std::nullopt;
    const bool combat = action || !pv.locks.empty() || weaponOn_;
    const bool ready = action && action->verb == Verb::Attack;
    const bool change = action && action->verb == Verb::SetActive;
    const bool drop = chosen != 0 && active && active->id == chosen;
    const bool holding = playerShip_->GetHoldMode() != HoldMode::None;
    const bool small = f.Area().width < Px(t.metrics.sidePanel * 1.35f);
    const int  count = (int)std::min<size_t>(8, pv.modules.size());
    const std::string id = std::to_string(chosen);
    const auto        shortcut = [&](int key, bool shift = false)
    { return std::string(shift ? " (Shift+" : " (") + bindings_.Label(key) + ")"; };
    const auto scanHint = "Open the scanner for signatures" + shortcut(KEY_P);
    // A changed target or a newly completed lock cannot inherit last frame's click.
    std::array<Control, 4> keys{
        { { "next", Icon::Next, small ? "Next" : "Next ship",
            "Select another ship, hostile first" + shortcut(KEY_TAB) },
          { "stab", Icon::Stabiliser, small ? "Stab" : "Stabiliser",
            "Toggle the stabiliser" + shortcut(KEY_X), true, pv.stabilizer },
          { "cargo", Icon::Cargo, "Cargo", "Open the cargo hold" + shortcut(KEY_I), true,
            desk_.IsOpen(WIN_INVENTORY) },
          { "scan", Icon::Scanner, small ? "Scan" : "Scanner", scanHint, true,
            desk_.IsOpen(WIN_SCANNER) } }
    };
    if (combat)
    {
        keys[1] =
            drop ? Control{ "drop/" + id, Icon::Unlock, small ? "Drop" : "Unlock",
                            (weaponOn_ ? "Guns on. Unlocking may transfer fire to another lock"
                                       : "Release this lock") +
                                shortcut(KEY_L, true) }
                 : Control{ (change ? "activate/" : "lock/") + id,
                            Icon::Lock,
                            change ? (small ? "Aim" : "Activate") : "Lock",
                            (weaponOn_ ? (change ? "Guns on. Transfer fire to the selected lock"
                                                 : "Guns on. Acquiring a lock may start fire")
                             : change  ? "Point the guns at this lock"
                                       : "Lock the selected ship") +
                                shortcut(KEY_L),
                            action && !ready,
                            true };
        keys[2] = { (ready && !weaponOn_ ? "fire/" : "waiting/") + id,
                    Icon::Fire,
                    "Fire",
                    weaponOn_ ? "Guns already on. Use Stop fire to disengage"
                    : ready   ? "Start shooting at the active target" + shortcut(KEY_F)
                              : "Select a ship and complete its active lock first",
                    ready && !weaponOn_,
                    true };
        keys[3] = { "cease",
                    Icon::Stop,
                    small ? "Cease" : "Stop fire",
                    "Stop all guns after their current cycles" + shortcut(KEY_F, true),
                    true,
                    weaponOn_ };
    }

    const float gap = t.metrics.rowGap;
    const float bar = t.metrics.buttonHeight;
    const float height = f.Area().height / Ui::Scale();
    const float row = std::min(bar, height * 0.18f);
    const float width = f.Area().width / Ui::Scale();
    // A tall stack has room for a rack below the instruments.
    const bool        tall = height > bar * 10 && height > width * 0.74f;
    const float       speedWidth = tall ? std::min({ bar * 6, height * 0.36f, width * 0.40f })
                                        : std::min(bar * 6, width * 0.24f);
    const bool        dock = nearbyStation_ && !combat && !BusyFlying();
    const auto        hold = playerShip_->GetHoldMode();
    const std::string speedId = holding ? "leave/" + std::to_string(playerShip_->GetHoldTargetId())
                                : dock  ? "berth/" + std::to_string(nearbyStation_->GetId())
                                        : "speed";
    const std::string status = hold == HoldMode::Orbit        ? "Orbit"
                               : hold == HoldMode::Keep       ? "Hold"
                               : holding                      ? "Follow"
                               : playerShip_->IsWarping()     ? "Warp"
                               : playerShip_->IsAutopilotOn() ? "Autopilot"
                               : pv.mining                    ? "Mining"
                               : dock                         ? "Dock"
                                                              : "Manual";
    const bool        scanner = count < 3 && !small && !tall;
    const int         slots = count + (scanner ? 1 : 0);
    const bool        showKeys = f.Hovered(f.Area()) || weaponOn_;
    const bool        showLock = active || weaponOn_;
    if (scanner && !combat)
        keys[3] = { "details",           Icon::Ship, "Ship",
                    "Show ship details", true,       desk_.IsOpen(WIN_STATUS) };
    std::string guns = weaponOn_ ? "Guns on" : "Guns off";
    if (active)
    {
        if (!active->held)
            guns += TextFormat("   Locking %.0f%%", active->progress * 100);
        guns += "   " + (aimed ? aimed->GetName() : std::string("Out of sight"));
    }
    else if (combat)
        guns += "   No lock";
    std::string gunLabel = guns;
    if (small && active)
    {
        gunLabel = weaponOn_ ? "On " : "Off ";
        if (!active->held)
            gunLabel += TextFormat("%.0f%% ", active->progress * 100);
        if (aimed)
            gunLabel += aimed->GetName();
    }

    Ui::Layout& L = flightLayout_;
    L.Begin(f);
    // Reserve the action rows even at rest. A hover never moves a gauge or
    // module under the pointer. The lock and cease-fire control stay in view.
    const float spacing = tall || small ? gap
                                        : std::clamp((width - speedWidth - 538.0f) * 0.5f, gap * 2,
                                                     t.metrics.gap * 5);
    const int   columns = !tall || slots > 4 ? 4 : slots > 2 ? 2 : 1;
    auto        rack = [&]
    {
        L.Column(Box().Id("rack").Grow().Gap(gap * 2),
                 [&]
                 {
                     if (!slots)
                         L.Row(Box().Id("empty").Grow(), [] {});
                     for (int first = 0; first < slots; first += columns)
                         L.Row(Box().Grow().Gap(gap * 2).Align(Ui::Align::Start, Ui::Align::Center),
                               [&]
                               {
                                   for (int i = first; i < std::min(slots, first + columns); ++i)
                                       L.Row(Box()
                                                 .Grow()
                                                 .Width(Size::Grow(0, tall ? 0 : bar * 3.73f))
                                                 .Height(Size::Grow(0, tall ? 0 : bar * 3.91f))
                                                 .Id(i == count ? "scanner-key" : "slot", i),
                                             [] {});
                               });
                 });
    };
    const uint32_t target = active ? (uint32_t)active->id : 0;
    L.Column(
        Box().Grow().Gap(gap),
        [&]
        {
            L.Row(Box().Id("active", target).GrowX().Height(Size::Fixed(row)), [] {});
            L.Row(Box().GrowX().Height(tall ? Size::Fixed(speedWidth) : Size::Grow()).Gap(spacing),
                  [&]
                  {
                      L.Row(Box().Id("layers").Grow(), [] {});
                      L.Row(Box().Id(speedId).Width(Size::Fixed(speedWidth)).Height(Size::Grow()),
                            [] {});
                      if (!tall)
                          rack();
                  });
            if (tall)
                rack();
            L.Row(Box().GrowX().Height(Size::Fixed(row * 1.3f)).Gap(gap).Pad(t.metrics.gap, 0),
                  [&]
                  {
                      if (showKeys)
                          for (const auto& key : keys)
                              L.Row(Box().Id(key.id).Grow(), [] {});
                  });
        });

    if (dock)
        L.Tooltip(speedId, "Request docking at " + nearbyStation_->GetName() + shortcut(KEY_E));
    else if (holding)
        L.Tooltip(speedId, Manoeuvre() + "   Click to disengage and brake here");
    else
        L.Tooltip(speedId, "Speed in units per second. Pointer: nose. Dot: course.");
    L.Tooltip("layers", "Open ship details and equipment");
    if (showLock)
        L.Tooltip("active", aimed ? guns + "  Click to select this ship" : guns, target);
    if (scanner)
        L.Tooltip("scanner-key", scanHint, count);
    if (showKeys)
        for (const auto& key : keys)
        {
            std::string tip = key.hint;
            if (selected_ &&
                (key.icon == Icon::Lock || key.icon == Icon::Unlock || key.icon == Icon::Fire))
                tip = selected_->GetName() + "  /  " + tip;
            L.Tooltip(key.id, tip);
        }
    for (int i = 0; i < count; ++i)
        L.Tooltip("slot", ModuleHint(pv.modules[i], i + 1), i);
    L.End();
    L.Draw();

    Rectangle layers = L.BoxOf("layers");
    const int rows = 1 + (int)(playerShip_->GetMaxShields() > 0) +
                     (int)(playerShip_->GetMaxArmour() > 0) + (int)(pv.maxEnergy > 0);
    layers.y += Px(gap);
    layers.height = (layers.height - 2 * Px(gap)) / rows;
    ReadLayers(*playerShip_, pv,
               [&](Icon icon, const char* name, float ratio, Color ink)
               {
                   Gauge(layers, icon, name, ratio, ink);
                   layers.y += layers.height;
               });
    if (L.Clicked("layers"))
        desk_.Toggle(WIN_STATUS);
    const bool hot = L.Hovered(speedId);
    Speed(L.BoxOf(speedId), *playerShip_, hot && holding ? "Release" : status, hot,
          dock && !small && !playerShip_->IsAutopilotOn() ? bindings_.Label(KEY_E) : "");
    if (L.Clicked(speedId))
    {
        if (holding)
            ReleaseHold();
        else if (dock)
            SendAction(Proto::Act::Dock{});
    }
    if (showLock)
        Caption(L.BoxOf("active", target), gunLabel, weaponOn_ ? c.warn : c.text, Face::Strong,
                t.fontSize.body, small ? std::nullopt : std::optional<Icon>(Icon::Target));
    if (aimed && L.Clicked("active", target))
    {
        selected_ = aimed;
        ShowSelection();
    }
    if (!slots)
        Caption(L.BoxOf("empty"), "No modules", c.dim, Face::Regular, t.fontSize.small);
    for (int i = 0; i < count; ++i)
    {
        Slot(L.BoxOf("slot", i), &pv.modules[i], bindings_.Label(KEY_ONE + i), L.Hovered("slot", i),
             false);
        if (L.Clicked("slot", i))
            SendAction(Proto::Act::Module{ i + 1, 0, -1, false });
    }
    if (scanner)
    {
        Slot(L.BoxOf("scanner-key", count), nullptr, bindings_.Label(KEY_P),
             L.Hovered("scanner-key", count), desk_.IsOpen(WIN_SCANNER));
        if (L.Clicked("scanner-key", count))
            desk_.Toggle(WIN_SCANNER);
    }
    if (!showKeys)
        return;
    for (const auto& key : keys)
        Key(key, L.BoxOf(key.id), L.Hovered(key.id));
    auto pressed = [&](size_t i) { return keys[i].enabled && L.Clicked(keys[i].id); };
    if (pressed(0))
        CycleTarget(1);
    else if (combat)
    {
        if (pressed(1) && drop)
            UnlockSelected();
        else if ((pressed(1) || pressed(2)) && action)
            Perform(*action, chosen, {});
        else if (pressed(3))
            SetWeapons(false);
    }
    else if (pressed(1))
        cmd_.toggleStabilizer = true;
    else if (pressed(2))
        desk_.Toggle(WIN_INVENTORY);
    else if (pressed(3))
        desk_.Toggle(scanner ? WIN_STATUS : WIN_SCANNER);
}
