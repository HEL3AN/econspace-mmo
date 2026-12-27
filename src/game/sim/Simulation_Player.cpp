// Everything the server does on behalf of one player: the verbs (fire, mine, loot, sell,
// dock, jump, refit, buy), the account behind them, and the mission board.
//
// One translation unit of Simulation (#17). It is also the preparation for #3: what a
// per-connection session would own is collected here first, instead of being scattered
// through the same file as the world and the NPCs.

#include "core/Paint.h"
#include "sim/Simulation.h"
#include "sim/ClientSession.h"
#include "sim/Chat.h"
#include "sim/PlayerStep.h"
#include "sim/SaveFile.h"
#include "sim/WorldRules.h"

#include "core/Archetype.h"
#include "core/Blueprint.h"
#include "core/Orbits.h"
#include "core/World.h"
#include "economy/Resource.h"
#include "entities/AsteroidField.h"
#include "entities/Combatant.h"
#include "entities/Derelict.h"
#include "entities/JumpGate.h"
#include "entities/NpcShip.h"
#include "entities/Ship.h"
#include "entities/ShipType.h"
#include "entities/Station.h"
#include "entities/Structure.h"
#include "core/Fitting.h"
#include "raymath.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <fstream>
#include <set>

namespace
{
// Player combat (server logic). The weapon's range is not here: it is in
// Sim::PLAYER_WEAPON_RANGE, shared because the client draws the targeting circle from it.
// Every other reach -- docking, mining, salvage, a gate -- belongs to the object being
// reached and comes from its archetype (#34). What a shot takes off is the ship's: its
// design's guns under a player (#279 step 5, ShipStats::damage), every
// Ships::PLAYER_FIRE_INTERVAL -- the one cooldown, which a siege's warships are reckoned at too.

// What a ship's guns do to something `to`, moving at `vTo`, of `signature` (#619 slice 2): the
// one hit rule, from where both ships are *now* and how they move -- the server's state, never
// an interpolated proxy's. A ship with no guns of its own (a stats block built by hand) fires
// its volley whole, at the reference range, as every shot did before.
Ships::Shot ShotAt(const std::vector<Ships::Gun>& guns, float damage, const Ships::TypeValues& mix,
                   Vector2 from, Vector2 vFrom, Vector2 to, Vector2 vTo, float signature,
                   float edge = 0.0f)
{
    if (guns.empty())
        return Ships::Shot{ damage, mix, 1.0f };
    const float dx = to.x - from.x, dy = to.y - from.y;
    const float d = std::max(0.0f, std::sqrt(dx * dx + dy * dy) - edge);
    const float omega =
        edge > 0.0f ? 0.0f : Ships::AngularVelocity(dx, dy, vTo.x - vFrom.x, vTo.y - vFrom.y);
    return Ships::Gunnery(guns, d, omega, signature);
}

// The modules that fire now at something `dist` away from the muzzles (the edge, for a structure):
// the weapons that are on, between runs, with the target inside their own reach (#619 slice 3).
// Their cycles begin here -- and run to the end whatever is switched after -- and the guns come
// back for the one hit rule. A weapon that is on and cannot fire says why on its slot: the target
// is out of its reach, the capacitor has less than a cycle costs, or it fires from the hold and
// has nothing loaded and no unit of its ammunition to load (#619 slice 4). A cycle spends its
// energy when it begins; a gun's round is taken from what it has loaded, and a unit of the good
// is taken out of the hold to load it, so what a railgun fires is what the pilot bought.
std::vector<Ships::Gun> FireReady(ClientSession& s, float dist)
{
    std::vector<Ships::Gun> fired;
    Ships::ModuleRuntime&   mods = s.Mods();
    const auto&             guns = s.ship->GetGuns();
    for (size_t i = 0; i < mods.Size(); ++i)
    {
        const Ships::ModuleSpec& spec = mods.Spec(i);
        if (spec.kind != Ships::ModuleKind::Weapon || spec.gun < 0 ||
            (size_t)spec.gun >= guns.size() || !mods.State(i).on || !mods.Ready(i))
            continue;
        const Ships::Gun& g = guns[(size_t)spec.gun];
        if (dist > Ships::ReachOf(g.spec))
        {
            mods.SetWhy(i, Ships::Why::OutOfRange);
            continue;
        }
        if (!mods.CanAfford(i))
        {
            mods.SetWhy(i, Ships::Why::NoEnergy);
            continue;
        }
        if (!spec.ammo.empty())
        {
            ResourceType good;
            if (!mods.HasRound(i) && Goods::Find(spec.ammo, good) &&
                s.ship->GetCargoAmount(good) > 0)
            {
                s.ship->RemoveCargo(good, 1);
                mods.Load(i, spec.rounds);
            }
            if (!mods.HasRound(i))
            {
                mods.SetWhy(i, Ships::Why::NoAmmo);
                continue;
            }
            mods.TakeRound(i);
        }
        mods.SetWhy(i, Ships::Why::None);
        mods.Begin(i);
        fired.push_back(g);
    }
    return fired;
}

// A station as a save names it (#227): the system it is in, its name, and which of that
// name it is there. An entity id comes from a counter that interleaves every system's
// stations with the NPCs hydrated before them, so it means the same station only within
// one server run. Null for an id that is no station.
nlohmann::json StationRefOf(const std::map<std::string, SystemState>& systems, int id)
{
    if (id == 0)
        return nullptr;
    for (const auto& kv : systems)
    {
        const auto& all = kv.second.entities;
        for (size_t i = 0; i < all.size(); i++)
        {
            if (all[i]->GetId() != id || all[i]->GetKind() != EntityKind::Station)
                continue;
            // Counted among stations of the same name only, so one added elsewhere in the
            // system does not change which is meant.
            int nth = 0;
            for (size_t k = 0; k < i; k++)
                if (all[k]->GetKind() == EntityKind::Station &&
                    all[k]->GetName() == all[i]->GetName())
                    nth++;
            return { { "system", kv.first }, { "station", all[i]->GetName() }, { "nth", nth } };
        }
    }
    return nullptr;
}

// The other direction, on load: the id that station has in this run, or 0 when the galaxy
// no longer has it.
int StationIdOf(const std::map<std::string, SystemState>& systems, const nlohmann::json& ref)
{
    if (!ref.is_object())
        return 0;
    const auto it = systems.find(ref.value("system", std::string()));
    if (it == systems.end())
        return 0;
    const std::string name = ref.value("station", std::string());
    int               nth = ref.value("nth", 0);
    for (const auto& e : it->second.entities)
        if (e->GetKind() == EntityKind::Station && e->GetName() == name && nth-- == 0)
            return e->GetId();
    return 0;
}
}  // namespace

// Credits as a pilot reads them.
// A ship's key from a saved field (#356): its id (`ShipIdOf`) since account version 14, a catalog
// index before -- which is what a first ship's key was, so it is read unchanged. `fallback` for a
// field that is absent, or an id this catalog has no hull for.
static int ReadShipKey(const nlohmann::json& j, const char* field, int fallback)
{
    const auto it = j.find(field);
    if (it == j.end())
        return fallback;
    if (it->is_number_integer())
        return it->get<int>();
    int key = fallback;
    if (it->is_string() && ShipKeyFromId(it->get<std::string>(), key))
        return key;
    return fallback;
}

static std::string Credits(double cr)
{
    return std::to_string((long long)std::llround(cr)) + " cr";
}

namespace
{
// A station a pilot may wake at: one that would let them dock (StepPlayerDock's rule).
bool TakesPilot(const ClientSession& s, const Entity& e)
{
    return e.GetKind() == EntityKind::Station && e.Has(Component::Dockable) &&
           Factions::TierOf(s.account.GetReputation(static_cast<const Station&>(e).GetFaction())) !=
               RepTier::Hated;
}

// How large the wreck of a player's ship is: about a generated battle's.
constexpr float SHIP_WRECK_SIZE = 40.0f;
}  // namespace

int Simulation::HomeOf(const ClientSession& s, std::string& systemId) const
{
    if (s.homeStationId != 0)
        for (const auto& kv : systems_)
            for (const auto& e : kv.second.entities)
                if (e->GetId() == s.homeStationId && TakesPilot(s, *e))
                {
                    systemId = kv.first;
                    return e->GetId();
                }
    for (const StartPoint& sp : starts_)
        if (const SystemState* st = SystemById(sp.systemId))
            for (const auto& e : st->entities)
                if (e->GetName() == sp.station && TakesPilot(s, *e))
                {
                    systemId = sp.systemId;
                    return e->GetId();
                }
    return 0;
}

double Simulation::ValueOf(const ClientSession& s, int catalogIndex, const SystemState& st) const
{
    const std::vector<ShipType>& catalog = GetShipCatalog();
    const int                    hull = ShipHull(catalogIndex);  // `catalogIndex` is a ship's key
    if (hull < 0 || hull >= (int)catalog.size())
        return 0.0;
    const ShipType&         t = catalog[hull];
    const Ships::Catalogue& ships = Archetypes::ShipCatalogue();
    const Ships::Design*    stock = ships.FindDesign(t.stats.design);
    const Ships::Design*    flown = designs_.Find(s.DesignOf(catalogIndex));
    if (stock == nullptr)
        return t.price;
    std::vector<float> ore;
    for (ResourceType rt : AllResourceTypes())
        ore.push_back((float)st.market.GetPrice(rt));
    return ShipValue(ships, t.price, *stock, flown != nullptr ? *flown : *stock, ore);
}

void Simulation::ServerRespawnPlayer(ClientSession& s)
{
    if (!s.ship)
        return;
    const std::vector<ShipType>& catalog = GetShipCatalog();
    const int                    hull = s.currentShip;  // a ship's key
    const int                    index = ShipHull(hull);
    const bool                   known = index >= 0 && index < (int)catalog.size();
    const std::string            hullName = known ? catalog[index].name : std::string("ship");
    const std::string            starter = catalog.empty() ? std::string("ship") : catalog[0].name;
    SystemState*                 here = SystemOf(s);
    const std::string            where = SystemName(s.systemId);

    // A courier's goods go with the ship (a wreck holds the share it always does): what the
    // collateral is for (#473 slice 4).
    FailCouriersOf(s.accountName, "lost their ship and the goods with it");

    // What went with it: the ship as fitted, at this system's prices, and the hold.
    const double value = here != nullptr ? ValueOf(s, hull, *here) : 0.0;
    int          cargo = 0;
    for (ResourceType rt : AllResourceTypes())
        cargo += s.ship->GetCargoAmount(rt);

    // The policy pays and is spent.
    const double cover = s.CoverOf(hull);
    const double paid = cover > 0.0 ? std::floor(InsurancePayout(cover, value)) : 0.0;
    s.insurance.erase(hull);
    if (paid > 0.0)
        s.account.AddMoney(paid);

    // Whatever it was doing is over.
    AbortOrder(s, "ship destroyed");

    // A wreck where it fell, holding a share of what was lost: whoever gets there first
    // searches it, as a structure's (Simulation_Build.cpp). For an hour, so a busy fight does
    // not leave the system full of them. The ship's share is credits; the hold's is the goods
    // themselves (#343) -- the same share of each, as a hauler's wreck holds its cargo. One
    // wreck holds every good of it (#472).
    if (here != nullptr)
    {
        const double share = Blueprints::Rules().wreckShare;
        const double worth = std::floor(value * share);
        Inventory    kept;  // what survives
        for (ResourceType rt : AllResourceTypes())
            kept.Add(rt, (int)std::floor(s.ship->GetCargoAmount(rt) * share));
        // What the pilot fitted beyond the hull's own fit survives at the modules' share
        // (#472 slice 10); the hull's own is the hull's, and an NPC ship drops none.
        const Ships::Catalogue& designs = Archetypes::ShipCatalogue();
        if (known)
            if (const Ships::Design* stockDesign = designs.FindDesign(catalog[index].stats.design))
                if (const Ships::Design* flown = designs_.Find(s.DesignOf(hull)))
                    for (const auto& [moduleId, n] : Ships::ModulesBeyond(*stockDesign, *flown))
                    {
                        ResourceType g;
                        if (ModuleGood(moduleId, g))
                            kept.Add(g, (int)std::floor(n * WorldRules::WreckRules().moduleShare));
                    }
        if (worth >= 1.0 || !kept.Empty())
        {
            const std::string pilot = s.ship->GetPilotName();
            const std::string name =
                "Wreck of " + (pilot.empty() ? std::string("a ") : pilot + "'s ") + hullName;
            auto wreck =
                std::make_unique<Derelict>(s.ship->GetPosition(), SHIP_WRECK_SIZE, name, worth);
            wreck->Contents() = kept;
            wreck->SetExpiresAt(time_ + SHIP_WRECK_SECONDS);
            AddStatic(s.systemId, std::move(wreck), std::string());
        }
    }

    // The hull leaves the hangar; the starter never does, and is the stock one again.
    if (known && hull != 0)
        s.ownedShips.erase(std::remove(s.ownedShips.begin(), s.ownedShips.end(), hull),
                           s.ownedShips.end());
    s.shipDesigns.erase(hull);
    s.berths.erase(hull);
    if (!s.Owns(0))
        s.ownedShips.insert(s.ownedShips.begin(), 0);
    s.berths.erase(0);  // the starter is issued at home: it is the one flown now
    s.currentShip = 0;
    if (!catalog.empty())
    {
        ShipStats stats = catalog[0].stats;
        ShipStatsFor(s.DesignOf(0), stats);
        s.ship->Refit(stats);
    }
    s.ship->ClearCargo();
    s.ship->Repair();
    s.ship->DisengageAutopilot();
    s.ship->CancelWarp();
    s.ship->ReleaseHold();
    s.ship->SetMiningOn(false);
    s.ship->Stop();
    s.Mods().Halt();
    s.locks.clear();  // a new ship holds nothing locked (#619)
    s.activeLock = 0;
    s.missions.ClearOffers();

    // Awake at home, docked, in whatever system that is.
    std::string homeSystem;
    const int   home = HomeOf(s, homeSystem);
    std::string wokeAt, cloneNote;
    if (home != 0)
    {
        SystemState& dest = systems_[homeSystem];
        if (!IsHot(dest))
            Orbits::Place(dest.entities, time_);  // where the clock has the station now
        s.systemId = homeSystem;
        Learn(s, homeSystem);  // where they wake is on their map (#431)
        Warm(dest);
        for (const auto& e : dest.entities)
            if (e->GetId() == home)
            {
                s.dockedStationId = home;
                s.dockBearing = { 0.0f, 1.0f };
                s.ship->Teleport(Sim::DockBerth(e->GetPosition(), e->GetSize(), s.dockBearing));
                wokeAt = e->GetName() + ", " + SystemName(homeSystem);
                // A flagged criminal wakes in a lawful station's clone bay (#649): the bay is
                // not a dock -- what brings a pilot back is the clone, not the station's
                // consent -- so the law does not bar it, but it bars the docks for as long as
                // the flag lasts, and a pilot who undocks cannot come back in before it lapses.
                // Said, not hidden: the pilot reads "lawful docks refuse you" in the same
                // minute. (Sending them to a dock that would take them would put a respawn
                // beyond their home, which is the place the clone is kept.)
                if (e->GetKind() == EntityKind::Station && s.account.IsCriminal() &&
                    Factions::IsLawful(static_cast<const Station&>(*e).GetFaction()))
                    cloneNote = " Its clone bay took you in, but lawful docks refuse a flagged "
                                "criminal for another " +
                                std::to_string((int)std::ceil(s.account.CriminalLeft() / 60.0)) +
                                " min";
                break;
            }
        GenerateDockOffers(s);
    }
    else
        // Nowhere would take them: beside a station here that would not shoot (#224).
        s.ship->Teleport(SafeArrival(s.systemId, &s));

    ClientSession::ShipLoss& loss = s.lastLoss;
    loss.seq++;
    loss.hull = hullName;
    loss.system = where;
    loss.value = value;
    loss.paid = paid;
    loss.cargo = cargo;
    loss.wokeAt = wokeAt;

    std::string text = "Ship lost: your " + hullName + " was destroyed in " + where;
    if (value > 0.0)
        text += ", worth " + Credits(value);
    if (cargo > 0)
        text += ", with " + std::to_string(cargo) + " units of cargo";
    if (paid > 0.0)
        text += "; insurance paid " + Credits(paid);
    else if (value > 0.0)
        text += "; it was not insured";
    text += wokeAt.empty() ? ". You are in your " + starter
                           : ". You wake at " + wokeAt + " in your " + starter;
    if (!cloneNote.empty())
        text += "." + cloneNote;
    s.RecordEvent(Ev::Kind::ShipDestroyed, text);
}

