#include <doctest/doctest.h>

#include <cmath>
#include <fstream>
#include <string>
#include <vector>

#include "goods_named.h"
#include "core/Archetype.h"
#include "core/Blueprint.h"
#include "core/Faction.h"
#include "economy/Market.h"
#include "economy/Resource.h"
#include "entities/Ship.h"
#include "entities/ShipType.h"
#include "entities/Station.h"
#include "sim/ClientSession.h"
#include "sim/Protocol.h"
#include "sim/SaveSchema.h"
#include "sim/Simulation.h"
#include "sim/WorldRules.h"
#include "temp_dir.h"
#include "factions_named.h"

// The trade loop (#343): goods are data in a chain, a system's market keeps a stock its
// stations make and use, prices follow the stock, and a player buys as well as sells --
// paying the fee everybody pays (#348).

namespace
{
const std::string DATA = TEST_DATA_DIR;

// The goods of data/goods.json for one test, and the three ores again after it: the rest of
// the suite was written against the registry a process starts with.
struct GoodsFile
{
    GoodsFile() { REQUIRE(Goods::Load(DATA + "goods.json")); }
    ~GoodsFile() { Goods::Load(DATA + "goods.json"); }
};

void LoadRegistries()
{
    REQUIRE(Factions::Load(DATA + "factions.json"));
    REQUIRE(Archetypes::Load(DATA + "archetypes.json"));
    REQUIRE(Blueprints::Load(DATA + "blueprints.json"));
}

void StartServer(Simulation& sim, const std::string& worldPath = std::string())
{
    sim.LoadUniverse(std::string(TEST_WORLD_DIR) + "universe.json");
    sim.Seed(1234u);
    if (worldPath.empty() || sim.LoadWorld(worldPath) != Save::Result::Ok)
        sim.InitGalaxy();
    sim.MaterializeAllSystems(std::string(TEST_WORLD_DIR) + "systems/");
}

// The system of the fixture world whose stations refine ore (core has two mining stations).
std::string RefiningSystem(const Simulation& sim)
{
    for (const auto& kv : sim.Systems())
        for (const Recipe& r : kv.second.profile.rates.recipes)
            for (const auto& out : r.out)
                if (out.first == Good::Named("Steel"))
                    return kv.first;
    return std::string();
}

bool Writes(const std::string& path, const std::string& text)
{
    std::ofstream f(path);
    f << text;
    return (bool)f;
}
}  // namespace

