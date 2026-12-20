#include <doctest/doctest.h>

#include <algorithm>
#include <fstream>
#include <memory>
#include <string>
#include <tuple>
#include <vector>

#include "goods_named.h"
#include "core/Archetype.h"
#include "core/Blueprint.h"
#include "core/DataDir.h"
#include "core/Faction.h"
#include "economy/Resource.h"
#include "core/Orbits.h"
#include "entities/AsteroidField.h"
#include "entities/Planet.h"
#include "gen/Galaxy.h"
#include "gen/Region.h"
#include "entities/ShipType.h"
#include "sim/ClientSession.h"
#include "sim/EventKinds.h"
#include "sim/Overview.h"
#include "sim/Simulation.h"
#include "sim/WorldRules.h"
#include "temp_dir.h"

// The event engine (#617 slice 2): kinds read from data, an ore bank that bounds what a region
// may spend, births decided from the seed and the clock and kept in the save, an Impact that is
// a satellite of its planet, a Collision that moves a belt's ore, and a new region with a past.

namespace
{
const std::string DATA = TEST_DATA_DIR;

void LoadData()
{
    REQUIRE(Factions::Load(DATA + "factions.json"));
    REQUIRE(Goods::Load(DATA + "goods.json"));
    REQUIRE(Archetypes::Load(DATA + "archetypes.json"));
    REQUIRE(Blueprints::Load(DATA + "blueprints.json"));
    REQUIRE(WorldRules::Load(DATA + "world_rules.json"));
    REQUIRE(FieldEvents::Load(DATA + "events.json"));
}

Gen::WorldParams Params(uint64_t seed)
{
    Gen::WorldParams p;
    p.seed = seed;
    p.centres = 1;
    p.owners = Factions::MajorIds();
    p.pirates = Factions::Id(Factions::Pirates());
    p.unaffiliated = Factions::Id(Factions::Unaffiliated());
    return p;
}

// A world as the server makes it: one centre and a frontier region beside it.
void MakeWorld(Simulation& sim, uint64_t seed, const std::string& seal = std::string(),
               const std::vector<Simulation::RegionOpening>& log = {})
{
    sim.SetSealDir(seal);
    REQUIRE(sim.OpenGalaxy(Params(seed), DATA, log));
    sim.Seed(0xC0FFEEu);
    sim.InitGalaxy();
    sim.MaterializeAllSystems(DATA + "systems/");
}

using Row = std::tuple<std::string, std::string, int, long long>;

// Every field with a life in the world: where, of what, how much it was made with and when it
// was born (rounded), in a fixed order.
std::vector<Row> Lived(const Simulation& sim)
{
    std::vector<Row> out;
    for (const auto& kv : sim.Systems())
        for (const auto& e : kv.second.entities)
            if (e->GetKind() == EntityKind::Field &&
                static_cast<const AsteroidField&>(*e).HasLife())
            {
                const AsteroidField& f = static_cast<const AsteroidField&>(*e);
                out.emplace_back(kv.first, Goods::Id(f.GetResource()), f.GetOreMax(),
                                 (long long)(f.BornAt() * 10.0));
            }
    std::sort(out.begin(), out.end());
    return out;
}

void Run(Simulation& sim, double seconds)
{
    for (double t = 0.0; t < seconds; t += 2.0)
        sim.MaintainWorld(2.0f);
}
}  // namespace

