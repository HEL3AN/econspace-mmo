#include "sim/Simulation.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>

#include "core/Archetype.h"
#include "entities/Ship.h"

// Targeting (#619, documents/combat_and_flight.md 3.1): select, lock, active. A lock is the
// commitment a gun fires at; it takes time by the target's signature, holds one of the ship's
// slots, and is shown to the one locked. The timer is Ships::Lock, shared with the NPCs.

namespace
{
float Dist(Vector2 a, Vector2 b)
{
    return std::hypot(a.x - b.x, a.y - b.y);
}
}  // namespace

bool Simulation::LockAimOf(ClientSession& s, SystemState& st, int id, LockAim& out)
{
    for (const auto& e : st.entities)
    {
        if (e->GetId() != id)
            continue;
        if (e->GetKind() == EntityKind::Npc)
        {
            if (!static_cast<const NpcShip&>(*e).IsAlive())
                return false;
        }
        else if (e->GetKind() != EntityKind::Structure)
            return false;
        else if (e->GetOwner() == s.accountName)
            return false;
        if (HiddenFrom(s, st, *e))
            return false;
        out = { e->GetPosition(), e->GetSize(), e->GetKind() == EntityKind::Structure };
        return true;
    }
    if (const ClientSession* p = PilotTarget(s, st, id))
    {
        out = { p->ship->GetPosition(), p->ship->GetSize(), false };
        return true;
    }
    return false;
}

std::string Simulation::CrimeRefusal(ClientSession& s, SystemState& st, int id)
{
    if (s.account.GetSafety() == Player::Safety::Red)
        return {};
    const Entity* victim = nullptr;
    for (const auto& e : st.entities)
        if (e->GetId() == id)
            victim = e.get();
    if (victim == nullptr)
        if (const ClientSession* p = PilotTarget(s, st, id))
            victim = p->ship.get();
    FactionId law = Factions::Unaffiliated();
    if (victim == nullptr || !IsCrime(st, s, *victim, law))
        return {};

    std::string what;
    if (victim->GetKind() == EntityKind::Npc)
    {
        const NpcShip& n = static_cast<const NpcShip&>(*victim);
        what = (n.GetRole() == NpcRole::Guard ? std::string("a corporation's guard")
                                              : FactionName(law) + " " + NpcRoleId(n.GetRole()));
    }
    else if (victim->GetKind() == EntityKind::Structure)
        what = victim->GetName().empty() ? std::string("a structure") : victim->GetName();
    else
        what = "another pilot's ship";
    char sec[16];
    std::snprintf(sec, sizeof sec, "%.1f", st.agg.security);
    if (victim->GetKind() == EntityKind::Npc && !what.empty() && what.rfind("a corp", 0) != 0)
        what = std::string(std::strchr("AEIOUaeiou", what[0]) != nullptr ? "an " : "a ") + what;
    const std::string base = "attacking " + what + " in a " + sec + " system is a crime under " +
                             FactionName(law) + " law";

    if (s.account.GetSafety() == Player::Safety::Yellow)
    {
        if (s.crimeAskId == id && time_ <= s.crimeAskUntil)
        {
            return {};  // asked, and answered by asking again; used up when the lock forms
        }
        s.crimeAskId = id;
        s.crimeAskUntil = time_ + CRIME_ASK_SECONDS;
        const std::string text = "Confirm: " + base + " (safety: yellow). Do it again within " +
                                 std::to_string((int)CRIME_ASK_SECONDS) + " s to go ahead";
        s.RecordEvent(Ev::Kind::Notice, text);
        return text;
    }
    const std::string text = "Refused: " + base + " (safety: green)";
    s.RecordEvent(Ev::Kind::Notice, text);
    return text;
}

bool Simulation::LockTarget(ClientSession& s, int id, bool quiet)
{
    auto refuse = [&](const std::string& why)
    {
        if (!quiet)
            s.RecordEvent(Ev::Kind::Notice, "Cannot lock: " + why);
        return false;
    };
    if (!s.ship || s.IsDocked() || !s.ship->IsAlive())
        return false;
    if (id == 0 || id == s.ship->GetId())
        return refuse("pick something else");
    if (s.FindLock(id) != nullptr)
        return true;  // already on its way, or held
    SystemState* st = SystemOf(s);
    LockAim      aim;
    if (st == nullptr || !LockAimOf(s, *st, id, aim))
        return refuse("nothing there to lock");
    {
        // The law before the lock (#651): a lock is the one commitment, so it is where a
        // pilot who does not want to be a criminal is stopped.
        const std::string law = CrimeRefusal(s, *st, id);
        if (!law.empty())
            return false;
    }
    const ShipStats& stats = s.ship->GetStats();
    if (Dist(aim.pos, s.ship->GetPosition()) - (aim.structure ? aim.size : 0.0f) > stats.lockRange)
        return refuse("out of lock range");
    if ((int)s.locks.size() >= stats.locks)
        return refuse("every lock is in use (" + std::to_string(stats.locks) + ")");
    const Ships::Rules& rules = Archetypes::ShipCatalogue().rules;
    Ships::Lock         lock;
    lock.Begin(id, Ships::LockTime(rules, aim.size, stats.scanRes));
    s.locks.push_back(lock);
    if (s.crimeAskId == id)
        s.crimeAskId = 0;  // a yellow answer is spent on the lock it was given for (#651)
    if (s.activeLock == 0 || s.FindLock(s.activeLock) == nullptr)
        s.activeLock = id;
    return true;
}