TEST_CASE("goods are data: a chain of tiers, and a mistake in the file changes nothing (#343)")
{
    LoadRegistries();  // the chain check below walks Archetypes::All(); load it, don't rely on
                       // another file
    const int n0 = Goods::Count();
    Goods::ResetToBuiltin();
    CHECK(Goods::Count() ==
          3);  // the registry before any load: the three ores of the original game
    {
        GoodsFile file;
        const int n = Goods::Count();
        CHECK(n >= 6);
        CHECK(n <= 40);
        // Every good above the raw tier is made by some station from goods of a lower tier,
        // and every raw one comes from a belt or a planet: the chain has no loose end.
        for (ResourceType g : AllResourceTypes())
        {
            CAPTURE(Goods::Id(g));
            const GoodDef& d = Goods::Def(g);
            CHECK(d.price > 0.0);
            CHECK(Goods::Id(g) == d.id);
            if (d.tier == 0)
            {
                bool grown = d.mined;
                for (const char* planet : { "planet.oceanic", "planet.rocky", "planet.gas" })
                    if (const auto* y = Goods::PlanetYield(planet))
                        for (const auto& a : *y)
                            grown = grown || a.first == g;
                CHECK(grown);
                continue;
            }
            bool made = false;
            for (const Archetype& a : Archetypes::All())
                if (const Industry* ind = Goods::IndustryOf(a.id))
                    for (const Recipe& r : ind->recipes)
                        for (const auto& out : r.out)
                            if (out.first == g)
                            {
                                made = true;
                                for (const auto& in : r.in)
                                    CHECK(Goods::Def(in.first).tier < d.tier);
                            }
            CHECK(made);
        }
        CHECK(Goods::Mined().size() == 3);
        CHECK(Goods::Rules().fee > 0.0);  // #348: a fee for everybody

        // A name reads as the good, and so does an id.
        ResourceType paste;
        REQUIRE(Goods::Find("Repair Paste", paste));
        CHECK(Goods::Id(paste) == "RepairPaste");
        CHECK(ResourceFromName("RepairPaste") == paste);

        // Strict (#191): each of these is refused, and the registry stays the file's.
        const TempDir tmp;
        const char*   bad[] = {
            R"({"goods": [{"id": "Iron", "prise": 10}]})",
            R"({"goods": [{"id": "Iron"}, {"id": "Iron"}]})",
            R"({"goods": [{"id": "Iron"}], "industries": {"x": {"uses": {"Gold": 1}}}})",
            R"({"goods": [{"id": "Iron"}], "industries": {"x": {"recipes": [{"in": {"Iron": 1}}]}}})",
            R"({"goods": [{"id": "Iron", "supply": "far"}]})",
            R"({"goods": []})",
        };
        for (const char* text : bad)
        {
            CAPTURE(text);
            const std::string path = tmp.Path("goods.json");
            REQUIRE(Writes(path, text));
            CHECK_FALSE(Goods::Load(path));
            CHECK_FALSE(Goods::Error().empty());
            CHECK(Goods::Count() == n);
        }
    }
    CHECK(Goods::Count() == n0);  // and the file again once it is done: what every test runs on
}

TEST_CASE("a market's price follows its stock, and its recipes run on what is in stock (#343)")
{
    GoodsFile          file;
    const ResourceType iron = Good::Iron();
    const ResourceType steel = Good::Named("Steel");
    const ResourceType food = Good::Named("Food");

    Market m;
    CHECK(m.Stock(iron) == doctest::Approx(m.Target(iron)));
    CHECK(m.Mid(iron) == doctest::Approx(m.GetBasePrice(iron)));
    CHECK(m.Bid(iron) < m.Ask(iron));  // the spread

    // Buying takes stock and raises the price; the next unit costs more than the first.
    const double firstAsk = m.Ask(iron);
    int          bought = 0;
    const double cost = m.Buy(iron, 100, bought);
    CHECK(bought == 100);
    CHECK(cost > firstAsk * 100.0);
    CHECK(m.Ask(iron) > firstAsk);
    CHECK(m.Stock(iron) == doctest::Approx(m.Target(iron) - 100.0));
    // ...and nobody buys what is not there.
    m.Buy(iron, 1000000, bought);
    CHECK(bought == (int)m.Target(iron) - 100);
    CHECK(m.Stock(iron) < 1.0);
    CHECK(m.Ask(iron) <= m.GetBasePrice(iron) * Goods::Rules().ceiling * 1.06);

    // A refinery turns ore into steel only as far as there is ore, and people eat.
    Market      works;
    MarketRates rates;
    rates.recipes.push_back(Goods::IndustryOf("station.mining_outpost")->recipes[0]);
    rates.use.assign((size_t)Goods::Count(), 0.0);
    rates.use[(size_t)food.Index()] = 8.0;
    works.SetStock(iron, 30.0);
    works.SetStock(steel, 0.0);  // a recipe runs only where its output is worth more (#566)
    const double steelBefore = works.Stock(steel);
    const double foodBefore = works.Stock(food);
    works.Step(rates, 1.0);  // an hour
    CHECK(works.Stock(iron) == doctest::Approx(0.0));
    CHECK(works.Stock(steel) == doctest::Approx(steelBefore + 10.0));  // 30 ore, 3 a bar
    CHECK(works.Stock(food) == doctest::Approx(foodBefore - 8.0));
    // With no ore, nothing more is made -- and nothing brings ore but a hauler (#343).
    works.Step(rates, 1.0);
    CHECK(works.Stock(steel) == doctest::Approx(steelBefore + 10.0));
    CHECK(works.Stock(iron) == doctest::Approx(0.0));

    // A hauler carries ore from a market that has plenty to this one, which has none: as much
    // as still pays, and never so much that the gap closes.
    Market plenty;
    plenty.SetStock(iron, plenty.Target(iron) * 4.0);
    const int cap = (int)Goods::Rules().haulCargo;
    REQUIRE(cap > 0);
    const int n = HaulAmount(plenty, works, iron, cap);
    CHECK(n > 0);
    CHECK(n <= cap);
    bought = 0;
    plenty.Buy(iron, n, bought);
    works.Sell(iron, n);
    CHECK(works.Bid(iron) * (1.0 - Goods::Rules().fee) >
          plenty.Ask(iron) * (1.0 + Goods::Rules().fee));
    // Nothing is carried the wrong way, nor between two markets alike.
    CHECK(HaulAmount(works, plenty, iron, cap) == 0);
    CHECK(HaulAmount(Market(), Market(), iron, cap) == 0);
}