TEST_CASE("events.json is read strictly (#617)")
{
    LoadData();
    CHECK(FieldEvents::Kinds().size() >= 2);
    REQUIRE(FieldEvents::Find("impact") != nullptr);
    CHECK(FieldEvents::Find("impact")->needs == "planet");
    REQUIRE(FieldEvents::Find("collision") != nullptr);
    CHECK(FieldEvents::Find("collision")->moves > 0.0);

    const TempDir     tmp;
    const std::string before = FieldEvents::Hash();
    auto              write = [&](const std::string& text)
    {
        const std::string path = tmp.Path("events.json");
        std::ofstream(path) << text;
        return path;
    };
    // A misspelling is not an absence.
    CHECK_FALSE(
        FieldEvents::Load(write(R"({"kinds":[{"id":"x","needs":"belt","moves":0.1,"hoursz":[1,2],
        "archetypes":{"public":{"fresh":"field.asteroid"}}}]})")));
    CHECK(FieldEvents::Error().find("hoursz") != std::string::npos);
    // An archetype that is not a field is no way to leave one.
    CHECK_FALSE(FieldEvents::Load(write(R"({"kinds":[{"id":"x","needs":"belt","moves":0.1,
        "archetypes":{"public":{"fresh":"station.trade_hub","mature":"station.trade_hub",
        "scattered":"station.trade_hub"}}}]})")));
    // A look is for one phase, and a large event's look is a seen one (slice 3).
    CHECK_FALSE(FieldEvents::Load(write(R"({"kinds":[{"id":"x","needs":"belt","moves":0.1,
        "archetypes":{"public":{"fresh":"field.debris.mature","mature":"field.debris.mature",
        "scattered":"field.debris.scattered"}}}]})")));
    CHECK(FieldEvents::Error().find("phase") != std::string::npos);
    CHECK_FALSE(FieldEvents::Load(write(R"({"kinds":[{"id":"x","needs":"belt","moves":0.1,
        "archetypes":{"public":{"fresh":"field.debris.fresh.small","mature":"field.debris.mature",
        "scattered":"field.debris.scattered"}}}]})")));
    // An omen needs its look and a planet to fall towards.
    CHECK_FALSE(FieldEvents::Load(write(R"({"kinds":[{"id":"x","needs":"planet","ores":{"Iron":1},
        "omen":{"minutes":5,"distance":3},"archetypes":{"public":{"fresh":"field.debris.fresh",
        "mature":"field.debris.mature","scattered":"field.debris.scattered"}}}]})")));
    CHECK(FieldEvents::Error().find("arriving") != std::string::npos);
    CHECK_FALSE(FieldEvents::Load(write(R"({"kinds":[{"id":"x","needs":"sky","moves":0.1}]})")));
    CHECK_FALSE(FieldEvents::Load(write(R"({"kinds":[{"id":"x","needs":"planet","ores":{"Iron":1},
        "hours":[5,2],"archetypes":{"public":{"fresh":"field.debris.fresh"}}}]})")));
    CHECK(FieldEvents::Hash() == before);  // nothing changed by a file that did not read
}

TEST_CASE("the same seed and clock make the same fields, and nobody needs to be there (#617)")
{
    LoadData();
    std::vector<Row> a, b;
    {
        Simulation sim;
        MakeWorld(sim, 3);
        Run(sim, 6.0 * 3600.0);
        a = Lived(sim);
    }
    {
        Simulation sim;
        MakeWorld(sim, 3);
        Run(sim, 6.0 * 3600.0);
        b = Lived(sim);
    }
    CHECK_FALSE(a.empty());  // the pre-roll alone gives a region some
    CHECK(a == b);
}

TEST_CASE("a region has a past when it opens: fields at every stage of life (#617)")
{
    LoadData();
    Simulation sim;
    MakeWorld(sim, 5);
    Run(sim, 4.0);
    int born = 0, young = 0, old = 0;
    for (const auto& kv : sim.Systems())
        for (const auto& e : kv.second.entities)
            if (e->GetKind() == EntityKind::Field &&
                static_cast<const AsteroidField&>(*e).HasLife())
            {
                const AsteroidField& f = static_cast<const AsteroidField&>(*e);
                const double         age = (sim.Time() - f.BornAt()) / f.Life();
                born++;
                young += age < 0.3 ? 1 : 0;
                old += age >= 0.3 ? 1 : 0;
                CHECK(age >= 0.0);
                CHECK(age < 1.0);  // a field that is over is not a field
            }
    CHECK(born > 0);
    CHECK(young > 0);
    CHECK(old > 0);
}

TEST_CASE("a region never spends more ore than its bank earned (#617)")
{
    LoadData();
    Simulation sim;
    MakeWorld(sim, 7);
    Run(sim, 3.0 * 3600.0);
    const WorldRules::Events& r = WorldRules::EventRules();
    for (int slot : sim.OpenSlots())
        for (int k = 0; k < 3; k++)
        {
            const double bank = sim.FieldBank(slot, k);
            CHECK(bank >= 0.0);
            // Never more than bankHours of the flow it accrues by.
            CHECK(bank <= sim.FieldFlowOf(slot, k) * r.bankHours + 1e-6);
        }
}