bool Simulation::InsureShip(ClientSession& s, int catalogIndex)
{
    const std::vector<ShipType>& catalog = GetShipCatalog();
    if (ShipHull(catalogIndex) < 0 || ShipHull(catalogIndex) >= (int)catalog.size())
        return false;
    const std::string name = catalog[ShipHull(catalogIndex)].name;
    auto              refuse = [&](const std::string& why)
    {
        s.RecordEvent(Ev::Kind::Notice, "Insurance refused: " + why);
        return false;
    };
    const SystemState* st = SystemOf(s);
    if (!s.IsDocked() || st == nullptr)
        return refuse("insurance is bought docked at a station");
    if (!s.Owns(catalogIndex))
        return refuse("you do not own a " + name);
    const double value = ValueOf(s, catalogIndex, *st);
    const double cover = s.CoverOf(catalogIndex);
    if (value <= 0.0)
        return refuse("a stock " + name + " is free and needs no insurance");
    if (cover >= value)
        return refuse("the " + name + " is covered for " + Credits(cover) + " already");
    const double premium = std::ceil(InsurancePremium(value, cover));
    if (!s.account.CanAfford(premium))
        return refuse("it costs " + Credits(premium) + " and you have " +
                      Credits(s.account.GetMoney()));
    s.account.AddMoney(-premium);
    s.insurance[catalogIndex] = value;
    s.RecordEvent(Ev::Kind::Notice, "Insured the " + name + " for " + Credits(value) + " (pays " +
                                        Credits(InsurancePayout(value, value)) + " if lost) for " +
                                        Credits(premium));
    return true;
}

// --- Player as a server agent (M4d-2b) ---

ClientSession& Simulation::CreateSession(const std::string& systemId, Vector2 pos,
                                         const ShipStats& stats)
{
    const int      id = ++sessionIdCounter_;
    ClientSession& s = sessions_[id];
    s.id = id;
    s.ship = std::make_unique<Ship>(pos, stats);
    // From the same counter as stations and NPCs, so a player's ship can be named in a
    // snapshot and selected like anything else without colliding with the world (#4).
    s.ship->SetId(NextAgentId());
    s.systemId = systemId;
    s.ownedShips = { 0 };  // everyone starts owning the starter (#5)
    s.currentShip = 0;
    s.shipDesigns.clear();  // flying its stock design (#279 fitting)
    // Home, until they dock at a shipyard, is the trade hub of the start they began at (#344).
    for (const StartPoint& sp : starts_)
        if (sp.systemId == systemId)
            if (const SystemState* st = SystemById(systemId))
                for (const auto& e : st->entities)
                    if (e->GetKind() == EntityKind::Station && e->GetName() == sp.station)
                    {
                        s.homeStationId = e->GetId();
                        break;
                    }
    if (SystemState* st = SystemById(systemId))
        Warm(*st);  // a player is here now (#295)
    return s;
}

void Simulation::DestroySession(int id)
{
    // A trade is between two who are here (#473): whoever it was with is told, and an invitation
    // to a pilot who is gone is forgotten.
    if (ClientSession* gone = Session(id))
        CancelTrade(*gone, gone->accountName + " left");
    for (auto& kv : sessions_)
        if (kv.second.trade.with == id)
            kv.second.trade = ClientSession::Trade{};
    sessions_.erase(id);
}

ClientSession* Simulation::Session(int id)
{
    auto it = sessions_.find(id);
    return it == sessions_.end() ? nullptr : &it->second;
}

const ClientSession* Simulation::Session(int id) const
{
    auto it = sessions_.find(id);
    return it == sessions_.end() ? nullptr : &it->second;
}

bool Simulation::BeginLinger(ClientSession& s)
{
    if (!s.ship || s.IsDocked())
        return false;
    s.lingerLeft = LINGER_SECONDS;
    // A criminal's ship stays a minute, as in EVE (#431, Decided after the rounds, 6): logging
    // off is not a way out of the price of a crime. The flag itself waits for them to be back.
    if (s.account.IsCriminal())
        s.lingerLeft = std::max(s.lingerLeft, (float)WorldRules::LawRules().flagLinger);
    return true;
}

std::vector<int> Simulation::StepLinger(float dt)
{
    std::vector<int> over;
    for (auto& kv : sessions_)
    {
        ClientSession& s = kv.second;
        if (!s.Lingering())
            continue;
        s.lingerLeft -= dt;
        if (s.lingerLeft <= 0.0f)
        {
            s.lingerLeft = 0.0f;  // still lingering until the host ends it
            over.push_back(s.id);
        }
    }
    return over;
}

bool Simulation::InCover(const ClientSession& s) const
{
    const SystemState* st = SystemOf(s);
    if (st == nullptr || !s.ship)
        return false;
    const Vector2 pp = s.ship->GetPosition();
    for (const auto& e : st->entities)
    {
        if (!e->Has(Component::Hazard) || !e->GetArchetype()->hazardHidesShips)
            continue;
        // radius 0 in the archetype means "as large as the object itself".
        const float r =
            e->GetArchetype()->hazardRadius > 0.0f ? e->GetArchetype()->hazardRadius : e->GetSize();
        const float dx = pp.x - e->GetPosition().x;
        const float dy = pp.y - e->GetPosition().y;
        if (dx * dx + dy * dy <= r * r)
            return true;
    }
    return false;
}

bool Simulation::GrantDebugMoney(ClientSession& s)
{
    if (!devCommands_)
        return false;
    s.account.AddMoney(1000.0);
    return true;
}

void Simulation::StepPlayerShip(ClientSession& s, const Proto::Command& cmd, float pilotBonus,
                                float dt)
{
    if (!s.ship)
        return;

    // A standing hold follows something that moves, so the step has to be told where that
    // something is now (#157). The server resolves it from the live entity; the client
    // resolves the same id from its own proxy.
    // Its velocity is the one StepPlayerAttachment measured on the last world tick (#298).
    Sim::HoldTarget        hold;
    const Sim::HoldTarget* holdPtr = nullptr;
    const int              holdId = s.ship->GetHoldTargetId();
    if (s.ship->GetHoldMode() != HoldMode::None && holdId != 0)
    {
        if (const SystemState* st = SystemOf(s))
            for (const auto& e : st->entities)
                if (e->GetId() == holdId)
                {
                    hold.pos = e->GetPosition();
                    if (s.holdTrackId == holdId)
                        hold.vel = s.holdTrackVel;
                    holdPtr = &hold;
                    break;
                }
        // ...or another pilot's ship, which is a session's rather than the system's: an
        // attack order chases one with a follow hold (#431 slice 10).
        if (holdPtr == nullptr)
            if (const ClientSession* p = PilotOf(holdId))
                if (p->systemId == s.systemId && !p->IsDocked() && p != &s)
                {
                    hold.pos = p->ship->GetPosition();
                    if (s.holdTrackId == holdId)
                        hold.vel = s.holdTrackVel;
                    holdPtr = &hold;
                }
        // A target that is gone -- destroyed, or in another system now -- releases the
        // hold rather than leaving the ship steering at a stale point forever.
        if (holdPtr == nullptr)
            s.ship->ReleaseHold();
    }

    // The step itself is shared with the client's prediction (sim/PlayerStep.h) — one
    // implementation, so predicted and authoritative movement cannot drift apart.
    Sim::StepPlayerShip(*s.ship, cmd, pilotBonus, dt, holdPtr);
}

void Simulation::StepPlayerModules(ClientSession& s, float dt)
{
    if (!s.ship)
        return;
    Ships::ModuleRuntime& mods = s.Mods();
    mods.Advance(dt);  // a run in progress completes, on or off; the capacitor refills
    mods.RunEffectless();
}

bool Simulation::StepPlayerFire(ClientSession& s, SystemState& st, int targetId, float dt,
                                PlayerCombatEvents* ev, bool advance)
{
    if (!s.ship || !s.ship->IsAlive())
        return false;
    if (advance)
        StepPlayerModules(s, dt);
    Ships::ModuleRuntime& mods = s.Mods();
    if (targetId == 0)
    {
        for (size_t i = 0; i < mods.Size(); ++i)
            if (mods.Spec(i).kind == Ships::ModuleKind::Weapon && mods.State(i).on && mods.Ready(i))
                mods.SetWhy(i, Ships::Why::NoLock);
        return false;
    }

    // The target, by id, in the player's system: a ship, something somebody built (#39), or
    // another pilot's ship (#431 slice 10), which belongs to a session rather than the system.
    Entity* found = nullptr;
    for (auto& e : st.entities)
        if (e->GetId() == targetId)
        {
            found = e.get();
            break;
        }
    if (found == nullptr)
        if (ClientSession* pilot = PilotTarget(s, st, targetId))
            return FirePilot(s, st, *pilot, ev);
    if (found == nullptr ||
        (found->GetKind() != EntityKind::Npc && found->GetKind() != EntityKind::Structure))
        return false;
    if (found->GetKind() == EntityKind::Npc && !static_cast<NpcShip*>(found)->IsAlive())
        return false;
    if (HiddenFrom(s, st, *found))
        return false;  // what a pilot has not found, they cannot aim at (#346, #415)

    const Vector2 shipPos = s.ship->GetPosition();
    const Vector2 at = found->GetPosition();
    const float   dx = at.x - shipPos.x;
    const float   dy = at.y - shipPos.y;
    // A structure is hit at its edge: an outpost is far larger than any ship.
    const bool                    isStructure = found->GetKind() == EntityKind::Structure;
    const std::vector<Ships::Gun> fired = FireReady(
        s, std::max(0.0f, std::sqrt(dx * dx + dy * dy) - (isStructure ? found->GetSize() : 0.0f)));
    if (fired.empty())
        return false;
    const Vector2     vTarget = found->GetKind() == EntityKind::Npc
                                    ? static_cast<NpcShip*>(found)->GetVelocity()
                                    : Vector2{ 0.0f, 0.0f };
    const Ships::Shot shot =
        ShotAt(fired, s.ship->GetDamage(), s.ship->GetMix(), shipPos, s.ship->GetVelocity(), at,
               vTarget, found->GetSize(), isStructure ? found->GetSize() : 0.0f);
    if (ev != nullptr)
    {
        ev->shotFrom = shipPos;
        ev->shotTo = at;
        ev->quality = shot.quality;
    }

    // A structure: its rules are construction's (Simulation_Build.cpp), and what the shot
    // costs the shooter is decided by whose law it stands under, not by its owner's colour.
    if (found->GetKind() == EntityKind::Structure)
    {
        FactionId  law = Factions::Unaffiliated();
        const bool crime = IsCrime(st, s, *found, law);
        if (crime && ev != nullptr)
        {
            ev->hitLawful = true;
            ev->hitFaction = law;
        }
        const bool killed = DamageStructure(st, targetId, shot.damage, &s, shot.mix);
        if (killed && crime && ev != nullptr)
        {
            ev->killedLawful = true;
            ev->killedFaction = law;
        }
        if (crime)
            MarkCrime(s, killed);  // the flag and the status (#431 slice 10)
        return true;
    }

    NpcShip* target = static_cast<NpcShip*>(found);
    // Whether this is a crime is decided before the shot provokes anyone (a guard that fired
    // first on the shooter is free to shoot back at); then the patrol answers it.
    FactionId  tf = target->GetFaction();
    const bool crime = IsCrime(st, s, *target, tf);
    target->TakeDamage(shot.damage, shot.mix);
    if (target->GetRole() == NpcRole::Guard && corps_.IdOf(s.accountName) != target->GetCorp())
        ProvokePatrol(st, target->GetCorp(), at, s.id, 0);

    // Account effects: attacking a lawful target is a crime; a kill is mission credit
    // (pirate) or a serious crime (lawful). Applied to the session's account, which is the
    // only one there is. `ev` is filled as well, because the client draws the consequences
    // -- a beam, a flash, a notice -- from facts rather than by recomputing them.
    if (crime)
    {
        if (ev != nullptr)
        {
            ev->hitLawful = true;
            ev->hitFaction = tf;
        }
        ChargeAttack(s, tf, false);
        CallPolice(st, s, tf);  // ...and the law comes, from real forces (#431 slice 9)
    }
    const bool killed = !target->IsAlive();
    if (crime)
        MarkCrime(s, killed);  // the flag and the status (#431 slice 10)
    if (killed)
    {
        CreditJobKill(s, *target);  // a besieger, for a break-the-siege job (#345)
        if (target->IsPirate())
        {
            if (ev != nullptr)
                ev->killedPirate = true;
            // Mission credit for the pirate, into this session's mission log.
            s.missions.OnPirateKilled();
            // ...and a little of the pilot's standing with the law back (#431 L4).
            s.account.AddSecurityStatus((float)WorldRules::LawRules().statusPirateKill);
        }
        else if (crime)
        {
            if (ev != nullptr)
            {
                ev->killedLawful = true;
                ev->killedFaction = tf;
            }
            ChargeAttack(s, tf, true);
        }
    }
    return true;
}

bool Simulation::FirePilot(ClientSession& s, SystemState& st, ClientSession& victim,
                           PlayerCombatEvents* ev)
{
    // The hit is applied by the server to the victim's own ship, from where both ships are
    // now -- never from an interpolated position (CLAUDE.md, #157).
    Ship&                         target = *victim.ship;
    const Vector2                 shipPos = s.ship->GetPosition();
    const Vector2                 at = target.GetPosition();
    const float                   dx = at.x - shipPos.x;
    const float                   dy = at.y - shipPos.y;
    const std::vector<Ships::Gun> fired = FireReady(s, std::sqrt(dx * dx + dy * dy));
    if (fired.empty())
        return false;
    const Ships::Shot shot =
        ShotAt(fired, s.ship->GetDamage(), s.ship->GetMix(), shipPos, s.ship->GetVelocity(), at,
               target.GetVelocity(), target.GetSize());
    if (ev != nullptr)
    {
        ev->shotFrom = shipPos;
        ev->shotTo = at;
        ev->quality = shot.quality;
        ev->victimSession = victim.id;
    }

    FactionId  law = Factions::Unaffiliated();
    const bool crime = IsCrime(st, s, target, law);
    target.TakeDamage(shot.damage, shot.mix);
    const bool killed = !target.IsAlive();
    // The victim's own guns nearby answer the shooter, as they would an NPC (#340).
    ProvokeGuards(st, victim, at, s.id, 0);
    if (crime)
    {
        if (ev != nullptr)
        {
            ev->hitLawful = true;
            ev->hitFaction = law;
        }
        ChargeAttack(s, law, false);
        if (killed)
        {
            ChargeAttack(s, law, true);
            if (ev != nullptr)
            {
                ev->killedLawful = true;
                ev->killedFaction = law;
            }
        }
        MarkCrime(s, killed);
        CallPolice(st, s, law);
    }
    if (killed)
    {
        // The loss itself is the one every lost ship takes (ServerRespawnPlayer, #344), on the
        // world tick: insurance, the wreck, waking at home. Said to both pilots here.
        if (ev != nullptr)
            ev->killedPilot = true;
        const std::string shooter =
            s.accountName.empty() ? std::string("another pilot") : s.accountName;
        const std::string lost =
            victim.accountName.empty() ? std::string("another pilot") : victim.accountName;
        victim.RecordEvent(Ev::Kind::UnderAttack, "Shot down by " + shooter);
        s.RecordEvent(Ev::Kind::Notice,
                      "You shot down " + lost +
                          (crime ? ": a crime against " + FactionName(law) : std::string()));
    }
    return true;
}

