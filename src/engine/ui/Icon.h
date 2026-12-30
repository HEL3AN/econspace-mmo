#pragma once

#include <cstdint>

namespace Ui
{
// Window switches, flight instruments and controls share a set of line drawings.
// Goods use the supplied colour for their shaded faces in the larger cargo rows.
// The caller supplies the colour and a box in screen pixels. The drawing stays square.
enum class Icon : uint8_t
{
    Ship,
    Flight,
    Target,
    Overview,
    Radar,
    Scanner,
    Map,
    Sensor,
    Missions,
    Chat,
    Corp,
    Contracts,
    Cargo,
    Settings,
    Station,
    Market,
    Hangar,
    Trade,

    Shield,
    Armor,
    Hull,
    Capacitor,
    Speed,
    Next,
    Lock,
    Unlock,
    Fire,
    Stop,
    Release,
    Weapon,
    Tractor,
    Repair,
    Stabiliser,
    Module,

    Pin,
    Close,
    Collapse,
    Expand,

    Orbit,
    Hold,
    Follow,
    Approach,
    Warp,
    Dock,
    Mine,
    Gate,
    Wreck,
    Structure,
    Planet,

    Ore,
    Crystal,
    Ice,
    Food,
    Fuel,
    Components,
    Medicine,
    Metal,
};
}  // namespace Ui
