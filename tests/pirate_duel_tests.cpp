#include "core/Archetype.h"
#include "core/Blueprint.h"
#include "core/Faction.h"
#include "entities/NpcShip.h"
#include "entities/Ship.h"
#include "entities/ShipType.h"
#include "sim/PlayerStep.h"
#include "sim/Simulation.h"
#include "sim/WorldRules.h"

#include <doctest/doctest.h>

#include <string>
#include <vector>

TEST_CASE("the free Scout can beat the lone pirate one jump from a start (#677)")
{
    const std::string data = TEST_DATA_DIR;
    REQUIRE(Factions::Load(data + "factions.json"));
    REQUIRE(Archetypes::Load(data + "archetypes.json"));
    REQUIRE(Blueprints::Load(data + "blueprints.json"));
    REQUIRE(WorldRules::Load(data + "world_rules.json"));
    Simulation sim;
    sim.LoadUniverse(std::string(TEST_WORLD_DIR) + "universe.json");
    sim.Seed(1234u);
    sim.InitGalaxy();

    // Load only the links so no stations or patrols join the fight.
    const auto& neighbours = sim.Neighbors(sim.Universe().startId);
    REQUIRE_FALSE(neighbours.empty());
    REQUIRE_FALSE(GetShipCatalog().empty());
    const auto& starter = GetShipCatalog().front();
    REQUIRE(starter.price == 0.0);
    ClientSession& pilot = sim.CreateSession(neighbours.front(), { 0.0f, 0.0f }, starter.stats);
    SystemState&   st = *sim.SystemOf(pilot);
    st.agg.baseSecurity = st.agg.security = 0.9f;
    st.agg.pirates = (float)WorldRules::SecurityRules().PiratesSeeded(st.agg.baseSecurity);
    REQUIRE(st.agg.pirates == 1.0f);

    Proto::Command keep;
    keep.navMode = 4;
    SUBCASE("keep at 100 on first arrival, before the first fleet pass")
    {
        keep.navRange = 100.0f;
    }
    SUBCASE("keep at 200 after the fleet has formed")
    {
        sim.ReconcileFleets(st);
        keep.navRange = 200.0f;
    }

    // Draw the first ship as the director does when the system warms.
    const FactionId gang = Factions::Pirates();
    sim.SpawnNpcInto(st, { 1500.0f, 0.0f }, gang, NpcRole::Pirate, {}, 0);
    REQUIRE(st.entities.size() == 1);
    NpcShip& pirate = static_cast<NpcShip&>(*st.entities.front());
    REQUIRE(pirate.GetDesign() == sim.FleetDesign(st, gang, NpcRole::Pirate, 0));
    keep.navHoldId = pirate.GetId();
    REQUIRE(sim.LockTarget(pilot, pirate.GetId()));
    pilot.ArmWeapons(true);

    const std::vector<Simulation::PlayerPresence> players = { { &pilot, pilot.ship.get() } };
    const auto                                    health = [&]()
    { return pilot.ship->GetHull() + pilot.ship->GetShields() + pilot.ship->GetArmour(); };
    const float         initial = health();
    Simulation::FireMap fires;
    constexpr float     dt = Sim::SIM_DT;
    int                 ticks = 0;
    while (ticks * dt < 60.0f && pilot.ship->IsAlive() && pirate.IsAlive())
    {
        sim.ApplyCommand(pilot, keep, dt, fires);
        keep.navMode = 0;  // the hold is a standing order
        sim.StepNpcAi(st, players);
        pirate.Update(dt);
        sim.StepNpcCombat(st, players, nullptr, dt);
        sim.StepPlayerAttachment(pilot, dt);
        sim.StepPlayerModules(pilot, dt);
        sim.StepPlayerLocks(pilot, st, dt);
        ++ticks;
    }
    MESSAGE("Scout vs " << pirate.GetDesign() << " at " << keep.navRange << ": " << ticks * dt
                        << " s, " << 100.0f * health() / initial << "% left");
    CHECK_FALSE(pirate.IsAlive());
    CHECK(pilot.ship->IsAlive());
    CHECK(health() < initial);
}