void Simulation::ChargeAttack(ClientSession& s, FactionId victim, bool killed)
{
    if (killed)
    {
        s.account.AddReputation(victim, -Crime::KILL_STANDING);
        s.account.AddBounty(victim, Crime::KILL_BOUNTY);
        return;
    }
    s.account.AddReputation(victim, -Crime::HIT_STANDING);
    s.account.AddBounty(victim, Crime::HIT_BOUNTY);
}

Simulation::PlayerMiningResult Simulation::StepPlayerMining(ClientSession& s, SystemState& st,
                                                            float miningBonus, float dt)
{
    PlayerMiningResult r;
    if (!s.ship || !s.ship->IsMiningOn() || s.ship->GetCargoUsed() >= s.ship->GetCargoCapacity())
        return r;

    Vector2 sp = s.ship->GetPosition();
    for (auto& e : st.entities)
    {
        // Asks what can be mined, and from how far, rather than what is an AsteroidField
        // (#34). Reading the ore itself still needs the class: how much is left is
        // per-instance state, and moving that off the class is the last step of #34, not
        // this one.
        if (!e->Has(Component::Mineable))
            continue;
        AsteroidField* field =
            e->GetKind() == EntityKind::Field ? static_cast<AsteroidField*>(e.get()) : nullptr;
        if (field != nullptr && field->HasLife())
        {
            const double lost = field->Age(time_);  // the cap's fall since the last look (#617)
            if (lost > 0.0)
                st.market.NoteDispersed(field->GetResource(), lost);
        }
        if (field == nullptr || !field->HasOre())
            continue;
        // A belt nobody told them of is not theirs to mine (#346): it is scanned for first.
        if (HiddenFrom(s, st, *e))
            continue;

        float dx = field->GetPosition().x - sp.x;
        float dy = field->GetPosition().y - sp.y;
        if (std::sqrt(dx * dx + dy * dy) > field->GetSize() + e->GetArchetype()->extractRange)
            continue;

        r.fieldId = field->GetId();

        // The ship sets the pace, the deposit how rich it is (#193), and the mining skill
        // (passed as a multiplier) speeds both up.
        // ...and the poorer the system's security, the richer the pickings (#431 L5, slice 11).
        // ...and the thinner a field with a life is, the slower it gives (#617).
        float rate = s.ship->GetStats().miningRate * e->GetArchetype()->extractRate * miningBonus *
                     (float)WorldRules::SecurityRules().Ore(st.agg.security) *
                     (float)field->Density(time_, WorldRules::FieldRules().yieldFloor);
        s.miningProgress += rate * dt;
        while (s.miningProgress >= 1.0f)
        {
            s.miningProgress -= 1.0f;
            int got = field->Extract(1);
            if (got <= 0 || !s.ship->AddCargo(field->GetResource(), got))
                break;
            r.minedUnits += got;
        }
        break;
    }
    // Mining xp into this session's account. The client sees the new total in the next
    // snapshot rather than crediting a copy of its own.
    if (r.minedUnits > 0)
        s.account.GetSkills().AddXp(SkillType::Mining, 3.0f * (float)r.minedUnits);
    return r;
}

std::string Simulation::JumpGateDestIfNear(const ClientSession& s, SystemState& st,
                                           int gateId) const
{
    if (!s.ship || gateId == 0)
        return std::string();
    for (const auto& e : st.entities)
        if (e->GetId() == gateId)
        {
            // Anything that links somewhere, at whatever distance it says it works from
            // (#34). Where it leads stays on the instance -- two gates of one kind lead
            // to different places, which is why that is not archetype data.
            if (!e->Has(Component::JumpLink))
                return std::string();
            const JumpGate* g = static_cast<const JumpGate*>(e.get());
            Vector2         sp = s.ship->GetPosition();
            float           dx = g->GetPosition().x - sp.x;
            float           dy = g->GetPosition().y - sp.y;
            if (std::sqrt(dx * dx + dy * dy) > g->GetSize() + e->GetArchetype()->jumpRange)
                return std::string();
            // An unstable mouth lets through only small ships (#342 S4), and so does a roaming
            // hole of its class (S9) -- which a pilot who has not found it cannot use at all,
            // whatever id their client names (#346).
            if (!MouthProblem(s, *e).empty() || HiddenFrom(s, st, *e))
                return std::string();
            return g->GetDestination();
        }
    return std::string();
}

double Simulation::StepPlayerLoot(ClientSession& s, SystemState& st, int derelictId)
{
    if (!s.ship || derelictId == 0)
        return 0.0;
    for (auto& e : st.entities)
        if (e->GetId() == derelictId)
        {
            // Salvageable, from the distance it declares (#34). What it pays out and
            // whether it has been taken already are per-instance.
            if (!e->Has(Component::Salvageable))
                return 0.0;
            Derelict* dr =
                e->GetKind() == EntityKind::Derelict ? static_cast<Derelict*>(e.get()) : nullptr;
            if (dr == nullptr || dr->IsLooted())
                return 0.0;
            if (HiddenFrom(s, st, *dr))
                return 0.0;  // a cache nobody has found is not there to search (#346)
            Vector2 sp = s.ship->GetPosition();
            float   dx = dr->GetPosition().x - sp.x;
            float   dy = dr->GetPosition().y - sp.y;
            if (std::sqrt(dx * dx + dy * dy) > dr->GetSize() + e->GetArchetype()->salvageRange)
                return 0.0;
            // What it holds (#343, #472): every good, as much as the hold has room for. What
            // does not fit stays for the next search, and it is searched once it is empty.
            if (dr->GetCargoAmount() > 0)
            {
                std::string took;
                const auto  goods = dr->Contents().All();  // a copy: taking changes it
                for (const auto& kv : goods)
                {
                    const int n =
                        std::min(s.ship->RoomFor(kv.first) / Goods::Volume(kv.first), kv.second);
                    if (n <= 0)
                        continue;
                    dr->Contents().Remove(kv.first, n);
                    s.ship->AddCargo(kv.first, n);
                    took += (took.empty() ? "" : ", ") + std::to_string(n) + " " +
                            ResourceName(kv.first);
                }
                if (took.empty())
                {
                    s.RecordEvent(Ev::Kind::Notice, "The hold is full: what " + dr->GetBaseName() +
                                                        " holds stays where it is");
                    return 0.0;
                }
                s.RecordEvent(Ev::Kind::Notice, "Took " + took + " from " + dr->GetBaseName());
                if (dr->GetCargoAmount() > 0)
                {
                    MarkStaticChanged(st, derelictId);
                    return 0.0;
                }
            }
            dr->SetLooted();
            // Everyone else in the system sees it searched now, not on their next visit
            // -- and nobody is offered a wreck the server will refuse (#38).
            MarkStaticChanged(st, derelictId);
            double reward = dr->GetReward();
            s.account.AddMoney(reward);
            return reward;
        }
    return 0.0;
}

// Whether the session is docked somewhere that trades, and whose it is. Every station has a
// market today, so this refuses nothing yet -- it starts refusing the moment a player builds
// a dock that is not also a market (#44), which is the point of the component being real
// (#34). `owner` is the faction whose standing prices the trade: the station's, or the faction
// that built the structure. Whose the fee is, and how much, is FeeAt's (#431 T3, #438).
static const Entity* DockedMarket(const ClientSession& s, const SystemState& st, FactionId& owner)
{
    owner = Factions::Unaffiliated();
    for (const auto& e : st.entities)
        if (e->GetId() == s.dockedStationId)
        {
            if (e->GetKind() == EntityKind::Station)
                owner = static_cast<const Station&>(*e).GetFaction();
            else if (!Outposts::FactionOf(e->GetOwner(), owner))
                owner = Factions::Unaffiliated();
            return e->Has(Component::Market) ? e.get() : nullptr;
        }
    return nullptr;
}

Simulation::PlayerSellResult Simulation::StepPlayerSell(ClientSession& s, SystemState& st,
                                                        int resourceType, int amount,
                                                        const std::string& from)
{
    PlayerSellResult r;
    FactionId        sf;
    const Entity*    at = nullptr;
    if (!s.ship || resourceType < 0 || resourceType >= Goods::Count() ||
        (at = DockedMarket(s, st, sf)) == nullptr)
        return r;
    const FeeTo feeTo = FeeAt(st, *at);
    // From the hold, or from another container here: the hangar (#472).
    Container   src;
    std::string why;
    if (!ContainerOf(s, from.empty() ? "hold" : from, src, why))
    {
        s.RecordEvent(Ev::Kind::Notice, "Selling refused: " + why);
        return r;
    }

    const ResourceType type = ResourceType::FromIndex(resourceType);
    // A division's role rights (#472 slice 5) bind a sale as they bind a move; so does a
    // delivery's parcel in the hold.
    if (!src.gives)
    {
        s.RecordEvent(Ev::Kind::Notice, "Selling refused: your role may not take from " + src.name);
        return r;
    }
    const int have = src.Spare(type);
    const int sold = amount < have ? amount : have;
    if (sold <= 0)
        return r;
    // What the units fetch at the bid, each lowering the price of the next (#343) -- the ask
    // read before the sale moves the stock, for the cap below.
    const double ask = st.market.Ask(type);
    r.gross = st.market.Sell(type, sold);
    src.goods->Remove(type, sold);
    r.sold = sold;
    if (!src.takeLog.empty())  // a corporation's division: what leaves is the corporation's to read
    {
        corps_.Touch();
        corps_.Record(s.accountName, Ev::Kind::Notice,
                      s.accountName + " took " + std::to_string(sold) + " " + ResourceName(type) +
                          " from " + src.takeLog);
    }

    // The trading skill and the station's owner's opinion raise what it pays -- never above
    // what it asked a moment ago, so a round trip at one market always loses (#343).
    const float  sellMul = SellPriceMultiplier(Factions::TierOf(s.account.GetReputation(sf)));
    const double paid = std::min(
        r.gross * s.account.GetSkills().GetBonus(SkillType::Trading) * sellMul, ask * sold);
    // Everybody pays the fee, human or agent (#348): the market's owner's (#343, #438), or the
    // holder's tax where a corporation holds the system (#431 T3).
    r.fee = paid * feeTo.rate;
    const double revenue = paid - r.fee;
    s.account.AddMoney(revenue);
    s.account.GetSkills().AddXp(SkillType::Trading, (float)(revenue * 0.05));
    s.account.AddReputation(sf, (float)(revenue * 0.002));
    r.revenue = revenue;
    PayFee(feeTo, r.fee);  // after: a pilot selling at their own market is paid it back
    return r;
}

Simulation::PlayerBuyResult Simulation::StepPlayerBuy(ClientSession& s, SystemState& st,
                                                      int resourceType, int amount,
                                                      const std::string& to)
{
    PlayerBuyResult r;
    FactionId       sf;
    if (!s.ship || amount <= 0 || resourceType < 0 || resourceType >= Goods::Count())
        return r;
    const ResourceType type = ResourceType::FromIndex(resourceType);
    const std::string  name = ResourceName(type);
    const Entity*      at = DockedMarket(s, st, sf);
    if (at == nullptr)
    {
        s.RecordEvent(Ev::Kind::Notice, "Buying " + name + " refused: no market here");
        return r;
    }
    const FeeTo feeTo = FeeAt(st, *at);
    // Into the hold, or into another container here: the hangar, which is how a pilot buys more
    // than one hold's worth (#472).
    Container   dst;
    std::string why;
    if (!ContainerOf(s, to.empty() ? "hold" : to, dst, why))
    {
        s.RecordEvent(Ev::Kind::Notice, "Buying " + name + " refused: " + why);
        return r;
    }
    if (!dst.accepts)
    {
        s.RecordEvent(Ev::Kind::Notice,
                      "Buying " + name + " refused: your role may not put into " + dst.name);
        return r;
    }
    // A station that thinks badly of a pilot charges more; one that likes them does not
    // charge less -- the spread is the market's living (#343).
    const double markup =
        1.0 / std::min(1.0f, SellPriceMultiplier(Factions::TierOf(s.account.GetReputation(sf))));
    const double fee = feeTo.rate;
    // As many as the stock, the hold and the money allow: counted down one at a time, since
    // every unit bought raises the price of the next.
    const int room = dst.goods->Room(dst.capacity, dst.ore, type);
    const int stock = (int)st.market.Stock(type);
    int       n = std::min({ amount, room / Goods::Volume(type), stock });
    while (n > 0 && st.market.QuoteBuy(type, n) * markup * (1.0 + fee) > s.account.GetMoney())
        n--;
    if (n <= 0)
    {
        const std::string no = room <= 0    ? dst.name + " is full"
                               : stock <= 0 ? std::string("the market has none")
                                            : std::string("not enough money for one");
        s.RecordEvent(Ev::Kind::Notice, "Buying " + name + " refused: " + no);
        return r;
    }
    int          bought = 0;
    const double price = st.market.Buy(type, n, bought) * markup;
    r.fee = price * fee;
    r.cost = price + r.fee;
    r.bought = bought;
    s.account.AddMoney(-r.cost);
    PayFee(feeTo, r.fee);
    dst.goods->Add(type, bought);
    s.account.GetSkills().AddXp(SkillType::Trading, (float)(price * 0.01));
    return r;
}

bool Simulation::SwitchShip(ClientSession& s, int catalogIndex)
{
    const std::vector<ShipType>& catalog = GetShipCatalog();
    if (!s.ship || ShipHull(catalogIndex) < 0 || ShipHull(catalogIndex) >= (int)catalog.size())
        return false;
    const ShipType& t = catalog[ShipHull(catalogIndex)];
    if (!s.Owns(catalogIndex))
    {
        // Not theirs; the client asking nicely does not make it so.
        s.RecordEvent(Ev::Kind::Notice, "Switch to " + t.name + " refused: not in your hangar");
        return false;
    }
    if (catalogIndex == s.currentShip)
        return true;
    // A ship is where it was left (#472): switch to it from there, docked.
    if (!s.IsDocked())
    {
        s.RecordEvent(Ev::Kind::Notice, "Switch to " + t.name + " refused: dock first");
        return false;
    }
    if (!ShipIsHere(s, catalogIndex))
    {
        s.RecordEvent(Ev::Kind::Notice, "Switch to " + t.name + " refused: it is at " +
                                            PlaceName(s.berths.at(catalogIndex).place) +
                                            ", not here");
        return false;
    }
    // The ship in that berth, as it was last fitted (#279 fitting), with its own hold; what
    // this one carries stays aboard it, where it is parked.
    ShipStats stats = t.stats;
    ShipStatsFor(s.DesignOf(catalogIndex), stats);
    ClientSession::Berth leaving;
    leaving.place = PlaceKeyHere(s);
    leaving.hold = s.ship->Hold();
    Inventory arriving;
    if (const auto it = s.berths.find(catalogIndex); it != s.berths.end())
    {
        arriving = it->second.hold;
        s.berths.erase(it);
    }
    s.berths[s.currentShip] = std::move(leaving);
    s.ship->Refit(stats);
    s.ship->Hold() = std::move(arriving);
    s.currentShip = catalogIndex;
    s.RecordEvent(Ev::Kind::Notice, "Now flying the " + t.name);
    return true;
}

bool Simulation::ShipStatsFor(const std::string& design, ShipStats& out) const
{
    const Ships::Design* d = designs_.Find(design);
    std::string          why;
    return d != nullptr && PlayerStats(*d, out, why);
}

void Simulation::FlyDesign(ClientSession& s, int hull, const std::string& design)
{
    s.shipDesigns[hull] = design;
    ShipStats stats;
    if (s.ship && hull == s.currentShip && ShipStatsFor(design, stats))
        s.ship->Refit(stats);
}

