#include "core/Goal.h"

namespace Goal
{

namespace
{
constexpr const char* DOCK_AT = "dock at ";

// "dock at Vela Hub (#12)" is what a mission still needs once its work is done, said for an
// agent; a player is told the station's name, and the pointer shows where it is.
bool NeedsDocking(const Mission& m)
{
    return m.needs.rfind(DOCK_AT, 0) == 0;
}

// Where a mission goes back to, by name when it is in this system.
std::string Destination(const Mission& m, const Keys& keys)
{
    return m.handInName.empty() ? "its station, in another system (map, " + keys.map + ")"
                                : m.handInName;
}

std::string Quoted(const std::string& title)
{
    return "\"" + title + "\"";
}

Prompt Make(Step step, std::string text, int pointAt = 0, bool missionsWindow = false)
{
    Prompt p;
    p.step = step;
    p.text = std::move(text);
    p.pointAt = pointAt;
    p.missionsWindow = missionsWindow;
    return p;
}

Prompt HandIn(const Mission& m, const Keys& keys)
{
    return Make(Step::HandIn,
                "Hand in " + Quoted(m.title) + " in the Missions window (" + keys.missions + ")", 0,
                true);
}
}  // namespace

Prompt Next(const State& s, const Flight* flight, const Keys& keys)
{
    // A finished mission comes first wherever the player is: it is money waiting.
    const Mission* ready = nullptr;
    for (const Mission& m : s.active)
        if (m.ready && ready == nullptr && !m.supply)
            ready = &m;
    // A supply job that is ready goes over by itself on the server's next pass (#429).
    for (const Mission& m : s.active)
        if (m.ready && m.supply)
            return Make(Step::Work, Quoted(m.title) + ": delivering the goods");
    // ...and a plan's job is paid by wire (#345): handed in from wherever the ship is.
    for (const Mission& m : s.active)
        if (m.ready && m.anywhere)
            return HandIn(m, keys);

    if (s.docked)
    {
        for (const Mission& m : s.active)
            if (m.ready && m.handInId == s.dockedStationId)
                return HandIn(m, keys);
        if (s.active.empty() && s.offers > 0 && s.roomForMore)
            return Make(Step::TakeMission,
                        "Take a mission from the board (Missions, " + keys.missions + ")", 0, true);
        if (ready != nullptr)
            return Make(Step::Undock, "Undock and take " + Quoted(ready->title) + " to " +
                                          Destination(*ready, keys));
        if (!s.active.empty())
        {
            const Mission& m = s.active.front();
            if (NeedsDocking(m))
                return Make(Step::Undock, "Undock and fly to " + Destination(m, keys));
            return Make(Step::Undock, "Undock and " + m.needs);
        }
        return Make(Step::Undock, "No work on this board: undock and try another station");
    }

    if (ready != nullptr)
    {
        if (!ready->handInName.empty())
            return Make(Step::FlyTo,
                        "Fly to " + ready->handInName + " and dock to hand in " +
                            Quoted(ready->title),
                        ready->handInId);
        return Make(Step::FarHandIn,
                    "Take " + Quoted(ready->title) + " to " + Destination(*ready, keys));
    }
    if (!s.active.empty())
    {
        const Mission& m = s.active.front();
        // The goods aboard and the site in this system: it is what to fly to (#429).
        if (m.supply && m.aboard && m.handInId != 0 && !m.handInName.empty())
            return Make(Step::FlyTo, "Fly to " + m.handInName + " to deliver " + Quoted(m.title),
                        m.handInId);
        if (NeedsDocking(m))
        {
            if (!m.handInName.empty())
                return Make(Step::FlyTo, "Fly to " + m.handInName + " and dock", m.handInId);
            return Make(Step::Work, Quoted(m.title) + ": fly to " + Destination(m, keys));
        }
        // A plan's job points at what it is about when that is here: a supply job's site, an
        // escort's hauler (#430).
        return Make(Step::Work, Quoted(m.title) + ": " + m.needs,
                    (m.anywhere || m.supply) && !m.handInName.empty() ? m.handInId : 0);
    }
    if (s.nearestStationId == 0)
        return Make(Step::FindStation,
                    "No station here: open the map (" + keys.map + ") and jump toward one");
    const int id = s.nearestStationId;
    if (!flight)
        return Make(Step::DockForWork, "Dock at " + s.nearestStationName + " to pick up work", id);
    if (flight->busy)
        return {};
    if (flight->inReach)
        return Make(Step::DockNow,
                    "Press " + keys.dock + " to dock at " + s.nearestStationName + " for work", id);
    if (!flight->shown)
        return Make(Step::DockForWork,
                    flight->selected ? "Press " + keys.target + " to open Target"
                                     : "Press " + keys.overview + " to open Overview",
                    id);
    if (flight->collapsed)
        return Make(Step::DockForWork, flight->selected ? "Expand Target" : "Expand Overview", id);
    if (flight->selected)
        return Make(Step::DockForWork,
                    flight->warpOffered ? "In Target, click Warp to" : "In Target, click Approach",
                    id);
    if (!flight->stationsListed)
        return Make(Step::DockForWork, "Choose Go in Overview to see stations", id);
    return Make(Step::DockForWork, "Select " + s.nearestStationName + " in Overview", id);
}

bool Shown(bool setting, int handedIn)
{
    return setting && handedIn < LEARNED_AFTER;
}

}  // namespace Goal