TEST_CASE("a recipe idles at its output's target, and keeps back what an order needs (#584)")
{
    GoodsFile          file;
    const ResourceType iron = Good::Iron();
    const ResourceType steel = Good::Named("Steel");
    MarketRates        rates;
    rates.recipes.push_back(Goods::IndustryOf("station.mining_outpost")->recipes[0]);
    rates.use.assign((size_t)Goods::Count(), 0.0);

    // Steel on the shelf at its target: the Iron is left where it is, though it would pay.
    Market full;
    full.SetStock(iron, 300.0);
    full.SetStock(steel, full.Target(steel));
    full.Step(rates, 1.0);
    CHECK(full.Stock(iron) == doctest::Approx(300.0));
    CHECK(full.Stock(steel) == doctest::Approx(full.Target(steel)));
    // Below it, the same recipe runs.
    full.SetStock(steel, 0.0);
    full.Step(rates, 1.0);
    CHECK(full.Stock(iron) < 300.0);

    // An open order's Iron is not made into Steel: the recipes take only what is above it.
    Market held;
    held.SetStock(iron, 100.0);
    held.SetStock(steel, 0.0);
    held.Reserve(iron, 80.0);
    held.Step(rates, 1.0);
    CHECK(held.Stock(iron) == doctest::Approx(80.0));
    CHECK(held.Stock(steel) == doctest::Approx(20.0 / 3.0));
    held.ClearReserve();
    held.Step(rates, 1.0);  // the recipe's own rate (20 cycles, 60 ore) is all it takes
    CHECK(held.Stock(iron) == doctest::Approx(20.0));
}

TEST_CASE("a client's quote of several units is the market's own (#572)")
{
    GoodsFile          file;
    const ResourceType iron = Good::Named("Iron");
    Market             m;
    // A thin shelf, where every unit moves the price: what a client rebuilds from the shelf and
    // the target the snapshot carries is what the market quotes.
    m.SetStock(iron, m.TargetOf(iron) * 0.6);
    for (int n : { 1, 3, 6, 9 })
        CHECK(Goods::QuoteBuyOn(m.GetBasePrice(iron), m.TargetOf(iron), m.Stock(iron), n) ==
              doctest::Approx(m.QuoteBuy(iron, n)));
}