void Simulation::Unlock(ClientSession& s, int id)
{
    if (id == 0)
        s.locks.clear();
    else
        s.locks.erase(std::remove_if(s.locks.begin(), s.locks.end(),
                                     [&](const Ships::Lock& l) { return l.target == id; }),
                      s.locks.end());
    if (s.FindLock(s.activeLock) == nullptr)
    {
        // Another held lock takes over, else any; the guns never point at a gone one.
        s.activeLock = 0;
        for (const Ships::Lock& l : s.locks)
            if (l.held || s.activeLock == 0)
                s.activeLock = l.target;
    }
}

bool Simulation::SetActiveLock(ClientSession& s, int id)
{
    if (s.FindLock(id) == nullptr)
        return false;
    s.activeLock = id;
    return true;
}

void Simulation::StepPlayerLocks(ClientSession& s, SystemState& st, float dt)
{
    if (s.locks.empty())
    {
        s.activeLock = 0;
        return;
    }
    if (!s.ship || s.IsDocked() || !s.ship->IsAlive())
    {
        Unlock(s, 0);
        return;
    }
    const float grace = Archetypes::ShipCatalogue().rules.lockGrace;
    const float range = s.ship->GetStats().lockRange;
    bool        lost = false;
    for (Ships::Lock& l : s.locks)
    {
        LockAim aim;
        bool    here = LockAimOf(s, st, l.target, aim);
        // A target that warps off is gone from the system's view as a pilot's would be.
        if (here)
            if (const ClientSession* p = PilotOf(l.target))
                here = !p->ship->IsWarping();
        if (!here)
        {
            l.Clear();
            lost = true;
            continue;
        }
        const bool reachable =
            Dist(aim.pos, s.ship->GetPosition()) - (aim.structure ? aim.size : 0.0f) <= range;
        if (!l.Step(dt, reachable, grace))
            lost = true;
    }
    if (lost)
    {
        s.locks.erase(std::remove_if(s.locks.begin(), s.locks.end(),
                                     [](const Ships::Lock& l) { return l.Empty(); }),
                      s.locks.end());
        Unlock(s, -1);  // no id matches: only the active lock is looked after
    }
}

std::vector<Proto::LockedByView> Simulation::LockedByOf(const ClientSession& s,
                                                        const SystemState&   st) const
{
    std::vector<Proto::LockedByView> out;
    if (!s.ship)
        return out;
    const int me = s.ship->GetId();
    for (const auto& e : st.entities)
        if (e->GetKind() == EntityKind::Npc)
        {
            const NpcShip& n = static_cast<const NpcShip&>(*e);
            if (n.IsAlive() && n.TargetLock().target == me)
                out.push_back({ n.GetId(), n.TargetLock().held });
        }
    for (const auto& kv : sessions_)
    {
        const ClientSession& o = kv.second;
        if (&o == &s || !o.ship || o.systemId != s.systemId || o.IsDocked())
            continue;
        if (const Ships::Lock* l = o.FindLock(me))
            out.push_back({ o.ship->GetId(), l->held });
    }
    return out;
}

bool Simulation::ApplyModule(ClientSession& s, const Proto::Act::Module& a)
{
    auto refuse = [&](const std::string& why)
    {
        s.RecordEvent(Ev::Kind::Notice, "Module: " + why);
        return false;
    };
    if (!s.ship)
        return false;
    Ships::ModuleRuntime& mods = s.Mods();
    if (a.slot > 0 && (size_t)a.slot > mods.Size())
        return refuse("no slot " + std::to_string(a.slot) + " (the ship has " +
                      std::to_string(mods.Size()) + ")");
    if (a.regroup)
    {
        if (a.slot <= 0 || a.group < 1 || a.group > Ships::MAX_GROUPS)
            return refuse("regroup needs a slot and a group 1-" +
                          std::to_string(Ships::MAX_GROUPS));
        if (mods.Spec((size_t)a.slot - 1).kind != Ships::ModuleKind::Weapon)
            return refuse("only weapons are in groups");
        mods.SetGroup((size_t)a.slot - 1, a.group);
        s.moduleGroups[s.ship->GetStats().design] = mods.Groups();  // rides with the design
        return true;
    }
    if (s.IsDocked())  // the groups are set at a station too; the guns are switched in space
        return refuse("undock first");
    if (a.slot > 0)
    {
        const size_t             i = (size_t)a.slot - 1;
        const Ships::ModuleSpec& spec = mods.Spec(i);
        const bool               now = spec.mines ? s.ship->IsMiningOn() : mods.State(i).on;
        const bool               want = a.on < 0 ? !now : a.on != 0;
        if (spec.mines)
            s.ship->SetMiningOn(want);  // a mining laser's on is the ship's mining (`M`)
        else
            mods.SetOn(i, want);
        // Switched on with nothing to fire (#619 slice 4): it is on and will say why it waits, but
        // the pilot is told now, once, rather than found out in the middle of a fight.
        if (want && !spec.ammo.empty() && s.AmmoLeft(i) == 0)
            s.RecordEvent(Ev::Kind::Notice, "Module note: slot " + std::to_string(a.slot) +
                                                " is out of " + spec.ammo +
                                                " -- buy some and carry it, or it will not fire");
        return true;
    }
    if (a.group >= 1 && a.group <= Ships::MAX_GROUPS)
    {
        const bool want = a.on < 0 ? !mods.GroupOn(a.group) : a.on != 0;
        if (!mods.SetGroupOn(a.group, want))
            return refuse("no weapon in group " + std::to_string(a.group));
        return true;
    }
    return refuse("name a slot (1-" + std::to_string(mods.Size()) + ") or a group (1-" +
                  std::to_string(Ships::MAX_GROUPS) + ")");
}
