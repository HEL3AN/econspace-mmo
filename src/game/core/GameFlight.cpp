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
    const auto& c = Ui::CurrentTheme().colors;
    if (ship.GetMaxShields() > 0)
        add(Icon::Shield, "Shields", ship.GetShields() / ship.GetMaxShields(), c.accent);
    if (ship.GetMaxArmour() > 0)
        add(Icon::Armor, "Armour", ship.GetArmour() / ship.GetMaxArmour(), c.warn);
    const float hull = ship.GetHull() / std::max(1.0f, ship.GetMaxHull());
    add(Icon::Hull, "Hull", hull, hull > 0.3f ? c.good : c.bad);
    if (pv.maxEnergy > 0)
    {
        const float energy = pv.energy / pv.maxEnergy;
        add(Icon::Capacitor, "Capacitor", energy, energy > 0.2f ? c.money : c.bad);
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
        case Ships::ModuleKind::Utility: return Icon::Module;
    }
    return Icon::Module;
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
    if (icon)
        Ui::DrawIcon(*icon, { x, r.y + (r.height - side) * 0.5f, side, side }, ink);
    Ui::DrawString(face, label, { x + offset, Ui::CentredTop(face, px, r.y, r.height) }, px, ink,
                   &r);
}

// The outer pointer is the nose, the dot is the actual course. Inside, the arc is a
// speedometer. Its scale is the current hull's rated speed, like the world marker.
void Dial(Rectangle r, const Ship& ship, bool hot)
{
    const Ui::Theme& t = Ui::CurrentTheme();
    const auto&      c = t.colors;
    const Vector2    p{ r.x + r.width * 0.5f, r.y + r.height * 0.5f };
    const float      radius = std::min(r.width, r.height) * 0.5f;
    if (radius < 1.0f)
        return;
    auto polar = [&](float angle, float k)
    { return Vector2{ p.x + std::cos(angle) * radius * k, p.y + std::sin(angle) * radius * k }; };
    const float speed = ship.GetSpeed();
    const float fraction = std::clamp(speed / std::max(ship.GetStats().maxSpeed, 1.0f), 0.0f, 1.0f);
    const float thin = std::max(1.0f, Px(t.metrics.border));
    DrawCircleV(p, radius, Ui::Faded(c.backdrop, 0.93f));
    DrawRing(p, radius * 0.97f, radius, 0, 360, 64, hot ? c.accent : c.border);
    DrawRing(p, radius * 0.70f, radius * 0.79f, 135, 405, 54, c.track);
    if (fraction > 0.001f)
        DrawRing(p, radius * 0.70f, radius * 0.79f, 135, 135 + 270 * fraction, 54, c.accent);
    for (int i = 0; i <= 36; ++i)
    {
        const float a = (135.0f + 7.5f * i) * DEG2RAD;
        DrawLineEx(polar(a, 0.81f), polar(a, i % 6 == 0 ? 0.93f : 0.86f), thin,
                   i % 6 == 0 ? c.text : c.border);
    }
    const float   nose = ship.GetHeading();
    const Vector2 tip = polar(nose, 0.82f);
    DrawLineEx(polar(nose - 0.10f, 0.99f), tip, thin * 2, c.titleText);
    DrawLineEx(polar(nose + 0.10f, 0.99f), tip, thin * 2, c.titleText);
    const Vector2 v = ship.GetVelocity();
    if (speed > 0.1f)
        DrawCircleV(polar(std::atan2(v.y, v.x), 0.75f), radius * 0.065f, c.money);

    const float font = std::min(t.fontSize.heading * 1.14f, radius * 0.60f / Ui::Scale());
    Caption({ p.x - radius * 0.67f, p.y - radius * 0.50f, radius * 1.34f, radius * 0.83f },
            TextFormat("%.0f", speed), c.titleText, Face::Strong, font);
    Caption({ r.x, p.y + radius * 0.15f, r.width, radius * 0.5f }, "u/s", c.dim, Face::Regular,
            t.fontSize.small);
}