TEST_CASE("buying at a station: the stock, the hold and the money decide, and the fee is paid "
          "(#343, #348)")
{
    GoodsFile file;
    LoadRegistries();
    Simulation sim;
    StartServer(sim);
    ClientSession& s =
        sim.CreateSession(sim.Universe().startId, Vector2{ 0.0f, 0.0f }, GetShipCatalog()[0].stats);
    SystemState& st = *sim.SystemOf(s);
    auto         station = std::make_unique<Station>(Vector2{ 0.0f, 0.0f }, 60.0f, "Depot",
                                                     Fac::TradersGuild(), StationRole::TradeHub);
    station->SetId(990001);
    st.entities.push_back(std::move(station));
    REQUIRE(sim.StepPlayerDock(s, st) == 990001);

    const ResourceType food = Good::Named("Food");
    s.account.SetMoney(10000.0);
    const double                      quote = st.market.QuoteBuy(food, 10);
    const double                      stock = st.market.Stock(food);
    const Simulation::PlayerBuyResult r = sim.StepPlayerBuy(s, st, food.Index(), 10);
    CHECK(r.bought == 10);
    CHECK(r.fee == doctest::Approx(quote * Goods::Rules().fee));
    CHECK(r.cost == doctest::Approx(quote * (1.0 + Goods::Rules().fee)));
    CHECK(s.account.GetMoney() == doctest::Approx(10000.0 - r.cost));
    CHECK(s.ship->GetCargoAmount(food) == 10);
    CHECK(st.market.Stock(food) == doctest::Approx(stock - 10.0));

    // Sold straight back, it fetches less than it cost: the spread and two fees.
    const Simulation::PlayerSellResult back = sim.StepPlayerSell(s, st, food.Index(), 10);
    CHECK(back.sold == 10);
    CHECK(back.fee > 0.0);
    CHECK(back.revenue < r.cost);
    CHECK(s.ship->GetCargoAmount(food) == 0);

    SUBCASE("as many as the money pays for")
    {
        s.account.SetMoney(st.market.Ask(food) * 3.5);
        const auto some = sim.StepPlayerBuy(s, st, food.Index(), 100);
        CHECK(some.bought >= 2);
        CHECK(some.bought <= 3);
        CHECK(s.account.GetMoney() >= 0.0);
    }
    SUBCASE("as many as the hold takes")
    {
        s.ship->AddCargo(Good::Iron(), (s.ship->GetCargoCapacity() - 4 * Goods::Volume(food)) /
                                           Goods::Volume(Good::Iron()));
        CHECK(sim.StepPlayerBuy(s, st, food.Index(), 100).bought == 4);
        const int seq = s.LastEventSeq();
        CHECK(sim.StepPlayerBuy(s, st, food.Index(), 1).bought == 0);
        bool said = false;
        for (const Ev::Event& e : s.EventsSince(seq))
            said = said || e.text.find("hold is full") != std::string::npos;
        CHECK(said);
    }
    SUBCASE("nothing in open space")
    {
        sim.StepPlayerUndock(s);
        CHECK(sim.StepPlayerBuy(s, st, food.Index(), 5).bought == 0);
        CHECK(s.ship->GetCargoAmount(food) == 0);
    }
}

