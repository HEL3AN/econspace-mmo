#include <doctest/doctest.h>

#include <fstream>
#include <memory>
#include <string>
#include <vector>

#include "core/Archetype.h"
#include "core/Blueprint.h"
#include "core/Faction.h"
#include "core/Fitting.h"
#include "core/Modules.h"
#include "economy/Resource.h"
#include "entities/NpcShip.h"
#include "entities/Ship.h"
#include "entities/ShipType.h"
#include "sim/ClientSession.h"
#include "sim/PlayerStep.h"
#include "sim/Protocol.h"
#include "sim/Simulation.h"
#include "temp_dir.h"
#include "factions_named.h"

// Energy and ammunition (#619 slice 4, documents/combat_and_flight.md 3.2): one capacitor every
// active module draws on, a railgun that fires from the hold, a shield that waits after a hit --
// the same rules for a pilot's ship and an NPC's, and the dps every siege reckons is what the
// capacitor can keep up.
namespace
{
const std::string DATA = TEST_DATA_DIR;
constexpr float   DT = 1.0f / 60.0f;

struct Scene
{
    Simulation                   sim;
    ClientSession*               s = nullptr;
    std::vector<Proto::TradeAck> acks;
    int                          nextId = 5000;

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
    void         Fly(const std::string& design)
    {
        ShipStats stats;
        REQUIRE(StatsOfDesign(design, stats));
        s->ship->Refit(stats);
    }
    // A target in front of the ship, locked, so every gun that is on has something to fire at.
    NpcShip* Target(float dist = 100.0f)
    {
        auto target = std::make_unique<NpcShip>(Vector2{ dist, 0.0f }, Fac::Pirates(),
                                                NpcRole::Pirate, std::vector<Vector2>{});
        target->SetId(++nextId);
        NpcShip* t = target.get();
        World().entities.push_back(std::move(target));
        s->ship->Teleport({ 0.0f, 0.0f });
        sim.LockTarget(*s, t->GetId());
        for (int i = 0; i < 1200; i++)
            sim.StepPlayerLocks(*s, World(), DT);
        REQUIRE(s->HeldTarget() == t->GetId());
        return t;
    }
};

// The cutter with `n` lasers where it carries two (its hull's own mid sockets), as a player
// would fit it: the design and what flying it means.
bool CutterWith(int lasers, int reactors, ShipStats& out)
{
    const Ships::Catalogue& c = Archetypes::ShipCatalogue();
    const Ships::Design*    hull = c.FindDesign("cutter");
    if (hull == nullptr)
        return false;
    std::vector<Ships::FitLine> fit = Ships::PlayerLines(*hull);
    for (Ships::FitLine& l : fit)
        if (l.module == "weapons.laser")
            l.count = lasers;
    if (reactors > 0)
    {
        Ships::FitLine r;
        r.module = "hull.reactor";
        r.in = "bow";
        r.on = "top";
        r.count = reactors;
        fit.push_back(r);
    }
    Ships::Design d;
    std::string   why;
    if (!Ships::PlayerFit(c, *hull, fit, d, why))
    {
        MESSAGE(why);
        return false;
    }
    return PlayerStats(d, out, why);
}
}  // namespace

TEST_CASE("the capacitor: a cycle spends it, time refills it, and an empty one cannot pay")
{
    std::vector<Ships::ModuleSpec> specs(2);
    for (int i = 0; i < 2; ++i)
    {
        specs[(size_t)i].id = "weapons.laser";
        specs[(size_t)i].kind = Ships::ModuleKind::Weapon;
        specs[(size_t)i].cycle = 0.5f;
        specs[(size_t)i].energy = 6.0f;
        specs[(size_t)i].gun = i;
    }
    Ships::ModuleRuntime r;
    r.Reset(specs, {});
    r.SetCapacitor(10.0f, 4.0f);
    CHECK(r.Energy() == doctest::Approx(10.0f));  // a ship starts full
    r.SetAllOn(Ships::ModuleKind::Weapon, true);
    REQUIRE(r.CanAfford(0));
    r.Begin(0);
    CHECK(r.Energy() == doctest::Approx(4.0f));
    CHECK_FALSE(r.CanAfford(1));  // 4 < 6: it waits
    r.Advance(0.5f);              // +2
    CHECK(r.Energy() == doctest::Approx(6.0f));
    CHECK(r.CanAfford(1));
    r.Advance(100.0f);
    CHECK(r.Energy() == doctest::Approx(10.0f));  // never past the capacity
    CHECK(std::string(Ships::WhyName(Ships::Why::NoEnergy)) == "no energy");
    CHECK(std::string(Ships::WhyName(Ships::Why::NoAmmo)) == "no ammo");
}