TEST_CASE("an Impact is a satellite of a planet; a Collision moves a belt's ore (#617)")
{
    LoadData();
    Simulation sim;
    MakeWorld(sim, 9);
    Run(sim, 12.0 * 3600.0);
    int impacts = 0;
    for (const auto& kv : sim.Systems())
        for (const auto& e : kv.second.entities)
            if (e->GetKind() == EntityKind::Field &&
                static_cast<const AsteroidField&>(*e).HasLife())
                if (e->GetOrbit().has_value())
                    impacts++;
    CHECK(impacts > 0);

    // A collision on its own: the belt gives up exactly what the fragments hold.
    SystemState*   home = nullptr;
    AsteroidField* belt = nullptr;
    for (auto& kv : sim.Systems())
        for (auto& e : kv.second.entities)
            if (belt == nullptr && e->GetKind() == EntityKind::Field &&
                !static_cast<AsteroidField&>(*e).HasLife() && Simulation::SignatureOf(*e) <= 0.0f &&
                static_cast<AsteroidField&>(*e).GetOre() > 800.0)
            {
                home = &kv.second;
                belt = static_cast<AsteroidField*>(e.get());
            }
    REQUIRE(belt != nullptr);
    const double           before = belt->GetOre();
    Simulation::FieldBirth b;
    b.slot = Gen::SlotOf(home->id);
    b.kind = "collision";
    b.system = home->id;
    b.t0 = sim.Time();
    b.hours = 12.0;
    b.size = 500.0f;
    b.seed = 42;
    CHECK(sim.BirthField(b));
    double fragments = 0.0;
    for (const auto& e : home->entities)
        if (e->GetKind() == EntityKind::Field && static_cast<AsteroidField&>(*e).HasLife() &&
            static_cast<AsteroidField&>(*e).GetName() == belt->GetName() + " fragments")
            fragments = static_cast<AsteroidField&>(*e).GetOreMax();
    CHECK(fragments > 0.0);
    CHECK(before - belt->GetOre() == doctest::Approx(fragments).epsilon(0.01));
}

TEST_CASE("every field with a life has a name a pilot can say (#647)")
{
    FieldEvents::Kind              impact = *FieldEvents::Find("impact");
    const std::vector<std::string> none;
    CHECK(FieldEvents::TitleOf(impact, "Ulondor", "Ulondor II", none) ==
          "Ulondor II impact debris");
    // Two at one planet are told apart, not both "Debris".
    CHECK(FieldEvents::TitleOf(impact, "Ulondor", "Ulondor II", { "Ulondor II impact debris" }) ==
          "Ulondor II impact debris B");
    FieldEvents::Kind collision = *FieldEvents::Find("collision");
    CHECK(FieldEvents::TitleOf(collision, "Ulondor", "Ulondor Belt", none) ==
          "Ulondor Belt fragments");
    // Whatever the world makes carries its own name, not the kind's.
    for (const FieldEvents::Kind& k : FieldEvents::Kinds())
        CHECK_FALSE(k.title.empty());
}

TEST_CASE("the bank and the births are kept by the save (#617)")
{
    LoadData();
    TempDir                 dir;
    const std::string       seal = dir.MakeDir("regions");
    const std::string       path = dir.Path("world.json");
    std::vector<double>     bank;
    size_t                  births = 0;
    std::vector<Row>        lived;
    Simulation::WorldHeader h;
    {
        Simulation sim;
        MakeWorld(sim, 11, seal);
        Run(sim, 2.0 * 3600.0);
        for (int slot : sim.OpenSlots())
            for (int k = 0; k < 3; k++)
                bank.push_back(sim.FieldBank(slot, k));
        births = sim.FieldBirths().size();
        lived = Lived(sim);
        REQUIRE(sim.SaveWorld(path));
        REQUIRE(Simulation::ReadWorldHeader(path, h));
    }
    Simulation again;
    again.SetSealDir(seal);
    REQUIRE(again.OpenGalaxy(Params(11), DATA, h.log));
    REQUIRE(again.LoadWorld(path) == Save::Result::Ok);
    again.MaterializeAllSystems(DATA + "systems/");
    size_t i = 0;
    for (int slot : again.OpenSlots())
        for (int k = 0; k < 3; k++)
            CHECK(again.FieldBank(slot, k) == doctest::Approx(bank[i++]).epsilon(1e-9));
    CHECK(again.FieldBirths().size() == births);
    // What was alive is alive: the same fields, from the save's added objects.
    CHECK(Lived(again) == lived);
}