TEST_CASE("stations make and use goods in the coarse pass, and the stock outlives a restart "
          "(#343)")
{
    GoodsFile file;
    LoadRegistries();
    const TempDir      tmp;
    const std::string  path = tmp.Path("world.json");
    const ResourceType steel = Good::Named("Steel");
    std::string        refinery;
    double             stock = 0.0;
    // Factions buy their guns at these markets (#464): with no money, they leave the steel to
    // pile up, which is what this case watches.
    const WorldRules::Styles rich = WorldRules::StyleRules();
    WorldRules::Styles       poor = rich;
    poor.holdingIncome = 0.0;
    WorldRules::SetStyleRules(poor);
    struct Restore
    {
        WorldRules::Styles was;
        ~Restore() { WorldRules::SetStyleRules(was); }
    } restore{ rich };
    {
        Simulation sim;
        StartServer(sim);
        refinery = RefiningSystem(sim);
        REQUIRE_FALSE(refinery.empty());
        // A yard in the same system would draw steel into modules (#472 slice 10); this case
        // watches the refinery alone.
        {
            std::vector<Recipe>& all = sim.SystemById(refinery)->profile.rates.recipes;
            all.erase(std::remove_if(all.begin(), all.end(),
                                     [](const Recipe& r)
                                     {
                                         for (const auto& out : r.out)
                                             if (Goods::Def(out.first).IsModule())
                                                 return true;
                                         return false;
                                     }),
                      all.end());
        }
        const SystemState& st = *sim.SystemById(refinery);
        CHECK(st.profile.belts > 0);  // its belts, which the coarse pass asks itself (#348)
        // Half an hour of the world with nobody in it: the refineries run on the belts' ore,
        // and the steel piles up past what the market keeps, cheaper for it.
        for (int i = 0; i < 900; i++)
            sim.MaintainWorld(2.0f);
        CHECK(st.market.Stock(steel) > st.market.Target(steel));
        CHECK(st.market.Mid(steel) < st.market.GetBasePrice(steel));
        stock = st.market.Stock(steel);
        REQUIRE(sim.SaveWorld(path));
    }
    Simulation again;
    StartServer(again, path);
    CHECK(again.SystemById(refinery)->market.Stock(steel) == doctest::Approx(stock).epsilon(1e-3));
}

TEST_CASE("an account's hold keeps any good by its id (#343)")
{
    GoodsFile file;
    LoadRegistries();
    Simulation sim;
    StartServer(sim);
    ClientSession& s =
        sim.CreateSession(sim.Universe().startId, Vector2{ 0.0f, 0.0f }, GetShipCatalog()[0].stats);
    const ResourceType medicine = Good::Named("Medicine");
    REQUIRE(s.ship->AddCargo(medicine, 6));
    const TempDir     tmp;
    const std::string path = tmp.Path("account.json");
    REQUIRE(sim.SaveAccount(s, path));
    {
        std::ifstream     f(path);
        const std::string text((std::istreambuf_iterator<char>(f)),
                               std::istreambuf_iterator<char>());
        CHECK(text.find("\"Medicine\"") != std::string::npos);
    }
    ClientSession& back =
        sim.CreateSession(sim.Universe().startId, Vector2{ 0.0f, 0.0f }, GetShipCatalog()[0].stats);
    REQUIRE(sim.LoadAccount(back, path) == Save::Result::Ok);
    CHECK(back.ship->GetCargoAmount(medicine) == 6);
    CHECK(back.ship->GetCargoAmount(Good::Iron()) == 0);  // not read as ore, as version 5 would
    CHECK(Save::ACCOUNT_VERSION >= 6);
}

TEST_CASE("the wire carries a purchase and the market's bid, ask and stock (#343)")
{
    GoodsFile       file;
    Proto::Act::Buy c;
    c.type = Good::Named("Ammunition").Index();
    c.amount = 12;
    Proto::Action back;
    REQUIRE(Proto::DecodeAction(Proto::EncodeAction(c), back));
    REQUIRE(std::holds_alternative<Proto::Act::Buy>(back));
    CHECK(std::get<Proto::Act::Buy>(back).type == c.type);
    CHECK(std::get<Proto::Act::Buy>(back).amount == 12);
    // A good the registry does not have is no purchase, not a purchase of another one.
    c.type = Goods::Count();
    REQUIRE(Proto::DecodeAction(Proto::EncodeAction(c), back));
    REQUIRE(std::holds_alternative<Proto::Act::Buy>(back));
    CHECK(std::get<Proto::Act::Buy>(back).type == -1);

    Proto::Snapshot s;
    s.systemId = "core";
    s.marketPrices = { 9.5f, 14.25f };
    s.marketAsk = { 10.5f, 15.75f };
    s.marketStock = { 400, 0 };
    s.marketTarget = { 500, 60 };
    s.marketMakes = { 0, 1 };
    s.tradeAcks.push_back(Proto::TradeAck{ 1, 0, 0.0, 0.0, 5, 80.0, 1.6 });
    Proto::Snapshot r;
    REQUIRE(Proto::DecodeSnapshot(Proto::EncodeSnapshot(s), r));
    REQUIRE(r.marketPrices.size() == 2);
    CHECK(r.marketAsk[1] == doctest::Approx(15.75f));
    CHECK(r.marketStock[0] == 400);
    CHECK(r.marketStock[1] == 0);
    REQUIRE(r.marketTarget.size() == 2);
    CHECK(r.marketTarget[0] == 500);
    REQUIRE(r.marketMakes.size() == 2);
    CHECK(r.marketMakes[1] == 1);
    REQUIRE(r.tradeAcks.size() == 1);
    CHECK(r.tradeAcks[0].bought == 5);
    CHECK(r.tradeAcks[0].cost == doctest::Approx(80.0));
    CHECK(r.tradeAcks[0].fee == doctest::Approx(1.6));
}

