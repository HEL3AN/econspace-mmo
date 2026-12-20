#include <doctest/doctest.h>

#include "core/Archetype.h"
#include "core/Blueprint.h"
#include "core/Faction.h"
#include "entities/AsteroidField.h"
#include "entities/Derelict.h"
#include "missions/Mission.h"
#include "entities/Ship.h"
#include "entities/ShipType.h"
#include "entities/Structure.h"
#include "sim/ClientSession.h"
#include "sim/Corporation.h"
#include "sim/Protocol.h"
#include "sim/Simulation.h"
#include "sim/WorldRules.h"
#include "temp_dir.h"

#include "goods_named.h"

#include <memory>
#include <variant>
#include <string>

// Server authority: what a verb is allowed to do is decided where it is applied -- a division's
// role rights, a trade's sums, a job's goods, a hidden cache -- never by what a client sends.
namespace
{
constexpr double NOW = 1.8e9;

struct World
{
    Simulation        sim;
    const std::string sys = "core";
    int               depot = 0;

    World()
    {
        REQUIRE(Factions::Load(std::string(TEST_DATA_DIR) + "factions.json"));
        REQUIRE(Archetypes::Load(std::string(TEST_DATA_DIR) + "archetypes.json"));
        REQUIRE(Blueprints::Load(std::string(TEST_DATA_DIR) + "blueprints.json"));
        sim.LoadUniverse(std::string(TEST_WORLD_DIR) + "universe.json");
        sim.Seed(1234u);
        sim.InitGalaxy();
        sim.MaterializeAllSystems(std::string(TEST_WORLD_DIR) + "systems/");
        Corps::Registry& r = sim.Corporations();
        REQUIRE(r.Create("anna", "Deep Haul", "DH", NOW).Ok());
        REQUIRE(r.InviteTo("anna", "boris", { "boris" }, NOW).Ok());
        REQUIRE(r.Join("boris", "DH", NOW).Ok());
        const Blueprint* bp = Blueprints::Find("outpost_market");
        REQUIRE(bp != nullptr);
        auto t = std::make_unique<Structure>(Vector2{ 120000.0f, -300000.0f }, 0.0f, "Depot",
                                             bp->archetype);
        t->SetBlueprint(bp->id);
        depot = sim.AddStatic(sys, std::move(t), Corps::OwnerOf(r.IdOf("anna")));
        REQUIRE(depot != 0);
    }
    Structure& Depot()
    {
        for (const auto& e : sim.SystemById(sys)->entities)
            if (e->GetId() == depot)
                return static_cast<Structure&>(*e);
        FAIL("the depot is gone");
        return static_cast<Structure&>(*sim.SystemById(sys)->entities[0]);
    }
    ClientSession& Docked(const std::string& account)
    {
        ClientSession& s = sim.CreateSession(sys, Vector2{ 0.0f, 0.0f }, GetShipCatalog()[0].stats);
        s.accountName = account;
        s.ship->ClearCargo();
        s.dockedStationId = depot;
        return s;
    }
};
}  // namespace

TEST_CASE("a member cannot sell from a division their role may not take from")
{
    World          w;
    ClientSession& boris = w.Docked("boris");  // a plain member
    // Stock: members put, directors take. Put 20 Iron there as the CEO would.
    w.Depot().Division("stock")->Add(Good::Iron(), 20);
    REQUIRE_FALSE(w.sim.Corporations().MayDivision("anna", "boris", "stock", "take"));
    const double                 before = boris.account.GetMoney();
    std::vector<Proto::TradeAck> acks;
    Proto::Act::Sell             sell;
    sell.type = Good::Iron().Index();
    sell.amount = 20;
    sell.from = "storage:stock";
    w.sim.ApplyAction(boris, sell, acks);
    INFO("stock left " << w.Depot().Division("stock")->Amount(Good::Iron()) << " money " << before
                       << " -> " << boris.account.GetMoney());
    CHECK(w.Depot().Division("stock")->Amount(Good::Iron()) == 20);
    CHECK(boris.account.GetMoney() == doctest::Approx(before));
}

// ---- trade overflow --------------------------------------------------------------------------
#include "gen/Galaxy.h"
#include "entities/Station.h"
#include "factions_named.h"

