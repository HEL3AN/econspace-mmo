#pragma once

#include <string>
#include <vector>

// What to do next, in one line (#364): the prompt a new or idle player sees under the
// location plate, with a pointer at what it names.
//
// It is worked out from where the player is and what they have taken on, never scripted:
// a tutorial that walks through steps in order is wrong the moment a player does one out of
// order, and this one cannot be, because it has no order -- it reads the state again every
// frame. No drawing and no Game here, so a test can hold every rule.
namespace Goal
{

// One mission the player has taken, as the missions window sees it (MissionList::Row).
struct Mission
{
    std::string title;
    bool        ready = false;     // can be handed in now: the server says so
    std::string needs;             // what it still needs, in the agent's words; empty when ready
    int         handInId = 0;      // the station it is handed in at
    std::string handInName;        // ...its name, when it is in this system; empty otherwise
    bool        anywhere = false;  // a faction plan's job (#345): handed in wherever the ship is
    // A supply job (#429): delivered by itself beside its site (handInId, when here) or docked
    // in its system; `aboard` once the goods are in the hold.
    bool supply = false;
    bool aboard = false;
};

struct State
{
    bool                 docked = false;
    int                  dockedStationId = 0;
    int                  offers = 0;            // on the docked station's board
    bool                 roomForMore = true;    // fewer missions taken than the most one may have
    std::vector<Mission> active;                // in the order the server lists them
    int                  selected = 0;          // active row the pilot chose
    int                  nearestStationId = 0;  // the nearest station in this system, 0 if none
    std::string          nearestStationName;
};

enum class Step
{
    None,
    DockForWork,  // in space with nothing to do: the nearest station has a job board
    DockNow,      // the flight prompt already names the dock key
    FindStation,  // ...and this system has no station
    TakeMission,  // docked at a board with work on it
    HandIn,       // docked where a finished mission is handed in
    Undock,       // docked with work to do elsewhere, or with nothing here
    FlyTo,        // a mission is finished, and the station it goes back to is in this system
    Work,         // a mission is under way: what it still needs
    FarHandIn,    // a mission is finished and goes back to another system
};

struct Prompt
{
    Step        step = Step::None;
    std::string text;
    // What the pointer points at: a thing in this system by id, or the missions window.
    int  pointAt = 0;
    bool missionsWindow = false;
};

// The same goal for a pilot at the controls (#7). An agent has no windows or
// hotkeys, and gets the destination alone. No tutorial progress to persist.
struct Flight
{
    bool busy = false;  // typing, manoeuvring, mining or fighting
    bool inReach = false;
    bool selected = false;
    bool warpOffered = false;
    bool shown = false;  // Overview before selection, Target afterwards
    bool collapsed = false;
    bool stationsListed = false;
};

// Labels for the controls named in the prompt. Agents keep the default wording.
struct Keys
{
    std::string map = "G";
    std::string missions = "J";
    std::string dock = "E";
    std::string target = "T";
    std::string overview = "O";
};

Prompt Next(const State& state, const Flight* flight = nullptr, const Keys& keys = {});

// What the player can actually do on the desk (#7). An agent has no such desk.
// The board may be a tab, a collapsed window, or closed for the whole trip.
struct Board
{
    bool shown = false;
    bool collapsed = false;
    bool offers = false;
    bool fits = true;
    bool readySelected = false;
    bool localDelivery = false;
    bool busy = false;
    bool inReach = false;
    bool warpOffered = false;
    bool stationShown = true;
    bool stationCollapsed = false;
};

Prompt Guide(Prompt goal, const Board& board, const Keys& keys = {});

// The prompt is for learning the loop -- dock, take work, do it, hand it in -- and goes away
// once the player has been round it this many times, or turns it off in Settings.
constexpr int LEARNED_AFTER = 3;
bool          Shown(bool setting, int handedIn);

}  // namespace Goal