TEST_CASE("every stock design is within its capacitor's means, so its dps is what it always was")
{
    REQUIRE(Factions::Load(DATA + "factions.json"));
    Archetypes::Load(DATA + "archetypes.json");
    const Ships::Catalogue& c = Archetypes::ShipCatalogue();
    for (const Ships::Design& d : c.designs)
    {
        Ships::Stats st;
        std::string  why;
        REQUIRE(Ships::Derive(c, d, st, why));
        CHECK_MESSAGE(Ships::EnergyDraw(st.modules) <= st.recharge, d.id);
        CHECK_MESSAGE(st.sustained == doctest::Approx(st.volley), d.id);
        CHECK_MESSAGE(Ships::Dps(st) == doctest::Approx(Ships::BurstDps(st)), d.id);
    }
    // The reference the sieges are measured in: the cruiser's railgun and the base gun, 44 a
    // second.
    Ships::Stats cruiser, cutter;
    std::string  why;
    REQUIRE(Ships::Derive(c, *c.FindDesign("cruiser"), cruiser, why));
    REQUIRE(Ships::Derive(c, *c.FindDesign("cutter"), cutter, why));
    CHECK(Ships::Dps(cruiser) == doctest::Approx(44.0f));
    CHECK(Ships::Dps(cutter) == doctest::Approx(44.0f));
}

TEST_CASE("a fit that outdraws its capacitor is held to what the recharge pays for")
{
    REQUIRE(Factions::Load(DATA + "factions.json"));
    Archetypes::Load(DATA + "archetypes.json");
    ShipStats two, four, fourReactor;
    REQUIRE(CutterWith(2, 0, two));
    REQUIRE(CutterWith(4, 0, four));
    REQUIRE(CutterWith(4, 1, fourReactor));
    const float draw4 = Ships::EnergyDraw(four.modules);
    CHECK(draw4 > four.recharge);
    CHECK(four.sustained < four.damage);  // fewer hull points a second than its volley says
    // Only the lasers are held back: the base gun is free, so a ship can always shoot.
    const float freeShare = four.guns[0].damage;
    CHECK(four.sustained > freeShare);
    CHECK(four.sustained ==
          doctest::Approx(freeShare + (four.damage - freeShare) * four.recharge / draw4));
    CHECK(two.sustained == doctest::Approx(two.damage));
    // A reactor in the socket bought back what the lasers draw: the energy is a part.
    CHECK(fourReactor.energy > four.energy);
    CHECK(fourReactor.recharge > four.recharge);
    CHECK(fourReactor.sustained > four.sustained);
}

TEST_CASE("ammunition and the capacitor are data, and a typo in either is a load error")
{
    REQUIRE(Factions::Load(DATA + "factions.json"));
    nlohmann::json j;
    {
        std::ifstream in(DATA + "ships.json");
        j = nlohmann::json::parse(in);
    }
    Ships::Catalogue c;
    std::string      why;
    REQUIRE(Ships::Parse(j, c, why));
    const Ships::ModulePart* rail = c.FindModule("weapons.railgun");
    REQUIRE(rail != nullptr);
    CHECK(rail->ammo == "Ammunition");
    CHECK(rail->rounds > 0);
    CHECK(c.FindModule("weapons.laser")->energy > 0.0f);
    CHECK(c.FindModule("hull.reactor")->provides.energy > 0.0f);
    CHECK(c.FindModule("hull.shield")->provides.shield > 0.0f);

    nlohmann::json bad = j;
    for (auto& m : bad["modules"])
        if (m["id"] == "weapons.railgun")
            m["ammo"]["good"] = "Unobtainium";
    CHECK_FALSE(Ships::Parse(bad, c, why));
    CHECK(why.find("ammo") != std::string::npos);

    nlohmann::json passive = j;
    for (auto& m : passive["modules"])
        if (m["id"] == "hull.armour")
            m["ammo"] = { { "good", "Ammunition" }, { "rounds", 5 } };
    CHECK_FALSE(Ships::Parse(passive, c, why));

    nlohmann::json rule = j;
    rule["rules"]["shieldDelay"] = -1;
    CHECK_FALSE(Ships::Parse(rule, c, why));
}