TEST_CASE("a small Impact is a signature: not in a pilot's snapshot until a scan finds it (#617)")
{
    LoadData();
    Simulation sim;
    MakeWorld(sim, 13);
    // A system with a planet, and a pilot in it.
    std::string system;
    for (const auto& kv : sim.Systems())
        for (const auto& e : kv.second.entities)
            if (system.empty() && e->GetKind() == EntityKind::Planet)
                system = kv.first;
    REQUIRE_FALSE(system.empty());
    Simulation::FieldBirth b;
    b.slot = Gen::SlotOf(system);
    b.kind = "impact";
    b.system = system;
    b.t0 = sim.Time();
    b.hours = 24.0;
    b.size = 600.0f;
    b.seed = 5;
    b.ore = "Iron";
    b.amount = (int)(WorldRules::EventRules().publicOre) - 100;  // small
    REQUIRE(sim.BirthField(b));
    int id = 0;
    for (const auto& e : sim.SystemById(system)->entities)
        if (e->GetKind() == EntityKind::Field && e->GetOrbit().has_value())
            id = e->GetId();
    REQUIRE(id != 0);
    ClientSession& s = sim.CreateSession(system, Vector2{ 0.0f, 0.0f }, GetShipCatalog()[0].stats);
    bool           seen = false;
    for (const Proto::EntitySnapshot& e : sim.BuildSnapshot(s, system).entities)
        seen = seen || e.id == id;
    CHECK_FALSE(seen);
    for (const Proto::EntityLayout& e : sim.BuildLayoutFor(s, system).entities)
        CHECK(e.id != id);
}

TEST_CASE(
    "an event is news and a pilot who is there has it in the journal; a past is silent (#617)")
{
    LoadData();
    Simulation sim;
    MakeWorld(sim, 15);
    Run(sim, 4.0);
    // The pre-roll made fields days old, and nobody was told of them.
    const bool quiet = std::none_of(sim.Chronicle().begin(), sim.Chronicle().end(),
                                    [](const ChronicleEntry& e) { return e.kind == "field"; });
    CHECK(quiet);
    std::string system;
    for (const auto& kv : sim.Systems())
        for (const auto& e : kv.second.entities)
            if (system.empty() && e->GetKind() == EntityKind::Planet)
                system = kv.first;
    REQUIRE_FALSE(system.empty());
    ClientSession& s = sim.CreateSession(system, Vector2{ 0.0f, 0.0f }, GetShipCatalog()[0].stats);
    Simulation::FieldBirth b;
    std::string            why;
    REQUIRE(sim.BirthFieldNow("impact", system, b, why, 0.0));  // no omen: the moment is now
    CHECK(std::any_of(sim.Chronicle().begin(), sim.Chronicle().end(), [&](const ChronicleEntry& e)
                      { return e.kind == "field" && e.system == system; }));
    bool told = false;
    for (const Ev::Event& e : s.journal)
        told = told || e.text.find("stream of rock") != std::string::npos;
    CHECK(told);
}