void Simulation::SaveDesigns(const std::string& path)
{
    std::set<std::string> live;
    for (const auto& [id, s] : sessions_)
    {
        for (const auto& [hull, design] : s.shipDesigns)
            live.insert(design);
        for (const auto& [name, design] : s.designLibrary)  // a saved design is kept (#279)
            live.insert(design);
    }
    // ...and what a ship held in a contract, or waiting for a pilot who is away, flies (#473).
    for (const auto& kv : contracts_)
        for (const ShipCopy& c : kv.second.giveShips)
            live.insert(c.design);
    for (const auto& kv : owners_)
        for (const ShipCopy& c : kv.second.ships)
            live.insert(c.design);
    // ...and what a corporation's patrols fly (#431 slice 12), for as long as one is set.
    for (const auto& kv : corps_.All())
        for (const auto& p : kv.second.patrols)
            if (!p.second.design.empty())
                live.insert(p.second.design);
    designs_.Prune(live);
    designs_.Save(path);
}

Save::Result Simulation::LoadDesigns(const std::string& path)
{
    return designs_.Load(path);
}

std::vector<Proto::DesignDef> Simulation::DesignDefsFor(const Proto::Snapshot& snap,
                                                        std::set<std::string>& sent) const
{
    std::vector<Proto::DesignDef> out;
    auto                          need = [&](const std::string& id)
    {
        if (!designs_.Holds(id) || !sent.insert(id).second)
            return;
        Proto::DesignDef def;
        def.design = *designs_.Find(id);
        out.push_back(std::move(def));
    };
    for (const std::string& id : snap.player.shipDesigns)
        need(id);
    for (const Proto::SavedDesign& d : snap.player.library)  // what the Fit tab prices (#279)
        need(d.design);
    for (const Proto::EntitySnapshot& e : snap.entities)
        need(e.design);
    return out;
}

void Simulation::StepPlayerAccountTick(ClientSession& s, float dt)
{
    // Piloting xp accrues in flight (not docked); the wanted level decays slowly.
    if (!s.IsDocked())
        s.account.GetSkills().AddXp(SkillType::Piloting, 4.0f * dt);
    s.account.DecayBounty(1.0 * dt);
    StepPilotLaw(s, dt);  // the criminal flag and security status (#431 slice 10)
}

bool Simulation::PayBounty(ClientSession& s, FactionId faction)
{
    const double      b = s.account.GetBounty(faction);
    const std::string who = FactionName(faction);
    if (b <= 0.0)
    {
        s.RecordEvent(Ev::Kind::Notice, "Bounty not paid: " + who + " has no bounty on you");
        return false;
    }
    if (!s.account.CanAfford(b))
    {
        s.RecordEvent(Ev::Kind::Notice, "Bounty not paid: " + who + " wants " + Credits(b) +
                                            " and you have " + Credits(s.account.GetMoney()));
        return false;
    }
    s.account.AddMoney(-b);
    s.account.SetBounty(faction, 0.0);
    s.RecordEvent(Ev::Kind::Notice, "Bounty paid to " + who + ": record cleared");
    return true;
}

bool Simulation::AtShipyard(const ClientSession& s) const
{
    const SystemState* st = SystemOf(s);
    if (st == nullptr || !s.IsDocked())
        return false;
    for (const auto& e : st->entities)
        if (e->GetId() == s.dockedStationId)
            return e->GetArchetype() != nullptr && e->GetArchetype()->Has(Component::Shipyard);
    return false;
}

bool Simulation::BuyShip(ClientSession& s, int catalogIndex)
{
    const std::vector<ShipType>& catalog = GetShipCatalog();
    // `catalogIndex` is a hull: as many of one kind as the pilot can pay for, each its own ship
    // with its own key, design, hold and policy (#572).
    if (!s.ship || catalogIndex < 0 || catalogIndex >= (int)catalog.size())
        return false;
    const ShipType& t = catalog[catalogIndex];
    if (!s.IsDocked())
    {
        s.RecordEvent(Ev::Kind::Notice, "Purchase refused: dock at a shipyard first");
        return false;
    }

    // Price multiplier by the docked station's faction reputation.
    FactionId sf = Factions::Unaffiliated();
    for (auto& e : SystemOf(s)->entities)
        if (e->GetId() == s.dockedStationId)
        {
            if (const Station* sta = e->GetKind() == EntityKind::Station
                                         ? static_cast<const Station*>(e.get())
                                         : nullptr)
                sf = sta->GetFaction();
            break;
        }
    const double price =
        t.price * ShipPriceMultiplier(Factions::TierOf(s.account.GetReputation(sf)));
    if (!s.account.CanAfford(price))
    {
        s.RecordEvent(Ev::Kind::Notice, "Purchase refused: a " + t.name + " costs " +
                                            Credits(price) + " here and you have " +
                                            Credits(s.account.GetMoney()));
        return false;
    }
    s.account.AddMoney(-price);
    const int key = s.NextKey(catalogIndex);
    s.ownedShips.push_back(key);
    s.shipDesigns[key] = t.stats.design;  // a new ship is the stock one
    // The ship flown so far stays here with what it carries; the new one has an empty hold.
    ClientSession::Berth left;
    left.place = PlaceKeyHere(s);
    left.hold = s.ship->Hold();
    s.berths[s.currentShip] = std::move(left);
    s.ship->Refit(t.stats);
    s.ship->ClearCargo();
    s.currentShip = key;
    s.RecordEvent(Ev::Kind::Notice,
                  "Bought a " + t.name + " for " + Credits(price) + "; now flying it");
    return true;
}

bool Simulation::RefitShip(ClientSession& s, const std::vector<Ships::FitLine>& fit)
{
    if (!s.ship)
        return false;
    const std::vector<ShipType>& catalog = GetShipCatalog();
    const int                    hull = s.currentShip;  // a ship's key
    if (ShipHull(hull) < 0 || ShipHull(hull) >= (int)catalog.size())
        return false;
    const std::string name = catalog[ShipHull(hull)].name;
    auto              refuse = [&](const std::string& why)
    {
        s.RecordEvent(Ev::Kind::Notice, "Refit refused: " + why);
        return false;
    };
    SystemState* st = SystemOf(s);
    if (!s.IsDocked() || st == nullptr)
        return refuse("dock at a station with a shipyard first");
    // A faction's station, or a player's finished structure grown into a shipyard (#432).
    const Entity* yard = nullptr;
    for (const auto& e : st->entities)
        if (e->GetId() == s.dockedStationId && (e->GetKind() == EntityKind::Station ||
                                                (e->GetKind() == EntityKind::Structure &&
                                                 !static_cast<const Structure&>(*e).IsBuilding())))
            yard = e.get();
    if (yard == nullptr || yard->GetArchetype() == nullptr ||
        !yard->GetArchetype()->Has(Component::Shipyard))
        return refuse("this station has no shipyard");

    const Ships::Catalogue& ships = Archetypes::ShipCatalogue();
    const Ships::Design*    stock = ships.FindDesign(catalog[ShipHull(hull)].stats.design);
    const Ships::Design*    now = designs_.Find(s.DesignOf(hull));
    if (stock == nullptr || now == nullptr)
        return false;
    Ships::Design want;
    std::string   why;
    if (!Ships::PlayerFit(ships, *stock, fit, want, why))
        return refuse(why);
    if (want.id == now->id)
        return refuse("that is the fit the " + name + " has");
    ShipStats stats;
    if (!PlayerStats(want, stats, why))
        return refuse(why);
    // Modules are goods (#472 slice 10): each one a fit adds is drawn from the hangar here,
    // then the hold, then bought at this market; each one it takes out goes to the hangar,
    // else the hold. Planned in full first, so a refit refused changes nothing.
    const Ships::ModuleMoves moves = Ships::RefitMoves(*stock, *now, want);
    Container                hangar;
    std::string              hangarWhy;
    const bool               haveHangar =
        ContainerOf(s, "hangar", hangar, hangarWhy) || ContainerOf(s, "storage", hangar, hangarWhy);
    Inventory&    hold = s.ship->Hold();
    FactionId     sellerFaction;
    const Entity* market = DockedMarket(s, *st, sellerFaction);
    struct Draw
    {
        ResourceType good;
        int          hangar = 0, hold = 0, buy = 0;
    };
    std::vector<Draw> draws;
    int               hangarFreed = 0, holdFreed = 0;
    double            cost = 0.0, fee = 0.0;
    const double      feeRate = market != nullptr ? FeeAt(*st, *market).rate : 0.0;
    const double      standing = 1.0 / std::min(1.0f, SellPriceMultiplier(Factions::TierOf(
                                                          s.account.GetReputation(sellerFaction))));
    for (const auto& [moduleId, n] : moves.take)
    {
        ResourceType g;
        if (!ModuleGood(moduleId, g))
            return refuse("there is no good for the module " + moduleId);
        Draw d;
        d.good = g;
        // From a division the pilot's role may take from (the rule MoveGoods keeps), and from
        // the hold what a delivery's parcel does not hold back.
        d.hangar = haveHangar && hangar.gives ? std::min(n, hangar.goods->Amount(g)) : 0;
        d.hold = std::min(n - d.hangar, std::max(0, hold.Amount(g) - ParcelUnits(s, g)));
        d.buy = n - d.hangar - d.hold;
        if (d.buy > 0)
        {
            const int stockHere = market != nullptr ? (int)st->market.Stock(g) : 0;
            if (market == nullptr || stockHere < d.buy)
                return refuse(std::to_string(d.buy - std::min(stockHere, d.buy)) + " more " +
                              ResourceName(g) + " needed: you have " +
                              std::to_string(d.hangar + d.hold) + " and this market has " +
                              std::to_string(stockHere));
            const double price = st->market.QuoteBuy(g, d.buy) * standing;
            cost += price * (1.0 + feeRate);
            fee += price * feeRate;
        }
        hangarFreed += d.hangar * Goods::Volume(g);
        holdFreed += d.hold * Goods::Volume(g);
        draws.push_back(d);
    }
    // Where what comes out goes: the hangar while it has room, then the hold.
    int hangarRoom = haveHangar ? hangar.capacity - hangar.goods->Used() + hangarFreed : 0;
    int holdUsed = hold.Used() - holdFreed;
    std::vector<std::pair<ResourceType, std::pair<int, int>>> returns;  // to hangar, to hold
    for (const auto& [moduleId, n] : moves.give)
    {
        ResourceType g;
        if (!ModuleGood(moduleId, g))
            continue;  // a module with no good is dismantled
        const int vol = Goods::Volume(g);
        int       toHangar =
            haveHangar && hangar.accepts ? std::min(n, std::max(0, hangarRoom) / vol) : 0;
        hangarRoom -= toHangar * vol;
        const int toHold = n - toHangar;
        holdUsed += toHold * vol;
        returns.push_back({ g, { toHangar, toHold } });
    }
    // ...and what is aboard after it has to be where the new hold lets it be: a refit may shrink
    // the ore hold, and the room it loses is not the general hold's (#572).
    Inventory after = hold;
    for (const Draw& d : draws)
        after.Remove(d.good, d.hold);
    for (const auto& r : returns)
        after.Add(r.first, r.second.second);
    if (holdUsed > stats.cargoCapacity || !after.Fits(stats.cargoCapacity, stats.oreCapacity))
        return refuse("the hold would carry " + std::to_string(holdUsed) + " and a " + name +
                      " holds " + std::to_string(stats.cargoCapacity) +
                      "; sell or store cargo first, or the modules taken out have nowhere to go");
    if (cost > 0.0 && !s.account.CanAfford(cost))
        return refuse("the modules it needs cost " + Credits(cost) + " here and you have " +
                      Credits(s.account.GetMoney()));

    std::string id = want.id;
    if (Ships::IsPlayerDesign(id))
    {
        id = designs_.File(want, s.accountName, why);
        if (id.empty())
            return refuse(why);
        designsChanged_ = true;
    }
    for (const Draw& d : draws)
    {
        if (d.hangar > 0)
        {
            hangar.goods->Remove(d.good, d.hangar);
            if (!hangar.takeLog.empty())  // a corporation's division: what leaves is logged
            {
                corps_.Touch();
                corps_.Record(s.accountName, Ev::Kind::Notice,
                              s.accountName + " took " + std::to_string(d.hangar) + " " +
                                  ResourceName(d.good) + " from " + hangar.takeLog);
            }
        }
        if (d.hold > 0)
            hold.Remove(d.good, d.hold);
        if (d.buy > 0)
        {
            int bought = 0;  // bought and fitted in one go: they never sit in the hold
            st->market.Buy(d.good, d.buy, bought);
        }
    }
    for (const auto& [g, to] : returns)
    {
        if (to.first > 0)
            hangar.goods->Add(g, to.first);
        if (to.second > 0)
            hold.Add(g, to.second);
    }
    if (cost > 0.0)
    {
        s.account.AddMoney(-cost);
        PayFee(FeeAt(*st, *market), fee);
    }
    FlyDesign(s, hull, id);
    std::string took;
    for (const auto& [g, to] : returns)
        took += (took.empty() ? "" : ", ") + std::to_string(to.first + to.second) + " " +
                ResourceName(g);
    s.RecordEvent(Ev::Kind::Notice,
                  "Refitted the " + name + (cost > 0.0 ? " for " + Credits(cost) : std::string()) +
                      (took.empty() ? std::string() : "; " + took + " taken out"));
    return true;
}

bool Simulation::SaveDesign(ClientSession& s, const std::string& name,
                            const std::vector<Ships::FitLine>& fit)
{
    auto refuse = [&](const std::string& why)
    {
        s.RecordEvent(Ev::Kind::Notice, "Design not saved: " + why);
        return false;
    };
    const std::vector<ShipType>& catalog = GetShipCatalog();
    const int                    hull = ShipHull(s.currentShip);
    if (!s.ship || hull < 0 || hull >= (int)catalog.size())
        return false;
    std::string why;
    if (!Ships::ValidDesignName(name, why))
        return refuse(why);
    const bool replaces = s.designLibrary.count(name) != 0;
    if (!replaces && (int)s.designLibrary.size() >= Ships::LIBRARY_MAX)
        return refuse("the library holds " + std::to_string(Ships::LIBRARY_MAX) +
                      " designs; delete one first");
    const Ships::Catalogue& ships = Archetypes::ShipCatalogue();
    const Ships::Design*    stock = ships.FindDesign(catalog[hull].stats.design);
    if (stock == nullptr)
        return false;
    // The same rules as a refit: a design that could not be flown is not one to keep.
    Ships::Design want;
    if (!Ships::PlayerFit(ships, *stock, fit, want, why))
        return refuse(why);
    std::string id = want.id;
    if (Ships::IsPlayerDesign(id))
    {
        id = designs_.File(want, s.accountName, why);
        if (id.empty())
            return refuse(why);
        designsChanged_ = true;
    }
    s.designLibrary[name] = id;
    s.RecordEvent(Ev::Kind::Notice, (replaces ? "Saved over design '" : "Saved design '") + name +
                                        "' for the " + catalog[hull].name);
    return true;
}

// A livery id is a short lower-case word. Which ones are the palette is the client's
// materials.json (`palette`), which the server does not read: it keeps a well-formed id, and
// one nobody knows is drawn as the default livery. Art only, so nothing hangs on it (#117).
static bool ValidLiveryId(const std::string& id)
{
    if (id.empty() || id.size() > 24)
        return false;
    for (char c : id)
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_'))
            return false;
    return true;
}

// A livery spec (#552): a palette id, plus a pilot's paint after a '/'. The paint is snapped
// into the rules of core/Paint.h and written back in its one canonical form, so what is kept
// and sent is always what the rules allow. False: the spec is not well formed; `palette` is
// then its palette part when that is sound, else empty.
static bool CanonicalLivery(const std::string& spec, std::string& out, std::string& palette)
{
    palette.clear();
    out.clear();
    if (spec.size() > 48)
        return false;
    bool         painted = false;
    Paint::Paint paint;
    std::string  id;
    const bool   parsed = Paint::Split(spec, id, painted, paint);
    if (ValidLiveryId(id))
        palette = id;
    if (!parsed || palette.empty())
        return false;
    out = painted ? Paint::Format(id, Paint::Snap(paint)) : id;
    return true;
}