namespace
{
const std::string SYSTEMS = std::string(TEST_WORLD_DIR) + "systems/";

struct TradeWorld
{
    Simulation  sim;
    std::string home;
    TradeWorld()
    {
        REQUIRE(Factions::Load(std::string(TEST_DATA_DIR) + "factions.json"));
        REQUIRE(Archetypes::Load(std::string(TEST_DATA_DIR) + "archetypes.json"));
        REQUIRE(Blueprints::Load(std::string(TEST_DATA_DIR) + "blueprints.json"));
        sim.LoadUniverse(std::string(TEST_WORLD_DIR) + "universe.json");
        sim.AttachRegion(7, SYSTEMS);
        sim.Seed(1234u);
        sim.InitGalaxy();
        sim.MaterializeAllSystems(SYSTEMS);
        home = sim.Universe().startId;
    }
    ClientSession& Pilot(const std::string& name, double money = 5000.0)
    {
        ClientSession& s =
            sim.CreateSession(home, Vector2{ 0.0f, 0.0f }, GetShipCatalog()[0].stats);
        s.accountName = name;
        s.ship->SetPilotName(name);
        s.account.SetMoney(money);
        for (const auto& e : sim.SystemById(home)->entities)
            if (e->GetKind() == EntityKind::Station &&
                static_cast<const Station&>(*e).GetFaction() == Fac::TradersGuild())
            {
                s.dockedStationId = e->GetId();
                break;
            }
        REQUIRE(s.dockedStationId != 0);
        return s;
    }
    void Act(ClientSession& s, const std::string& action, const std::string& with = "",
             Exchange::Bundle bundle = {}, int rev = 0)
    {
        Proto::Act::Deal d;
        d.action = action;
        d.with = with;
        d.bundle = std::move(bundle);
        d.rev = rev;
        std::vector<Proto::TradeAck> acks;
        sim.ApplyAction(s, d, acks);
    }
};
}  // namespace

TEST_CASE("a trade refuses lines whose total passes what a trade may hold")
{
    TradeWorld     w;
    ClientSession& ann = w.Pilot("ann");
    ClientSession& bob = w.Pilot("bob");
    REQUIRE(ann.ship->AddCargo(Good::Iron(), 40));
    w.Act(ann, "open", "bob");
    w.Act(bob, "open", "ann");
    Exchange::Bundle b;
    b.goods.push_back({ Good::Iron().Index(), 5, "" });
    b.goods.push_back({ Good::Iron().Index(), 2147483647, "" });
    w.Act(ann, "put", "", b);
    const Proto::TradeView v = w.sim.TradeViewFor(ann);
    long long              offered = 0;
    for (const auto& g : v.mine.goods)
        offered += g.amount;
    CHECK(offered >= 0);
    CHECK(offered <= 40);  // never more than the hold had
}

TEST_CASE("oversized lines cannot lower a trade's market fee")
{
    TradeWorld     w;
    ClientSession& ann = w.Pilot("ann");
    ClientSession& bob = w.Pilot("bob");
    REQUIRE(ann.ship->AddCargo(Good::Iron(), 1));
    REQUIRE(bob.ship->AddCargo(Good::Iron(), 1));
    w.Act(ann, "open", "bob");
    w.Act(bob, "open", "ann");
    Exchange::Bundle plain;
    plain.credits = 1000;
    w.Act(ann, "put", "", plain);
    const double honest = w.sim.TradeViewFor(ann).fee;
    for (ClientSession* s : { &ann, &bob })
    {
        Exchange::Bundle b;
        b.goods.push_back({ Good::Iron().Index(), 1, "" });
        b.goods.push_back({ Good::Iron().Index(), 2147483647, "" });
        b.credits = 1000;
        w.Act(*s, "put", "", b);
    }
    const double cheat = w.sim.TradeViewFor(ann).fee;
    INFO("fee honest " << honest << " with wrapped lines " << cheat);
    CHECK(cheat >= honest);
}

