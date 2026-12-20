#include <doctest/doctest.h>

#include <algorithm>
#include <memory>
#include <string>
#include <vector>

#include "goods_named.h"
#include "core/Archetype.h"
#include "core/Blueprint.h"
#include "core/Faction.h"
#include "economy/Market.h"
#include "economy/Resource.h"
#include "entities/AsteroidField.h"
#include "entities/ShipType.h"
#include "sim/ClientSession.h"
#include "sim/EventKinds.h"
#include "sim/Protocol.h"
#include "sim/Simulation.h"
#include "sim/WorldRules.h"
#include "temp_dir.h"

// Fields with a life (#617, documents/mining_and_fields.md, slice 1): a cap that follows the
// field's age, a yield that follows its density, ore that leaves it unmined as a sink, a crew
// whose rate is the miner design's, and an end that every system sees on the same clock.

namespace
{
const std::string DATA = TEST_DATA_DIR;

void StartServer(Simulation& sim, const std::string& worldPath = std::string())
{
    REQUIRE(Factions::Load(DATA + "factions.json"));
    REQUIRE(Goods::Load(DATA + "goods.json"));
    REQUIRE(Archetypes::Load(DATA + "archetypes.json"));
    REQUIRE(Blueprints::Load(DATA + "blueprints.json"));
    REQUIRE(WorldRules::Load(DATA + "world_rules.json"));
    sim.LoadUniverse(std::string(TEST_WORLD_DIR) + "universe.json");
    sim.Seed(1234u);
    if (worldPath.empty() || sim.LoadWorld(worldPath) != Save::Result::Ok)
        sim.InitGalaxy();
    sim.SetAllHot(false);
    sim.MaterializeAllSystems(std::string(TEST_WORLD_DIR) + "systems/");
}

// A system with a market and a crew of miners: where an NPC crew has a shelf to fill.
std::string TradingSystem(Simulation& sim)
{
    for (auto& kv : sim.Systems())
        if (kv.second.profile.markets > 0 && kv.second.agg.miners >= 1.0f)
            return kv.first;
    return std::string();
}

AsteroidField* FieldIn(SystemState& st, int id)
{
    for (auto& e : st.entities)
        if (e->GetId() == id)
            return static_cast<AsteroidField*>(e.get());
    return nullptr;
}
}  // namespace

TEST_CASE("a field's cap rises, holds, thins and ends with its age (#617)")
{
    const FieldCurve c;  // the shipped shares: 0.10, 0.40, 0.35, 0.80, 0.25
    CHECK(c.Cap(-0.1) == 0.0);
    CHECK(c.Cap(0.0) == doctest::Approx(0.4));
    CHECK(c.Cap(0.05) == doctest::Approx(0.7));
    CHECK(c.Cap(0.10) == doctest::Approx(1.0));
    CHECK(c.Cap(0.30) == doctest::Approx(1.0));
    CHECK(c.Cap(0.575) == doctest::Approx(0.625));  // half way down to a quarter
    CHECK(c.Cap(0.80) == doctest::Approx(0.25));
    CHECK(c.Cap(0.90) == doctest::Approx(0.125));
    CHECK(c.Cap(1.0) == 0.0);
}

TEST_CASE("what a field holds is its cap less what was taken, and the rest disperses (#617)")
{
    REQUIRE(Goods::Load(DATA + "goods.json"));
    AsteroidField f({ 0.0f, 0.0f }, 500.0f, "Loose Iron", Good::Iron(), 1000);
    f.SetLife(1000.0, 10000.0, FieldCurve());
    CHECK(f.HasLife());
    CHECK(f.EndsAt() == doctest::Approx(11000.0));

    // Not yet born: nothing to take. At a fifth of its life it is full.
    CHECK(f.OreAt(900.0) == 0.0);
    f.Age(3000.0);
    CHECK(f.GetOre() == doctest::Approx(1000.0));

    // What is taken is taken for good: a field does not grow back.
    CHECK(f.Take(300.0) == doctest::Approx(300.0));
    f.Regrow(0.5, 100.0);
    CHECK(f.GetOre() == doctest::Approx(700.0));
    CHECK(f.Taken() == doctest::Approx(300.0));

    // Thinning: at 0.575 of its life the cap fell from 1000 to 625: 375 left it unmined.
    const double lost = f.Age(1000.0 + 0.575 * 10000.0);
    CHECK(lost == doctest::Approx(375.0));
    CHECK(f.GetOre() == doctest::Approx(325.0));  // 625 - 300
    // Mined below the cap, the cap's fall takes nothing more than there is.
    CHECK(f.Take(325.0) == doctest::Approx(325.0));
    CHECK(f.Age(1000.0 + 0.9 * 10000.0) == doctest::Approx(0.0));
    CHECK(f.GetOre() == 0.0);

    // Slower as it thins, never slower than the floor.
    AsteroidField g({ 0.0f, 0.0f }, 500.0f, "Loose Iron", Good::Iron(), 1000);
    g.SetLife(0.0, 10000.0, FieldCurve());
    g.Age(2000.0);
    CHECK(g.Density(2000.0, 0.3) == doctest::Approx(1.0));
    g.Take(500.0);
    g.Age(2000.0);
    CHECK(g.Density(2000.0, 0.3) == doctest::Approx(0.65));
    g.Take(500.0);
    g.Age(2000.0);
    CHECK(g.Density(2000.0, 0.3) == doctest::Approx(0.3));
}