TEST_CASE("lasers drain a pilot's capacitor, and a slot that cannot pay says no energy")
{
    Scene     f;
    ShipStats four;
    REQUIRE(CutterWith(4, 0, four));
    f.s->ship->Refit(four);
    NpcShip* t = f.Target();
    f.Act(Proto::Act::Module{ 0, 1, 1, false });  // group 1: the base gun and every laser
    Ships::ModuleRuntime& m = f.s->Mods();
    REQUIRE(m.Size() == 5);  // the base gun and four lasers
    CHECK(m.Energy() == doctest::Approx(four.energy));

    Simulation::PlayerCombatEvents ev;
    float                          low = m.Energy();
    bool                           idled = false;
    for (int i = 0; i < 60 * 40 && !idled; i++)
    {
        t->SetHull(t->GetMaxHull());  // never dies: it is the capacitor being watched
        t->SetArmour(t->GetMaxArmour());
        f.sim.StepPlayerFire(*f.s, f.World(), t->GetId(), DT, &ev);
        low = std::min(low, m.Energy());
        for (size_t k = 1; k < m.Size(); ++k)
            idled = idled || m.State(k).why == Ships::Why::NoEnergy;
    }
    CHECK(low < four.energy * 0.5f);  // it was drawn down...
    CHECK(idled);                     // ...until a gun waited for it
    // The base gun does not: it is free, whatever the pool.
    CHECK(m.State(0).why != Ships::Why::NoEnergy);
    // Left to refill, the guns are back.
    f.Act(Proto::Act::Module{ 0, 1, 0, false });
    for (int i = 0; i < 60 * 20; i++)
        f.sim.StepPlayerFire(*f.s, f.World(), 0, DT, &ev);
    CHECK(m.Energy() == doctest::Approx(four.energy));
}

TEST_CASE(
    "a railgun fires from the hold: a unit of Ammunition loads its rounds, and none fires none")
{
    Scene f;
    f.Fly("raider");
    ResourceType ammo;
    REQUIRE(Goods::Find("Ammunition", ammo));
    NpcShip* t = f.Target(600.0f);
    f.Act(Proto::Act::Module{ 0, 1, 1, false });
    Ships::ModuleRuntime& m = f.s->Mods();
    size_t                rail = 0;
    for (size_t i = 0; i < m.Size(); ++i)
        if (m.Spec(i).id == "weapons.railgun")
            rail = i;
    REQUIRE(rail > 0);
    const int rounds = m.Spec(rail).rounds;
    REQUIRE(rounds > 0);

    // Nothing in the hold: it waits, says so, and the pilot reads -1 -> 0 rounds, not "no gun".
    f.s->ship->ClearCargo();
    CHECK(f.s->AmmoLeft(rail) == 0);
    Simulation::PlayerCombatEvents ev;
    for (int i = 0; i < 60; i++)
        f.sim.StepPlayerFire(*f.s, f.World(), t->GetId(), DT, &ev);
    CHECK(m.State(rail).why == Ships::Why::NoAmmo);
    CHECK(m.State(rail).cycleLeft == 0.0f);

    // Two units: 2 * rounds shots, one after another, then it is dry again. The hold gives a
    // unit up when the gun loads it, so the number the pilot reads falls by one a shot.
    REQUIRE(f.s->ship->AddCargo(ammo, 2));
    CHECK(f.s->AmmoLeft(rail) == 2 * rounds);
    int shots = 0;
    for (int i = 0; i < 60 * 80; i++)
    {
        t->SetHull(t->GetMaxHull());
        t->SetArmour(t->GetMaxArmour());
        const int before = f.s->AmmoLeft(rail);
        f.sim.StepPlayerFire(*f.s, f.World(), t->GetId(), DT, &ev);
        if (f.s->AmmoLeft(rail) < before)
        {
            shots++;
            CHECK(f.s->AmmoLeft(rail) == before - 1);
        }
    }
    CHECK(shots == 2 * rounds);
    CHECK(f.s->ship->GetCargoAmount(ammo) == 0);
    CHECK(m.State(rail).why == Ships::Why::NoAmmo);
}