// A wing on either side of the dial. Taper only the outer ends. Keep the world visible
// between the instruments and around the buttons, even against a lit station.
void Wing(Rectangle r, bool left, bool hot)
{
    const auto& t = Ui::CurrentTheme();
    const auto& c = t.colors;
    const float cut = std::min(Px(t.metrics.gap) * 1.5f, r.height * 0.18f);
    const float x = left ? r.x : r.x + r.width;
    const float dx = left ? cut : -cut;
    const Color fill = Ui::Faded(hot ? c.title : c.backdrop, 0.87f);
    DrawRectangleRec({ left ? r.x + cut : r.x, r.y, r.width - cut, r.height }, fill);
    DrawRectangleRec({ left ? r.x : r.x + r.width - cut, r.y + cut, cut, r.height - 2 * cut },
                     fill);
    for (bool top : { false, true })
    {
        const float y = top ? r.y : r.y + r.height;
        Vector2     a{ x + dx, y }, b{ x, y + (top ? cut : -cut) }, d{ x + dx, b.y };
        if (top == left)
            DrawTriangle(a, b, d, fill);
        else
            DrawTriangle(a, d, b, fill);
        DrawLineEx(a, b, Px(t.metrics.border), c.accent);
        DrawLineEx(a, { left ? r.x + r.width : r.x, y }, Px(t.metrics.border),
                   top ? c.border : c.track);
    }
}

void Gauge(Rectangle r, Icon icon, const char* name, float ratio, Color ink)
{
    const auto& t = Ui::CurrentTheme();
    const float gap = Px(t.metrics.rowGap);
    const float side = std::min(r.height, Px(t.fontSize.title));
    const float mid = r.y + r.height * 0.5f;
    Ui::DrawIcon(icon, { r.x, mid - side * 0.5f, side, side }, ink);
    const bool  wide = r.width >= Px(t.fontSize.body * 10.0f);
    const float num = Ui::MeasureString(Face::Numbers, Px(t.fontSize.label), "100%").x + gap;
    const float label =
        wide ? Ui::MeasureString(Face::Regular, Px(t.fontSize.label), "Armour").x + gap : 0.0f;
    if (wide)
        Ui::DrawString(Face::Regular, icon == Icon::Capacitor ? "Cap" : name,
                       { r.x + side + gap,
                         Ui::CentredTop(Face::Regular, Px(t.fontSize.label), r.y, r.height) },
                       Px(t.fontSize.label), t.colors.text, &r);
    const float x = r.x + side + gap + label;
    const float w = r.x + r.width - num - gap - x;
    const float h = std::min(Px(t.metrics.barHeight), r.height * 0.3f);
    if (w > 0)
    {
        const float unit = w / (wide ? 14 : 6);
        for (float start = 0; start < w - 0.5f; start += unit)
        {
            const Rectangle cell{ x + start, mid - h * 0.5f, unit * 0.82f, h };
            DrawRectangleRec(cell, t.colors.track);
            DrawRectangleRec({ cell.x, cell.y, std::clamp(w * ratio - start, 0.0f, cell.width), h },
                             ink);
        }
    }
    Caption({ r.x + r.width - num, r.y, num, r.height }, TextFormat("%.0f%%", ratio * 100), ink,
            Face::Numbers, t.fontSize.label);
}