TEST_CASE("a member cannot buy into a division their role may not put into")
{
    World w;
    REQUIRE(w.sim.Corporations().SetDivision("anna", "stock", "", "put", "director").Ok());
    ClientSession& boris = w.Docked("boris");
    boris.account.SetMoney(100000.0);
    REQUIRE(w.sim.Corporations().MayDivision("anna", "boris", "stock", "view"));
    REQUIRE_FALSE(w.sim.Corporations().MayDivision("anna", "boris", "stock", "put"));
    std::vector<Proto::TradeAck> acks;
    Proto::Act::Buy              buy;
    buy.type = Good::Iron().Index();
    buy.amount = 5;
    buy.to = "storage:stock";
    w.sim.ApplyAction(boris, buy, acks);
    CHECK(w.Depot().Division("stock")->Amount(Good::Iron()) == 0);
    CHECK(boris.account.GetMoney() == doctest::Approx(100000.0));
}

TEST_CASE("what a pilot takes from a corporation's division by selling is in its journal")
{
    World          w;
    ClientSession& anna = w.Docked("anna");  // the CEO may take
    w.Depot().Division("stock")->Add(Good::Iron(), 20);
    const size_t                 before = w.sim.Corporations().Of("anna")->journal.size();
    std::vector<Proto::TradeAck> acks;
    Proto::Act::Sell             sell;
    sell.type = Good::Iron().Index();
    sell.amount = 8;
    sell.from = "storage:stock";
    w.sim.ApplyAction(anna, sell, acks);
    CHECK(w.Depot().Division("stock")->Amount(Good::Iron()) == 12);
    CHECK(w.sim.Corporations().Of("anna")->journal.size() == before + 1);
}

TEST_CASE("a line of a trade is clamped on the wire to what a trade may hold")
{
    Proto::Act::Deal deal;
    deal.action = "put";
    deal.bundle.goods.push_back({ Good::Iron().Index(), 2000000000, "" });
    Proto::Action back;
    REQUIRE(Proto::DecodeAction(Proto::EncodeAction(deal), back));
    const auto& d = std::get<Proto::Act::Deal>(back);
    REQUIRE(d.bundle.goods.size() == 1);
    CHECK(d.bundle.goods[0].amount == Exchange::MAX_UNITS);
}

namespace
{
// A board of the home station that offers `type`, drawn in a world per seed.
struct Board
{
    std::unique_ptr<TradeWorld> w;
    ClientSession*              ann = nullptr;
    Mission                     offer;
    bool                        found = false;
};

Board BoardWith(MissionType type, double money = 100000.0)
{
    for (unsigned seed = 1; seed < 80; seed++)
    {
        Board b;
        b.w = std::make_unique<TradeWorld>();
        b.ann = &b.w->Pilot("ann", money);
        SetRandomSeed(seed);
        b.w->sim.GenerateDockOffers(*b.ann);
        for (const Mission& m : b.ann->missions.Offers())
            if (m.type == type && !b.found)
            {
                b.offer = m;
                b.found = true;
            }
        if (b.found)
            return b;
    }
    return Board{};
}
}  // namespace

TEST_CASE("a delivery's parcel is loaded into the hold, held back from sale, and handed in")
{
    Board b = BoardWith(MissionType::Delivery);
    REQUIRE(b.found);
    Simulation&    sim = b.w->sim;
    ClientSession& ann = *b.ann;
    const Mission  offer = b.offer;
    REQUIRE(offer.targetCount > 0);  // the card says what will be carried
    CHECK(offer.description.find(ResourceName(offer.resource)) != std::string::npos);
    const int                    held0 = ann.ship->GetCargoAmount(offer.resource);
    std::vector<Proto::TradeAck> acks;

    sim.ApplyAction(ann, Proto::Act::AcceptOffer{ offer.offerId }, acks);
    REQUIRE(ann.missions.Active().size() == 1);
    CHECK(ann.ship->GetCargoAmount(offer.resource) == held0 + offer.targetCount);

    SUBCASE("the reserved units cannot be sold, moved or put into a trade")
    {
        const double     money = ann.account.GetMoney();
        Proto::Act::Sell sell;
        sell.type = offer.resource.Index();
        sell.amount = offer.targetCount;
        sim.ApplyAction(ann, sell, acks);
        CHECK(ann.ship->GetCargoAmount(offer.resource) == held0 + offer.targetCount);
        CHECK(ann.account.GetMoney() == doctest::Approx(money));
        CHECK(sim.MoveGoods(ann, "hold", "hangar", offer.resource.Index(), offer.targetCount,
                            "store") == 0);
        CHECK(ann.ship->GetCargoAmount(offer.resource) == held0 + offer.targetCount);
    }

    SUBCASE("handed in at its destination with the goods, it pays and takes them")
    {
        ann.dockedStationId = offer.destStationId;
        const double money = ann.account.GetMoney();
        REQUIRE(sim.CompleteMission(ann, 0));
        CHECK(ann.account.GetMoney() == doctest::Approx(money + offer.rewardMoney));
        CHECK(ann.ship->GetCargoAmount(offer.resource) == held0);
        CHECK(ann.missions.Active().empty());
    }

    SUBCASE("with the goods gone it fails and pays nothing")
    {
        ann.ship->RemoveCargo(offer.resource, offer.targetCount);
        ann.dockedStationId = offer.destStationId;
        const double money = ann.account.GetMoney();
        CHECK_FALSE(sim.CompleteMission(ann, 0));
        CHECK(ann.account.GetMoney() == doctest::Approx(money));
        CHECK(ann.missions.Active().empty());
    }
}

