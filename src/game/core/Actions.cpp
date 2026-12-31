#include "core/Actions.h"

#include "economy/Resource.h"
#include "missions/MissionSystem.h"
#include "ui/Units.h"

#include <cmath>
#include <cstdio>

namespace Actions
{

namespace
{
std::string Number(const char* format, float v)
{
    char buf[64];
    std::snprintf(buf, sizeof(buf), format, v);
    return buf;
}

float Distance(Vector2 a, Vector2 b)
{
    const float dx = a.x - b.x, dy = a.y - b.y;
    return std::sqrt(dx * dx + dy * dy);
}

// "40 Iron, 10 Crystal".
std::string CostOf(const Blueprint& bp)
{
    std::string cost;
    for (const auto& c : bp.cost)
        cost += (cost.empty() ? "" : ", ") + std::to_string(c.second) + " " + ResourceName(c.first);
    return cost;
}

// An action's label is its verb's one name, then what tells this one apart from the others
// of the same verb: "Orbit at 200", "Jump to Vela" (#365).
Action Make(Verb verb, const std::string& detail = std::string(), float distance = 0.0f)
{
    Action a;
    a.verb = verb;
    a.label = Label(verb, detail);
    a.distance = distance;
    a.tool = ToolFor(verb);
    return a;
}

// What can be done about a lock on `t` (#619): commit to it, or let go and choose what the
// guns address.
void AddLock(std::vector<Action>& out, const Target& t)
{
    if (t.id == 0)
        return;
    if (!t.locked)
    {
        out.push_back(Make(Verb::Lock));
        return;
    }
    if (!t.active)
        out.push_back(Make(Verb::SetActive));
    out.push_back(Make(Verb::Unlock));
    if (t.active && t.held)
        out.push_back(Make(Verb::Attack));
}
}  // namespace

const char* Name(Verb verb)
{
    switch (verb)
    {
        case Verb::Select: return "Target";
        case Verb::Approach: return "Approach";
        case Verb::Orbit: return "Orbit";
        // Said as what it does (#309): hold a distance from it, wherever it goes. The status
        // line says "HOLDING 500 FROM" of the same order.
        case Verb::Keep: return "Hold";
        case Verb::Follow: return "Follow";
        case Verb::SetRange: return "Set range...";
        case Verb::Warp: return "Warp to";
        case Verb::Dock: return "Dock";
        case Verb::Mine: return "Mine";
        case Verb::Attack: return "Attack";
        case Verb::Lock: return "Lock";
        case Verb::Unlock: return "Unlock";
        case Verb::SetActive: return "Set active";
        case Verb::Investigate: return "Investigate";
        case Verb::Jump: return "Jump";
        case Verb::FlyHere: return "Fly here";
        case Verb::WarpHere: return "Warp here";
        case Verb::Build: return "Build";
        case Verb::Accept: return "Accept";
        case Verb::HandIn: return "Hand in";
        case Verb::Dismantle: return "Dismantle";
        case Verb::Refit: return "Refit";
        case Verb::Defence: return "Rules of engagement...";
        case Verb::Take: return "Take";
        case Verb::SaveDesign: return "Save as";
        case Verb::ApplyDesign: return "Apply";
        case Verb::RenameDesign: return "Rename";
        case Verb::DeleteDesign: return "Delete";
    }
    return "";
}

std::string Heading(const std::string& name, float distance)
{
    return name + "  " + Ui::Distance(distance);
}

std::string Label(Verb verb, const std::string& detail)
{
    std::string out = Name(verb);
    if (!detail.empty())
        out += " " + detail;
    return out;
}

const char* ToolFor(Verb verb)
{
    switch (verb)
    {
        case Verb::Approach:
        case Verb::Warp:
        case Verb::FlyHere:
        case Verb::WarpHere: return "move_to";
        case Verb::Orbit:
        case Verb::Keep:
        case Verb::Follow: return "hold_station";
        case Verb::Dock: return "dock";
        case Verb::Mine: return "mine";
        case Verb::Jump: return "travel_to_system";
        case Verb::Build: return "build";
        case Verb::Accept: return "accept_mission";
        case Verb::HandIn: return "complete_mission";
        case Verb::Dismantle: return "dismantle";
        case Verb::Refit: return "refit";
        case Verb::Defence: return "set_defence";
        case Verb::Take: return "corp_act";
        case Verb::SaveDesign: return "save_design";
        case Verb::ApplyDesign: return "apply_design";
        case Verb::RenameDesign: return "rename_design";
        case Verb::DeleteDesign: return "delete_design";
        case Verb::Attack: return "attack";
        case Verb::Lock:
        case Verb::SetActive: return "lock";
        case Verb::Unlock: return "unlock";
        case Verb::Investigate: return "salvage";
        // The interface's own: they change what a window shows, not the world. An agent
        // names a thing by its id and a range by a number, and needs neither.
        case Verb::Select:
        case Verb::SetRange: return "";
    }
    return "";
}

std::vector<Action> ForRefit(const std::vector<Ships::FitLine>& fit, bool atShipyard, bool changed)
{
    std::vector<Action> out;
    if (!atShipyard || !changed)
        return out;
    Action a = Make(Verb::Refit);
    a.fit = fit;
    out.push_back(std::move(a));
    return out;
}

std::vector<Action> ForLibrary(const LibraryTarget& lib)
{
    std::vector<Action> out;
    if (lib.typedOk && (lib.room || lib.typedTaken))
    {
        Action a = Make(Verb::SaveDesign);
        a.design = lib.typed;
        a.fit = lib.fit;
        out.push_back(std::move(a));
    }
    if (lib.selected.empty())
        return out;
    if (lib.canApply)
    {
        Action a = Make(Verb::ApplyDesign);
        a.design = lib.selected;
        out.push_back(std::move(a));
    }
    if (lib.typedOk && !lib.typedTaken)
    {
        Action a = Make(Verb::RenameDesign);
        a.design = lib.selected;
        a.renameTo = lib.typed;
        out.push_back(std::move(a));
    }
    Action del = Make(Verb::DeleteDesign);
    del.design = lib.selected;
    out.push_back(std::move(del));
    return out;
}

int HoldMode(Verb verb)
{
    switch (verb)
    {
        case Verb::Orbit: return 3;
        case Verb::Keep: return 4;
        case Verb::Follow: return 5;
        default: return 0;
    }
}

Action FollowToBerth(float radius, float dockReach)
{
    return Make(Verb::Follow, "station", (radius + dockReach) * 0.5f);
}

float DefaultRange(float size)
{
    return size * HOLD_RANGES[1];
}

TargetCommands GroupTargetCommands(const std::vector<Action>& actions)
{
    TargetCommands out;
    bool           hasWarp = false;
    for (const Action& a : actions)
    {
        if (a.verb == Verb::Select || a.verb == Verb::SetRange || HoldMode(a.verb) != 0)
            continue;
        switch (a.verb)
        {
            case Verb::Dock:
            case Verb::Mine:
            case Verb::Jump:
            case Verb::Investigate:
            case Verb::Lock:
            case Verb::SetActive:
            case Verb::Attack: out.interaction.push_back(a); break;
            case Verb::Unlock: break;  // always after the combat command, even when firing
            case Verb::Approach: out.travel.push_back(a); break;
            case Verb::Warp:
                (hasWarp ? out.more : out.travel).push_back(a);
                hasWarp = true;
                break;
            // Only explicitly chosen verbs get a direct button. An outpost might offer
            // nothing but Dismantle.
            default: out.more.push_back(a); break;
        }
    }
    for (const Action& a : actions)
        if (a.verb == Verb::Unlock)
            out.interaction.push_back(a);
    return out;
}

std::optional<Action> CombatAction(const std::vector<Action>& actions)
{
    for (const Action& a : actions)
        if (a.verb == Verb::Lock || a.verb == Verb::SetActive || a.verb == Verb::Attack)
            return a;
    return std::nullopt;
}

std::vector<Action> For(const Target& t, Vector2 from)
{
    std::vector<Action> out;
    out.push_back(Make(Verb::Select));
    out.push_back(Make(Verb::Approach, "", t.size + 70.0f));

    // The two standing behaviours, and the one that matches velocity. Every fight is flown
    // as one of these. Only for a thing with an id: a hold follows its target by id.
    const float base = t.size;
    if (t.id != 0)
    {
        for (float mult : HOLD_RANGES)
            out.push_back(Make(Verb::Orbit, Number("at %.0f", base * mult), base * mult));
        // Named for what it does (#309): hold this distance from it, wherever it goes.
        out.push_back(Make(Verb::Keep, Number("at %.0f", DefaultRange(base)), DefaultRange(base)));
        // Matching its velocity as well as its distance: the one that stays with a station
        // going round a planet rather than arriving behind it (#298).
        out.push_back(
            Make(Verb::Follow, Number("at %.0f", DefaultRange(base)), DefaultRange(base)));
        // Any distance, not just the presets: the selected-item window's range control.
        out.push_back(Make(Verb::SetRange, "", DefaultRange(base)));
    }

    // A warp only when it is far enough to be worth one. The drop distance is offered rather
    // than assumed: arriving on top of a station and arriving far enough out to look at it
    // first are different intentions.
    if (Distance(t.pos, from) > WARP_MIN)
    {
        out.push_back(Make(Verb::Warp, "", t.size + 70.0f));
        out.push_back(
            Make(Verb::Warp, Number("(%.0f out)", base * HOLD_RANGES[2]), base * HOLD_RANGES[2]));
    }

    // Listed exhaustively rather than with a `default:` so that a new kind of object -- the
    // point of #44 -- cannot quietly ship with an empty menu.
    switch (t.kind)
    {
        case EntityKind::Station: out.push_back(Make(Verb::Dock)); break;
        case EntityKind::Field: out.push_back(Make(Verb::Mine)); break;
        case EntityKind::Npc: AddLock(out, t); break;
        case EntityKind::Derelict:
            if (!t.looted)
                out.push_back(Make(Verb::Investigate));
            break;
        case EntityKind::Gate:
            out.push_back(Make(Verb::Jump, t.destinationName.empty() ? std::string()
                                                                     : "to " + t.destinationName));
            break;
        // Your own you take apart; anyone else's you can shoot down (#39). Whether that is a
        // crime is the server's to say, by whose law it stands under -- the menu does not
        // pretend to know.
        case EntityKind::Structure:
            if (t.dockable)
                out.push_back(Make(Verb::Dock));
            if (t.mine)
            {
                // What it grows into (#433), from the edge, as the server measures the reach:
                // at once within it, a build order beyond.
                const float edge = Distance(t.pos, from) - t.size;
                for (const Blueprint& bp : t.upgrades)
                {
                    Action a =
                        Make(Verb::Build, bp.name + " onto it (" + CostOf(bp) + ")" +
                                              (edge > bp.reach ? ", flying there first" : ""));
                    a.distance = edge > bp.reach ? bp.reach : 0.0f;
                    a.blueprint = bp.id;
                    out.push_back(a);
                }
                // Whom it fires at is set in the selected-item window, where it shows what
                // each choice costs (#340).
                if (t.armed)
                    out.push_back(Make(Verb::Defence));
                out.push_back(Make(Verb::Dismantle,
                                   t.refund.empty() ? std::string() : "(back: " + t.refund + ")"));
            }
            else
            {
                // An abandoned one (#468) is anyone's to take, from beside it.
                if (t.abandoned)
                    out.push_back(Make(Verb::Take));
                AddLock(out, t);
            }
            break;
        // Another pilot's ship may be shot at (#431 slice 10); the server decides whether
        // that is a crime. One's own is scenery here.
        case EntityKind::PlayerShip:
            if (!t.mine)
                AddLock(out, t);
            break;
        // Scenery: going there is all there is to do with them.
        case EntityKind::Star:
        case EntityKind::Planet:
        case EntityKind::Nebula:
        case EntityKind::Unknown: break;
    }
    return out;
}

std::vector<Action> ForMission(const MissionTarget& m)
{
    std::vector<Action> out;
    if (m.index < 0)
        return out;
    // The server decides both; these are offered only where they could work, so a button
    // is not a refusal waiting to happen.
    if (m.offer && m.docked && m.active < MissionSystem::MAX_ACTIVE)
    {
        Action a = Make(Verb::Accept);
        a.mission = m.index;
        out.push_back(a);
    }
    if (!m.offer && m.ready)
    {
        Action a = Make(Verb::HandIn);
        a.mission = m.index;
        out.push_back(a);
    }
    return out;
}

std::vector<Blueprint> UpgradesOnto(const std::string&            onto,
                                    const std::vector<Blueprint>& blueprints)
{
    std::vector<Blueprint> out;
    if (onto.empty())
        return out;
    for (const Blueprint& bp : blueprints)
        for (const std::string& id : bp.onto)
            if (id == onto)
            {
                out.push_back(bp);
                break;
            }
    return out;
}

std::vector<Action> ForPoint(Vector2 point, Vector2 from, const std::vector<Blueprint>& blueprints)
{
    std::vector<Action> out;
    out.push_back(Make(Verb::FlyHere, "", 18.0f));
    const float d = Distance(point, from);
    if (d > WARP_MIN)
        out.push_back(Make(Verb::WarpHere, "", 60.0f));

    // Every blueprint, with what it costs: laid down at once within its reach, and beyond it
    // a build order that flies there first (#39). The rest -- the hold, the room, the caps --
    // the server decides and says in the journal.
    for (const Blueprint& bp : blueprints)
    {
        if (!bp.onto.empty())
            continue;  // an upgrade goes onto a structure of one's own (#433): For offers it
        Action a = Make(Verb::Build, bp.name + " (" + CostOf(bp) + ")" +
                                         (d > bp.reach ? ", flying there first" : ""));
        a.distance = d > bp.reach ? bp.reach : 0.0f;  // nonzero: it is an order, not a deploy
        a.blueprint = bp.id;
        out.push_back(a);
    }
    return out;
}

}  // namespace Actions
