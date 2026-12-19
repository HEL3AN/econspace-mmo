#include <doctest/doctest.h>

#include <fstream>
#include <memory>
#include <string>
#include <vector>

#include "core/Archetype.h"
#include "core/Blueprint.h"
#include "core/Faction.h"
#include "core/Modules.h"
#include "entities/NpcShip.h"
#include "entities/Ship.h"
#include "entities/ShipType.h"
#include "sim/ClientSession.h"
#include "sim/Protocol.h"
#include "sim/Simulation.h"
#include "temp_dir.h"
#include "factions_named.h"

// Modules (#619 slice 3, documents/combat_and_flight.md 3.5): a ship's active parts as slots with
// one runtime for a pilot and an NPC, groups a pilot sets and the design keeps, and cycles that
// complete whatever is switched after they begin.
namespace
{
const std::string DATA = TEST_DATA_DIR;
constexpr float   DT = 1.0f / 60.0f;

std::vector<Ships::ModuleSpec> ThreeGuns()
{
    std::vector<Ships::ModuleSpec> out;
    for (int i = 0; i < 3; ++i)
    {
        Ships::ModuleSpec m;
        m.id = i == 0 ? "base.gun" : "weapons.laser";
        m.kind = Ships::ModuleKind::Weapon;
        m.cycle = 0.5f;
        m.gun = i;
        out.push_back(m);
    }
    Ships::ModuleSpec r;
    r.id = "armour.repairer";
    r.kind = Ships::ModuleKind::Repair;
    r.cycle = 4.0f;
    out.push_back(r);
    return out;
}

struct Scene
{
    Simulation                   sim;
    ClientSession*               s = nullptr;
    std::vector<Proto::TradeAck> acks;
    int                          nextId = 4000;

    Scene()
    {
        REQUIRE(Factions::Load(DATA + "factions.json"));
        Archetypes::Load(DATA + "archetypes.json");
        Blueprints::Load(DATA + "blueprints.json");
        sim.LoadUniverse(std::string(TEST_WORLD_DIR) + "universe.json");
        sim.Seed(1234u);
        sim.InitGalaxy();
        s = &sim.CreateSession(sim.Universe().startId, Vector2{ 0.0f, 0.0f },
                               GetShipCatalog()[0].stats);
        sim.SetAllHot(true);
    }
    SystemState& World() { return *sim.SystemOf(*s); }
    void         Act(const Proto::Action& a) { sim.ApplyAction(*s, a, acks); }
    // The pilot flies the cutter: a base gun and two lasers.
    void Cutter()
    {
        ShipStats stats;
        REQUIRE(StatsOfDesign("cutter", stats));
        s->ship->Refit(stats);
    }
};
}  // namespace

TEST_CASE("the runtime: groups, switching, and a cycle that completes")
{
    Ships::ModuleRuntime r;
    r.Reset(ThreeGuns(), { 1, 1, 2 });
    REQUIRE(r.Size() == 4);
    CHECK(r.State(2).group == 2);
    CHECK(r.State(3).group == 1);  // no group given: the default

    CHECK_FALSE(r.AnyOn(Ships::ModuleKind::Weapon));
    CHECK(r.SetGroupOn(1, true));
    CHECK(r.State(0).on);
    CHECK(r.State(1).on);
    CHECK_FALSE(r.State(2).on);
    CHECK(r.GroupOn(1));
    CHECK_FALSE(r.GroupOn(2));
    CHECK_FALSE(r.SetGroupOn(4, true));  // nothing in group 4
    CHECK_FALSE(r.SetOn(9, true));       // no such slot
    CHECK_FALSE(r.SetGroup(0, 5));       // no such group

    // A run begins; switching off lets it finish, and nothing starts after it.
    REQUIRE(r.Ready(0));
    r.Begin(0);
    CHECK_FALSE(r.Ready(0));
    r.SetOn(0, false);
    CHECK(r.State(0).cycleLeft == doctest::Approx(0.5f));
    r.Advance(0.3f);
    CHECK(r.State(0).cycleLeft == doctest::Approx(0.2f));
    r.Advance(0.3f);
    CHECK(r.State(0).cycleLeft == doctest::Approx(0.0f));
    CHECK_FALSE(r.Ready(0));  // off: it does not start again

    // A repairer runs its cycle and says it has no effect yet; its effect is slice 6's.
    r.SetOn(3, true);
    r.RunEffectless();
    CHECK(r.State(3).cycleLeft == doctest::Approx(4.0f));
    CHECK(r.State(3).why == Ships::Why::NoEffect);

    r.Halt();
    CHECK_FALSE(r.AnyOn(Ships::ModuleKind::Weapon));
    CHECK(r.State(3).cycleLeft == 0.0f);
    CHECK(r.Groups() == std::vector<int>{ 1, 1, 2, 1 });
}