TEST_CASE("a delivery is not taken without room in the hold for its parcel")
{
    Board b = BoardWith(MissionType::Delivery);
    REQUIRE(b.found);
    ClientSession& ann = *b.ann;
    // Fill the hold with whatever there is room for.
    const ResourceType fill = Good::Iron();
    ann.ship->AddCargo(fill, ann.ship->RoomFor(fill) / Goods::Volume(fill));
    std::vector<Proto::TradeAck> acks;
    const int                    used = ann.ship->GetCargoUsed();
    b.w->sim.ApplyAction(ann, Proto::Act::AcceptOffer{ b.offer.offerId }, acks);
    CHECK(ann.missions.Active().empty());
    CHECK(ann.ship->GetCargoUsed() == used);
}

namespace
{
// The home market's stock of every good set to `share` of its target; every other system's to
// `others` of its own.
void SetStocks(TradeWorld& w, double share, double others)
{
    for (auto& kv : w.sim.Systems())
    {
        SystemState* st = w.sim.SystemById(kv.first);
        for (ResourceType g : AllResourceTypes())
            st->market.SetStock(g, st->market.Target(g) * (kv.first == w.home ? share : others));
    }
}

// An offer of mining on the home station's board, in some world per seed.
bool MiningOffer(TradeWorld& w, ClientSession& ann, Mission& out)
{
    for (unsigned seed = 1; seed < 60; seed++)
    {
        SetRandomSeed(seed);
        // A new draw of the station's work: its offers run out with time.
        w.sim.SetTime(w.sim.Time() + WorldRules::JobRules().offerLife + 1.0);
        w.sim.GenerateDockOffers(ann);
        for (const Mission& m : ann.missions.Offers())
            if (m.type == MissionType::Mining)
            {
                out = m;
                return true;
            }
    }
    return false;
}
}  // namespace

TEST_CASE("an ore job is posted only while the station is short of the ore")
{
    TradeWorld     w;
    ClientSession& ann = w.Pilot("ann", 100000.0);
    SetStocks(w, 2.0, 2.0);  // plenty at home
    for (unsigned seed = 1; seed < 40; seed++)
    {
        SetRandomSeed(seed);
        w.sim.SetTime(w.sim.Time() + WorldRules::JobRules().offerLife + 1.0);
        w.sim.GenerateDockOffers(ann);
        for (const Mission& m : ann.missions.Offers())
            CHECK(m.type != MissionType::Mining);
    }
    SetStocks(w, 0.3, 1.0);
    Mission offer;
    CHECK(MiningOffer(w, ann, offer));
}

TEST_CASE("buying ore at the posting station and handing it in never profits")
{
    TradeWorld     w;
    ClientSession& ann = w.Pilot("ann", 1.0e6);
    SetStocks(w, 0.3, 1.0);
    Mission offer;
    REQUIRE(MiningOffer(w, ann, offer));
    std::vector<Proto::TradeAck> acks;
    const double                 start = ann.account.GetMoney();
    w.sim.ApplyAction(ann, Proto::Act::AcceptOffer{ offer.offerId }, acks);
    REQUIRE(ann.missions.Active().size() == 1);
    Proto::Act::Buy buy;
    buy.type = offer.resource.Index();
    buy.amount = offer.targetCount;
    w.sim.ApplyAction(ann, buy, acks);
    REQUIRE(ann.ship->GetCargoAmount(offer.resource) >= offer.targetCount);
    w.sim.ApplyAction(ann, Proto::Act::CompleteMission{ 0 }, acks);
    CHECK(ann.account.GetMoney() <= start);
}