TEST_CASE(
    "an Impact has an omen, a moment and an aftermath: three looks, one static (#617 slice 3)")
{
    LoadData();
    Simulation sim;
    MakeWorld(sim, 13);
    Run(sim, 4.0);
    std::string system;
    for (const auto& kv : sim.Systems())
        for (const auto& e : kv.second.entities)
            if (system.empty() && e->GetKind() == EntityKind::Planet)
                system = kv.first;
    REQUIRE_FALSE(system.empty());
    ClientSession& s = sim.CreateSession(system, Vector2{ 0.0f, 0.0f }, GetShipCatalog()[0].stats);
    const FieldEvents::Kind& kind = *FieldEvents::Find("impact");
    const size_t             chronicle = sim.Chronicle().size();

    Simulation::FieldBirth b;
    std::string            why;
    REQUIRE(sim.BirthFieldNow("impact", system, b, why, 120.0));  // two minutes of omen
    AsteroidField* field = nullptr;
    for (const auto& e : sim.SystemById(system)->entities)
        if (e->GetKind() == EntityKind::Field && static_cast<AsteroidField&>(*e).HasLife() &&
            static_cast<AsteroidField&>(*e).BornAt() == b.t0)
            field = static_cast<AsteroidField*>(e.get());
    REQUIRE(field != nullptr);
    const int id = field->GetId();

    // The omen: the body is there, falling in, with nothing to mine, and nobody has been told.
    CHECK(std::string(field->PhaseAt(sim.Time())) == "arriving");
    CHECK(field->GetArchetype()->phase == "arriving");
    CHECK(field->OreAt(sim.Time()) == 0.0);
    CHECK_FALSE(field->HasOre());
    CHECK(sim.Chronicle().size() == chronicle);
    // ...further out than the orbit it will be on, and closer as the clock runs: f(time).
    const Orbit   orbit = *field->GetOrbit();
    const Planet* planet = nullptr;
    {
        int n = 0;
        for (const auto& e : sim.SystemById(system)->entities)
            if (e->GetKind() == EntityKind::Planet && n++ == orbit.planet)
                planet = static_cast<const Planet*>(e.get());
    }
    REQUIRE(planet != nullptr);
    auto away = [&](double t)
    {
        const Vector2 at = Orbits::SatellitePosition(orbit, planet->PositionAt(t), t);
        const Vector2 pp = planet->PositionAt(t);
        return std::hypot(at.x - pp.x, at.y - pp.y);
    };
    CHECK(away(sim.Time()) > orbit.radius * 1.5f);
    CHECK(away(sim.Time() + 60.0) < away(sim.Time()));
    CHECK(away(b.t0) == doctest::Approx(orbit.radius).epsilon(1e-4));
    // A pilot who arrives mid-omen is told of it, by the layout: the look is the omen's.
    const std::string omen = FieldEvents::LookOf(kind, false, "arriving");
    const std::string omenSmall = FieldEvents::LookOf(kind, true, "arriving");
    bool              seen = false;
    for (const Proto::EntityLayout& e : sim.BuildLayoutFor(s, system).entities)
        if (e.id == id)
            seen = e.archetype == omen || e.archetype == omenSmall;
    // (a small event is a signature, hidden from this pilot until a scan)
    CHECK((seen || field->GetArchetype()->Has(Component::Signature)));

    // The moment: at t0 the look changes, the news goes out and the pilot is told.
    Run(sim, 124.0);
    CHECK(std::string(field->PhaseAt(sim.Time())) == "fresh");
    CHECK(field->GetArchetype()->phase == "fresh");
    CHECK(sim.Chronicle().size() == chronicle + 1);
    bool told = false;
    for (const Ev::Event& e : s.journal)
        told = told || e.text.find("stream of rock") != std::string::npos;
    CHECK(told);

    // The aftermath: mature as it thins, scattered at the end, gone after.
    Run(sim, field->MatureAt() - sim.Time() + 4.0);
    CHECK(field->GetArchetype()->phase == "mature");
    Run(sim, field->ScatteredAt() - sim.Time() + 4.0);
    CHECK(field->GetArchetype()->phase == "scattered");
    Run(sim, field->EndsAt() - sim.Time() + 4.0);
    bool there = false;
    for (const auto& e : sim.SystemById(system)->entities)
        there = there || e->GetId() == id;
    CHECK_FALSE(there);
}

TEST_CASE("a field mid-life keeps the look of its stretch across a save (#617 slice 3)")
{
    LoadData();
    TempDir                 dir;
    const std::string       seal = dir.MakeDir("regions");
    const std::string       path = dir.Path("world.json");
    Simulation::WorldHeader h;
    std::string             system;
    int                     id = 0;
    double                  mature = 0.0;
    {
        Simulation sim;
        MakeWorld(sim, 17, seal);
        for (const auto& kv : sim.Systems())
            for (const auto& e : kv.second.entities)
                if (system.empty() && e->GetKind() == EntityKind::Planet)
                    system = kv.first;
        REQUIRE_FALSE(system.empty());
        Simulation::FieldBirth b;
        std::string            why;
        REQUIRE(sim.BirthFieldNow("impact", system, b, why, 10.0));
        for (const auto& e : sim.SystemById(system)->entities)
            if (e->GetKind() == EntityKind::Field && static_cast<AsteroidField&>(*e).HasLife() &&
                static_cast<AsteroidField&>(*e).BornAt() == b.t0)
            {
                id = e->GetId();
                mature = static_cast<AsteroidField&>(*e).MatureAt();
            }
        REQUIRE(id != 0);
        Run(sim, 30.0);  // past the moment
        REQUIRE(sim.SaveWorld(path));
        REQUIRE(Simulation::ReadWorldHeader(path, h));
    }
    Simulation again;
    again.SetSealDir(seal);
    REQUIRE(again.OpenGalaxy(Params(17), DATA, h.log));
    REQUIRE(again.LoadWorld(path) == Save::Result::Ok);
    again.MaterializeAllSystems(DATA + "systems/");
    int fresh = 0;
    for (const auto& kv : again.Systems())
        for (const auto& e : kv.second.entities)
            if (e->GetKind() == EntityKind::Field && static_cast<AsteroidField&>(*e).HasLife() &&
                e->GetArchetype() != nullptr && e->GetArchetype()->phase == "fresh" &&
                e->GetOrbit().has_value())
                fresh++;
    CHECK(fresh >= 1);
    CHECK(mature > 0.0);
}

