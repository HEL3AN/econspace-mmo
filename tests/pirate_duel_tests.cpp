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

    Proto::Command cmd;
    cmd.navMode = 4;
    SUBCASE("keep at 100 on first arrival, before the first fleet pass")
    {
        cmd.navRange = 100.0f;
    }
    SUBCASE("keep at 200 after the fleet has formed")
    {
        sim.ReconcileFleets(st);
        cmd.navRange = 200.0f;
    }
    SUBCASE("a tight orbit spoils both ships' aim until the pilot brakes (#685)")
    {
        cmd.navMode = 3;
        cmd.navRange = 50.0f;
    }

    // Draw the first ship as the director does when the system warms.
    const FactionId gang = Factions::Pirates();
    const bool      orbit = cmd.navMode == 3;
    sim.SpawnNpcInto(st, { orbit ? cmd.navRange : 1500.0f, 0.0f }, gang, NpcRole::Pirate, {}, 0);
    REQUIRE(st.entities.size() == 1);
    NpcShip& pirate = static_cast<NpcShip&>(*st.entities.front());
    REQUIRE(pirate.GetDesign() == sim.FleetDesign(st, gang, NpcRole::Pirate, 0));
    cmd.navHoldId = pirate.GetId();
    REQUIRE(sim.LockTarget(pilot, pirate.GetId()));
    pilot.ArmWeapons(true);

    const std::vector<Simulation::PlayerPresence> players = { { &pilot, pilot.ship.get() } };
    const auto                                    health = [&]()
    { return pilot.ship->GetHull() + pilot.ship->GetShields() + pilot.ship->GetArmour(); };
    const float            initial = health();
    Simulation::FireMap    fires;
    std::vector<FireEvent> replies;
    constexpr float        dt = Sim::SIM_DT;
    int                    ticks = 0;
    auto                   step = [&]()
    {
        sim.ApplyCommand(pilot, cmd, dt, fires);
        cmd.navMode = 0;  // the hold is a standing order
        sim.StepNpcAi(st, players);
        pirate.Update(dt);
        const auto before = replies.size();
        sim.StepNpcCombat(st, players, &replies, dt);
        if (!pirate.IsAlive())
            CHECK(replies.size() == before);
        sim.StepPlayerAttachment(pilot, dt);
        sim.StepPlayerModules(pilot, dt);
        sim.StepPlayerLocks(pilot, st, dt);
        ++ticks;
    };
    if (orbit)
    {
        while (ticks * dt < 10.0f)
            step();
        // Both guns are firing. The server deals a trace of damage even where whole
        // percentages would read zero.
        for (auto* shots : { &fires[pilot.systemId], &replies })
        {
            REQUIRE(shots->size() > 1);
            for (const FireEvent& shot : *shots)
            {
                CHECK(shot.quality > 0.0f);
                CHECK(shot.quality < 0.01f);
            }
            shots->clear();
        }
        CHECK(health() < initial);
        CHECK(pirate.GetArmour() < pirate.GetMaxArmour());
        cmd.brake = true;
    }
    while (ticks * dt < 60.0f && pilot.ship->IsAlive() && pirate.IsAlive())
        step();
    MESSAGE("Scout vs " << pirate.GetDesign() << " at " << cmd.navRange << ": " << ticks * dt
                        << " s, " << 100.0f * health() / initial << "% left");
    REQUIRE_FALSE(pirate.IsAlive());
    CHECK(pilot.ship->IsAlive());
    CHECK(health() < initial);
    if (orbit)
    {
        for (const auto* shots : { &fires[pilot.systemId], &replies })
        {
            REQUIRE_FALSE(shots->empty());
            CHECK(shots->back().quality > 0.5f);
        }
        // Before wreck cleanup, even a ready gun on a dead ship cannot answer the kill.
        const float left = health();
        replies.clear();
        pirate.Modules().ClearCycles();
        REQUIRE(pirate.ReadyToFire());
        sim.StepNpcCombat(st, players, &replies, dt);
        CHECK(replies.empty());
        CHECK(health() == left);
    }
}