TEST_CASE("a design lists its slots: the base gun, then one for each module fitted")
{
    REQUIRE(Factions::Load(DATA + "factions.json"));
    Archetypes::Load(DATA + "archetypes.json");
    ShipStats starter, cutter;
    REQUIRE(StatsOfDesign(GetShipCatalog()[0].stats.design, starter));
    REQUIRE(StatsOfDesign("cutter", cutter));
    REQUIRE_FALSE(starter.modules.empty());
    CHECK(starter.modules[0].id == "base.gun");
    CHECK(starter.modules[0].gun == 0);
    CHECK(starter.modules[0].cycle == Ships::PLAYER_FIRE_INTERVAL);

    // Two lasers fitted are two slots and two guns, whose damage still sums to the volley.
    int lasers = 0;
    for (const Ships::ModuleSpec& m : cutter.modules)
        if (m.id == "weapons.laser")
        {
            lasers++;
            CHECK(m.kind == Ships::ModuleKind::Weapon);
            REQUIRE(m.gun >= 1);
            CHECK(cutter.guns[(size_t)m.gun].damage == doctest::Approx(3.0f));
        }
    CHECK(lasers == 2);
    float sum = 0.0f;
    for (const Ships::Gun& g : cutter.guns)
        sum += g.damage;
    CHECK(sum == doctest::Approx(cutter.damage));
}

TEST_CASE("a module of a kind says its cycle; a weapon takes none of its own")
{
    nlohmann::json j;
    {
        REQUIRE(Factions::Load(DATA + "factions.json"));
        std::string why;
        std::string text;
        {
            std::ifstream in(DATA + "ships.json");
            j = nlohmann::json::parse(in);
        }
    }
    nlohmann::json bad = j;
    bad["modules"].push_back({ { "id", "armour.repairer" },
                               { "mass", 2 },
                               { "kind", "repair" },
                               { "cost", { { "Iron", 2 } } } });
    Ships::Catalogue c;
    std::string      why;
    CHECK_FALSE(Ships::Parse(bad, c, why));  // a repairer without a cycle
    CHECK(why.find("cycle") != std::string::npos);

    nlohmann::json good = j;
    good["modules"].push_back({ { "id", "armour.repairer" },
                                { "mass", 2 },
                                { "kind", "repair" },
                                { "cycle", 4 },
                                { "energy", 3 },
                                { "cost", { { "Iron", 2 } } } });
    CHECK(Ships::Parse(good, c, why));

    nlohmann::json weapon = j;
    for (auto& m : weapon["modules"])
        if (m["id"] == "weapons.laser")
            m["cycle"] = 1.5;
    CHECK_FALSE(Ships::Parse(weapon, c, why));

    nlohmann::json kind = j;
    kind["modules"].push_back(
        { { "id", "x.y" }, { "mass", 1 }, { "kind", "cloak" }, { "cost", { { "Iron", 1 } } } });
    CHECK_FALSE(Ships::Parse(kind, c, why));
}