TEST_CASE("the shield waits after a hit before it refills, on the server and in prediction")
{
    REQUIRE(Factions::Load(DATA + "factions.json"));
    Archetypes::Load(DATA + "archetypes.json");
    const ShipStats& stats = GetShipCatalog()[0].stats;
    REQUIRE(stats.shieldDelay > 0.0f);
    Ship        server({ 0.0f, 0.0f }, stats);
    Ship        client({ 0.0f, 0.0f }, stats);
    const float full = server.GetMaxShields();
    CHECK(server.GetShields() == doctest::Approx(full));

    server.TakeDamage(20.0f, Ships::TypeValues{});
    const float hurt = server.GetShields();
    REQUIRE(hurt < full);
    CHECK(server.GetShieldWait() == doctest::Approx(stats.shieldDelay));

    // The snapshot carries the wait; the client ship, replaying inputs on top of it, waits the
    // same ticks and refills the same amount -- the two never disagree about the shield.
    client.ApplyView(server.GetPosition(), server.GetHeading(), server.GetVelocity(),
                     server.GetHull(), server.GetShields(), server.GetArmour(),
                     server.GetShieldWait());
    Proto::Command idle{};
    const int      waitTicks = (int)(stats.shieldDelay / DT);
    for (int i = 0; i < waitTicks - 2; i++)
    {
        Sim::StepPlayerShip(server, idle, 1.0f, DT);
        Sim::StepPlayerShip(client, idle, 1.0f, DT);
    }
    CHECK(server.GetShields() == doctest::Approx(hurt));  // still waiting
    CHECK(client.GetShields() == doctest::Approx(hurt));
    for (int i = 0; i < 60 * 3; i++)
    {
        Sim::StepPlayerShip(server, idle, 1.0f, DT);
        Sim::StepPlayerShip(client, idle, 1.0f, DT);
    }
    CHECK(server.GetShields() > hurt);
    CHECK(client.GetShields() == doctest::Approx(server.GetShields()));
    CHECK(client.GetShieldWait() == doctest::Approx(server.GetShieldWait()));
}

TEST_CASE("a shield emitter is a part: it adds to the shield every hull has")
{
    REQUIRE(Factions::Load(DATA + "factions.json"));
    Archetypes::Load(DATA + "archetypes.json");
    const Ships::Catalogue& c = Archetypes::ShipCatalogue();
    const Ships::Design*    hull = c.FindDesign("cutter");
    REQUIRE(hull != nullptr);
    std::vector<Ships::FitLine> fit = Ships::PlayerLines(*hull);
    for (Ships::FitLine& l : fit)  // the armour plates' sockets take emitters instead
        if (l.module == "hull.armour")
            l.module = "hull.shield";
    Ships::Design d;
    std::string   why;
    REQUIRE_MESSAGE(Ships::PlayerFit(c, *hull, fit, d, why), why);
    ShipStats plain, shielded;
    REQUIRE(StatsOfDesign("cutter", plain));
    REQUIRE(PlayerStats(d, shielded, why));
    CHECK(shielded.shield > plain.shield);
    CHECK(shielded.shieldRegen > plain.shieldRegen);
    CHECK(plain.shield == doctest::Approx(c.rules.shield));
}