namespace
{
// The first system with a star, where a comet can fall past it.
std::string SystemWithStar(const Simulation& sim)
{
    for (const auto& kv : sim.Systems())
        for (const auto& e : kv.second.entities)
            if (e->GetKind() == EntityKind::Star)
                return kv.first;
    return std::string();
}

AsteroidField* LivedField(Simulation& sim, const std::string& system, double t0)
{
    for (const auto& e : sim.SystemById(system)->entities)
        if (e->GetKind() == EntityKind::Field && static_cast<AsteroidField&>(*e).HasLife() &&
            static_cast<AsteroidField&>(*e).BornAt() == t0)
            return static_cast<AsteroidField*>(e.get());
    return nullptr;
}
}  // namespace

TEST_CASE("a comet crosses the system on a line the clock decides, and leaves (#617 slice 4)")
{
    LoadData();
    Simulation sim;
    MakeWorld(sim, 13);
    Run(sim, 4.0);
    const std::string system = SystemWithStar(sim);
    REQUIRE_FALSE(system.empty());
    Simulation::FieldBirth b;
    std::string            why;
    REQUIRE(sim.BirthFieldNow("comet", system, b, why, 120.0, 0.05));  // a pass of three minutes
    AsteroidField* field = LivedField(sim, system, b.t0);
    REQUIRE(field != nullptr);
    REQUIRE(field->GetTrack().has_value());
    const int   id = field->GetId();
    const Track track = *field->GetTrack();
    // Named after its cause and its place, the first free letter after it (#647's rule).
    CHECK(field->GetName() == sim.SystemName(system) + " comet A");
    Simulation::FieldBirth b2;
    REQUIRE(sim.BirthFieldNow("comet", system, b2, why, 130.0, 0.05));
    CHECK(LivedField(sim, system, b2.t0)->GetName() == sim.SystemName(system) + " comet B");
    CHECK(Overview::ArrivesIn(240.0) == "4 min");
    CHECK(Overview::ArrivesIn(45.0) == "45 s");
    CHECK(Overview::ArrivesIn(4200.0) == "1 h 10 min");
    CHECK(std::string(field->PhaseAt(sim.Time())) == "arriving");
    CHECK(field->GetArchetype()->facing == "star");

    // It starts at the edge: `reach` of the system's radius from the star, give or take, and
    // is nowhere near the star at the omen and again at the end.
    Vector2 star{ 0.0f, 0.0f };
    for (const auto& e : sim.SystemById(system)->entities)
        if (e->GetKind() == EntityKind::Star)
            star = e->GetPosition();
    auto fromStar = [&](double t)
    {
        const Vector2 p = Orbits::TrackPosition(track, t);
        return std::hypot(p.x - star.x, p.y - star.y);
    };
    const double reach = FieldEvents::Find("comet")->reach * 1000000.0;
    CHECK(fromStar(sim.Time()) == doctest::Approx(reach).epsilon(0.01));
    CHECK(fromStar(b.t0 + b.hours * 3600.0) == doctest::Approx(reach).epsilon(0.01));
    CHECK(fromStar(0.5 * (sim.Time() + b.t0 + b.hours * 3600.0)) < 0.4 * reach);

    // Where it is is the clock's: the same however the time was run, and the field is where
    // its line says at every point of the pass.
    for (int i = 0; i < 4; i++)
    {
        Run(sim, 30.0);
        const Vector2 want = Orbits::TrackPosition(track, sim.Time());
        const Vector2 at = field->GetPosition();
        CHECK(at.x == doctest::Approx(want.x).epsilon(1e-4));
        CHECK(at.y == doctest::Approx(want.y).epsilon(1e-4));
    }
    // Its moment: omen over, fresh, the news told; and a pilot's snapshot carries it moving.
    CHECK(std::string(field->PhaseAt(sim.Time())) == "fresh");
    CHECK(field->GetArchetype()->phase == "fresh");
    CHECK(field->HasOre());
    // It is gone at the end of its time, in no system's way after.
    Run(sim, field->EndsAt() - sim.Time() + 4.0);
    bool there = false;
    for (const auto& e : sim.SystemById(system)->entities)
        there = there || e->GetId() == id;
    CHECK_FALSE(there);
}