TEST_CASE("the verb: switch a slot, a group, regroup; the design keeps the groups")
{
    Scene f;
    f.Cutter();
    Ships::ModuleRuntime& m = f.s->Mods();
    REQUIRE(m.Size() >= 3);

    // Every weapon starts in group 1, all off.
    CHECK_FALSE(f.s->WeaponsOn());
    f.Act(Proto::Act::Module{ 2, 0, 1, false });
    CHECK(m.State(1).on);
    CHECK_FALSE(m.State(0).on);
    f.Act(Proto::Act::Module{ 2, 0, -1, false });  // toggle
    CHECK_FALSE(m.State(1).on);

    // Slot 3 goes to group 2; group 1 then switches the other two.
    f.Act(Proto::Act::Module{ 3, 2, 0, true });
    CHECK(m.State(2).group == 2);
    f.Act(Proto::Act::Module{ 0, 1, 1, false });
    CHECK(m.State(0).on);
    CHECK(m.State(1).on);
    CHECK_FALSE(m.State(2).on);
    f.Act(Proto::Act::Module{ 0, 2, -1, false });
    CHECK(m.State(2).on);
    CHECK_FALSE(f.sim.ApplyModule(*f.s, Proto::Act::Module{ 9, 0, 1, false }));  // no slot 9
    CHECK_FALSE(
        f.sim.ApplyModule(*f.s, Proto::Act::Module{ 0, 4, 1, false }));  // nothing in group 4

    // The groups ride with the design: leave it and come back, and they are as they were left.
    const std::string design = f.s->ship->GetStats().design;
    REQUIRE(f.s->moduleGroups.count(design) == 1);
    f.s->ship->Refit(GetShipCatalog()[0].stats);
    CHECK(f.s->Mods().Size() == GetShipCatalog()[0].stats.modules.size());
    f.Cutter();
    CHECK(f.s->Mods().State(2).group == 2);
    CHECK_FALSE(f.s->Mods().State(2).on);  // switching is not kept: a new ship starts at rest
}

TEST_CASE("a pilot's guns fire by module: the ones on, the ones in reach, and a cycle completes")
{
    Scene f;
    f.Cutter();
    auto target = std::make_unique<NpcShip>(Vector2{ 100.0f, 0.0f }, Fac::Pirates(),
                                            NpcRole::Pirate, std::vector<Vector2>{});
    target->SetId(++f.nextId);
    NpcShip* t = target.get();
    f.World().entities.push_back(std::move(target));
    f.s->ship->Teleport({ 0.0f, 0.0f });
    f.sim.LockTarget(*f.s, t->GetId());
    for (int i = 0; i < 1200; i++)
        f.sim.StepPlayerLocks(*f.s, f.World(), DT);
    REQUIRE(f.s->HeldTarget() == t->GetId());

    Ships::ModuleRuntime& m = f.s->Mods();
    f.Act(Proto::Act::Module{ 3, 2, 0, true });   // the second laser in group 2
    f.Act(Proto::Act::Module{ 0, 1, 1, false });  // group 1 on: the base gun and the first laser
    Simulation::PlayerCombatEvents ev;
    REQUIRE(f.sim.StepPlayerFire(*f.s, f.World(), t->GetId(), DT, &ev));
    CHECK(m.State(0).cycleLeft > 0.0f);
    CHECK(m.State(1).cycleLeft > 0.0f);
    CHECK(m.State(2).cycleLeft == 0.0f);  // off: it did not fire

    // Off mid-cycle: the run finishes; nothing starts after it.
    f.Act(Proto::Act::Module{ 0, 1, 0, false });
    CHECK(m.State(0).cycleLeft > 0.0f);
    int shots = 0;
    for (int i = 0; i < 90; i++)
        if (f.sim.StepPlayerFire(*f.s, f.World(), t->GetId(), DT, &ev))
            shots++;
    CHECK(shots == 0);
    CHECK(m.State(0).cycleLeft == 0.0f);

    // On again with nothing locked: they wait and say why.
    f.Act(Proto::Act::Module{ 0, 1, 1, false });
    CHECK_FALSE(f.sim.StepPlayerFire(*f.s, f.World(), 0, DT, &ev));
    CHECK(m.State(0).why == Ships::Why::NoLock);
}

TEST_CASE("an NPC flies the same runtime: a module for every gun, all on")
{
    Scene    f;
    auto     raider = std::make_unique<NpcShip>(Vector2{ 100.0f, 0.0f }, Fac::Pirates(),
                                                NpcRole::Pirate, std::vector<Vector2>{});
    NpcShip* n = raider.get();
    REQUIRE_FALSE(n->GetGuns().empty());
    const Ships::ModuleRuntime& m = n->Modules();
    size_t                      weapons = 0;
    for (size_t i = 0; i < m.Size(); ++i)
        if (m.Spec(i).kind == Ships::ModuleKind::Weapon)
        {
            weapons++;
            CHECK(m.State(i).on);
            CHECK(m.Spec(i).gun >= 0);
        }
    CHECK(weapons == n->GetGuns().size());
    CHECK(n->ReadyToFire());
    n->ResetFireTimer();
    CHECK_FALSE(n->ReadyToFire());
}