TEST_CASE("an NPC pays for its guns from the capacitor its design has")
{
    Scene f;
    auto  cutter = std::make_unique<NpcShip>(Vector2{ 100.0f, 0.0f }, Fac::Pirates(),
                                             NpcRole::Police, std::vector<Vector2>{});
    const Ships::ModuleRuntime& m = cutter->Modules();
    CHECK(m.Capacity() > 0.0f);
    CHECK(m.Energy() == doctest::Approx(m.Capacity()));
    bool costly = false;
    for (size_t i = 0; i < m.Size(); ++i)
        costly = costly || m.Spec(i).energy > 0.0f;
    CHECK(costly);  // a patrol flies lasers
}

TEST_CASE("the snapshot carries the capacitor, a gun's rounds and the shield's wait")
{
    Proto::Snapshot s;
    s.systemId = "core";
    s.player.energy = 31.5f;
    s.player.maxEnergy = 50.0f;
    s.player.recharge = 9.0f;
    s.player.shieldWait = 2.5f;
    Proto::ModuleView laser{ "weapons.laser", 0, true, 1, 0.5f, 0.25f, "no energy" };
    laser.energy = 2.0f;
    Proto::ModuleView rail{ "weapons.railgun", 0, true, 1, 0.5f, 0.0f, "" };
    rail.ammo = 38;
    s.player.modules = { laser, rail };
    Proto::Snapshot r;
    REQUIRE(Proto::DecodeSnapshot(Proto::EncodeSnapshot(s), r));
    CHECK(r.player.energy == doctest::Approx(31.5f));
    CHECK(r.player.maxEnergy == doctest::Approx(50.0f));
    CHECK(r.player.recharge == doctest::Approx(9.0f));
    CHECK(r.player.shieldWait == doctest::Approx(2.5f));
    REQUIRE(r.player.modules.size() == 2);
    CHECK(r.player.modules[0].why == "no energy");
    CHECK(r.player.modules[0].energy == doctest::Approx(2.0f));
    CHECK(r.player.modules[0].ammo == -1);
    CHECK(r.player.modules[1].ammo == 38);
}

TEST_CASE("module time passes once a tick: a command and a running Attack order share it")
{
    Scene     f;
    ShipStats four;
    REQUIRE(CutterWith(4, 0, four));
    f.s->ship->Refit(four);
    Ships::ModuleRuntime& m = f.s->Mods();
    REQUIRE(m.Size() == 5);
    // Draw the pool down by hand, with nothing on and nothing to shoot at, so only time moves it.
    m.SetAllOn(Ships::ModuleKind::Weapon, false);
    for (size_t i = 1; i < m.Size(); ++i)
        m.Begin(i);
    const float low = m.Energy();
    REQUIRE(low < m.Capacity());
    const float cycle = m.State(1).cycleLeft;
    REQUIRE(cycle > 0.0f);

    Orders::Order o;
    o.kind = Orders::Kind::Attack;
    o.targetId = f.Target(5000.0f)->GetId();  // out of every gun's reach: only time moves the pool
    f.sim.GiveOrder(*f.s, o);
    REQUIRE(f.s->HasRunningOrder());
    m.SetAllOn(Ships::ModuleKind::Weapon, false);  // the order arms them; this test watches time
    const float before = m.Energy();
    const float left = m.State(1).cycleLeft;

    // One world tick, as the host runs it: the client's command, the session's module time, and the
    // order's step. The tick's module time is counted once.
    Simulation::FireMap fires;
    Proto::Command      idle{};
    f.sim.ApplyCommand(*f.s, idle, DT, fires);
    CHECK(m.Energy() == doctest::Approx(before));  // a command does not count the tick
    f.sim.StepPlayerModules(*f.s, DT);
    f.sim.StepPlayerOrder(*f.s, f.World(), DT);
    CHECK(f.s->HasRunningOrder());
    CHECK(f.s->Mods().Energy() - before == doctest::Approx(m.RechargeRate() * DT).epsilon(0.02));
    CHECK(m.State(1).cycleLeft == doctest::Approx(std::max(0.0f, left - DT)));
}
