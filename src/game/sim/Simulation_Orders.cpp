// The standing-order executor (#26): one translation unit of Simulation (#17).

#include "sim/Simulation.h"
#include "sim/ClientSession.h"
#include "sim/PlayerStep.h"
#include "sim/WarpPath.h"

#include "core/Archetype.h"
#include "core/Blueprint.h"
#include "core/Route.h"
#include "core/World.h"
#include "entities/Entity.h"
#include "entities/JumpGate.h"
#include "entities/NpcShip.h"
#include "entities/Ship.h"

#include <cmath>

// --- Standing orders (#26) --------------------------------------------------
//
// The executor decides what this tick's command should be and drives the ship through
// Sim::StepPlayerShip -- the same function a client command goes through. It never moves
// the ship itself, so there is exactly one implementation of "how a ship moves" and an
// ordered ship behaves identically to a flown one.

namespace
{
Entity* FindById(SystemState& st, int id)
{
    for (auto& e : st.entities)
        if (e->GetId() == id)
            return e.get();
    return nullptr;
}

float DistTo(const Ship& s, Vector2 p)
{
    float dx = p.x - s.GetPosition().x;
    float dy = p.y - s.GetPosition().y;
    return std::sqrt(dx * dx + dy * dy);
}

// A warp order goes around a star or a planet, not through it (#160) -- the same bend a
// client chooses for its own warps, from the same rule.
void BendAroundBodies(Proto::Command& nav, Vector2 from, const SystemState& st)
{
    std::vector<WarpPath::Body> bodies;
    for (const auto& e : st.entities)
        if (e->GetKind() == EntityKind::Star || e->GetKind() == EntityKind::Planet)
            bodies.push_back({ e->GetPosition(), e->GetSize() });
    nav.navViaSet = WarpPath::Via(from, nav.navTarget, bodies, nav.navVia);
}
}  // namespace

int Simulation::GiveOrder(ClientSession& s, const Orders::Order& o)
{
    if (s.HasRunningOrder() && s.order.kind == Orders::Kind::Attack)
        s.ArmWeapons(false);  // the attack it replaces armed it
    s.order = o;
    s.orderId = ++s.nextOrderId;
    s.orderStatus = Orders::Status::Running;
    s.orderDetail.clear();
    s.orderNavIssued = false;
    s.routeNext.clear();
    s.routeIn.clear();
    s.routeAt = -1.0;
    return s.orderId;
}

Route::Result Simulation::RouteFor(const ClientSession& s) const
{
    std::vector<std::string> stops = s.order.waypoints;
    stops.push_back(s.order.destSystem);
    const int                   pref = std::clamp(s.order.preference, 0, Route::PREFERENCE_MAX);
    const WorldLoader::Universe known = KnownUniverseFor(s);
    // The mass matters only where a crossing limits it, and is worked out once per design.
    double mass = 0.0;
    for (const WorldLoader::SystemLink& l : known.links)
        if (l.maxMass > 0.0f)
        {
            const std::string design = s.DesignOf(s.currentShip);
            if (design != s.routeMassDesign || design.empty())
            {
                s.routeMassDesign = design;
                s.routeMass = ShipMass(s);
            }
            mass = s.routeMass;
            break;
        }
    return Route::FindVia(known, s.systemId, stops, mass, time_, (Route::Preference)pref);
}

void Simulation::AbortOrder(ClientSession& s, const std::string& why)
{
    if (s.orderStatus != Orders::Status::Running)
        return;
    s.orderStatus = Orders::Status::Failed;
    s.orderDetail = why;
    s.RecordEvent(Ev::Kind::OrderFailed, std::string(Orders::KindName(s.order.kind)) + ": " + why);
    if (s.ship)
    {
        s.ship->DisengageAutopilot();
        s.ship->CancelWarp();
        s.ship->SetMiningOn(false);
        s.ship->ReleaseHold();  // nothing else would: a hold is standing
    }
    if (s.order.kind == Orders::Kind::Attack)
        s.ArmWeapons(false);  // armed for the order, and only for it
}