TEST_CASE("a field of a world file is as it was described, taken and all (#617)")
{
    const TempDir     tmp;
    const std::string path = tmp.Path("world.json");
    std::string       system;
    int               id = 0;
    double            taken = 0.0;
    {
        Simulation sim;
        StartServer(sim);
        system = TradingSystem(sim);
        REQUIRE_FALSE(system.empty());
        id = sim.PlaceField(system, Good::Iron(), 2000, 24.0, 600.0, { 4000.0f, 0.0f });
        REQUIRE(id != 0);
        // A delta tells the clients before any snapshot, and the field says when it is gone.
        bool told = false;
        for (const Proto::LayoutDelta& d : sim.TakeLayoutDeltas())
            for (const Proto::EntityLayout& el : d.added)
                told = told || (el.id == id && el.expiresAt > sim.Time());
        CHECK(told);
        AsteroidField* f = FieldIn(*sim.SystemById(system), id);
        REQUIRE(f != nullptr);
        for (int i = 0; i < 1800; i++)  // an hour
            sim.MaintainWorld(2.0f);
        f->Take(100.0);
        taken = f->Taken();
        REQUIRE(sim.SaveWorld(path));
    }
    Simulation again;
    StartServer(again, path);
    const SystemState* st = again.SystemById(system);
    REQUIRE(st != nullptr);
    const AsteroidField* back = nullptr;
    for (const auto& e : st->entities)
        if (e->GetKind() == EntityKind::Field && static_cast<const AsteroidField&>(*e).HasLife())
            back = static_cast<const AsteroidField*>(e.get());
    REQUIRE(back != nullptr);
    CHECK(back->Taken() == doctest::Approx(taken).epsilon(1e-3));
    CHECK(back->Life() == doctest::Approx(24.0 * 3600.0));
    CHECK(back->GetOreMax() == 2000);
    CHECK(back->Curve() == WorldRules::FieldRules().curve);
}

TEST_CASE("the crew mines a field at its design's rate, never past its ore, and it is gone at its "
          "end (#617)")
{
    Simulation sim;
    StartServer(sim);
    const std::string system = TradingSystem(sim);
    REQUIRE_FALSE(system.empty());
    SystemState&       st = *sim.SystemById(system);
    const ResourceType iron = Good::Iron();
    const int          id = sim.PlaceField(system, iron, 20000, 10.0, 600.0, { 4000.0f, 0.0f });
    REQUIRE(id != 0);
    AsteroidField* f = FieldIn(st, id);
    REQUIRE(f != nullptr);

    // An hour of the crew: some, and no more than the design can carry in an hour.
    const Ships::Miner m =
        Ships::RoleMiner(Archetypes::ShipCatalogue(), Factions::Id(Factions::Unaffiliated()));
    REQUIRE(m.rate > 0.0f);
    st.market.SetStock(iron, 0.0);
    for (int i = 0; i < 1800; i++)
        sim.MaintainWorld(2.0f);
    const double mined = st.market.FlowOf(iron).mined;
    CHECK(mined > 0.0);
    CHECK(mined <=
          WorldRules::FieldRules().crew * m.rate * f->GetArchetype()->extractRate * 3600.0 * 1.01);
    CHECK(f->Taken() > 0.0);

    // Over its life it thins: ore left unmined is counted as dispersed, and then it is gone.
    for (int i = 0; i < 18000 + 10; i++)  // another ten hours: past its end
        sim.MaintainWorld(2.0f);
    CHECK(FieldIn(st, id) == nullptr);
    CHECK(st.market.FlowOf(iron).dispersed > 0.0);
    bool told = false;
    for (const Proto::LayoutDelta& d : sim.TakeLayoutDeltas())
        told = told || std::find(d.removed.begin(), d.removed.end(), id) != d.removed.end();
    CHECK(told);
}