bool Simulation::SetLivery(ClientSession& s, const std::string& id)
{
    if (id.empty() || id == "default")
    {
        s.livery.clear();
        return true;
    }
    std::string canonical, palette;
    if (!CanonicalLivery(id, canonical, palette))
    {
        s.RecordEvent(Ev::Kind::Notice, "Unknown livery '" + Chat::Sanitize(id, 48) + "'");
        return false;
    }
    s.livery = canonical;
    return true;
}

bool Simulation::ApplyDesign(ClientSession& s, const std::string& name)
{
    auto refuse = [&](const std::string& why)
    {
        s.RecordEvent(Ev::Kind::Notice, "Refit refused: " + why);
        return false;
    };
    const auto it = s.designLibrary.find(name);
    if (it == s.designLibrary.end())
        return refuse("there is no design called '" + name + "' in your library");
    const Ships::Design* d = designs_.Find(it->second);
    if (d == nullptr)
        return refuse("design '" + name + "' is no longer on file");
    const int                    hull = HullOf(it->second);
    const std::vector<ShipType>& catalog = GetShipCatalog();
    if (hull < 0 || hull >= (int)catalog.size())
        return refuse("design '" + name + "' is for no hull in the hangar");
    if (hull != ShipHull(s.currentShip))
        return refuse("design '" + name + "' is for the " + catalog[hull].name +
                      "; switch to one first");
    // Its fit, as a player would send it: one price and one set of rules for both (#109).
    return RefitShip(s, Ships::PlayerLines(*d));
}

bool Simulation::RenameDesign(ClientSession& s, const std::string& from, const std::string& to)
{
    auto refuse = [&](const std::string& why)
    {
        s.RecordEvent(Ev::Kind::Notice, "Design not renamed: " + why);
        return false;
    };
    const auto it = s.designLibrary.find(from);
    if (it == s.designLibrary.end())
        return refuse("there is no design called '" + from + "' in your library");
    std::string why;
    if (!Ships::ValidDesignName(to, why))
        return refuse(why);
    if (to == from)
        return true;
    if (s.designLibrary.count(to) != 0)
        return refuse("you already have a design called '" + to + "'");
    const std::string id = it->second;
    s.designLibrary.erase(it);
    s.designLibrary[to] = id;
    s.RecordEvent(Ev::Kind::Notice, "Renamed design '" + from + "' to '" + to + "'");
    return true;
}

bool Simulation::DeleteDesign(ClientSession& s, const std::string& name)
{
    if (s.designLibrary.erase(name) == 0)
    {
        s.RecordEvent(Ev::Kind::Notice, "Design not deleted: there is no design called '" + name +
                                            "' in your library");
        return false;
    }
    s.RecordEvent(Ev::Kind::Notice, "Deleted design '" + name + "'");
    return true;
}

bool Simulation::AccountHostileToFaction(const ClientSession& s, FactionId f) const
{
    if (f == Factions::Pirates())
        return true;
    if (s.account.IsWanted(f))
        return true;
    RepTier t = Factions::TierOf(s.account.GetReputation(f));
    return t == RepTier::Hostile || t == RepTier::Hated;
}

std::vector<Mission> Simulation::StationWork(SystemState& st, int stationId)
{
    BoardGiver            giver;
    std::vector<Station*> all;
    for (auto& e : st.entities)
        if (Station* sta =
                e->GetKind() == EntityKind::Station ? static_cast<Station*>(e.get()) : nullptr)
            all.push_back(sta);
    if (!BoardGiverOf(st, stationId, giver))
        return {};

    const WorldRules::Jobs&    r = WorldRules::JobRules();
    std::vector<StationOffer>& board = stationOffers_[stationId];
    // What has run out comes off; what is left keeps its number. Then the board is topped up,
    // so a station always has work while it stays the same work for a while.
    board.erase(std::remove_if(board.begin(), board.end(),
                               [&](const StationOffer& o) { return o.until <= time_; }),
                board.end());
    while ((int)board.size() < r.stationOffers)
    {
        StationOffer o;
        o.m = MissionSystem::MakeOffer(giver.id, giver.faction, giver.role, all);
        // An ore job is only worth posting while the market is short of that ore: the draw is
        // repeated, a few times, for work the station would actually post.
        for (int tries = 0; tries < 8 && o.m.type == MissionType::Mining &&
                            OreJobFor(st, o.m.resource, o.m.targetCount).reward <= 0.0;
             tries++)
            o.m = MissionSystem::MakeOffer(giver.id, giver.faction, giver.role, all);
        o.m.offerId = nextOfferId_++;
        if (nextOfferId_ >= Offers::CONTRACT_BASE)
            nextOfferId_ = 1;
        o.until = time_ + r.offerLife;
        board.push_back(std::move(o));
    }
    std::vector<Mission> out;
    for (const StationOffer& o : board)
        out.push_back(o.m);
    return out;
}

void Simulation::GenerateDockOffers(ClientSession& s)
{
    SystemState* st = SystemOf(s);
    if (st == nullptr)
        return;
    BoardGiver giver;
    if (!BoardGiverOf(*st, s.dockedStationId, giver))
        return;

    // Reward multiplier by the board faction's reputation.
    const float repMul =
        MissionRewardMultiplier(Factions::TierOf(s.account.GetReputation(giver.faction)));
    // The work the faction's plans want done goes first (#345): it is what the world around
    // the station is actually doing.
    std::vector<Mission> board = JobsPostedAt(s, giver.id);
    // A station's own work pays the better the lower the security here (#431 L5, slice 11).
    const double risk = WorldRules::SecurityRules().Pay(st->agg.security);
    for (Mission m : StationWork(*st, giver.id))
    {
        m.rewardMoney *= risk * repMul;
        m.rewardRep *= repMul;
        if (m.type == MissionType::Mining)
        {
            // An ore job is "bring it here": posted only while this market is short of the
            // ore, and paid what the ore costs to source nearby plus the hauling, never more
            // than buying it here costs. The market moves, so the board is priced each time
            // it is drawn and a taken job keeps the price it was taken at.
            const OreJob job = OreJobFor(*st, m.resource, m.targetCount);
            if (job.reward <= 0.0)
                continue;
            m.marketValue = st->market.QuoteSell(m.resource, m.targetCount);
            m.rewardMoney = job.reward;
        }
        if (m.type == MissionType::Delivery)
            ParcelFor(*st, m);  // what the pilot will carry, shown on the card
        board.push_back(m);
    }
    s.missions.SetOffers(std::move(board));
}

void Simulation::ParcelFor(const SystemState& st, Mission& m) const
{
    // The good the market is furthest below its target stock in: the one a delivery helps.
    ResourceType best;
    double       gap = -1.0;
    for (int i = 0; i < Goods::Count(); i++)
    {
        const ResourceType g = ResourceType::FromIndex(i);
        const double       short_ = st.market.Target(g) - st.market.Stock(g);
        if (short_ > gap)
        {
            gap = short_;
            best = g;
        }
    }
    m.resource = best;
    m.targetCount = std::max(4, std::min(20, (int)gap));
    std::string to = "its destination";
    for (const auto& e : st.entities)
        if (e->GetId() == m.destStationId)
            to = e->GetName();
    m.description = "Carry " + std::to_string(m.targetCount) + " " + ResourceName(m.resource) +
                    " to " + to + " (loaded into your hold when you take it)";
}

int Simulation::ParcelUnits(const ClientSession& s, ResourceType good) const
{
    int n = 0;
    for (const Mission& m : s.missions.Active())
        if (m.type == MissionType::Delivery && m.resource == good && m.targetCount > 0)
            n += m.targetCount;
    return n;
}

void Simulation::FailLostParcels(ClientSession& s)
{
    std::vector<Mission>& active = s.missions.Active();
    for (size_t i = 0; i < active.size();)
    {
        const Mission& m = active[i];
        if (m.type == MissionType::Delivery && m.targetCount > 0 &&
            (!s.ship || s.ship->GetCargoAmount(m.resource) < ParcelUnits(s, m.resource)))
        {
            s.RecordEvent(Ev::Kind::Notice, "Delivery failed, nothing paid -- " + m.title +
                                                ": the " + std::to_string(m.targetCount) + " " +
                                                ResourceName(m.resource) +
                                                " it carried are no longer in your hold");
            active.erase(active.begin() + (long)i);
            continue;
        }
        i++;
    }
}

bool Simulation::MissionCompletableNow(const ClientSession& s, const Mission& m) const
{
    if (IsPlanJob(m.type))
        return PlanJobReadyNow(s, m);  // anywhere: the faction pays by wire (#345)
    if (s.dockedStationId == 0 || !s.ship)
        return false;
    switch (m.type)
    {
        case MissionType::Bounty:
            return m.giverStationId == s.dockedStationId && m.progress >= m.targetCount;
        case MissionType::Mining:
            return m.giverStationId == s.dockedStationId &&
                   s.ship->GetCargoAmount(m.resource) >= m.targetCount;
        case MissionType::Delivery:
            return m.destStationId == s.dockedStationId && m.targetCount > 0 &&
                   s.ship->GetCargoAmount(m.resource) >= m.targetCount;
        case MissionType::Contract: return ContractReadyNow(s, m);
        case MissionType::Supply:
        case MissionType::Escort:
        case MissionType::Siege:
        case MissionType::Besiege:
        case MissionType::Survey:
        case MissionType::Raid: break;  // a plan's, above
    }
    return false;
}

bool Simulation::AcceptMission(ClientSession& s, int offerId)
{
    const std::vector<Mission>& offers = s.missions.Offers();
    int                         offerIndex = -1;
    for (size_t i = 0; i < offers.size(); i++)
        if (offers[i].offerId == offerId && offerId != 0)
            offerIndex = (int)i;
    // A station's own work is the station's (#425): taken by somebody else, or run out, since
    // this pilot's board was drawn. Either way the pilot is shown the board as it is now.
    if (offerIndex >= 0 && Offers::IsStationWork(offerId))
    {
        SystemState* st = SystemOf(s);
        bool         there = false;
        if (st != nullptr && s.IsDocked())
            for (const Mission& m : StationWork(*st, s.dockedStationId))
                there = there || m.offerId == offerId;
        if (!there)
            offerIndex = -1;
    }
    if (offerIndex < 0)
    {
        s.RecordEvent(Ev::Kind::Notice, "Mission not taken: offer " + std::to_string(offerId) +
                                            " is no longer on the board -- taken, or its time "
                                            "is up");
        if (s.IsDocked())
            GenerateDockOffers(s);
        return false;
    }
    // A plan's job is the plan's (#345): over when it is, even for a board drawn before.
    if (IsPlanJob(offers[offerIndex].type) &&
        director_.Plans().All().count(offers[offerIndex].planId) == 0)
    {
        s.RecordEvent(Ev::Kind::Notice, "Mission not taken: offer " + std::to_string(offerId) +
                                            " is over -- what it was for is done");
        if (s.IsDocked())
            GenerateDockOffers(s);
        return false;
    }
    const std::string what = offers[offerIndex].title + ": " + offers[offerIndex].description;
    if ((int)s.missions.Active().size() >= MissionSystem::MAX_ACTIVE)
    {
        s.RecordEvent(Ev::Kind::Notice, "Mission not taken: already carrying " +
                                            std::to_string(MissionSystem::MAX_ACTIVE) +
                                            " missions, the most one pilot may; hand one in first");
        return false;
    }
    // A market's contract is one pilot's (#343): off every board once taken.
    // A delivery's parcel is loaded into the hold: refused when there is no room for it.
    const Mission& want = offers[offerIndex];
    if (want.type == MissionType::Delivery && want.targetCount > 0)
    {
        if (!s.ship ||
            s.ship->RoomFor(want.resource) / Goods::Volume(want.resource) < want.targetCount)
        {
            s.RecordEvent(Ev::Kind::Notice, "Mission not taken: the hold has no room for the " +
                                                std::to_string(want.targetCount) + " " +
                                                ResourceName(want.resource) + " it carries");
            return false;
        }
    }
    // An ore job is still wanted: a board drawn when the market was short may be stale. It is
    // paid the lower of the price it showed and the price now.
    double freshReward = -1.0;
    if (want.type == MissionType::Mining)
    {
        const SystemState* here = SystemOf(s);
        const OreJob       job =
            here != nullptr ? OreJobFor(*here, want.resource, want.targetCount) : OreJob{};
        if (job.reward <= 0.0)
        {
            s.RecordEvent(Ev::Kind::Notice,
                          "Mission not taken: the station no longer needs that ore brought");
            return false;
        }
        freshReward = job.reward;
    }
    // A market's contract is taken only once the mission is, and given back if it is not.
    const bool contract = want.type == MissionType::Contract;
    const int  contractId = want.contractId;
    if (contract && !TakeContract(s, want))
        return false;
    const int     station = s.dockedStationId;
    const Mission taken = offers[offerIndex];  // Accept moves it off the board
    if (!s.missions.Accept(offerIndex))
    {
        if (contract)
        {
            const auto it = contracts_.find(contractId);
            if (it != contracts_.end())
                it->second.taken = false;
        }
        return false;
    }
    if (freshReward >= 0.0)
        s.missions.Active().back().rewardMoney =
            std::min(s.missions.Active().back().rewardMoney, freshReward);
    if (taken.type == MissionType::Delivery && taken.targetCount > 0)
        s.ship->AddCargo(taken.resource, taken.targetCount);  // the parcel, in the hold
    if (taken.type == MissionType::Survey)
    {
        // Its time starts now, and the faction's own survey waits for it (#345).
        s.missions.Active().back().deadline = time_ + WorldRules::JobRules().surveyWindow;
        SurveyTaken(s.missions.Active().back());
    }
    if (IsPlanJob(taken.type))
        JobNews(s, taken, false);
    s.RecordEvent(Ev::Kind::Notice, "Mission taken -- " + what);
    // ...and so is a station's own work (#425): off its board for everyone docked there, whose
    // boards are shown again without it. Theirs keep every other number.
    if (Offers::IsStationWork(offerId))
    {
        auto& board = stationOffers_[station];
        board.erase(std::remove_if(board.begin(), board.end(),
                                   [&](const StationOffer& o) { return o.m.offerId == offerId; }),
                    board.end());
        for (auto& kv : sessions_)
            if (kv.second.dockedStationId == station && kv.second.systemId == s.systemId)
                GenerateDockOffers(kv.second);
    }
    return true;
}

bool Simulation::CompleteMission(ClientSession& s, int activeIndex)
{
    std::vector<Mission>& active = s.missions.Active();
    if (activeIndex < 0 || activeIndex >= (int)active.size())
    {
        s.RecordEvent(Ev::Kind::Notice, "Hand-in refused: no such active mission");
        return false;
    }
    if (IsPlanJob(active[activeIndex].type))
        return CompleteJob(s, activeIndex);
    if (active[activeIndex].type == MissionType::Contract)
        return CompleteContract(s, activeIndex);
    // A delivery whose parcel is gone has failed: nothing is paid.
    if (active[activeIndex].type == MissionType::Delivery &&
        active[activeIndex].destStationId == s.dockedStationId)
    {
        const size_t before = active.size();
        FailLostParcels(s);
        if (active.size() != before)
            return false;
    }
    const Mission&    m = active[activeIndex];
    const std::string what = m.title + ": " + m.description;
    if (!MissionCompletableNow(s, m))
    {
        s.RecordEvent(Ev::Kind::Notice,
                      "Hand-in refused -- " + what + " is not done, or is not handed in here");
        return false;
    }

    if ((m.type == MissionType::Mining || m.type == MissionType::Delivery) && s.ship)
        s.ship->RemoveCargo(m.resource, m.targetCount);
    const double reward = m.rewardMoney;
    s.account.AddMoney(m.rewardMoney);
    s.account.AddReputation(m.faction, m.rewardRep);
    active.erase(active.begin() + activeIndex);  // m dangles from here on
    s.RecordEvent(Ev::Kind::Notice, "Mission complete -- " + what + ", paid " + Credits(reward));
    return true;
}