TEST_CASE("an ore job pays the ore's cost at a nearby market plus the freight quote")
{
    TradeWorld     w;
    ClientSession& ann = w.Pilot("ann", 1.0e6);
    SetStocks(w, 0.1, 3.0);  // dear here, plenty in every neighbour
    Mission offer;
    REQUIRE(MiningOffer(w, ann, offer));
    const SystemState&       here = *w.sim.SystemById(w.home);
    const Simulation::OreJob job = w.sim.OreJobFor(here, offer.resource, offer.targetCount);
    REQUIRE_FALSE(job.from.empty());
    CHECK(job.from != w.home);  // the station itself is never the source
    CHECK(job.haul > 0.0);
    CHECK(job.reward == doctest::Approx(job.source + job.haul).epsilon(0.01).scale(1.0));
    CHECK(offer.rewardMoney == doctest::Approx(job.reward));
    // Brought from there, it profits by about the freight.
    const SystemState& from = *w.sim.SystemById(job.from);
    const double       cost =
        from.market.QuoteBuy(offer.resource, offer.targetCount) * (1.0 + Goods::Rules().fee);
    CHECK(offer.rewardMoney - cost == doctest::Approx(job.haul).epsilon(0.02).scale(1.0));
}

TEST_CASE("a hidden cache is as absent as one that does not exist")
{
    TradeWorld    w;
    const Entity* e = nullptr;
    std::string   at;
    for (const auto& si : w.sim.Universe().systems)
        if (const SystemState* st = w.sim.SystemById(si.id))
            for (const auto& x : st->entities)
                if (e == nullptr && x->GetArchetype() != nullptr &&
                    x->GetArchetype()->id == "derelict.cache")
                {
                    e = x.get();
                    at = si.id;
                }
    REQUIRE(e != nullptr);
    ClientSession& ann = w.Pilot("ann");
    w.sim.ServerEnterSystem(ann, at, ann.systemId);
    ann.dockedStationId = 0;
    ann.ship->SetPosition(e->GetPosition());
    Simulation::Container c;
    std::string           why, whyMissing;
    CHECK_FALSE(w.sim.ContainerOf(ann, "can:" + std::to_string(e->GetId()), c, why));
    CHECK_FALSE(w.sim.ContainerOf(ann, "can:987654", c, whyMissing));
    CHECK(why == "there is no can #" + std::to_string(e->GetId()) + " here");
    CHECK(whyMissing == "there is no can #987654 here");
}

TEST_CASE("a hull is bought only at a shipyard")
{
    TradeWorld     w;
    ClientSession& ann = w.Pilot("ann", 1e9);
    // Dock at the home system's station that has no shipyard, if there is one.
    const Entity* plain = nullptr;
    for (const auto& e : w.sim.SystemById(w.home)->entities)
        if (e->GetKind() == EntityKind::Station && e->GetArchetype() != nullptr &&
            !e->GetArchetype()->Has(Component::Shipyard))
            plain = e.get();
    if (plain == nullptr)
        return;  // every station here has one
    ann.dockedStationId = plain->GetId();
    const size_t                 ships = ann.berths.size();
    std::vector<Proto::TradeAck> acks;
    w.sim.ApplyAction(ann, Proto::Act::BuyShip{ 1 }, acks);
    CHECK(ann.berths.size() == ships);
    CHECK(ann.account.GetMoney() == doctest::Approx(1e9));
}

TEST_CASE("a structure is handed over by the rules of a sale")
{
    World w;
    w.Depot().StartBuilding(
        NOW, NOW + 1000.0);  // still going up: a sale refuses it, and so does a hand-over
    const Corps::Outcome o =
        w.sim.TransferStructure("anna", w.sys, w.depot, "boris", "", { "boris" });
    CHECK_FALSE(o.Ok());
    CHECK(w.Depot().GetOwner() == Corps::OwnerOf(w.sim.Corporations().IdOf("anna")));
}