TEST_CASE("a full shelf is not mined past its cap (#617)")
{
    Simulation sim;
    StartServer(sim);
    const std::string system = TradingSystem(sim);
    REQUIRE_FALSE(system.empty());
    SystemState&       st = *sim.SystemById(system);
    const ResourceType iron = Good::Iron();
    const int          id = sim.PlaceField(system, iron, 20000, 10.0, 600.0, { 4000.0f, 0.0f });
    REQUIRE(id != 0);
    st.market.SetStock(iron, st.market.Target(iron) * 100.0);  // clipped to the cap by the step
    // A few passes: the industries use a little, and the crew takes no more than the room that
    // leaves under the cap -- an hour at the full rate would be hundreds.
    for (int i = 0; i < 4; i++)
        sim.MaintainWorld(2.0f);
    CHECK(FieldIn(st, id)->Taken() <= 5.0);
    CHECK(st.market.Stock(iron) <= st.market.Target(iron) * 10.0 + 1e-6);
}

TEST_CASE(
    "a vent puffs in cycles: each is a whole one, and what was taken of the last is forgotten "
    "(#617 slice 4)")
{
    REQUIRE(Goods::Load(DATA + "goods.json"));
    FieldCurve c;
    c.bloomEnd = 0.1;
    c.bloomFrom = 0.2;
    c.richEnd = 0.45;
    c.thinEnd = 0.8;
    c.thinTo = 0.1;
    c.period = 3.0 * 3600.0;
    AsteroidField vent(Vector2{ 0.0f, 0.0f }, 500.0f, "Ice Vent", Good::Ice(), 600);
    vent.SetLife(1000.0, 48.0 * 3600.0, c);
    REQUIRE(vent.Periodic());
    CHECK(std::string(vent.PhaseAt(1000.0 + 10.0)) == "fresh");
    CHECK(std::string(vent.PhaseAt(1000.0 + 20.0 * 3600.0)) == "fresh");  // one look all through
    CHECK(std::string(vent.PhaseAt(500.0)) == "arriving");
    // Full in the middle of a puff, thinned towards its end, and a whole one again in the next.
    const double mid = 1000.0 + 0.3 * c.period;
    const double late = 1000.0 + 0.75 * c.period;
    const double next = 1000.0 + 1.3 * c.period;
    CHECK(vent.CapAt(mid) == doctest::Approx(600.0));
    CHECK(vent.CapAt(late) < vent.CapAt(mid));
    CHECK(vent.CapAt(next) == doctest::Approx(600.0));
    // Mine it dry in one puff: the next is not poorer for it.
    vent.Age(mid);
    CHECK(vent.Take(1000.0) == doctest::Approx(600.0));
    CHECK_FALSE(vent.HasOre());
    vent.Age(mid + 60.0);
    CHECK_FALSE(vent.HasOre());  // still the same puff
    vent.Age(next);
    CHECK(vent.GetOre() == doctest::Approx(600.0));
    // Nothing before it began or after it ended.
    CHECK(vent.CapAt(500.0) == 0.0);
    CHECK(vent.CapAt(1000.0 + 49.0 * 3600.0) == 0.0);
}

TEST_CASE("a comet sublimates faster than rock disperses: the same ore, a shorter rich time "
          "(#617 slice 4)")
{
    REQUIRE(Archetypes::Load(DATA + "archetypes.json"));
    REQUIRE(FieldEvents::Load(DATA + "events.json"));
    REQUIRE(WorldRules::Load(DATA + "world_rules.json"));
    const FieldEvents::Kind* comet = FieldEvents::Find("comet");
    REQUIRE(comet != nullptr);
    REQUIRE(comet->hasCurve);
    const FieldCurve rock = WorldRules::FieldRules().curve;
    // Held full for less of its life, and thinner at every point after it has begun to thin.
    CHECK(comet->curve.richEnd < rock.richEnd);
    CHECK(comet->curve.thinEnd < rock.thinEnd);
    for (double share : { 0.3, 0.4, 0.5, 0.6, 0.7 })
        CHECK(comet->curve.Cap(share) < rock.Cap(share));
}