TEST_CASE("modules are goods: made by a yard's recipe, scarce everywhere else (#472 slice 10)")
{
    GoodsFile          file;
    const ResourceType laser = Good::Named("weapons.laser");
    const GoodDef&     def = Goods::Def(laser);
    REQUIRE(def.IsModule());
    CHECK(def.module == "weapons.laser");
    // Its price is its parts' at their base prices times the yard margin, never typed.
    double parts = 0.0;
    for (const auto& [g, n] : def.parts)
        parts += n * Goods::Def(g).price;
    CHECK(def.price == doctest::Approx(std::round(parts * Goods::Rules().moduleMargin)));

    // A new market has none on its shelf, and the price at no stock is the ceiling: finite,
    // so the haulers have a gap to carry a yard's stock into.
    Market m;
    CHECK(m.Stock(laser) == doctest::Approx(0.0));
    CHECK(std::isfinite(m.Ask(laser)));
    CHECK(m.Mid(laser) == doctest::Approx(def.price * Goods::Rules().ceiling));
    int bought = 0;
    CHECK(m.Buy(laser, 1, bought) == doctest::Approx(0.0));
    CHECK(bought == 0);

    // The shipyard's recipe makes it from its parts, and stops at the cap every recipe has.
    const Industry* yard = Goods::IndustryOf("station.shipyard");
    REQUIRE(yard != nullptr);
    MarketRates rates;
    rates.recipes = yard->recipes;
    bool makesLaser = false;
    for (const Recipe& r : rates.recipes)
        for (const auto& out : r.out)
            makesLaser = makesLaser || out.first == laser;
    CHECK(makesLaser);
    // A bare shelf has no Crystal to share among every part the yard makes: the laser's own
    // recipe is what is stepped here.
    {
        std::vector<Recipe> mine;
        for (const Recipe& r : rates.recipes)
            for (const auto& out : r.out)
                if (out.first == laser)
                    mine.push_back(r);
        rates.recipes = mine;
    }
    m.Step(rates, 10.0);
    CHECK(m.Stock(laser) > 0.0);
    for (int i = 0; i < 200; i++)
        m.Step(rates, 10.0);
    CHECK(m.Stock(laser) <= m.Target(laser) * 10.0 + 1e-9);

    // A market without the recipe never makes one, and a yard's own starts with it on the shelf.
    Market other;
    other.Step(MarketRates{}, 100.0);
    CHECK(other.Stock(laser) == doctest::Approx(0.0));
    Market fresh;
    fresh.SetMarkets(1, &rates);
    CHECK(fresh.Stock(laser) == doctest::Approx(fresh.Target(laser)));
}