void Simulation::StepPlayerOrder(ClientSession& s, SystemState& st, float dt)
{
    if (s.orderStatus != Orders::Status::Running || !s.ship)
        return;

    auto finish = [&s](Orders::Status status, const std::string& detail)
    {
        s.orderStatus = status;
        s.orderDetail = detail;
        if (s.ship)
        {
            s.ship->DisengageAutopilot();
            s.ship->SetMiningOn(false);
            s.ship->ReleaseHold();  // a hold order's, or the approach's to a moving target
        }
        if (s.order.kind == Orders::Kind::Attack)
            s.ArmWeapons(false);
        // The journal entry is the point: it is what an agent sleeps on rather than
        // polling the world to find out whether its order is done.
        s.RecordEvent(status == Orders::Status::Done ? Ev::Kind::OrderDone : Ev::Kind::OrderFailed,
                      std::string(Orders::KindName(s.order.kind)) + ": " + detail);
    };

    // Give up while there is still a ship to give up with. An agent may be thirty seconds
    // from its next decision; an order that keeps flying a dying ship into whatever is
    // killing it makes agent play a lottery.
    if (s.ship->GetMaxHull() > 0.0f &&
        s.ship->GetHull() / s.ship->GetMaxHull() < Orders::ABORT_HULL_FRACTION)
    {
        AbortOrder(s, "hull critical");
        return;
    }

    // Undock needs no approach and no ship step.
    if (s.order.kind == Orders::Kind::Undock)
    {
        StepPlayerUndock(s);
        finish(Orders::Status::Done, "undocked");
        return;
    }

    // A hold is the ship's own standing behaviour (#157, #298): the order engages it once and
    // then only keeps the ship stepping, since an agent sends no commands of its own. The
    // step is the session's, which tells the ship where its target is and how it moves.
    if (Orders::IsHold(s.order.kind))
    {
        if (FindById(st, s.order.targetId) == nullptr)
        {
            finish(Orders::Status::Failed, "target is not in this system");
            return;
        }
        if (!s.orderNavIssued)
        {
            Proto::Command nav;
            nav.navMode = s.order.kind == Orders::Kind::Orbit  ? 3
                          : s.order.kind == Orders::Kind::Keep ? 4
                                                               : 5;
            nav.navHoldId = s.order.targetId;
            nav.navRange = s.order.stopDist;
            StepPlayerShip(s, nav, 1.0f, dt);
            s.orderNavIssued = true;
            return;
        }
        if (s.ship->GetHoldMode() == HoldMode::None)
        {
            finish(Orders::Status::Failed, "the hold was released");
            return;
        }
        StepPlayerShip(s, Proto::Command{}, 1.0f, dt);
        return;
    }

    // A route is a sequence of jumps. The path is recomputed on arrival in each system
    // rather than planned once and followed blindly: the galaxy drifts underneath a long
    // journey, and a route that was safe when it was planned may not be by the third hop.
    if (s.order.kind == Orders::Kind::Route)
    {
        // A waypoint reached is passed (#432); the journey goes on to the next.
        while (!s.order.waypoints.empty() && s.order.waypoints.front() == s.systemId)
            s.order.waypoints.erase(s.order.waypoints.begin());
        if (s.order.waypoints.empty() && s.systemId == s.order.destSystem)
        {
            finish(Orders::Status::Done, "arrived in " + s.order.destSystem);
            return;
        }
        // ...over what this pilot knows: the gates of the charted galaxy and the roaming
        // holes they found (#342 S9), each mouth and hole only if the ship fits and it is
        // still open. Planned on arrival and once a second, not every tick (ClientSession).
        if (s.routeIn != s.systemId || time_ - s.routeAt >= 1.0)
        {
            const Route::Result route = RouteFor(s);
            if (route.path.size() < 2)
            {
                finish(Orders::Status::Failed,
                       route.reason.empty() ? "no route to " + s.order.destSystem : route.reason);
                return;
            }
            s.routeNext = route.path[1];
            s.routeIn = s.systemId;
            s.routeAt = time_;
        }
        const std::string& nextHop = s.routeNext;

        // The gate for this hop. Gates carry their destination, so the hop names the gate.
        JumpGate* gate = nullptr;
        for (auto& e : st.entities)
        {
            JumpGate* g =
                e->GetKind() == EntityKind::Gate ? static_cast<JumpGate*>(e.get()) : nullptr;
            if (g != nullptr && g->GetDestination() == nextHop && !HiddenFrom(s, st, *g))
            {
                gate = g;
                break;
            }
        }
        if (gate == nullptr)
        {
            finish(Orders::Status::Failed, "no gate to " + nextHop + " in this system");
            return;
        }
        if (s.order.targetId != gate->GetId())
        {
            // The next hop changed on the way -- a link closed, a hole was found: turn for the
            // new gate rather than finish the warp to the old one.
            if (s.order.targetId != 0 && s.orderNavIssued)
            {
                s.ship->CancelWarp();
                s.ship->DisengageAutopilot();
            }
            s.order.targetId = gate->GetId();
            s.orderNavIssued = false;
        }

        float gateDist = DistTo(*s.ship, gate->GetPosition());
        if (gateDist > gate->GetSize() + 100.0f)
        {
            if (!s.orderNavIssued)
            {
                Proto::Command nav;
                nav.navMode = 2;  // warp: gates are far apart and an agent is paying for time
                nav.navTarget = gate->GetPosition();
                nav.navStopDist = gate->GetSize() + 60.0f;
                BendAroundBodies(nav, s.ship->GetPosition(), st);
                Sim::StepPlayerShip(*s.ship, nav, 1.0f, dt);
                s.orderNavIssued = true;
                return;
            }
            Sim::StepPlayerShip(*s.ship, Proto::Command{}, 1.0f, dt);
            return;
        }

        // At the gate: jump, then let the next tick plan from where we land -- unless it is an
        // unstable mouth this ship is too heavy for (#342 S4), which no waiting will change.
        s.ship->DisengageAutopilot();
        const std::string barred = MouthProblem(s, *gate);
        if (!barred.empty())
        {
            finish(Orders::Status::Failed, barred);
            return;
        }

        std::string dest = JumpGateDestIfNear(s, st, gate->GetId());
        if (dest.empty())
        {
            Sim::StepPlayerShip(*s.ship, Proto::Command{}, 1.0f, dt);
            return;  // still closing the last few units
        }
        EnterThrough(s, gate->GetId(), dest);
        s.RecordEvent(Ev::Kind::Jumped, "Jumped to " + dest);
        s.orderNavIssued = false;
        return;
    }

    // Everything else acts on a place: an object by id, or a bare point.
    Entity* target = s.order.targetId != 0 ? FindById(st, s.order.targetId) : nullptr;
    // ...or, for an attack, another pilot's ship (#431 slice 10), which is a session's.
    if (target == nullptr && s.order.targetId != 0 && s.order.kind == Orders::Kind::Attack)
        if (ClientSession* pilot = PilotTarget(s, st, s.order.targetId))
            target = pilot->ship.get();
    if (s.order.targetId != 0 && target == nullptr)
    {
        finish(Orders::Status::Failed, "target is not in this system");
        return;
    }
    Vector2 dest = target != nullptr ? target->GetPosition() : s.order.point;
    float   size = target != nullptr ? target->GetSize() : 0.0f;
    // A planet and whatever orbits one are where the clock puts them (#210): they move the
    // whole time the ship is on its way.
    const bool moving =
        target != nullptr &&
        (target->GetKind() == EntityKind::Planet || target->GetKind() == EntityKind::PlayerShip ||
         target->GetOrbit().has_value() || target->GetTrack().has_value());  // a comet too

    // How close this order needs to get before it can act.
    float arrive = s.order.stopDist;
    if (s.order.kind == Orders::Kind::Dock)
    {
        // The dock's own range, asked of the dock, rather than a second copy of the
        // number: StepPlayerDock admits at exactly this distance, so a constant here
        // would park the ship just outside the door the moment a player-built dock
        // declares a different one (#44).
        const Archetype* a = target != nullptr ? target->GetArchetype() : nullptr;
        arrive = size + (a != nullptr ? a->dockRange : 0.0f);
    }
    else if (s.order.kind == Orders::Kind::Mine)
    {
        // The belt's own reach, asked of the belt, for the same reason the dock's is
        // asked of the dock: a constant here parks the ship outside a range that data
        // decides (#34).
        const Archetype* a = target != nullptr ? target->GetArchetype() : nullptr;
        arrive = size + (a != nullptr ? a->extractRange : 0.0f);
    }
    else if (s.order.kind == Orders::Kind::Build)
    {
        // Everything but the distance is asked before flying anywhere: a hold that cannot pay,
        // or a spot that is taken, is better said now than at the end of a warp. Asked again
        // on every fresh approach, since the world changes under a long one.
        const Blueprint* bp = Blueprints::Find(s.order.blueprint);
        if (bp == nullptr || !bp->byPlayers)
        {
            finish(Orders::Status::Failed, "there is no blueprint '" + s.order.blueprint + "'");
            return;
        }
        // An upgrade (#433) names the outpost it is built onto, and is laid down where that is.
        const Vector2 at = target != nullptr ? target->GetPosition() : s.order.point;
        if (!s.orderNavIssued)
        {
            const std::string why = PlacementProblem(s, *bp, at, false);
            if (!why.empty())
            {
                finish(Orders::Status::Failed, why);
                return;
            }
        }
        // Well inside the reach, so the ship that stops short of its aim is still in it -- from
        // the outpost's edge for an upgrade, as PlacementProblem measures it.
        arrive = size + bp->reach * 0.6f;
    }
    else if (s.order.kind == Orders::Kind::Attack)
    {
        // Something to shoot at, and within the weapon's reach of it -- a structure from its
        // edge, as StepPlayerFire measures it.
        const bool ship = target != nullptr && (target->GetKind() == EntityKind::Npc ||
                                                target->GetKind() == EntityKind::PlayerShip);
        const bool built = target != nullptr && target->GetKind() == EntityKind::Structure;
        if (!ship && !built)
        {
            finish(Orders::Status::Failed, "only a ship or a structure can be attacked");
            return;
        }
        arrive = Ships::ProfileOf(s.ship->GetGuns()).optimal * 0.9f + (built ? size : 0.0f);
        if (s.ship->GetGuns().empty())
            arrive = PLAYER_WEAPON_RANGE + (built ? size : 0.0f);
        // Lock it on the way in (#619): an attack is approach, lock, fire. A slot that is
        // full gives up its oldest lock to it -- the order is what the pilot asked for last.
        if (s.FindLock(s.order.targetId) == nullptr)
        {
            // The safety level stops an attack that is a crime before the ship is sent (#651);
            // the refusal is already in the journal. At yellow, ordering it again is the answer.
            if (SystemState* here = SystemOf(s))
            {
                const std::string law = CrimeRefusal(s, *here, s.order.targetId);
                if (!law.empty())
                {
                    finish(Orders::Status::Failed, law);
                    return;
                }
            }
            if ((int)s.locks.size() >= s.ship->GetStats().locks && !s.locks.empty())
                Unlock(s, s.locks.front().target);
            LockTarget(s, s.order.targetId, true);
        }
        SetActiveLock(s, s.order.targetId);
    }

    float dist = DistTo(*s.ship, dest);

    // While out of range, fly there. The nav order is issued once: re-issuing it every
    // tick would restart the warp spin-up forever. A ship still in warp is not there yet
    // even inside the range: it crosses the outer part of it before dropping out, and a
    // dock refuses a ship in warp.
    if (dist > arrive || s.ship->IsWarping())
    {
        // Arrived where the target was, and it is not there any more: a planet and its
        // satellites move (#210). The approach follows the target by id, so it is aimed
        // again at where the target is now.
        if (s.orderNavIssued && !s.ship->IsWarping() && !s.ship->IsAutopilotOn() &&
            s.ship->GetHoldMode() == HoldMode::None)
            s.orderNavIssued = false;
        if (!s.orderNavIssued)
        {
            // Asked for, or simply too far to fly: across a million-unit system an order
            // that keeps to sublight never arrives in a session (#159). But a warp goes to
            // a point, and the last stretch to something that moves is flown with a hold
            // that follows it (#377): warped again, it landed short again, for ever.
            const bool     warp = dist > World::WARP_WORTH_IT ||
                                  (s.order.useWarp && (!moving || dist > Orders::CHASE_WITHIN));
            Proto::Command nav;
            if (warp)
            {
                nav.navMode = 2;
                nav.navTarget = dest;
                nav.navStopDist = arrive * 0.8f;  // aim inside the range, not at its edge
                BendAroundBodies(nav, s.ship->GetPosition(), st);
            }
            else if (moving)
            {
                // The same follow a player's hold_station flies, its ring inside the range:
                // the target's motion fed forward and a pull towards it, so the gap closes
                // at whatever the ship has to spare. The one path a hold already takes to
                // the client, which predicts it from its proxy of the target (#157).
                nav.navMode = 5;
                nav.navHoldId = target->GetId();
                nav.navRange = arrive * 0.8f;
            }
            else
            {
                nav.navMode = 1;
                nav.navTarget = dest;
                nav.navStopDist = arrive * 0.8f;
            }
            // The session's step, which tells a hold where its target is.
            StepPlayerShip(s, nav, 1.0f, dt);
            s.orderNavIssued = true;
            return;
        }
        StepPlayerShip(s, Proto::Command{}, 1.0f, dt);
        return;
    }

    // In range: the approach is over, whatever happens next.
    s.orderNavIssued = false;
    s.ship->DisengageAutopilot();
    s.ship->ReleaseHold();

    switch (s.order.kind)
    {
        case Orders::Kind::MoveTo:
            Sim::StepPlayerShip(*s.ship, Proto::Command{}, 1.0f, dt);
            finish(Orders::Status::Done, "arrived");
            return;

        case Orders::Kind::Dock:
        {
            if (s.IsDocked())
            {
                finish(Orders::Status::Done, "docked");
                return;
            }
            if (StepPlayerDock(s, st) == 0)
            {
                // In range and still refused: reputation, or warping. Either way the order
                // cannot finish, and the reason is already queued for the player.
                finish(Orders::Status::Failed, "docking refused");
                return;
            }
            finish(Orders::Status::Done, "docked");
            return;
        }

        case Orders::Kind::Mine:
        {
            if (s.ship->GetCargoUsed() >= s.ship->GetCargoCapacity())
            {
                finish(Orders::Status::Done, "hold full");
                return;
            }
            s.ship->SetMiningOn(true);
            Sim::StepPlayerShip(*s.ship, Proto::Command{}, 1.0f, dt);
            PlayerMiningResult r =
                StepPlayerMining(s, st, s.account.GetSkills().GetBonus(SkillType::Mining), dt);
            if (r.fieldId == 0)
            {
                // In range but nothing came out: the field is exhausted.
                finish(Orders::Status::Done, "field is exhausted");
                return;
            }
            if (!s.order.untilFull)
                finish(Orders::Status::Done, "mined");
            return;
        }

        case Orders::Kind::Build:
        {
            Sim::StepPlayerShip(*s.ship, Proto::Command{}, 1.0f, dt);
            const Blueprint&  bp = *Blueprints::Find(s.order.blueprint);
            const Vector2     at = target != nullptr ? target->GetPosition() : s.order.point;
            const std::string why = PlacementProblem(s, bp, at);
            if (!why.empty())
            {
                finish(Orders::Status::Failed, why);
                return;
            }
            const int id = Deploy(s, bp.id, at, s.order.name);
            if (id == 0)
                finish(Orders::Status::Failed, "the system would not take it");
            else
                finish(Orders::Status::Done, "site #" + std::to_string(id) + " laid down");
            return;
        }

        case Orders::Kind::Attack:
        {
            const int id = s.order.targetId;
            s.ArmWeapons(true);
            Sim::StepPlayerShip(*s.ship, Proto::Command{}, 1.0f, dt);
            PlayerCombatEvents ev;
            if (StepPlayerFire(s, st, s.HeldTarget() == id ? id : 0, dt, &ev, false))
                s.orderShots.push_back(
                    { ev.shotFrom, ev.shotTo, id, ev.quality, ev.victimSession });
            if (ev.killedPilot)
            {
                finish(Orders::Status::Done, "target destroyed");
                return;
            }
            // Gone from the system, or a ship that is a wreck now: done either way. Another
            // pilot's ship that docked, left or hid is gone from the order too.
            const Entity* left = FindById(st, id);
            if (left == nullptr && PilotTarget(s, st, id) == nullptr)
                finish(Orders::Status::Done, "target destroyed");
            else if (left != nullptr && left->GetKind() == EntityKind::Npc &&
                     !static_cast<const NpcShip*>(left)->IsAlive())
                finish(Orders::Status::Done, "target destroyed");
            return;
        }

        default: break;
    }

    finish(Orders::Status::Failed, "unsupported order");
}