int Simulation::StepPlayerDock(ClientSession& s, SystemState& st)
{
    if (!s.ship || s.ship->IsWarping())
        return 0;

    Vector2 pp = s.ship->GetPosition();
    // Asks what is dockable rather than what is a Station (#34): a player's outpost (#433)
    // joins this pass by declaring the component. A dock that refuses this pilot is passed
    // over for another in reach, and said only when none takes them.
    std::string refused;
    for (auto& e : st.entities)
    {
        if (!e->Has(Component::Dockable))
            continue;
        float dx = e->GetPosition().x - pp.x;
        float dy = e->GetPosition().y - pp.y;
        if (std::sqrt(dx * dx + dy * dy) > e->GetSize() + e->GetArchetype()->dockRange)
            continue;
        const std::string why = DockRefusal(s, *e);
        if (!why.empty())
        {
            if (refused.empty())
                refused = why;
            continue;
        }
        s.ship->DisengageAutopilot();
        s.ship->ReleaseHold();
        s.ship->Stop();
        s.dockedStationId = e->GetId();
        // Berthed on the side it came in from, and from now on carried there (#298).
        s.dockBearing = Sim::DockBearing(e->GetPosition(), pp);
        s.ship->Teleport(Sim::DockBerth(e->GetPosition(), e->GetSize(), s.dockBearing));
        s.RecordEvent(Ev::Kind::Docked, "Docked at " + e->GetName());
        // A shipyard is where a hull is issued, so it is where a pilot wakes when their ship
        // is lost (#344): the last one they docked at. A station's: a player's shipyard
        // (#432) refits, but issues no hull to wake in.
        if (e->GetKind() == EntityKind::Station && e->GetArchetype() != nullptr &&
            e->GetArchetype()->Has(Component::Shipyard) && s.homeStationId != e->GetId())
        {
            s.homeStationId = e->GetId();
            s.RecordEvent(Ev::Kind::Notice, e->GetName() +
                                                " is your home now: if your ship is lost, you "
                                                "wake here");
        }
        s.Mods().Refill();      // the capacitor fills at a berth (#619 slice 4)
        FailLostParcels(s);     // a parcel left behind is a failed delivery
        GenerateDockOffers(s);  // fresh station mission board (M4f-2)
        SettleHangar(s);        // rent owed here, paid if it can be (#472)
        return s.dockedStationId;
    }
    if (!refused.empty())
        s.RecordEvent(Ev::Kind::Notice, "Docking denied: " + refused);
    return 0;
}

std::string Simulation::DockRefusal(const ClientSession& s, const Entity& e) const
{
    // Reputation admittance (M4f-4): at the Hated tier a faction's dock refuses -- a station's,
    // or a structure a faction built; Hostile still admits. Reputation is authoritative here
    // (s.account), and the player is told via the snapshot.
    FactionId  f = Factions::Unaffiliated();
    const bool faction = e.GetKind() == EntityKind::Station
                             ? (f = static_cast<const Station&>(e).GetFaction(), true)
                             : Outposts::FactionOf(e.GetOwner(), f);
    // A structure without a market (#433) is a private dock: its owner's, and the owner's
    // corporation's (#347). A faction's outpost takes no pilot at all; only a market is open.
    const std::string& owner = e.GetOwner();
    if (e.GetKind() == EntityKind::Structure && !owner.empty() && !e.Has(Component::Market))
    {
        // The rule the client's Dock action reads too (#438).
        if (!faction && static_cast<const Structure&>(e).DocksPilot(
                            s.accountName, corps_.SameCorp(owner, s.accountName)))
            return std::string();
        return e.GetName() +
               (faction ? " is " + FactionName(f) + "'s" : " is " + OwnerName(owner) + "'s") +
               ", and docks only its owner's ships";
    }
    // In a system a corporation holds, its own structures dock whom it says (#431 T3): its
    // members, its members and each structure's allow-list, or anyone.
    const SystemState* st = SystemOf(s);
    if (e.GetKind() == EntityKind::Structure && !faction && !owner.empty() && st != nullptr &&
        !st->agg.holderCorp.empty() && corps_.IdOf(owner) == st->agg.holderCorp)
    {
        const Corps::Corp* c = corps_.Find(st->agg.holderCorp);
        const bool         member = corps_.SameCorp(owner, s.accountName);
        const bool ally = static_cast<const Structure&>(e).GetDefence().Allows(s.accountName);
        if (c != nullptr && !member && c->docking != Corps::Docking::All &&
            !(c->docking == Corps::Docking::Allies && !s.accountName.empty() && ally))
            return e.GetName() + " docks only " +
                   (c->docking == Corps::Docking::Own ? "members of " : "members and friends of ") +
                   c->name + " [" + c->ticker + "]";
    }
    if (faction && Factions::TierOf(s.account.GetReputation(f)) == RepTier::Hated)
        return "hostile reputation";
    // A lawful faction's dock refuses a flagged criminal (#431 L4) until the flag lapses.
    if (faction && Factions::IsLawful(f) && s.account.IsCriminal())
        return "you are flagged a criminal for another " +
               std::to_string((int)std::ceil(s.account.CriminalLeft() / 60.0)) + " min";
    return std::string();
}

void Simulation::StepPlayerUndock(ClientSession& s)
{
    if (s.dockedStationId == 0)
        return;
    // Out at the berth beside where the station is now, at rest -- not wherever the ship
    // was when it docked, which an orbiting station left long ago (#298).
    if (s.ship)
        if (const SystemState* st = SystemOf(s))
            for (const auto& e : st->entities)
                if (e->GetId() == s.dockedStationId)
                {
                    s.ship->Teleport(Sim::DockBerth(e->GetPosition(), e->GetSize(), s.dockBearing));
                    break;
                }
    s.RecordEvent(Ev::Kind::Undocked, "Undocked");
    if (s.trade.with != 0)
        CancelTrade(s, s.accountName + " undocked");  // a trade is between two docked pilots
    s.dockedStationId = 0;
}

void Simulation::StepPlayerAttachment(ClientSession& s, float dt)
{
    if (!s.ship || dt <= 0.0f)
        return;
    const SystemState* st = SystemOf(s);
    if (st == nullptr)
        return;

    if (s.IsDocked())
    {
        for (const auto& e : st->entities)
            if (e->GetId() == s.dockedStationId)
            {
                const Vector2 berth = Sim::DockBerth(e->GetPosition(), e->GetSize(), s.dockBearing);
                const Vector2 was = s.ship->GetPosition();
                s.ship->Carry(berth, { (berth.x - was.x) / dt, (berth.y - was.y) / dt });
                break;
            }
        return;
    }

    // Measured here, once a world tick, rather than in the player step: commands come in
    // bursts, and two steps inside one tick would see the target standing still.
    const int     id = s.ship->GetHoldMode() != HoldMode::None ? s.ship->GetHoldTargetId() : 0;
    const Entity* target = nullptr;
    if (id != 0)
        for (const auto& e : st->entities)
            if (e->GetId() == id)
            {
                target = e.get();
                break;
            }
    // ...or another pilot's ship in this system (#431 slice 10).
    if (target == nullptr && id != 0)
        if (const ClientSession* p = PilotOf(id))
            if (p != &s && p->systemId == s.systemId && !p->IsDocked())
                target = p->ship.get();
    if (target == nullptr)
    {
        s.holdTrackId = 0;
        s.holdTrackVel = { 0.0f, 0.0f };
        return;
    }
    const Vector2 now = target->GetPosition();
    if (s.holdTrackId == id)
        s.holdTrackVel = { (now.x - s.holdTrackPos.x) / dt, (now.y - s.holdTrackPos.y) / dt };
    else
        s.holdTrackVel = { 0.0f, 0.0f };  // first sight: one tick before it can be measured
    s.holdTrackId = id;
    s.holdTrackPos = now;
}

void Simulation::ServerEnterSystem(ClientSession& s, const std::string& destId, std::string fromId)
{
    // fromId is taken by value: every caller passes s.systemId, which the next line
    // overwrites. Held by reference it read as the destination, no gate there leads to
    // itself, and every jump ended beside a station or in open space instead (#310).
    if (!HasSystem(destId))
        return;
    s.systemId = destId;
    if (!s.ship)
        return;

    // A cold system's bodies were placed at its last coarse pass; where the ship arrives
    // is reckoned from where they are now. Its ships are made once the arrival is known, so
    // none is dropped on top of the player (#295).
    SystemState& dest = systems_[destId];
    if (!IsHot(dest))
        Orbits::Place(dest.entities, time_);
    float heading = s.ship->GetHeading();
    s.ship->Teleport(ArrivalFrom(destId, fromId, &s, &heading));
    s.ship->SetHeading(heading);
    s.ship->DisengageAutopilot();
    s.ship->CancelWarp();
    s.dockedStationId = 0;     // the jump releases the docking
    s.missions.ClearOffers();  // clear the board of the station we left; active missions
                               // survive the jump (they address stations by id) — otherwise
                               // Bounty/Delivery into another system would be uncompletable
    Warm(dest);

    // On the pilot's own charts from now on (#431 K1) -- and their corporation's -- but on
    // nobody else's: it becomes public only when a faction charts it.
    Learn(s, destId);
    // The first ship into a system beyond the wormhole (#143): that it was reached at all
    // is news, and its discoverer may name it (#145). Only where no faction came first: a
    // system on the public charts was reached by somebody (#431 K3). It is first contact
    // (K4): where people live, their name for it is known from now on, and theirs stands.
    SystemAggregate& agg = dest.agg;
    if (!agg.publicChart && agg.discoverer.empty())
    {
        agg.discoverer = s.ship ? s.ship->GetPilotName() : std::string();
        chartsChanged_ = true;  // world state: written at once
        const std::string designation = SystemName(destId);
        const std::string native = agg.givenName.empty() ? NativeNameOf(destId) : std::string();
        if (!native.empty())
            CallSystem(dest, native);
        const std::string people =
            native.empty() ? std::string() : ": its people call it " + native;
        PushEvent("First ship into " + designation + people);
        s.RecordEvent(Ev::Kind::Notice, "First ship ever into " + designation + people);
        // Where nobody's people had a name for it, its finder may give it one -- and nobody
        // found where to do that in the 0.1 playtest (#513).
        if (native.empty() && agg.givenName.empty())
            s.RecordEvent(Ev::Kind::Notice,
                          "You discovered " + designation +
                              " -- you may name it (map \u2192 star \u2192 Name this system)");
    }
}

Vector2 Simulation::ArrivalFrom(const std::string& destId, const std::string& fromId,
                                const ClientSession* who, float* heading) const
{
    // Beside the gate that leads back to where the ship came from -- the wormhole, for the
    // link between home and the region, is such a gate too -- on the side towards the middle
    // of the system, clear of the gate, and facing away from it. Gates do not move, so the
    // position is the one in the layout every client has.
    const SystemState* sys = SystemById(destId);
    if (sys != nullptr && !fromId.empty())
        for (const auto& e : sys->entities)
            if (e->GetKind() == EntityKind::Gate &&
                static_cast<const JumpGate&>(*e).GetDestination() == fromId)
            {
                const Vector2 gp = e->GetPosition();
                const float   d = std::sqrt(gp.x * gp.x + gp.y * gp.y);
                // Towards the centre; a gate at the very centre is left along +y.
                const Vector2 dir =
                    d > 1.0f ? Vector2{ -gp.x / d, -gp.y / d } : Vector2{ 0.0f, 1.0f };
                const float off = e->GetSize() + ARRIVAL_CLEARANCE;
                if (heading != nullptr)
                    *heading = std::atan2(dir.y, dir.x);
                return { gp.x + dir.x * off, gp.y + dir.y * off };
            }
    return SafeArrival(destId, who);
}

Vector2 Simulation::SafeArrival(const std::string& systemId, const ClientSession* who) const
{
    const SystemState* sys = SystemById(systemId);
    // A station whose owner counts this player an enemy refuses them and, if it is armed,
    // shoots (#193): arriving beside it is respawning into fire (#224).
    auto takesUs = [&](const Entity& e)
    {
        return who == nullptr ||
               !AccountHostileToFaction(*who, static_cast<const Station&>(e).GetFaction());
    };
    if (sys != nullptr)
        for (const auto& e : sys->entities)
            if (e->GetKind() == EntityKind::Station && takesUs(*e))
            {
                const Archetype* a = e->GetArchetype();
                const float      reach = a != nullptr ? a->dockRange : 0.0f;
                const Vector2    p = e->GetPosition();
                return { p.x, p.y + e->GetSize() + reach * 0.5f };
            }
    // No station -- a system beyond the wormhole has none (#140): clear of the star, which
    // is a hundred and fifty thousand units across, not a fixed distance that is inside it.
    float clear = World::SYSTEM_RADIUS * 0.1f;
    if (sys != nullptr)
        for (const auto& e : sys->entities)
            if (e->GetKind() == EntityKind::Star)
            {
                // A binary's stars stand either side of the middle (#142): clear of the
                // furthest edge of any of them.
                const Vector2 s = e->GetPosition();
                clear = std::max(clear, sqrtf(s.x * s.x + s.y * s.y) + e->GetSize() + 60000.0f);
            }
    // And out of reach of every gun that would fire: the first of eight bearings at that
    // distance that no hostile defensive station, or armed faction outpost (#39), covers.
    auto armedAgainstUs = [&](const Entity& e)
    {
        if (e.GetKind() == EntityKind::Station)
            return !takesUs(e);
        FactionId f;
        return e.GetKind() == EntityKind::Structure && who != nullptr &&
               !static_cast<const Structure&>(e).IsBuilding() &&
               Outposts::FactionOf(e.GetOwner(), f) && AccountHostileToFaction(*who, f);
    };
    auto underFire = [&](Vector2 at)
    {
        if (sys == nullptr)
            return false;
        for (const auto& e : sys->entities)
            if (e->Has(Component::Defensive) && armedAgainstUs(*e))
            {
                const Archetype* a = e->GetArchetype();
                const float      reach = e->GetSize() + (a != nullptr ? a->weaponRange : 0.0f);
                if (Vector2Distance(at, e->GetPosition()) < reach + 20000.0f)
                    return true;
            }
        return false;
    };
    static const Vector2 BEARINGS[] = { { 0.0f, 1.0f },       { 1.0f, 0.0f },
                                        { 0.0f, -1.0f },      { -1.0f, 0.0f },
                                        { 0.707f, 0.707f },   { 0.707f, -0.707f },
                                        { -0.707f, -0.707f }, { -0.707f, 0.707f } };
    for (const Vector2& b : BEARINGS)
    {
        const Vector2 at = { b.x * clear, b.y * clear };
        if (!underFire(at))
            return at;
    }
    return { 0.0f, clear };
}