TEST_CASE("a comet is in a pilot's snapshot while it crosses, and survives a save (#617 slice 4)")
{
    LoadData();
    TempDir                 dir;
    const std::string       seal = dir.MakeDir("regions");
    const std::string       path = dir.Path("world.json");
    Simulation::WorldHeader h;
    std::string             system;
    Track                   track;
    {
        Simulation sim;
        MakeWorld(sim, 17, seal);
        system = SystemWithStar(sim);
        REQUIRE_FALSE(system.empty());
        ClientSession& s =
            sim.CreateSession(system, Vector2{ 0.0f, 0.0f }, GetShipCatalog()[0].stats);
        Simulation::FieldBirth b;
        std::string            why;
        REQUIRE(sim.BirthFieldNow("comet", system, b, why, 10.0));
        AsteroidField* f = LivedField(sim, system, b.t0);
        REQUIRE(f != nullptr);
        track = *f->GetTrack();
        const int id = f->GetId();
        Run(sim, 30.0);
        bool inSnapshot = false;
        // (a small one is a signature: hidden from this pilot until a scan finds it)
        for (const Proto::EntitySnapshot& e : sim.BuildSnapshot(s, system).entities)
            inSnapshot = inSnapshot || e.id == id;
        CHECK((inSnapshot || f->GetArchetype()->Has(Component::Signature)));
        REQUIRE(sim.SaveWorld(path));
        REQUIRE(Simulation::ReadWorldHeader(path, h));
    }
    Simulation again;
    again.SetSealDir(seal);
    REQUIRE(again.OpenGalaxy(Params(17), DATA, h.log));
    REQUIRE(again.LoadWorld(path) == Save::Result::Ok);
    again.MaterializeAllSystems(DATA + "systems/");
    int comets = 0;
    for (const auto& e : again.SystemById(system)->entities)
        if (e->GetKind() == EntityKind::Field && e->GetTrack().has_value() &&
            static_cast<AsteroidField&>(*e).HasLife())
        {
            comets++;
            CHECK(e->GetTrack()->vel.x == doctest::Approx(track.vel.x));
            CHECK(e->GetTrack()->vel.y == doctest::Approx(track.vel.y));
            CHECK(e->GetTrack()->at == doctest::Approx(track.at));
            // Placed by the clock the world was loaded at, not where it was saved.
            const Vector2 want = Orbits::TrackPosition(*e->GetTrack(), again.Time());
            CHECK(e->GetPosition().x == doctest::Approx(want.x).epsilon(1e-4));
        }
    CHECK(comets == 1);
}

TEST_CASE("a vent wakes on a planet of ice and puffs in cycles; the new kinds read strictly "
          "(#617 slice 4)")
{
    LoadData();
    const FieldEvents::Kind* vent = FieldEvents::Find("vent");
    REQUIRE(vent != nullptr);
    CHECK(vent->needs == "ice");
    CHECK(vent->curve.period > 0.0);
    const TempDir tmp;
    auto          write = [&](const std::string& text)
    {
        const std::string path = tmp.Path("events.json");
        std::ofstream(path) << text;
        return path;
    };
    // A comet that crosses the system says how; a vent says where it sits and how it puffs.
    CHECK_FALSE(FieldEvents::Load(write(R"({"kinds":[{"id":"x","needs":"star","ores":{"Ice":1},
        "archetypes":{"public":{"fresh":"field.comet.fresh","mature":"field.comet.mature",
        "scattered":"field.comet.scattered"}}}]})")));
    CHECK(FieldEvents::Error().find("track") != std::string::npos);
    CHECK_FALSE(FieldEvents::Load(write(R"({"kinds":[{"id":"x","needs":"ice","ores":{"Ice":1},
        "archetypes":{"public":{"fresh":"field.vent"}}}]})")));
    CHECK(FieldEvents::Error().find("vent") != std::string::npos);
    CHECK_FALSE(FieldEvents::Load(write(R"({"kinds":[{"id":"x","needs":"star","ores":{"Ice":1},
        "track":{"perihelion":[0.2,0.3],"reach":0.9,"lenght":3},
        "archetypes":{"public":{"fresh":"field.comet.fresh"}}}]})")));
    CHECK(FieldEvents::Error().find("lenght") != std::string::npos);
    LoadData();  // the real file again, for the cases that follow

    // On a world that has a planet of ice, a vent is a satellite that stays on its limb and
    // is one look all through its life.
    Simulation sim;
    MakeWorld(sim, 13);
    Run(sim, 4.0);
    std::string system;
    for (const auto& kv : sim.Systems())
        for (const auto& e : kv.second.entities)
            if (system.empty() && e->GetKind() == EntityKind::Planet &&
                static_cast<const Planet&>(*e).GetPlanetType() == PlanetType::Ice)
                system = kv.first;
    if (system.empty())
        return;  // this seed has no ice world; the vent is covered by the cycle test of a field
    Simulation::FieldBirth b;
    std::string            why;
    REQUIRE(sim.BirthFieldNow("vent", system, b, why, 0.0));
    AsteroidField* f = LivedField(sim, system, b.t0);
    REQUIRE(f != nullptr);
    CHECK(f->Periodic());
    REQUIRE(f->GetOrbit().has_value());
    CHECK(f->GetOrbit()->speed == 0.0f);
    CHECK(f->GetArchetype()->id.rfind("field.vent", 0) == 0);
    Run(sim, 5.0 * 3600.0);  // five puffs later it is the same look, and still there
    CHECK(f->GetArchetype()->id.rfind("field.vent", 0) == 0);
    CHECK(std::string(f->PhaseAt(sim.Time())) == "fresh");
}