// The cycle continues after switching a module off. Show that independently of its switch.
void Slot(Rectangle r, const Proto::ModuleView& m, int key, bool hot)
{
    const auto& t = Ui::CurrentTheme();
    const auto& c = t.colors;
    const bool  waiting = m.on && !m.why.empty();
    const Color ink = waiting ? c.warn : m.on ? c.accent : c.text;
    const float line = Px(t.fontSize.label * 1.25f);
    const bool  named = r.width > Px(t.metrics.buttonHeight * 4.5f);
    if (!named && r.height >= line * 3 && r.width >= line * 3)
    {
        r.height -= line;
        const std::string label = waiting ? m.why : Obs::ModuleName(m.id);
        Caption({ r.x, r.y + r.height, r.width, line }, label, ink, Face::Regular,
                t.fontSize.small);
    }
    const float d = std::min({ Px(t.metrics.buttonHeight * 1.6f), r.height, r.width });
    Vector2     p{ r.x + (named ? d : r.width) * 0.5f, r.y + r.height * 0.5f };
    const float ring = d * 0.46f;
    DrawCircleV(p, ring, hot ? c.border : m.on ? c.selected : c.title);
    DrawRing(p, ring * 0.9f, ring, 0, 360, 32, m.on || hot ? ink : c.border);
    if (m.left > 0 && m.cycle > 0)
    {
        const float turn = std::clamp(1.0f - m.left / m.cycle, 0.0f, 1.0f) * 360.0f;
        if (turn > 0)
            DrawRing(p, ring * 0.80f, ring, 270, 270 + turn, 32, c.accent);
    }
    const float s = ring * 1.12f;
    Ui::DrawIcon(ModuleIcon(m), { p.x - s * 0.5f, p.y - s * 0.5f, s, s }, ink);
    const float   badge = std::min(Px(t.fontSize.small * 1.15f), ring);
    const Vector2 pin{ p.x - ring * 0.71f, p.y - ring * 0.65f };
    DrawCircleV(pin, badge * 0.58f, m.on ? ink : c.border);
    Caption({ pin.x - badge * 0.5f, pin.y - badge * 0.5f, badge, badge }, std::to_string(key),
            m.on ? c.onAccent : c.titleText, Face::Strong,
            std::min(t.fontSize.small, badge / Ui::Scale()));
    if (named)
    {
        const float x = p.x + ring + Px(t.metrics.rowGap);
        const float width = r.x + r.width - x;
        Caption({ x, r.y, width, r.height * 0.5f }, Obs::ModuleName(m.id), c.titleText,
                Face::Strong, t.fontSize.body);
        std::string state = waiting ? m.why : m.on ? "On" : m.left > 0 ? "Finishing" : "Off";
        if (m.ammo >= 0)
            state += TextFormat("   %d left", m.ammo);
        Caption({ x, r.y + r.height * 0.5f, width, r.height * 0.5f }, state, ink, Face::Regular,
                t.fontSize.label);
    }
}

struct Control
{
    std::string id;
    Icon        icon;
    const char* text;
    const char* hint;
    bool        enabled = true;
    bool        lit = false;
};

void Key(const Control& key, Rectangle r, bool hot)
{
    const auto& t = Ui::CurrentTheme();
    const auto& c = t.colors;
    const bool  on = key.enabled && key.lit;
    const Color light = key.icon == Icon::Stop ? c.warn : c.accent;
    const Color ink = on             ? c.onAccent
                      : !key.enabled ? Ui::Faded(c.dim, 0.65f)
                      : hot          ? light
                                     : c.text;
    Ui::FillShape(r, Ui::Corner::Chamfer, Px(t.metrics.gap),
                  on ? light : Ui::Faded(hot && key.enabled ? c.border : c.panel, 0.91f));
    if (hot && key.enabled)
        Ui::OutlineShape(r, Ui::Corner::Chamfer, Px(t.metrics.gap), Px(t.metrics.border), light);
    else if (key.enabled && !on)
        DrawRectangleRec(
            { r.x + Px(t.metrics.gap), r.y, r.width - Px(t.metrics.gap), Px(t.metrics.border) },
            c.border);
    const float size = Px(t.fontSize.label);
    // Keep an intelligible verb on compact panels. The icon is the first thing to give.
    const bool fits = r.width > Ui::MeasureString(Face::Strong, size, key.text).x +
                                    Px(t.fontSize.title + t.metrics.gap);
    Caption(r, key.text, ink, Face::Strong, t.fontSize.label,
            fits ? std::optional<Icon>(key.icon) : std::nullopt);
}
}  // namespace