bool Simulation::SaveAccount(const ClientSession& s, const std::string& path)
{
    using nlohmann::json;
    json j;
    j["version"] = Save::ACCOUNT_VERSION;
    // The world it was saved in (#392), so another world does not read its place as one of
    // its own. A field an older build ignores, so no version bump (#20).
    if (!worldId_.empty())
        j["world"] = worldId_;
    j["money"] = s.account.GetMoney();

    // By faction id (#355): an index is this process's registry order, which a later one --
    // with a region's natives added -- does not share.
    json rep = json::object(), bounty = json::object();
    for (FactionId f : Factions::All())
    {
        rep[Factions::Id(f)] = s.account.GetReputation(f);
        bounty[Factions::Id(f)] = s.account.GetBounty(f);
    }
    j["reputation"] = rep;
    j["bounty"] = bounty;
    // Under the law (#431 slice 10): fields an older build ignores, so no version bump (#20).
    // The flag is what is left of it: it runs down only while the pilot is in the world.
    j["securityStatus"] = s.account.GetSecurityStatus();
    if (s.account.IsCriminal())
        j["criminalLeft"] = s.account.CriminalLeft();
    // The safety level (#651); an account without one is green, so nothing to bump.
    j["safety"] = (int)s.account.GetSafety();

    const Skills& sk = s.account.GetSkills();
    j["skills"] = { { "piloting", sk.GetXp(SkillType::Piloting) },
                    { "mining", sk.GetXp(SkillType::Mining) },
                    { "trading", sk.GetXp(SkillType::Trading) } };

    // Where the player was and what they were carrying (#49). Until sessions existed the
    // one player never went away, so losing this on disconnect was invisible; with a
    // session per connection it is the first thing a returning player notices.
    if (s.ship)
    {
        j["place"] = { { "system", s.systemId },
                       { "pos", json::array({ s.ship->GetPosition().x, s.ship->GetPosition().y }) },
                       { "heading", s.ship->GetHeading() } };
        // And where that was relative to the nearest body, because bodies move (#210): a
        // ship left beside a station that orbits a planet came back further from it every
        // time, since the station had gone on round and the ship had not (#258).
        if (const SystemState* sys = SystemById(s.systemId))
        {
            const Vector2 at = s.ship->GetPosition();
            const Entity* best = nullptr;
            float         bestD = NEAR_BODY_RANGE;
            for (const auto& e : sys->entities)
            {
                const EntityKind k = e->GetKind();
                if (k == EntityKind::Npc || k == EntityKind::PlayerShip || k == EntityKind::Star)
                    continue;
                const float d = Vector2Distance(at, e->GetPosition()) - e->GetSize();
                if (d < bestD)
                {
                    bestD = d;
                    best = e.get();
                }
            }
            if (best != nullptr)
            {
                // Named by kind, name and which of that name it is: planets share theirs.
                int nth = 0;
                for (const auto& e : sys->entities)
                {
                    if (e.get() == best)
                        break;
                    if (e->GetKind() == best->GetKind() && e->GetName() == best->GetName())
                        nth++;
                }
                const Vector2 o = { at.x - best->GetPosition().x, at.y - best->GetPosition().y };
                j["place"]["near"] = { { "kind", (int)best->GetKind() },
                                       { "name", best->GetName() },
                                       { "nth", nth },
                                       { "offset", json::array({ o.x, o.y }) } };
            }
            // Docked, and at which dock (#425): a pilot who left docked comes back docked,
            // rather than adrift beside the berth. Named the way `near` names a body -- an
            // entity id is good for one run -- and with the side it is berthed on. A field an
            // older build ignores, so no version bump (#20).
            for (const auto& e : sys->entities)
            {
                if (e->GetId() != s.dockedStationId || s.dockedStationId == 0)
                    continue;
                int nth = 0;
                for (const auto& o : sys->entities)
                {
                    if (o.get() == e.get())
                        break;
                    if (o->GetKind() == e->GetKind() && o->GetName() == e->GetName())
                        nth++;
                }
                j["place"]["docked"] = { { "kind", (int)e->GetKind() },
                                         { "name", e->GetName() },
                                         { "nth", nth },
                                         { "bearing",
                                           json::array({ s.dockBearing.x, s.dockBearing.y }) } };
                break;
            }
        }

        json cargo = json::array();
        for (ResourceType r : AllResourceTypes())
            if (int n = s.ship->GetCargoAmount(r))
                cargo.push_back({ { "resource", Goods::Id(r) }, { "amount", n } });
        j["cargo"] = cargo;
    }

    if (!s.authStored.empty())
        j["auth"] = { { "salt", s.authSalt }, { "stored", s.authStored } };

    // Each ship as the design it flies (#279 fitting). The design itself is in designs.json,
    // which is told this account names it, so it is kept for as long as the file says so.
    json                  ships = json::array();
    std::set<std::string> named;
    for (int hull : s.ownedShips)
    {
        const std::string design = s.DesignOf(hull);
        json              entry = { { "hull", ShipIdOf(hull) }, { "design", design } };
        // A parked ship's place and what it holds (#472 slice 8).
        if (const auto b = s.berths.find(hull); b != s.berths.end())
        {
            entry["at"] = b->second.place;
            json goods = json::object();
            for (const auto& g : b->second.hold.All())
                goods[Goods::Id(g.first)] = g.second;
            if (!goods.empty())
                entry["hold"] = goods;
        }
        ships.push_back(std::move(entry));
        named.insert(design);
    }
    j["ships"] = ships;
    j["ship"] = ShipIdOf(s.currentShip);
    // Insurance and home (#344): fields an older build ignores, so no version bump (#20).
    json insurance = json::array();
    for (const auto& [hull, cover] : s.insurance)
        if (s.Owns(hull))
            insurance.push_back({ { "hull", ShipIdOf(hull) }, { "cover", cover } });
    j["insurance"] = insurance;
    if (!s.livery.empty())  // (#516): a field an older build ignores
        j["livery"] = s.livery;
    j["home"] = StationRefOf(systems_, s.homeStationId);
    // The library (#279 fitting, step 3): names of the account's, designs by id, kept in
    // designs.json for as long as a save names them. A field an older build ignores, so no
    // version bump (#20).
    json library = json::array();
    for (const auto& [name, design] : s.designLibrary)
    {
        library.push_back({ { "name", name }, { "design", design } });
        named.insert(design);
    }
    j["designs"] = library;
    // The weapon groups a pilot set, by design (#619 slice 3): they ride with the design, so a
    // design applied from the library comes back grouped as it was left. A field an older build
    // ignores, so no version bump (#20).
    json groups = json::object();
    for (const auto& [design, by] : s.moduleGroups)
    {
        bool plain = true;
        for (int g : by)
            plain = plain && g == Ships::GROUP_DEFAULT;
        if (!plain && named.count(design) != 0)
            groups[design] = by;
    }
    if (!groups.empty())
        j["moduleGroups"] = groups;
    // What this pilot has found (#346), by key, and the systems on their own charts (#431),
    // as "system:<id>". A field an older build ignores, so no version bump (#20); and an
    // older build reading it keeps no "system:" key -- it is no system's signature.
    j["scanned"] = json(s.known);
    // ...and what they saw standing in each system, and when (#431 slice 14): one bounded
    // summary per system. Ignored by an older build, so no version bump either.
    json observed = json::object();
    for (const auto& [system, sighting] : s.sightings)
        observed[system] = WorldLoader::ToJson(sighting);
    j["observed"] = observed;
    // ...which of those charts were bought from a pilot, and how often they sold each (#473):
    // fields an older build ignores, so no version bump -- and it would read a copy as its own.
    if (!s.secondHand.empty())
    {
        json bought = json::object();
        for (const auto& [system, how] : s.secondHand)
            bought[system] = { { "from", how.from }, { "at", how.at }, { "hops", how.hops } };
        j["secondHand"] = bought;
    }
    if (!s.chartSales.empty())
        j["chartSales"] = s.chartSales;
    // ...and how many renamings of charts it has been through (#431 slice 15), so a load reads
    // it through the ones after. Ignored by an older build: no version bump.
    j["chartRenames"] = growth_.chartRenames.size();
    if (!s.accountName.empty())
        designs_.SetUsers(s.accountName, named);

    // A mission addresses its stations by id while the server runs -- that is what lets
    // one survive a jump -- but an id is good for one run only (#227). The save names them
    // the way the data does, by system and station, and the load looks the ids up again.
    json missions = json::array();
    for (const Mission& m : s.missions.Active())
    {
        missions.push_back({ { "type", (int)m.type },
                             { "faction", Factions::Id(m.faction) },
                             { "title", m.title },
                             { "description", m.description },
                             { "giver", StationRefOf(systems_, m.giverStationId) },
                             { "dest", StationRefOf(systems_, m.destStationId) },
                             { "resource", Goods::Id(m.resource) },
                             { "target", m.targetCount },
                             { "progress", m.progress },
                             { "rewardMoney", m.rewardMoney },
                             { "rewardRep", m.rewardRep },
                             { "marketValue", m.marketValue } });
        // A plan's job (#345): which plan -- its id is the world's and saved with it -- where,
        // and by when; an escort's convoy and whether the pilot has been with it.
        if (IsPlanJob(m.type))
        {
            json& mj = missions.back();
            mj["plan"] = m.planId;
            mj["system"] = m.systemId;
            mj["where"] = m.systemName;
            mj["deadline"] = m.deadline;
            mj["stage"] = m.stage;
            mj["rode"] = m.rode;
            if (IsSiegeJob(m.type))
                mj["against"] = Factions::Id(m.against);  // the other side (#407)
        }
        // A market's contract (#343): which -- the world keeps it -- where, and by when.
        if (m.type == MissionType::Contract)
        {
            json& mj = missions.back();
            mj["contract"] = m.contractId;
            mj["system"] = m.systemId;
            mj["where"] = m.systemName;
            mj["deadline"] = m.deadline;
        }
    }
    j["missions"] = missions;
    // How far the corporation's journal has been read (#431 C2). Additions an older build
    // ignores. The pending part of the journal is given at login, so nothing is left of it.
    if (!s.corpJournalOf.empty())
        j["corpJournal"] = { { "corp", s.corpJournalOf }, { "seen", s.corpJournalSeen } };

    // Atomically, with an older copy kept (#341): a truncated account file used to read as a
    // name nobody had taken, and the first person to log in under it claimed it.
    return Save::WriteFileAtomic(
        path, j.dump(2, ' ', false, nlohmann::json::error_handler_t::replace) + "\n",
        ACCOUNT_BACKUPS);
}

Save::Result Simulation::AppendPendingJournal(const std::string&            path,
                                              const std::vector<Ev::Event>& events)
{
    using nlohmann::json;
    std::ifstream in(path);
    if (!in.is_open())
        return Save::Result::Missing;
    json j = json::parse(in, nullptr, false);
    in.close();
    if (j.is_discarded() || !j.is_object())
        return Save::Result::Corrupt;
    if (j.value("version", Save::UNVERSIONED) > Save::ACCOUNT_VERSION)
        return Save::Result::TooNew;  // never written over (#20)
    json journal = j.value("journal", json::array());
    if (!journal.is_array())
        journal = json::array();
    for (const Ev::Event& e : events)
        journal.push_back({ { "kind", Ev::KindName(e.kind) }, { "text", e.text } });
    while (journal.size() > MAX_PENDING_JOURNAL)
        journal.erase(journal.begin());
    j["journal"] = journal;
    return Save::WriteFileAtomic(
               path, j.dump(2, ' ', false, nlohmann::json::error_handler_t::replace) + "\n",
               ACCOUNT_BACKUPS)
               ? Save::Result::Ok
               : Save::Result::Corrupt;
}

