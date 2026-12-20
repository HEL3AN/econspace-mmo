#include "core/Orbits.h"

#include "entities/Planet.h"
#include <algorithm>
#include <cmath>

namespace Orbits
{
Vector2 SatellitePosition(const Orbit& o, Vector2 planet, double time)
{
    double a = o.phase;
    float  r = o.radius;
    if (o.radius > 0.0f)
    {
        // Still falling in: the angle it will have on arrival, and the way left to go.
        const bool falling = o.arriveAt > 0.0 && time < o.arriveAt && o.fallSecs > 0.0;
        a += (double)o.speed / o.radius * (falling ? o.arriveAt : time);
        if (falling)
        {
            const double left = std::min(1.0, (o.arriveAt - time) / o.fallSecs);
            r += (float)(left * left * (double)o.fallFrom);
        }
    }
    a = std::fmod(a, 2.0 * PI);  // in double, for the reason Planet::PositionAt gives
    return { planet.x + cosf((float)a) * r, planet.y + sinf((float)a) * r };
}

Vector2 TrackPosition(const Track& t, double time)
{
    const double dt = time - t.at;
    return { (float)((double)t.from.x + (double)t.vel.x * dt),
             (float)((double)t.from.y + (double)t.vel.y * dt) };
}

void Place(std::vector<std::unique_ptr<Entity>>& entities, double time)
{
    std::vector<const Planet*> planets;
    for (auto& e : entities)
        if (e->GetKind() == EntityKind::Planet)
        {
            Planet* p = static_cast<Planet*>(e.get());
            p->SetClock(time);
            planets.push_back(p);
        }
    for (auto& e : entities)
    {
        const std::optional<Orbit>& o = e->GetOrbit();
        if (o && o->planet >= 0 && o->planet < (int)planets.size())
            e->SetPosition(SatellitePosition(*o, planets[o->planet]->GetPosition(), time));
        else if (const std::optional<Track>& tr = e->GetTrack())
            e->SetPosition(TrackPosition(*tr, time));
    }
}
}  // namespace Orbits
