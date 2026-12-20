#pragma once

#include <algorithm>
#include <cmath>
#include <cstdio>

#include "sim/Protocol.h"
#include <functional>
#include <string>
#include <vector>

// The overview as a list a player flies by (#157).
//
// In EVE the overview is the instrument: a player picks a thing from a list and chooses what
// to do about it, rather than hunting for it on screen. That matters more as a system grows
// forty times larger (#159) -- at a million units almost nothing you need is on screen. This
// is the half of it with no drawing in it: which rows, in what order. The client draws what
// it returns; a test can hold everything it decides.
namespace Overview
{

// The tabs. Grouped by what a player is choosing between, not by class: a gate and a station
// are both somewhere to go, a star and a belt are both features of the place.
enum class Filter
{
    All,
    Destinations,  // stations and gates -- somewhere to dock or to leave by
    Ships,         // NPCs and other players
    Features,      // stars, planets, belts, nebulae, wrecks
    Hostile        // anything that would shoot at you
};

enum class Sort
{
    Distance,
    Name,
    Kind
};

// How long until a field that is still an omen arrives, in words ("4 min", "45 s", "1 h 10 min"):
// what the overview, the target card and the agent's `observe` all say of it (#617 slice 4).
inline std::string ArrivesIn(double seconds)
{
    const int s = std::max(1, (int)std::ceil(seconds));
    char      buf[48];
    if (s < 90)
        snprintf(buf, sizeof(buf), "%d s", s);
    else if (s < 3600)
        snprintf(buf, sizeof(buf), "%d min", (s + 30) / 60);
    else
        snprintf(buf, sizeof(buf), "%d h %02d min", s / 3600, (s / 60) % 60);
    return buf;
}

const char*                Label(Filter f);
const std::vector<Filter>& AllFilters();

struct Row
{
    const Proto::EntitySnapshot* entity = nullptr;
    float                        distance = 0.0f;
    bool                         hostile = false;
    std::string                  kind;  // what the row says the thing is
    std::string                  name;
};

// Whether a thing would shoot at the viewer. Passed in rather than computed here, because the
// answer depends on the viewer's standing and the client and the agent already have one.
using IsHostile = std::function<bool(const Proto::EntitySnapshot&)>;

// The rows for one tab, in order. Hostile rows come first under any sort, because they are
// the reason to change plan -- the same rule the agent's text projection follows.
std::vector<Row> Build(const std::vector<Proto::EntitySnapshot>& entities, Vector2 from,
                       Filter filter, Sort sort, const IsHostile& hostile);

// The word a row uses for a kind of thing. Shared with nothing on purpose: this is what a
// player reads in a column, and it may say "pilot" where the agent's projection says it too.
const char* KindWord(const Proto::EntitySnapshot& e);

// What an object is called in an instrument: its own name, else -- for an NPC ship -- its
// design's, which says how it is fitted ("Cutter (railguns, heavy)", #464 slice 7), else
// what it is.
std::string LabelOf(const Proto::EntitySnapshot& e);

// A name as the overview's column shows it (#663): the current system's name is in the header,
// so "Morara Minor Exchange" reads "Exchange" there. Only a whole leading word run is cut ("Ara"
// does not cut "Arakan Station"), and a name that is the system's own, or would be left empty,
// stays full. Every other place -- the card, chat, econagent -- keeps the full name.
std::string ShortName(const std::string& name, const std::string& system);

}  // namespace Overview