Save::Result Simulation::LoadAccount(ClientSession& s, const std::string& path)
{
    using nlohmann::json;
    std::ifstream in(path);
    if (!in.is_open())
        return Save::Result::Missing;
    json j = json::parse(in, nullptr, false);
    if (j.is_discarded() || !j.is_object())
        return Save::Result::Corrupt;
    // Refused, not read: a later build may store money or cargo differently, and loading
    // it here would hand the player a plausible-looking wrong account -- then save it.
    const int version = j.value("version", Save::UNVERSIONED);
    if (version > Save::ACCOUNT_VERSION)
        return Save::Result::TooNew;

    s.account.SetMoney(j.value("money", 500.0));
    // A version 3 file and older lists them by the compiled index; a newer one by id.
    const auto perFaction = [&](const char* key, const auto& set)
    {
        const json v = j.value(key, json());
        FactionId  f;
        if (v.is_array())
            for (size_t i = 0; i < v.size(); i++)
            {
                if (v[i].is_number() && Factions::FromLegacyIndex((int)i, f))
                    set(f, v[i].get<double>());
            }
        else if (v.is_object())
            for (auto it = v.begin(); it != v.end(); ++it)
                if (it->is_number() && Factions::Find(it.key(), f))
                    set(f, it->get<double>());
    };
    perFaction("reputation", [&](FactionId f, double x) { s.account.SetReputation(f, (float)x); });
    perFaction("bounty", [&](FactionId f, double x) { s.account.SetBounty(f, x); });
    const json status = j.value("securityStatus", json());
    s.account.SetSecurityStatus(status.is_number() ? status.get<float>() : 0.0f);
    const json flag = j.value("criminalLeft", json());
    s.account.SetCriminalLeft(flag.is_number() ? flag.get<double>() : 0.0);
    {
        const json sf = j.value("safety", json());
        s.account.SetSafety(Player::SafetyOf(sf.is_number_integer() ? sf.get<int>() : 0));
    }
    if (j.contains("skills"))
    {
        Skills& sk = s.account.GetSkills();
        sk.SetXp(SkillType::Piloting, (float)j["skills"].value("piloting", 0));
        sk.SetXp(SkillType::Mining, (float)j["skills"].value("mining", 0));
        sk.SetXp(SkillType::Trading, (float)j["skills"].value("trading", 0));
    }

    // An account from another world (#392) keeps what is the pilot's -- money, skills, ships
    // -- and leaves behind what was the other world's: where they were and the missions its
    // stations gave. Its system ids would name systems here, just not the same ones.
    const json stamp = j.value("world", json());
    const bool foreign = ForeignWorld(stamp.is_string() ? stamp.get<std::string>() : std::string());
    if (foreign)
        s.RecordEvent(Ev::Kind::Notice,
                      "You were last in another world; your place and missions there are gone");
    // What happened while they were away (#431 C2): the pending part of their journal, which
    // the host kept in this file, and what their corporation's journal has had since.
    if (!foreign && j.contains("journal") && j["journal"].is_array())
        for (const json& ej : j["journal"])
        {
            Ev::Kind kind;
            if (ej.is_object() && ej.contains("text") && ej["text"].is_string() &&
                Ev::KindFrom(ej.value("kind", std::string()), kind))
                s.RecordEvent(kind, ej["text"].get<std::string>());
        }
    const json cj = j.value("corpJournal", json());
    s.corpJournalOf = cj.is_object() ? cj.value("corp", std::string()) : std::string();
    s.corpJournalSeen = cj.is_object() ? cj.value("seen", 0) : 0;
    ReadCorpJournal(s);

    // What they found (#346): this world's, and only what is still there -- a hole that has
    // closed since is no longer a way anywhere.
    // Read through the renamings since it was saved (#431 slice 15): a region that drifted
    // into the archive, or came back from it into another slot, since.
    std::set<std::string>                        scanned;
    std::map<std::string, WorldLoader::Sighting> seenThere;
    if (!foreign && j.contains("scanned") && j["scanned"].is_array())
        for (const json& k : j["scanned"])
            if (k.is_string())
                scanned.insert(k.get<std::string>());
    const json observed = j.value("observed", json());
    if (!foreign && observed.is_object())
        for (auto o = observed.begin(); o != observed.end(); ++o)
        {
            WorldLoader::Sighting seen = WorldLoader::SightingFrom(o.value());
            if (seen.Observed())
                seenThere[o.key()] = std::move(seen);
        }
    const json   seenRenames = j.value("chartRenames", json());
    const size_t renamesSeen =
        seenRenames.is_number_unsigned() ? seenRenames.get<size_t>() : (size_t)0;
    std::map<std::string, ClientSession::Provenance> boughtCharts;
    if (!foreign && j.contains("secondHand") && j["secondHand"].is_object())
        for (auto b = j["secondHand"].begin(); b != j["secondHand"].end(); ++b)
            if (b.value().is_object())
            {
                ClientSession::Provenance how;
                how.from = b.value().value("from", std::string());
                how.at = b.value().value("at", 0.0);
                how.hops = b.value().value("hops", 1);
                boughtCharts[b.key()] = std::move(how);
            }
    for (size_t i = renamesSeen; i < growth_.chartRenames.size(); ++i)
        RenameKnowledge(scanned, seenThere, growth_.chartRenames[i], &boughtCharts);
    // A system of the galaxy, or one of the archive's (slice 15): kept, marked drifted.
    auto there = [&](const std::string& id) { return HasSystem(id) || IsArchivedChart(id); };

    s.known.clear();
    for (const std::string& key : scanned)
    {
        const bool         hole = key.rfind("hole:", 0) == 0;
        const RoamingHole* h = hole ? HoleById(key.substr(5)) : nullptr;
        // A system on their charts (#431) that is on everyone's now needs no key.
        const std::string chart = ChartedSystemOf(key);
        if (!chart.empty() ? IsArchivedChart(chart) || (HasSystem(chart) && !OnPublicCharts(chart))
            : hole         ? (h != nullptr && h->closesAt > time_)
                           : there(key.substr(0, key.find('/'))))
            s.known.insert(key);
    }
    s.secondHand.clear();
    for (auto& [system, how] : boughtCharts)
        if (s.known.count(ChartKey(system)) != 0)
            s.secondHand[system] = std::move(how);
    s.chartSales.clear();
    if (!foreign && j.contains("chartSales") && j["chartSales"].is_object())
        for (auto c = j["chartSales"].begin(); c != j["chartSales"].end(); ++c)
            if (c.value().is_number_integer() && there(c.key()))
                s.chartSales[c.key()] = c.value().get<int>();
    // ...and what they saw there (#431 slice 14): this world's, of systems it still has.
    s.sightings.clear();
    s.liveSystems.clear();
    for (auto& [system, seen] : seenThere)
        if (there(system))
            s.sightings[system] = std::move(seen);

    bool redock = false;  // docked where they left (#425): its board once the rest is read
    // Where they were (#49). A saved system that the galaxy no longer has -- an edited
    // universe, an older save -- leaves the player wherever the session was created
    // rather than in a system that does not exist.
    if (s.ship && !foreign && j.contains("place") && j["place"].is_object())
    {
        const auto& pl = j["place"];
        std::string sys = pl.value("system", std::string());
        // Left in a region that went into the archive and came back since: where it is now.
        for (size_t i = renamesSeen; i < growth_.chartRenames.size(); ++i)
        {
            const auto to = growth_.chartRenames[i].ids.find(sys);
            if (to != growth_.chartRenames[i].ids.end())
                sys = to->second;
        }
        if (!sys.empty() && HasSystem(sys))
        {
            s.systemId = sys;
            // The bodies of a cold system where they are now, not at its last coarse pass
            // (#295); its ships are made on the next tick, around the player once placed.
            SystemState& state = systems_[sys];
            if (!IsHot(state))
                Orbits::Place(state.entities, time_);
            // A position from before #159 is in a system forty times smaller, where every
            // body has since moved and grown; kept, it would put the ship inside a star.
            if (version >= 2 && pl.contains("pos") && pl["pos"].is_array() && pl["pos"].size() >= 2)
                s.ship->Teleport({ (float)pl["pos"][0], (float)pl["pos"][1] });
            else
                s.ship->Teleport(SafeArrival(sys, &s));
            // Beside the body it was left beside, wherever that body has got to (#258).
            if (version >= 2 && pl.contains("near") && pl["near"].is_object())
            {
                const json& nr = pl["near"];
                const int   kind = nr.value("kind", -1);
                const auto  name = nr.value("name", std::string());
                int         nth = nr.value("nth", 0);
                for (const auto& e : state.entities)
                    if ((int)e->GetKind() == kind && e->GetName() == name && nth-- == 0)
                    {
                        const json& o = nr["offset"];
                        if (o.is_array() && o.size() >= 2)
                            s.ship->Teleport({ e->GetPosition().x + (float)o[0],
                                               e->GetPosition().y + (float)o[1] });
                        break;
                    }
            }
            s.ship->SetHeading((float)pl.value("heading", 0.0));
            // Docked where they left (#425), wherever that dock has got to on its orbit. One
            // the system no longer has -- destroyed, dismantled -- leaves the ship in space
            // where it was, and the pilot is told why they are not docked.
            if (pl.contains("docked") && pl["docked"].is_object())
            {
                const json&   dk = pl["docked"];
                const int     kind = dk.value("kind", -1);
                const auto    name = dk.value("name", std::string());
                int           nth = dk.value("nth", 0);
                const Entity* dock = nullptr;
                for (const auto& e : state.entities)
                    if ((int)e->GetKind() == kind && e->GetName() == name && nth-- == 0)
                    {
                        dock = e->Has(Component::Dockable) ? e.get() : nullptr;
                        break;
                    }
                if (dock != nullptr)
                {
                    Vector2    bearing = { 0.0f, 1.0f };
                    const json b = dk.value("bearing", json());
                    if (b.is_array() && b.size() >= 2 && b[0].is_number() && b[1].is_number())
                        bearing = Sim::DockBearing({ 0.0f, 0.0f },
                                                   { b[0].get<float>(), b[1].get<float>() });
                    s.ship->Stop();
                    s.dockedStationId = dock->GetId();
                    s.dockBearing = bearing;
                    s.ship->Teleport(
                        Sim::DockBerth(dock->GetPosition(), dock->GetSize(), s.dockBearing));
                    redock = true;
                }
                else
                    s.RecordEvent(Ev::Kind::Notice, name + ", where you were docked, is no longer "
                                                           "there; you are in space where it was");
            }
        }
    }

    if (j.contains("auth") && j["auth"].is_object())
    {
        s.authSalt = j["auth"].value("salt", std::string());
        s.authStored = j["auth"].value("stored", std::string());
    }

    // The hangar (#5). An account written before this existed has no list, and defaults
    // to the starter -- which is what such an account was, since nothing else was kept.
    // No schema bump for that reason: an older reader ignores these keys and a newer one
    // defaults them, which is the case the version deliberately does not cover (#20).
    //
    // Since version 5 each ship names the design it flies (#279 fitting); before, a ship was
    // its hull index and flew the stock design, which is what it is read as.
    if (j.contains("ships") && j["ships"].is_array())
    {
        s.ownedShips.clear();
        s.shipDesigns.clear();
        s.berths.clear();
        const int hulls = (int)GetShipCatalog().size();
        for (const auto& v : j["ships"])
        {
            int         idx = -1;
            std::string design;
            if (version < 5 && v.is_number_integer())
                idx = v.get<int>();
            else if (version >= 5 && v.is_object())
            {
                idx = ReadShipKey(v, "hull", -1);
                design = v.value("design", std::string());
            }
            if (idx < 0 || ShipHull(idx) >= hulls || s.Owns(idx))
                continue;
            s.ownedShips.push_back(idx);
            if (version >= 10 && v.is_object() && v.contains("at") && !foreign)
            {
                ClientSession::Berth b;
                b.place = v.value("at", std::string());
                if (v.contains("hold") && v["hold"].is_object())
                    for (auto g = v["hold"].begin(); g != v["hold"].end(); ++g)
                    {
                        ResourceType good;
                        if (g.value().is_number_integer() && Goods::Find(g.key(), good))
                            b.hold.Add(good, g.value().get<int>());
                    }
                s.berths[idx] = std::move(b);
            }
            const std::string stock = GetShipCatalog()[ShipHull(idx)].stats.design;
            // A design the server no longer has -- or one that is not this hull's -- is
            // not flown as something else: the ship is its hull's stock design again, and
            // the player is told.
            if (design.empty() || design == stock)
                continue;
            ShipStats stats;
            if (designs_.Find(design) == nullptr || HullOf(design) != ShipHull(idx) ||
                !ShipStatsFor(design, stats))
            {
                s.RecordEvent(Ev::Kind::Notice, "Your " + GetShipCatalog()[ShipHull(idx)].name +
                                                    "'s fit is no longer valid; it is back to "
                                                    "its stock fit");
                continue;
            }
            s.shipDesigns[idx] = design;
        }
        if (s.ownedShips.empty())
            s.ownedShips.push_back(0);
    }
    // The saved designs (#279 fitting, step 3). One the server no longer has, or that is for
    // no hull any more, is dropped with a word, as a ship's is.
    s.designLibrary.clear();
    if (j.contains("designs") && j["designs"].is_array())
        for (const auto& v : j["designs"])
        {
            if (!v.is_object() || (int)s.designLibrary.size() >= Ships::LIBRARY_MAX)
                continue;
            const std::string name = v.value("name", std::string());
            const std::string design = v.value("design", std::string());
            std::string       why;
            if (!Ships::ValidDesignName(name, why) || s.designLibrary.count(name) != 0)
                continue;
            if (designs_.Find(design) == nullptr || HullOf(design) < 0)
            {
                s.RecordEvent(Ev::Kind::Notice,
                              "Saved design '" + name + "' is no longer valid and was removed");
                continue;
            }
            s.designLibrary[name] = design;
        }

    // Weapon groups by design (#619 slice 3): read as far as they are well formed.
    s.moduleGroups.clear();
    s.modulesFor_ = "?";  // the runtime is made again, in these groups, when it is next asked for
    if (j.contains("moduleGroups") && j["moduleGroups"].is_object())
        for (auto g = j["moduleGroups"].begin(); g != j["moduleGroups"].end(); ++g)
        {
            if (!g.value().is_array() || g.value().size() > 32 || s.moduleGroups.size() >= 64)
                continue;
            std::vector<int> by;
            for (const auto& x : g.value())
                by.push_back(x.is_number_integer() && x.get<int>() >= 1 &&
                                     x.get<int>() <= Ships::MAX_GROUPS
                                 ? x.get<int>()
                                 : Ships::GROUP_DEFAULT);
            s.moduleGroups[g.key()] = std::move(by);
        }

    s.livery.clear();
    if (j.contains("livery") && j["livery"].is_string())
    {
        const std::string id = j["livery"].get<std::string>();
        std::string       canonical, palette;
        if (CanonicalLivery(id, canonical, palette))
            s.livery = canonical;
        else if (!palette.empty())  // a damaged paint costs the paint, not the palette (#552)
        {
            s.livery = palette;
            s.RecordEvent(Ev::Kind::Notice, "Your livery paint was damaged and was reset");
        }
    }

    // Insurance and home (#344). A policy on a hull the account no longer has is dropped; a
    // home the galaxy no longer has leaves the one the session began with (CreateSession).
    s.insurance.clear();
    if (j.contains("insurance") && j["insurance"].is_array())
        for (const auto& v : j["insurance"])
        {
            if (!v.is_object())
                continue;
            const int    hull = ReadShipKey(v, "hull", -1);
            const double cover = v.value("cover", 0.0);
            if (s.Owns(hull) && cover > 0.0)
                s.insurance[hull] = cover;
        }
    if (!foreign)
        if (const int home = StationIdOf(systems_, j.value("home", json())))
            s.homeStationId = home;

    const int wanted = ReadShipKey(j, "ship", 0);
    s.currentShip = s.Owns(wanted) ? wanted : s.ownedShips.front();
    // Every owned hull but the flown one is parked (#472 slice 8): one with no berth is from
    // an account written before ships had places, and is wherever the pilot docks.
    s.berths.erase(s.currentShip);
    for (int hull : s.ownedShips)
        if (hull != s.currentShip && s.berths.count(hull) == 0)
            s.berths[hull] = ClientSession::Berth();
    if (s.ship)
    {
        ShipStats stats = GetShipCatalog()[ShipHull(s.currentShip)].stats;
        ShipStatsFor(s.DesignOf(s.currentShip), stats);
        s.ship->Refit(stats);
    }

    // Cargo is refilled through AddCargo rather than written in, so a hold that shrank
    // between sessions -- a smaller ship, a changed catalog -- drops the overflow instead
    // of carrying more than it can.
    if (s.ship && j.contains("cargo") && j["cargo"].is_array())
    {
        s.ship->ClearCargo();
        // What only the general hold may take first, then the mined goods, which may fill
        // either: a shrunk ore hold drops ore before it drops anything else (#572).
        for (const bool mined : { false, true })
            for (const auto& c : j["cargo"])
            {
                if (!c.is_object())
                    continue;
                // A good this server's registry does not have is left behind rather than read
                // as another one (#343).
                const int    amount = c.value("amount", 0);
                ResourceType good;
                if (amount > 0 && Goods::Find(c.value("resource", std::string()), good) &&
                    Goods::Def(good).mined == mined)
                    s.ship->AddCargo(good, amount);
            }
    }

    if (!foreign && j.contains("missions") && j["missions"].is_array())
    {
        std::vector<Mission> active;
        for (const auto& mj : j["missions"])
        {
            if (!mj.is_object())
                continue;
            Mission m;
            m.type = (MissionType)mj.value("type", 0);
            const json fj = mj.value("faction", json());
            if (fj.is_number_integer())
                Factions::FromLegacyIndex(fj.get<int>(), m.faction);  // version 3 and older
            else if (fj.is_string())
                Factions::Find(fj.get<std::string>(), m.faction);
            m.title = mj.value("title", std::string());
            m.description = mj.value("description", std::string());
            m.resource = ResourceFromName(mj.value("resource", std::string()));
            m.targetCount = mj.value("target", 0);
            m.progress = mj.value("progress", 0);
            m.rewardMoney = mj.value("rewardMoney", 0.0);
            m.rewardRep = mj.value("rewardRep", 0.0f);
            m.marketValue = mj.value("marketValue", 0.0);
            const json giver = mj.value("giver", json());
            const json dest = mj.value("dest", json());
            if (IsPlanJob(m.type))
            {
                // A plan's job is handed in anywhere: what it needs is its plan, not a station.
                m.planId = mj.value("plan", 0);
                m.systemId = mj.value("system", std::string());
                m.systemName = mj.value("where", m.systemId);
                m.deadline = mj.value("deadline", 0.0);
                m.stage = mj.value("stage", 0);
                m.rode = mj.value("rode", false);
                if (mj.contains("against") && mj["against"].is_string())
                    Factions::Find(mj["against"].get<std::string>(), m.against);
                m.giverStationId = StationIdOf(systems_, giver);
                if (director_.Plans().All().count(m.planId) == 0 && m.progress < m.targetCount)
                {
                    s.RecordEvent(Ev::Kind::Notice,
                                  "Job dropped -- " + m.title + ": what it was for is over");
                    continue;
                }
            }
            else if (m.type == MissionType::Contract)
            {
                // Its station and what is owed are the world's contract's; one the world no
                // longer has -- over while the pilot was away -- is gone.
                m.contractId = mj.value("contract", 0);
                m.systemId = mj.value("system", std::string());
                m.systemName = mj.value("where", m.systemId);
                m.deadline = mj.value("deadline", 0.0);
                m.giverStationId = StationIdOf(systems_, giver);
                m.destStationId = StationIdOf(systems_, dest);
                const auto c = contracts_.find(m.contractId);
                if (c == contracts_.end() || !c->second.taken || m.destStationId == 0)
                {
                    s.RecordEvent(Ev::Kind::Notice,
                                  "Contract dropped -- " + m.title + ": it is over");
                    continue;
                }
            }
            else if (version >= 3)
            {
                m.giverStationId = StationIdOf(systems_, giver);
                m.destStationId = StationIdOf(systems_, dest);
                // A mission handed in at a station the galaxy no longer has could never be
                // completed, and would hold one of the player's slots for good.
                const int handIn =
                    m.type == MissionType::Delivery ? m.destStationId : m.giverStationId;
                if (handIn == 0)
                {
                    s.RecordEvent(Ev::Kind::Notice, "Mission dropped -- " + m.title +
                                                        ": its station is no longer there");
                    continue;
                }
            }
            else
            {
                // Before #227 the ids themselves were written. They are the best there is,
                // and right whenever the world has materialised in the same order since.
                m.giverStationId = giver.is_number_integer() ? giver.get<int>() : 0;
                m.destStationId = dest.is_number_integer() ? dest.get<int>() : 0;
            }
            active.push_back(std::move(m));
        }
        s.missions.SetMirror({}, std::move(active));
    }
    // The board of the station they are docked at again (#425): the station's own, which
    // stays the same for a while (WorldRules::Jobs::offerLife), after what its faction posts --
    // read once their missions are, so a job they hold already is not offered again.
    if (redock)
        GenerateDockOffers(s);
    // The systems on their own charts (#431), once their place is known.
    LoadKnown(s);
    return Save::Result::Ok;
}