TEST_CASE("an event's news is handed to the host once, and names the field (#647)")
{
    LoadData();
    Simulation sim;
    MakeWorld(sim, 13);
    Run(sim, 4.0);
    sim.TakeNews();
    const std::string system = SystemWithStar(sim);
    REQUIRE_FALSE(system.empty());
    Simulation::FieldBirth b;
    std::string            why;
    REQUIRE(sim.BirthFieldNow("comet", system, b, why, 0.0));
    const std::vector<std::string> news = sim.TakeNews();
    if (!news.empty())  // a system on the public charts says it; one that is not keeps it to its
                        // own
        CHECK(news.back().find("comet") != std::string::npos);
    CHECK(sim.TakeNews().empty());
}

TEST_CASE("a pilot who is there when a comet comes has it in the journal, said as the world "
          "would say it (#617 slice 4)")
{
    LoadData();
    Simulation sim;
    MakeWorld(sim, 13);
    Run(sim, 4.0);
    const std::string system = SystemWithStar(sim);
    REQUIRE_FALSE(system.empty());
    ClientSession& s = sim.CreateSession(system, Vector2{ 0.0f, 0.0f }, GetShipCatalog()[0].stats);
    Simulation::FieldBirth b;
    std::string            why;
    REQUIRE(sim.BirthFieldNow("comet", system, b, why, 0.0));  // no omen: the moment is now
    bool told = false;
    for (const Ev::Event& e : s.journal)
        told = told || e.text.find("A comet has fallen past the star of " +
                                   sim.SystemName(system)) != std::string::npos;
    CHECK(told);
}

TEST_CASE("a pilot who comes in later is given the news the feed said, with how long ago (#663)")
{
    LoadData();
    Simulation sim;
    MakeWorld(sim, 13);
    Run(sim, 4.0);
    sim.TakeNews();
    // A comet in a system on the public charts is announced; find one, the way the feed does.
    std::string said;
    for (const auto& kv : sim.Systems())
    {
        Simulation::FieldBirth b;
        std::string            why;
        bool                   star = false;
        for (const auto& e : kv.second.entities)
            star = star || e->GetKind() == EntityKind::Star;
        if (!star || !sim.BirthFieldNow("comet", kv.first, b, why, 0.0))
            continue;
        const std::vector<std::string> news = sim.TakeNews();
        if (!news.empty())
        {
            said = news.back();
            break;
        }
    }
    REQUIRE_FALSE(said.empty());

    // Told, so it is replayed; only told lines are (a survey is in the chronicle, not the feed).
    std::vector<Simulation::PastNews> past = sim.RecentNews();
    REQUIRE_FALSE(past.empty());
    CHECK(past.back().text == said);
    for (const Simulation::PastNews& n : past)
    {
        bool told = false;
        for (const ChronicleEntry& e : sim.Chronicle())
            told = told || (e.told && e.text == n.text);
        CHECK(told);
    }
    CHECK((int)past.size() <= WorldRules::NewsRules().replayMax);

    // Hours later it says so; past the window it is gone.
    Run(sim, 5.0 * 3600.0);
    past = sim.RecentNews();
    bool found = false;
    for (const Simulation::PastNews& n : past)
        if (n.text == said)
        {
            found = true;
            CHECK(n.ago >= 5.0 * 3600.0);
        }
    CHECK(found);
    WorldRules::News tight = WorldRules::NewsRules();
    tight.replayHours = 1.0;
    WorldRules::SetNewsRules(tight);
    for (const Simulation::PastNews& n : sim.RecentNews())
        CHECK(n.text != said);
    tight.replayHours = 24.0;
    tight.replayMax = 1;
    WorldRules::SetNewsRules(tight);
    CHECK(sim.RecentNews().size() <= 1);
    WorldRules::SetNewsRules(WorldRules::News());
}