TEST_CASE("a module in goods.json names its part and its parts, and nothing else (#472)")
{
    const TempDir     tmp;
    const std::string path = tmp.Path("goods.json");
    auto              write = [&](const std::string& good)
    {
        std::ofstream f(path);
        f << R"({"goods":[{"id":"Iron","price":10,"stock":100,"mined":true},)" << good << "]}";
    };
    write(R"({"id":"m","module":"x.y","parts":{"Iron":2},"stock":4})");
    CHECK(Goods::Load(path));
    CHECK(Goods::Def(Good::Named("m")).price > 0.0);
    write(R"({"id":"m","module":"x.y","stock":4})");  // no parts
    CHECK_FALSE(Goods::Load(path));
    write(R"({"id":"m","module":"x.y","parts":{"Iron":2},"price":9,"stock":4})");  // a typed price
    CHECK_FALSE(Goods::Load(path));
    write(R"({"id":"m","parts":{"Iron":2},"stock":4})");  // parts of no module
    CHECK_FALSE(Goods::Load(path));
    write(R"({"id":"m","module":"x.y","parts":{"Nothing":2},"stock":4})");
    CHECK_FALSE(Goods::Load(path));
    Goods::Load(DATA + "goods.json");
}

TEST_CASE("a recipe runs only while its output is worth more than its inputs, fee included (#566)")
{
    GoodsFile          file;
    const ResourceType laser = Good::Named("weapons.laser");
    const ResourceType crystal = Good::Named("Crystal"), circuits = Good::Named("Circuits");
    const Industry*    yard = Goods::IndustryOf("station.shipyard");
    REQUIRE(yard != nullptr);
    MarketRates rates;
    for (const Recipe& r : yard->recipes)
        for (const auto& out : r.out)
            if (out.first == laser)
                rates.recipes.push_back(r);
    REQUIRE_FALSE(rates.recipes.empty());

    // Lasers dear (none on the shelf), the parts plentiful: it makes them.
    Market m;
    m.SetStock(crystal, m.Target(crystal));
    m.SetStock(circuits, m.Target(circuits));
    m.SetStock(laser, 0.0);
    const double crystalBefore = m.Stock(crystal);
    m.Step(rates, 1.0);
    CHECK(m.Stock(laser) > 0.0);
    CHECK(m.Stock(crystal) < crystalBefore);

    // Lasers at the cap, the price on the floor, worth less than their parts: it stops, and
    // the parts stay where they are.
    Market full;
    full.SetStock(crystal, full.Target(crystal));
    full.SetStock(circuits, full.Target(circuits));
    full.SetStock(laser, full.Target(laser) * 10.0);
    const double circuitsBefore = full.Stock(circuits);
    full.Step(rates, 1.0);
    CHECK(full.Stock(circuits) == doctest::Approx(circuitsBefore));
    CHECK(full.Stock(laser) == doctest::Approx(full.Target(laser) * 10.0));
}

TEST_CASE("a yard nobody buys from stops drawing Iron: the modules it makes pay less than their "
          "parts once the shelf is full (#566)")
{
    GoodsFile       file;
    const Industry* yard = Goods::IndustryOf("station.shipyard");
    REQUIRE(yard != nullptr);
    MarketRates rates;
    rates.recipes = yard->recipes;
    const ResourceType iron = Good::Named("Iron");
    // Every part is kept at its target by whoever supplies it: what is measured is what the
    // yard draws, hour by hour, with no ship ever bought.
    Market m;
    double early = 0.0, late = 0.0;
    for (int hour = 0; hour < 400; hour++)
    {
        for (ResourceType g : AllResourceTypes())
            if (!Goods::Def(g).IsModule())
                m.SetStock(g, m.Target(g));
        const double before = m.Stock(iron);
        m.Step(rates, 1.0);
        (hour < 100 ? early : hour >= 300 ? late : early) += before - m.Stock(iron);
    }
    MESSAGE("a yard's Iron draw: " << early << " in its first 300 hours, " << late
                                   << " in the last 100");
    CHECK(early > 0.0);
    CHECK(late < 0.05 * early);  // it has stopped; before, it drew on for ever
}