TEST_CASE("a crew's pace is the field's cap over its rich phase, and zero where there is none "
          "(#654)")
{
    REQUIRE(FieldEvents::Load(DATA + "events.json"));
    REQUIRE(WorldRules::Load(DATA + "world_rules.json"));
    const FieldCurve rock = WorldRules::FieldRules().curve;
    AsteroidField    belt({ 0.0f, 0.0f }, 100.0f, "Belt", Good::Iron(), 1000);
    CHECK(belt.CrewPace() == 0.0);  // a belt has no life and no pace

    AsteroidField f({ 0.0f, 0.0f }, 100.0f, "Loose", Good::Iron(), 2400);
    f.SetLife(0.0, 24.0 * 3600.0, rock);
    REQUIRE(rock.richEnd > 0.0);
    CHECK(f.CrewPace() == doctest::Approx(2400.0 / (rock.richEnd * 24.0)));

    FieldCurve none = rock;  // no rich phase: no pace, and no division by it
    none.richEnd = 0.0;
    AsteroidField g({ 0.0f, 0.0f }, 100.0f, "Loose", Good::Iron(), 2400);
    g.SetLife(0.0, 24.0 * 3600.0, none);
    CHECK(g.CrewPace() == 0.0);

    // A comet reads its own curve: the same ore over a shorter rich phase is a faster pace.
    const FieldEvents::Kind* comet = FieldEvents::Find("comet");
    REQUIRE(comet != nullptr);
    AsteroidField c({ 0.0f, 0.0f }, 100.0f, "Comet", Good::Ice(), 2400);
    c.SetLife(0.0, 24.0 * 3600.0, comet->curve);
    CHECK(c.CrewPace() == doctest::Approx(2400.0 / (comet->curve.richEnd * 24.0)));
    CHECK(c.CrewPace() > f.CrewPace());
}

// Four thousand units from the first market: a crew's leg is a few seconds.
static Vector2 NextToMarket(const SystemState& st)
{
    for (const auto& e : st.entities)
        if (e->Has(Component::Market))
            return { e->GetPosition().x + 4000.0f, e->GetPosition().y };
    return { 4000.0f, 0.0f };
}

TEST_CASE("a crew near a market leaves a new field whole for ten minutes, and has it by the end "
          "of its rich phase (#654)")
{
    Simulation sim;
    StartServer(sim);
    const std::string system = TradingSystem(sim);
    REQUIRE_FALSE(system.empty());
    SystemState&       st = *sim.SystemById(system);
    const ResourceType iron = Good::Iron();
    const double       t0 = sim.Time();
    const int          id = sim.PlaceField(system, iron, 20000, 24.0, 600.0, NextToMarket(st));
    REQUIRE(id != 0);
    const double richEnd = WorldRules::FieldRules().curve.richEnd;
    for (int i = 0; i < 300; i++)  // ten minutes
        sim.MaintainWorld(2.0f);
    AsteroidField* f = FieldIn(st, id);
    REQUIRE(f != nullptr);
    const double now = sim.Time();
    CHECK(now - t0 == doctest::Approx(600.0).epsilon(0.01));
    CHECK(f->GetOre() >= 0.9 * f->CapAt(now));
    CHECK(f->Taken() > 0.0);  // it is being worked, only not all at once
    // To the end of the rich phase: little is left of what it held.
    const double end = t0 + richEnd * 24.0 * 3600.0;
    while (sim.Time() < end)
        sim.MaintainWorld(2.0f);
    f = FieldIn(st, id);
    REQUIRE(f != nullptr);
    CHECK(f->GetOre() <= 0.1 * 20000.0);
}

TEST_CASE("a crew's first take waits for the leg from the nearest market (#654)")
{
    const Ships::Miner m =
        Ships::RoleMiner(Archetypes::ShipCatalogue(), Factions::Id(Factions::Unaffiliated()));
    {
        // A field far from every market: nothing taken before the crew could have arrived.
        Simulation sim;
        StartServer(sim);
        const std::string system = TradingSystem(sim);
        REQUIRE_FALSE(system.empty());
        SystemState&  st = *sim.SystemById(system);
        const Vector2 far = { 900000.0f, 0.0f };
        double        nearest = 1e18;
        for (const auto& e : st.entities)
            if (e->Has(Component::Market))
                nearest = std::min(nearest, (double)std::hypot(e->GetPosition().x - far.x,
                                                               e->GetPosition().y - far.y));
        REQUIRE(m.speed > 0.0f);
        const double leg = nearest / (double)m.speed;
        REQUIRE(leg > 120.0);
        const int id = sim.PlaceField(system, Good::Iron(), 20000, 24.0, 600.0, far);
        REQUIRE(id != 0);
        const double t0 = sim.Time();
        while (sim.Time() < t0 + leg * 0.5)
            sim.MaintainWorld(2.0f);
        CHECK(FieldIn(st, id)->Taken() == 0.0);
        while (sim.Time() < t0 + leg + 60.0)
            sim.MaintainWorld(2.0f);
        CHECK(FieldIn(st, id)->Taken() > 0.0);
    }
    {
        // Beside the market the leg is a few seconds: the first minute is worked.
        Simulation sim;
        StartServer(sim);
        const std::string system = TradingSystem(sim);
        SystemState&      st = *sim.SystemById(system);
        const int id = sim.PlaceField(system, Good::Iron(), 20000, 24.0, 600.0, NextToMarket(st));
        REQUIRE(id != 0);
        for (int i = 0; i < 30; i++)
            sim.MaintainWorld(2.0f);
        CHECK(FieldIn(st, id)->Taken() > 0.0);
    }
}