std::string Game::ModuleHint(const Proto::ModuleView& m, int key)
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
    return text + "  (key " + std::to_string(key) + ")";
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

// The same estimate as Selected, attached to the ship. Pick a clear side locally.
// A label on the other side of the screen would be worse than leaving it out.
void Game::DrawAimHint(Vector2 centre, float radius) const
{
    const auto it = std::find_if(snapshot_.entities.begin(), snapshot_.entities.end(),
                                 [&](const auto& e) { return e.id == selected_->GetId(); });
    if (it == snapshot_.entities.end() || playerShip_->GetGuns().empty())
        return;
    const auto& t = Ui::CurrentTheme();
    const float dist = Vector2Distance(it->pos, snapshot_.player.pos);
    const auto  aim =
        Obs::EstimateVolley(playerShip_->GetGuns(), dist, AngularVelocityOf(*it), it->size);
    const bool orbit =
        playerShip_->GetHoldMode() == HoldMode::Orbit && playerShip_->GetHoldTargetId() == it->id;
    const std::string warning = aim.trackingLimited
                                    ? (orbit ? "Tracking limit / Try Hold" : "Tracking limit")
                                : aim.quality == 0     ? "Out of reach"
                                : aim.quality <= 0.33f ? "Move closer"
                                                       : "";
    const std::string reading =
        "Est. volley " + aim.percent + (warning.empty() ? "" : "   " + warning);
    const auto& c = t.colors;
    const Color ink = warning.empty() ? c.accent : c.warn;
    const float px = Px(t.fontSize.label), pad = Px(t.metrics.gap);
    const float width =
        std::max(Ui::MeasureString(Face::Regular, px, reading).x, Px(t.metrics.tabWidth)) + pad * 2;
    const float   line = Px(t.metrics.rowHeight);
    const auto&   layout = desk_.Layout();
    const Vector2 own = GetWorldToScreen2D(shipDrawPos_, camera_);
    const float   offset = radius + pad * 3;
    for (float dy : { -1.0f, 1.0f })
        for (float dx : { -1.0f, 1.0f })
        {
            const Vector2   corner{ centre.x + dx * offset, centre.y + dy * offset };
            const Rectangle r{ corner.x - (dx < 0 ? width : 0), corner.y - (dy < 0 ? line * 2 : 0),
                               width, line * 2 };
            if (r.x < 0 || r.x + width > screenWidth_ || r.y < 0 ||
                r.y + r.height > screenHeight_ || CheckCollisionCircleRec(own, pad * 3, r))
                continue;
            bool blocked = false;
            for (int i = 0; i < layout.Count(); ++i)
                if (layout.Shown(i) && layout.Spec(i).layer != Ui::Layer::World &&
                    Ui::Overlapping(layout.Rect(i), r))
                {
                    blocked = true;
                    break;
                }
            if (blocked)
                continue;
            const float edge = radius + pad;
            DrawLineEx({ centre.x + dx * edge, centre.y + dy * edge }, corner, Px(t.metrics.border),
                       ink);
            DrawRectangleRec(r, Ui::Faded(c.backdrop, 0.84f));
            DrawLineEx(corner, { corner.x + dx * width, corner.y }, Px(t.metrics.border), ink);
            const auto distance = Ui::Distance(dist);
            const auto measure = [&](std::string_view s)
            { return Ui::MeasureString(Face::Strong, px, s).x; };
            const auto name =
                Ui::Ellipsize(Overview::LabelOf(*it), width - 3 * pad - measure(distance), measure);
            Caption({ r.x, r.y, width, line }, name + "   " + distance, c.titleText, Face::Strong,
                    t.fontSize.label);
            Caption({ r.x, r.y + line, width, line }, reading, ink, Face::Regular,
                    t.fontSize.label);
            return;
        }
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
    // A changed target or a newly completed lock cannot inherit last frame's click.
    std::array<Control, 4> keys{ { { "next", Icon::Next, small ? "Next" : "Next ship",
                                     "Select another ship, hostile first (Tab)" },
                                   { "stab", Icon::Stabiliser, small ? "Stab" : "Stabiliser",
                                     "Toggle the stabiliser (X)", true, pv.stabilizer },
                                   { "cargo", Icon::Cargo, "Cargo", "Open the cargo hold (I)", true,
                                     desk_.IsOpen(WIN_INVENTORY) },
                                   { "scan", Icon::Scanner, small ? "Scan" : "Scanner",
                                     "Open the scanner for signatures (P)", true,
                                     desk_.IsOpen(WIN_SCANNER) } } };
    if (combat)
    {
        keys[1] =
            drop ? Control{ "drop/" + id, Icon::Unlock, small ? "Drop" : "Unlock",
                            weaponOn_
                                ? "Guns on. Unlocking may transfer fire to another lock (Shift+L)"
                                : "Release this lock (Shift+L)" }
                 : Control{ (change ? "activate/" : "lock/") + id,
                            Icon::Lock,
                            change ? (small ? "Aim" : "Activate") : "Lock",
                            weaponOn_ ? (change ? "Guns on. Transfer fire to the selected lock (L)"
                                                : "Guns on. Acquiring a lock may start fire (L)")
                            : change  ? "Point the guns at this lock (L)"
                                      : "Lock the selected ship (L)",
                            action && !ready,
                            true };
        keys[2] = { (ready && !weaponOn_ ? "fire/" : "waiting/") + id,
                    Icon::Fire,
                    "Fire",
                    weaponOn_ ? "Guns already on. Use Stop fire to disengage"
                    : ready   ? "Start shooting at the active target"
                              : "Select a ship and complete its active lock first",
                    ready && !weaponOn_,
                    true };
        keys[3] = { "cease",
                    Icon::Stop,
                    small ? "Cease" : "Stop fire",
                    "Stop all guns after their current cycles (Shift+F)",
                    true,
                    weaponOn_ };
    }

    const float gap = t.metrics.rowGap;
    const float bar = t.metrics.buttonHeight;
    const float height = f.Area().height / Ui::Scale();
    const float row = std::min(bar, height * 0.18f);
    const float dial = std::min(
        { bar * 4.4f, height - row * 2.35f - gap * 2, f.Area().width / Ui::Scale() * 0.24f });
    const bool        dock = nearbyStation_ && !combat && !BusyFlying();
    const std::string contextual = holding ? "leave"
                                   : dock  ? "berth/" + std::to_string(nearbyStation_->GetId())
                                           : "";
    const std::string status = holding                        ? Manoeuvre()
                               : playerShip_->IsWarping()     ? "Warp"
                               : playerShip_->IsAutopilotOn() ? "Autopilot"
                               : pv.mining                    ? "Mining"
                                                              : "Manual flight";
    std::string       modeLabel = status;
    if (dock)
        modeLabel = (small ? "" : status + "   /   ") + nearbyStation_->GetName();
    if (holding && small)
    {
        const auto  hold = playerShip_->GetHoldMode();
        const auto* destination = FindEntityById(playerShip_->GetHoldTargetId());
        modeLabel = (hold == HoldMode::Orbit  ? "Orbit "
                     : hold == HoldMode::Keep ? "Hold "
                                              : "Follow ") +
                    Ui::Distance(playerShip_->GetHoldRange());
        if (destination)
            modeLabel += "   " + destination->GetName();
    }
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
    L.Column(
        Box().Grow().Gap(gap),
        [&]
        {
            L.Row(Box().GrowX().Height(Size::Fixed(row)).Gap(gap).Pad(t.metrics.gap, 0),
                  [&]
                  {
                      L.Row(Box().Id("mode").Grow(), [] {});
                      if (!contextual.empty())
                          L.Row(Box()
                                    .Id(contextual)
                                    .Width(Size::Fixed(bar * 3.5f))
                                    .Height(Size::Grow()),
                                [] {});
                  });
            L.Row(Box().Grow().Gap(gap),
                  [&]
                  {
                      L.Row(Box().Id("layers").Grow(), [] {});
                      L.Row(Box().Id("dial").Width(Size::Fixed(dial)).Height(Size::Grow()), [] {});
                      L.Column(
                          Box().Id("rack").Grow().Gap(gap).Pad(small ? gap : t.metrics.gap, gap),
                          [&]
                          {
                              L.Row(Box()
                                        .Id("active", active ? (uint32_t)active->id : 0)
                                        .GrowX()
                                        .Height(Size::Fixed(row * 0.9f)),
                                    [] {});
                              if (!count)
                                  L.Row(Box().Id("empty").Grow(), [] {});
                              for (int start = 0; start < count; start += 4)
                                  L.Row(Box().Grow().Gap(gap),
                                        [&]
                                        {
                                            for (int i = start; i < std::min(count, start + 4); ++i)
                                                L.Row(Box().Grow().Id("slot", i), [] {});
                                        });
                          });
                  });
            L.Row(Box().GrowX().Height(Size::Fixed(row * 1.3f)).Gap(gap).Pad(t.metrics.gap, 0),
                  [&]
                  {
                      for (const auto& key : keys)
                          L.Row(Box().Id(key.id).Grow(), [] {});
                  });
        });

    const uint32_t target = active ? (uint32_t)active->id : 0;
    L.Tooltip("mode", status);
    if (dock)
        L.Tooltip(contextual, "Request docking at " + nearbyStation_->GetName() + " (E)");
    if (holding)
        L.Tooltip("leave", "Leave orbit, hold or follow and brake here");
    L.Tooltip("layers", "Open ship details and equipment");
    L.Tooltip("dial", "Speed in units per second. White pointer: nose. Gold dot: course.");
    L.Tooltip("active", aimed ? guns + "  Click to select this ship" : guns, target);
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

    const Rectangle mode = L.BoxOf("mode");
    Ui::FillShape(mode, Ui::Corner::Chamfer, Px(gap), Ui::Faded(c.backdrop, 0.78f));
    Caption(mode, modeLabel, holding ? c.accent : c.text, Face::Strong, t.fontSize.body,
            Icon::Flight);
    if (!contextual.empty())
    {
        Key({ contextual, holding ? Icon::Release : Icon::Station, holding ? "Release" : "Dock  E",
              "" },
            L.BoxOf(contextual), L.Hovered(contextual));
        if (L.Clicked(contextual))
        {
            if (holding)
                ReleaseHold();
            else
                SendAction(Proto::Act::Dock{});
        }
    }

    Rectangle layers = L.BoxOf("layers");
    Wing(layers, true, L.Hovered("layers"));
    const float pad = std::min(Px(t.metrics.gap * 1.5f), layers.width * 0.08f);
    layers.x += pad;
    layers.width -= pad * 2;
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
    Dial(L.BoxOf("dial"), *playerShip_, L.Hovered("dial"));
    Wing(L.BoxOf("rack"), false, false);
    const Color gunInk = weaponOn_                               ? c.warn
                         : active || L.Hovered("active", target) ? c.accent
                                                                 : c.dim;
    Caption(L.BoxOf("active", target), gunLabel, gunInk, Face::Strong, t.fontSize.label,
            small ? std::nullopt : std::optional<Icon>(Icon::Target));
    if (aimed && L.Clicked("active", target))
    {
        selected_ = aimed;
        desk_.SetOpen(WIN_TARGET, true);
        desk_.Raise(WIN_TARGET);
    }
    if (!count)
        Caption(L.BoxOf("empty"), "No modules", c.dim, Face::Regular, t.fontSize.small);
    for (int i = 0; i < count; ++i)
    {
        Slot(L.BoxOf("slot", i), pv.modules[i], i + 1, L.Hovered("slot", i));
        if (L.Clicked("slot", i))
            SendAction(Proto::Act::Module{ i + 1, 0, -1, false });
    }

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
        desk_.Toggle(WIN_SCANNER);
}
