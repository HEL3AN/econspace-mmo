#include <doctest/doctest.h>

#include "core/Archetype.h"
#include "core/Blueprint.h"
#include "core/Faction.h"
#include "entities/Ship.h"
#include "entities/ShipType.h"
#include "entities/Station.h"
#include "entities/Structure.h"
#include "gen/Galaxy.h"
#include "gen/Region.h"
#include "sim/Corporation.h"
#include "sim/Observation.h"
#include "sim/FactionMind.h"
#include "sim/Protocol.h"
#include "sim/Simulation.h"
#include "sim/WorldRules.h"

#include "sim/SaveSchema.h"

#include "factions_named.h"
#include "temp_dir.h"
#include "goods_named.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstdint>
#include <fstream>
#include <string>
#include <vector>

// Exchange between pilots (#473, documents/player_exchange.md), slice 1: a direct trade of goods,
// credits and charts between two pilots docked at one station. The server is the escrow: what a
// side confirms is what it saw, the swap is all or nothing, nothing is made or lost, and a chart
// is a copy that says where it came from.

namespace
{

const std::string SYSTEMS = std::string(TEST_WORLD_DIR) + "systems/";

struct World
{
    Simulation  sim;
    std::string home, entry, deeper;

    World()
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
        for (const auto& l : sim.Universe().links)
            if (l.a == home && Gen::DepthOf(l.b) == 1)
                entry = l.b;
            else if (l.b == home && Gen::DepthOf(l.a) == 1)
                entry = l.a;
        for (const auto& l : sim.Universe().links)
            if ((l.a == entry || l.b == entry) && Gen::DepthOf(l.a == entry ? l.b : l.a) == 2)
                deeper = l.a == entry ? l.b : l.a;
        REQUIRE_FALSE(entry.empty());
        REQUIRE_FALSE(deeper.empty());
        for (FactionId f : Factions::All())
            sim.MindOf(f).intel.erase(deeper);
    }

    ClientSession& Pilot(const std::string& name, double money = 5000.0)
    {
        ClientSession& s =
            sim.CreateSession(home, Vector2{ 0.0f, 0.0f }, GetShipCatalog()[0].stats);
        s.accountName = name;
        s.ship->SetPilotName(name);
        s.account.SetMoney(money);
        return s;
    }

    int GuildStation()
    {
        for (const auto& e : sim.SystemById(home)->entities)
            if (e->GetKind() == EntityKind::Station &&
                static_cast<const Station&>(*e).GetFaction() == Fac::TradersGuild())
                return e->GetId();
        return 0;
    }

    void Dock(ClientSession& s)
    {
        s.dockedStationId = GuildStation();
        REQUIRE(s.dockedStationId != 0);
    }

    void Visit(ClientSession& s, const std::string& system)
    {
        s.dockedStationId = 0;
        sim.ServerEnterSystem(s, system, s.systemId);
        sim.MaintainWorld(2.0f);
        sim.ServerEnterSystem(s, home, system);
        sim.MaintainWorld(2.0f);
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

    // Both ask for each other: an open trade.
    void Open(ClientSession& a, ClientSession& b)
    {
        Act(a, "open", b.accountName);
        Act(b, "open", a.accountName);
        REQUIRE(sim.TradeViewFor(a).with == b.accountName);
    }

    int Rev(const ClientSession& s) { return sim.TradeViewFor(s).rev; }

    void Confirm(ClientSession& s) { Act(s, "confirm", "", {}, Rev(s)); }

    static Exchange::Bundle Of(ResourceType t, int n)
    {
        Exchange::Bundle b;
        b.goods.push_back({ t.Index(), n, "" });
        return b;
    }
    static Exchange::Bundle Credits(long long c)
    {
        Exchange::Bundle b;
        b.credits = c;
        return b;
    }
};

bool Told(const ClientSession& s, const std::string& text)
{
    for (const Ev::Event& e : s.journal)
        if (e.text.find(text) != std::string::npos)
            return true;
    return false;
}

}  // namespace

TEST_CASE("a direct trade moves goods and credits at once, when both have confirmed (#473)")
{
    World          w;
    ClientSession& ann = w.Pilot("ann");
    ClientSession& bob = w.Pilot("bob");
    w.Dock(ann);
    w.Dock(bob);
    REQUIRE(ann.ship->AddCargo(Good::Iron(), 40));

    // A trade opens only when both ask.
    w.Act(ann, "open", "bob");
    CHECK(w.sim.TradeViewFor(ann).asking == "bob");
    CHECK(w.sim.TradeViewFor(bob).invites == std::vector<std::string>{ "ann" });
    CHECK(w.sim.TradeViewFor(ann).with.empty());
    w.Act(bob, "open", "ann");
    CHECK(w.sim.TradeViewFor(ann).with == "bob");
    CHECK(w.sim.TradeViewFor(bob).with == "ann");

    w.Act(ann, "put", "", w.Of(Good::Iron(), 25));
    w.Act(bob, "put", "", w.Credits(500));
    // The server describes both sides to both.
    const Proto::TradeView v = w.sim.TradeViewFor(bob);
    REQUIRE(v.theirs.goods.size() == 1);
    CHECK(v.theirs.goods[0].amount == 25);
    CHECK(v.mine.credits == 500);

    // ...and over the wire, in the snapshot.
    Proto::Snapshot snap = w.sim.BuildSnapshot(bob, bob.systemId);
    Proto::Snapshot back;
    REQUIRE(Proto::DecodeSnapshot(Proto::EncodeSnapshot(snap), back));
    CHECK(back.player.trade.with == "ann");
    CHECK(back.player.trade.rev == v.rev);
    CHECK(back.player.trade.mine.credits == 500);
    REQUIRE(back.player.trade.theirs.goods.size() == 1);
    CHECK(back.player.trade.theirs.goods[0].amount == 25);

    const double annMoney = ann.account.GetMoney(), bobMoney = bob.account.GetMoney();
    const double treasury = w.sim.MindOf(Fac::TradersGuild()).treasury;
    w.Confirm(ann);
    // Nothing has moved while one side has not confirmed.
    CHECK(ann.ship->GetCargoAmount(Good::Iron()) == 40);
    CHECK(bob.ship->GetCargoAmount(Good::Iron()) == 0);
    w.Confirm(bob);

    CHECK(ann.ship->GetCargoAmount(Good::Iron()) == 15);
    CHECK(bob.ship->GetCargoAmount(Good::Iron()) == 25);
    const double fee = w.sim.TradeViewFor(ann).fee;  // each side's half, as it was shown
    (void)fee;
    // The fee went to the station's owner, and what the pilots paid is what it received.
    const double feePaid = w.sim.MindOf(Fac::TradersGuild()).treasury - treasury;
    CHECK(feePaid > 0.0);
    CHECK(ann.account.GetMoney() + bob.account.GetMoney() + feePaid ==
          doctest::Approx(annMoney + bobMoney));
    CHECK(ann.account.GetMoney() == doctest::Approx(annMoney + 500.0 - feePaid / 2.0));
    CHECK(bob.account.GetMoney() == doctest::Approx(bobMoney - 500.0 - feePaid / 2.0));
    CHECK(Told(ann, "Trade with bob done"));
    CHECK(Told(bob, "Trade with ann done"));
    CHECK_FALSE(w.sim.TakeTradeLog().empty());
    // The trade stays open and empty: the revision has moved on.
    CHECK(w.sim.TradeViewFor(ann).mine.goods.empty());
}

TEST_CASE("both pilots see the fractional share of the market fee they paid (#704)")
{
    World          w;
    ClientSession& ann = w.Pilot("ann", 1000);
    ClientSession& bob = w.Pilot("bob", 1000);
    w.Dock(ann);
    w.Dock(bob);
    w.Open(ann, bob);
    w.Act(ann, "put", "", w.Credits(75));
    const auto trade = w.sim.TradeViewFor(bob);
    REQUIRE(trade.fee == doctest::Approx(0.75));
    CHECK(Obs::DescribeTrade(trade).find("fee 0.75 cr each") != std::string::npos);
    w.Confirm(ann);
    w.Confirm(bob);

    CHECK(ann.account.GetMoney() == doctest::Approx(1000 - 75 - 0.75));
    CHECK(bob.account.GetMoney() == doctest::Approx(1000 + 75 - 0.75));
    CHECK(Told(ann, "Fee 0.75 cr each."));
    CHECK(Told(bob, "Fee 0.75 cr each."));
}

TEST_CASE("what is confirmed is what was seen: a change un-confirms both, an old revision is "
          "refused (#473)")
{
    World          w;
    ClientSession& ann = w.Pilot("ann");
    ClientSession& bob = w.Pilot("bob");
    w.Dock(ann);
    w.Dock(bob);
    REQUIRE(ann.ship->AddCargo(Good::Iron(), 40));
    w.Open(ann, bob);
    w.Act(ann, "put", "", w.Of(Good::Iron(), 10));
    const int seen = w.Rev(bob);

    w.Confirm(ann);
    CHECK(w.sim.TradeViewFor(bob).theirs.confirmed);
    // Ann swaps the offer after Bob looked: both are un-confirmed, the revision moves.
    w.Act(ann, "withdraw", "", w.Of(Good::Iron(), 10));
    w.Act(ann, "put", "", w.Of(Good::Iron(), 1));
    CHECK_FALSE(w.sim.TradeViewFor(bob).theirs.confirmed);
    CHECK(w.Rev(bob) != seen);

    // Bob's confirm of what he saw is refused -- even from a client that never looked again.
    w.Act(bob, "confirm", "", {}, seen);
    CHECK(Told(bob, "the offer changed"));
    CHECK_FALSE(w.sim.TradeViewFor(bob).mine.confirmed);
    CHECK(ann.ship->GetCargoAmount(Good::Iron()) == 40);
    CHECK(bob.ship->GetCargoAmount(Good::Iron()) == 0);
}

TEST_CASE("taking back a trade line keeps the same good from another container (#704)")
{
    World          w;
    ClientSession& ann = w.Pilot("ann");
    ClientSession& bob = w.Pilot("bob");
    w.Dock(ann);
    w.Dock(bob);
    const int iron = Good::Iron().Index();
    REQUIRE(ann.ship->AddCargo(Good::Iron(), 20));
    REQUIRE(w.sim.MoveGoods(ann, "hold", "hangar", iron, 8) == 8);
    w.Open(ann, bob);
    w.Act(ann, "put", "", w.Of(Good::Iron(), 12));
    Exchange::Bundle stored;
    stored.goods.push_back({ iron, 8, "hangar" });
    w.Act(ann, "put", "", stored);
    w.Act(bob, "put", "", w.Credits(100));
    w.Confirm(bob);

    // Take back the exact line Ann sees, including the source of the drag from Cargo.
    const auto before = w.sim.TradeViewFor(ann);
    REQUIRE(before.theirs.confirmed);
    REQUIRE(before.mine.goods.size() == 2);
    Exchange::Bundle back;
    for (const auto& g : before.mine.goods)
        if (g.from == "hangar")
            back.goods.push_back(g);
    REQUIRE(back.goods.size() == 1);
    w.Act(ann, "withdraw", "", back);
    const auto after = w.sim.TradeViewFor(bob);
    CHECK(after.rev != before.rev);
    CHECK_FALSE(after.mine.confirmed);
    CHECK(after.mine.credits == 100);
    REQUIRE(after.theirs.goods.size() == 1);
    CHECK(after.theirs.goods[0].from == "hold");
    CHECK(after.theirs.goods[0].amount == 12);

    w.Act(ann, "cancel");
    CHECK(w.sim.TradeViewFor(bob).with.empty());
    CHECK(ann.ship->GetCargoAmount(Good::Iron()) == 12);
    CHECK(w.sim.HangarViewFor(ann).goods[(size_t)iron] == 8);
}

TEST_CASE("a trade that fails a check changes nothing, and says why (#473)")
{
    World          w;
    ClientSession& ann = w.Pilot("ann");
    ClientSession& bob = w.Pilot("bob", 100.0);
    w.Dock(ann);
    w.Dock(bob);
    REQUIRE(ann.ship->AddCargo(Good::Iron(), 20));
    w.Open(ann, bob);

    // More than a pilot has is refused at the offer.
    w.Act(ann, "put", "", w.Of(Good::Iron(), 21));
    CHECK(w.sim.TradeViewFor(ann).mine.goods.empty());
    w.Act(bob, "put", "", w.Credits(101));
    CHECK(w.sim.TradeViewFor(bob).mine.credits == 0);

    // What was offered is gone by the time it is confirmed: the whole trade is off.
    w.Act(ann, "put", "", w.Of(Good::Iron(), 20));
    w.Act(bob, "put", "", w.Credits(50));
    REQUIRE(w.sim.MoveGoods(ann, "hold", "hangar", Good::Iron().Index(), 20) == 20);
    w.Confirm(bob);
    CHECK(Told(bob, "no longer has 20 Iron"));
    CHECK_FALSE(w.sim.TradeViewFor(bob).mine.confirmed);
    CHECK(bob.account.GetMoney() == doctest::Approx(100.0));
    CHECK(bob.ship->GetCargoAmount(Good::Iron()) == 0);
}

TEST_CASE("what a full hold cannot take goes to the hangar here, and a trade with no room anywhere "
          "is refused whole (#473)")
{
    World          w;
    ClientSession& ann = w.Pilot("ann");
    ClientSession& bob = w.Pilot("bob");
    w.Dock(ann);
    w.Dock(bob);
    REQUIRE(ann.ship->AddCargo(Good::Iron(), 20));
    while (bob.ship->AddCargo(Good::Ice(), 1))  // a full hold
    {
    }
    w.Open(ann, bob);
    w.Act(ann, "put", "", w.Of(Good::Iron(), 20));
    w.Confirm(ann);
    w.Confirm(bob);
    CHECK(ann.ship->GetCargoAmount(Good::Iron()) == 0);
    CHECK(bob.ship->GetCargoAmount(Good::Iron()) == 0);
    CHECK(w.sim.HangarViewFor(bob).goods[(size_t)Good::Iron().Index()] == 20);
    CHECK(Told(bob, "Trade with ann done"));
}

TEST_CASE("a trade is between two docked pilots, and ends when they part (#473)")
{
    World          w;
    ClientSession& ann = w.Pilot("ann");
    ClientSession& bob = w.Pilot("bob");
    ClientSession& cy = w.Pilot("cy");
    // Not docked: refused.
    w.Act(ann, "open", "bob");
    CHECK(Told(ann, "dock at a station first"));
    w.Dock(ann);
    w.Dock(bob);
    w.Act(ann, "open", "nobody");
    CHECK(Told(ann, "no pilot of that name"));
    w.Act(ann, "open", "cy");
    CHECK(Told(ann, "cy is not docked"));
    w.Dock(cy);
    w.Open(ann, bob);
    // A pilot already trading is not asked.
    w.Act(cy, "open", "bob");
    CHECK(Told(cy, "already trading with ann"));

    // Undocking ends it, for both.
    w.sim.StepPlayerUndock(ann);
    CHECK(w.sim.TradeViewFor(bob).with.empty());
    CHECK(Told(bob, "ended"));

    // A pilot who leaves the server ends it too.
    w.Dock(ann);
    w.Open(ann, bob);
    w.sim.DestroySession(ann.id);
    CHECK(w.sim.TradeViewFor(bob).with.empty());
}

TEST_CASE("a chart is a copy: the seller keeps theirs, the buyer is told what is new, and it says "
          "where it came from (#473)")
{
    World          w;
    ClientSession& ann = w.Pilot("ann");
    ClientSession& bob = w.Pilot("bob");
    w.Visit(ann, w.deeper);
    REQUIRE(ann.known.count(w.sim.ChartKey(w.deeper)) == 1);
    REQUIRE_FALSE(w.sim.Knows(bob, w.deeper));
    w.Dock(ann);
    w.Dock(bob);
    w.Open(ann, bob);

    Exchange::Bundle chart;
    chart.charts.push_back(w.deeper);
    w.Act(ann, "put", "", chart);
    w.Act(bob, "put", "", w.Credits(300));
    // Bob is told what is new to him, and not where it is.
    const Proto::TradeView v = w.sim.TradeViewFor(bob);
    REQUIRE(v.theirs.charts.size() == 1);
    CHECK(v.theirs.charts[0].system.empty());
    CHECK(v.theirs.charts[0].text.find("new to you: 1 system") != std::string::npos);
    CHECK(v.theirs.charts[0].text.find(w.sim.SystemName(w.deeper)) == std::string::npos);
    // Ann sees her own, named, with how common it is.
    CHECK(w.sim.TradeViewFor(ann).mine.charts[0].system == w.deeper);

    w.Confirm(ann);
    w.Confirm(bob);
    CHECK(w.sim.Knows(bob, w.deeper));
    CHECK(ann.known.count(w.sim.ChartKey(w.deeper)) == 1);  // the seller keeps theirs
    REQUIRE(bob.secondHand.count(w.deeper) == 1);
    CHECK(bob.secondHand.at(w.deeper).from == "ann");
    CHECK(bob.secondHand.at(w.deeper).hops == 1);
    CHECK(ann.chartSales.at(w.deeper) == 1);
    CHECK(ann.secondHand.count(w.deeper) == 0);
    // A copy is no find: no faction pays for it, and a sale of it is no first contact.
    const Simulation::ChartOffer o = w.sim.ChartOfferFor(bob, Fac::TradersGuild(), w.deeper);
    CHECK(o.price == 0);
    CHECK(o.why.find("you bought this chart") != std::string::npos);

    // Offered again, it is known to the buyer: nothing new, and the listing says so; it can
    // be resold to a pilot as a second-hand copy, one hop further.
    ClientSession& cy = w.Pilot("cy");
    w.Dock(cy);
    w.Act(bob, "cancel");
    w.Open(bob, cy);
    w.Act(bob, "put", "", chart);
    const Proto::TradeView resale = w.sim.TradeViewFor(cy);
    CHECK(resale.theirs.charts[0].text.find("second-hand, copied once") != std::string::npos);
    w.Confirm(bob);
    w.Confirm(cy);
    CHECK(cy.secondHand.at(w.deeper).hops == 2);
    CHECK(cy.secondHand.at(w.deeper).from == "bob");

    // A visit of their own makes it theirs.
    w.Visit(bob, w.deeper);
    CHECK(bob.secondHand.count(w.deeper) == 0);

    // The mark is kept with the account: a copy read back is still a copy.
    const TempDir     tmp;
    const std::string path = tmp.Path("cy.json");
    REQUIRE(w.sim.SaveAccount(cy, path));
    ClientSession& back = w.Pilot("cy2");
    REQUIRE(w.sim.LoadAccount(back, path) == Save::Result::Ok);
    REQUIRE(back.secondHand.count(w.deeper) == 1);
    CHECK(back.secondHand.at(w.deeper).from == "bob");
    CHECK(back.secondHand.at(w.deeper).hops == 2);
}

TEST_CASE("a pilot trades only what is on their own charts (#473)")
{
    World          w;
    ClientSession& ann = w.Pilot("ann");
    ClientSession& bob = w.Pilot("bob");
    w.Dock(ann);
    w.Dock(bob);
    w.Open(ann, bob);
    Exchange::Bundle chart;
    chart.charts.push_back(w.deeper);
    w.Act(ann, "put", "", chart);  // never been there
    CHECK(w.sim.TradeViewFor(ann).mine.charts.empty());
    CHECK(Told(ann, "is not on your own charts"));
    chart.charts = { w.home };  // public space has nothing to sell
    w.Act(ann, "put", "", chart);
    CHECK(w.sim.TradeViewFor(ann).mine.charts.empty());
}

TEST_CASE("nothing is made or lost across any run of trades (#473)")
{
    World                       w;
    std::vector<ClientSession*> pilots = { &w.Pilot("ann", 10000.0), &w.Pilot("bob", 10000.0),
                                           &w.Pilot("cy", 10000.0) };
    for (ClientSession* p : pilots)
    {
        w.Dock(*p);
        REQUIRE(p->ship->AddCargo(Good::Iron(), 30));
        REQUIRE(p->ship->AddCargo(Good::Ice(), 10));
    }
    const FactionId guild = Fac::TradersGuild();
    auto            total = [&](ResourceType t)
    {
        long long n = 0;
        for (ClientSession* p : pilots)  // the hold, and the hangar what spilled into
            n += p->ship->GetCargoAmount(t) + w.sim.HangarViewFor(*p).goods[(size_t)t.Index()];
        return n;
    };
    auto money = [&]()
    {
        double m = w.sim.MindOf(guild).treasury;
        for (ClientSession* p : pilots)
            m += p->account.GetMoney();
        return m;
    };
    const long long iron = total(Good::Iron()), ice = total(Good::Ice());
    const double    cash = money();

    // A fixed pseudo-random walk: who trades with whom, and what is put in.
    std::uint32_t rng = 12345u;
    auto          next = [&](std::uint32_t n)
    {
        rng = rng * 1664525u + 1013904223u;
        return (rng >> 8) % n;
    };
    int done = 0;
    for (int i = 0; i < 300; ++i)
    {
        ClientSession& a = *pilots[next(3)];
        ClientSession& b = *pilots[next(3)];
        if (&a == &b)
            continue;
        w.Act(a, "open", b.accountName);
        w.Act(b, "open", a.accountName);
        for (int k = 0; k < 3; ++k)
        {
            ClientSession& who = next(2) ? a : b;
            const auto     what = next(3);
            if (what == 0)
                w.Act(who, "put", "", w.Of(Good::Iron(), (int)next(25) + 1));
            else if (what == 1)
                w.Act(who, "put", "", w.Of(Good::Ice(), (int)next(12) + 1));
            else
                w.Act(who, "put", "", w.Credits((long long)next(1500) + 1));
        }
        w.Confirm(a);
        w.Confirm(b);
        if (Told(a, "done"))
            done++;
        w.Act(a, "cancel");
        for (ClientSession* p : pilots)
            p->journal.clear();
        CHECK(total(Good::Iron()) == iron);
        CHECK(total(Good::Ice()) == ice);
        CHECK(money() == doctest::Approx(cash));
    }
    CHECK(done > 20);  // the walk is not all refusals
}

// --- Exchange contracts (#473, slice 2): goods, credits and charts held at a station ---------

namespace
{
struct Desk : World
{
    // A contract through the verb.
    void Board(ClientSession& s, const std::string& action, Exchange::Bundle giving = {},
               Exchange::Bundle asking = {}, int id = 0, const std::string& to = "",
               bool corp = false, int days = 0)
    {
        Proto::Act::Board b;
        b.action = action;
        b.id = id;
        b.giving = std::move(giving);
        b.asking = std::move(asking);
        b.to = to;
        b.corp = corp;
        b.days = days;
        std::vector<Proto::TradeAck> acks;
        sim.ApplyAction(s, b, acks);
    }
    int OpenId() const
    {
        int id = 0;
        for (const auto& kv : sim.Contracts())
            if (kv.second.IsExchange())
                id = std::max(id, kv.first);
        return id;
    }
    int Hangar(const ClientSession& s, ResourceType t) const
    {
        return sim.HangarViewFor(s).goods[(size_t)t.Index()];
    }
};
}  // namespace

TEST_CASE("a pilot posts goods for credits and another takes them, the server holding both "
          "between (#473)")
{
    Desk           w;
    ClientSession& ann = w.Pilot("ann");
    ClientSession& bob = w.Pilot("bob");
    w.Dock(ann);
    w.Dock(bob);
    REQUIRE(ann.ship->AddCargo(Good::Iron(), 40));
    const WorldRules::Exchange& rules = WorldRules::ExchangeRules();
    const double annMoney = ann.account.GetMoney(), bobMoney = bob.account.GetMoney();
    const double treasury = w.sim.MindOf(Fac::TradersGuild()).treasury;

    w.Board(ann, "post", w.Of(Good::Iron(), 30), w.Credits(600));
    const int id = w.OpenId();
    REQUIRE(id != 0);
    // Held: out of the hold, the posting fee paid to the station's owner.
    CHECK(ann.ship->GetCargoAmount(Good::Iron()) == 10);
    CHECK(ann.account.GetMoney() == doctest::Approx(annMoney - rules.postingFee));
    CHECK(w.sim.Contracts().at(id).giveGoods.Amount(Good::Iron()) == 30);
    CHECK(w.sim.MindOf(Fac::TradersGuild()).treasury ==
          doctest::Approx(treasury + rules.postingFee));

    // Bob reads it, as the server describes it, and over the wire.
    Proto::Snapshot snap = w.sim.BuildSnapshot(bob, bob.systemId);
    Proto::Snapshot back;
    REQUIRE(Proto::DecodeSnapshot(Proto::EncodeSnapshot(snap), back));
    REQUIRE(back.player.board.size() == 1);
    const Proto::DealView& d = back.player.board[0];
    CHECK(d.issuer == "ann");
    CHECK(d.askCredits == 600);
    REQUIRE(d.give.size() == 1);
    CHECK(d.give[0].amount == 30);
    CHECK(d.canAccept);
    CHECK(d.fee > 0.0);

    // Ann may not take her own; bob takes it.
    w.Board(ann, "accept", {}, {}, id);
    CHECK(Told(ann, "yours: cancel it"));
    w.Board(bob, "accept", {}, {}, id);
    CHECK(w.sim.Contracts().count(id) == 0);
    CHECK(bob.ship->GetCargoAmount(Good::Iron()) + w.Hangar(bob, Good::Iron()) == 30);
    // Whatever the market took of it went to the holder, and nothing else was lost.
    const double feePaid = w.sim.MindOf(Fac::TradersGuild()).treasury - treasury;
    CHECK(ann.account.GetMoney() + bob.account.GetMoney() + feePaid ==
          doctest::Approx(annMoney + bobMoney));
    CHECK(ann.account.GetMoney() == doctest::Approx(annMoney - rules.postingFee + 600.0));
    CHECK(Told(ann, "was taken by bob"));
    CHECK(Told(bob, "Took contract"));
}

TEST_CASE("an offline issuer is paid: goods into their hangar (#473)")
{
    Desk           w;
    ClientSession& ann = w.Pilot("ann");
    ClientSession& bob = w.Pilot("bob");
    w.Dock(ann);
    w.Dock(bob);
    REQUIRE(ann.ship->AddCargo(Good::Iron(), 30));
    REQUIRE(bob.ship->AddCargo(Good::Ice(), 5));
    // Ann gives Iron and asks for Ice; she then goes away.
    w.Board(ann, "post", w.Of(Good::Iron(), 30), w.Of(Good::Ice(), 5));
    const int id = w.OpenId();
    REQUIRE(id != 0);
    w.sim.DestroySession(ann.id);
    w.Board(bob, "accept", {}, {}, id);
    CHECK(w.sim.Contracts().count(id) == 0);
    int ice = 0;
    for (const auto& place : w.sim.Hangars())
    {
        const auto h = place.second.find("ann");
        if (h != place.second.end())
            ice += h->second.goods.Amount(Good::Ice());
    }
    CHECK(ice == 5);
    CHECK(bob.ship->GetCargoAmount(Good::Iron()) + w.Hangar(bob, Good::Iron()) == 30);
}

TEST_CASE("a contract can be cancelled or can run out, and what it held goes back; audiences "
          "and the cap hold (#473)")
{
    Desk           w;
    ClientSession& ann = w.Pilot("ann");
    ClientSession& bob = w.Pilot("bob");
    ClientSession& cy = w.Pilot("cy");
    for (ClientSession* p : { &ann, &bob, &cy })
        w.Dock(*p);
    REQUIRE(ann.ship->AddCargo(Good::Iron(), 40));
    const double annMoney = ann.account.GetMoney();
    const auto&  rules = WorldRules::ExchangeRules();

    // Cancelled: the goods and credits come back, the posting fee does not.
    Exchange::Bundle give = w.Of(Good::Iron(), 20);
    give.credits = 100;
    w.Board(ann, "post", give, w.Credits(50));
    const int first = w.OpenId();
    REQUIRE(first != 0);
    w.Board(bob, "cancel", {}, {}, first);
    CHECK(w.sim.Contracts().count(first) == 1);  // not bob's
    w.Board(ann, "cancel", {}, {}, first);
    CHECK(w.sim.Contracts().count(first) == 0);
    CHECK(ann.ship->GetCargoAmount(Good::Iron()) + w.Hangar(ann, Good::Iron()) == 40);
    CHECK(ann.account.GetMoney() == doctest::Approx(annMoney - rules.postingFee));

    // To a pilot: only that pilot takes it.
    w.Board(ann, "post", w.Of(Good::Iron(), 10), w.Credits(10), 0, "bob");
    const int second = w.OpenId();
    REQUIRE(second != 0);
    CHECK(w.sim.BoardFor(cy).empty());
    w.Board(cy, "accept", {}, {}, second);
    CHECK(Told(cy, "not offered to you"));
    CHECK(w.sim.BoardFor(bob).size() == 1);

    // Out of time: back to the poster, who is told.
    w.sim.SetTime(w.sim.Time() + (rules.defaultDays + 1.0) * 86400.0);
    w.sim.StepBoard();
    CHECK(w.sim.Contracts().count(second) == 0);
    CHECK(Told(ann, "ran out of time"));
    CHECK(ann.ship->GetCargoAmount(Good::Iron()) + w.Hangar(ann, Good::Iron()) == 40);

    // The cap on what one pilot keeps open.
    for (int i = 0; i < rules.maxOpen + 2; ++i)
        w.Board(ann, "post", w.Of(Good::Iron(), 1), w.Credits(5));
    int open = 0;
    for (const auto& kv : w.sim.Contracts())
        open += kv.second.IsExchange() ? 1 : 0;
    CHECK(open == rules.maxOpen);
    CHECK(Told(ann, "the most there may be"));
}

TEST_CASE("a contract's chart is a copy frozen when it was posted, and it is saved (#473)")
{
    Desk           w;
    ClientSession& ann = w.Pilot("ann");
    ClientSession& bob = w.Pilot("bob");
    w.Visit(ann, w.deeper);
    w.Dock(ann);
    w.Dock(bob);
    Exchange::Bundle give;
    give.charts.push_back(w.deeper);
    give.goods.push_back({ Good::Iron().Index(), 1, "" });
    REQUIRE(ann.ship->AddCargo(Good::Iron(), 1));
    w.Board(ann, "post", give, w.Credits(200));
    const int id = w.OpenId();
    REQUIRE(id != 0);
    // Bob is told what is new to him, not where.
    const auto board = w.sim.BoardFor(bob);
    REQUIRE(board.size() == 1);
    REQUIRE(board[0].giveCharts.size() == 1);
    CHECK(board[0].giveCharts[0].find("new to you") != std::string::npos);
    CHECK(board[0].giveCharts[0].find(w.sim.SystemName(w.deeper)) == std::string::npos);

    // A restart loses nothing: what is held and what it asks come back as they were.
    const TempDir     tmp;
    const std::string path = tmp.Path("world_exchange.json");
    REQUIRE(w.sim.SaveWorld(path));
    Simulation b;
    b.LoadUniverse(std::string(TEST_WORLD_DIR) + "universe.json");
    b.AttachRegion(7, SYSTEMS);
    b.Seed(1234u);
    REQUIRE(b.LoadWorld(path) == Save::Result::Ok);
    b.MaterializeAllSystems(SYSTEMS);
    REQUIRE(b.Contracts().count(id) == 1);
    const Contract& c = b.Contracts().at(id);
    CHECK(c.IsExchange());
    CHECK(c.poster == "ann");
    CHECK(c.giveGoods.Amount(Good::Iron()) == 1);
    CHECK(c.asking.credits == 200);
    REQUIRE(c.giveCharts.size() == 1);
    CHECK(c.giveCharts[0].system == w.deeper);

    // Bob, on the restarted server, takes it.
    ClientSession& bob2 = b.CreateSession(w.home, Vector2{ 0.0f, 0.0f }, GetShipCatalog()[0].stats);
    bob2.accountName = "bob";
    bob2.account.SetMoney(1000.0);
    bob2.dockedStationId = w.GuildStation();
    Proto::Act::Board take;
    take.action = "accept";
    take.id = id;
    std::vector<Proto::TradeAck> acks;
    b.ApplyAction(bob2, take, acks);
    CHECK(b.Contracts().count(id) == 0);
    CHECK(b.Knows(bob2, w.deeper));
    CHECK(bob2.secondHand.count(w.deeper) == 1);
}

TEST_CASE("a corporation posts from its office and treasury, and what it is paid goes back into "
          "them; one may be offered to a corporation (#473 slice 3)")
{
    Desk           w;
    ClientSession& ann = w.Pilot("ann");
    ClientSession& bob = w.Pilot("bob");
    ClientSession& cy = w.Pilot("cy");
    ClientSession& di = w.Pilot("di");
    for (ClientSession* p : { &ann, &bob, &cy, &di })
        w.Dock(*p);
    Corps::Registry& corps = w.sim.Corporations();
    REQUIRE(corps.Create("ann", "Ann Works", "ANN", 1000.0).Ok());
    const std::string id = corps.IdOf("ann");
    corps.Credit(id, 20000.0);
    Corps::Act open;
    open.verb = "office";
    REQUIRE(w.sim.ApplyOfficeAct("ann", open).Ok());
    REQUIRE(w.sim.OfficeHere(ann) != nullptr);
    // A member who is not an officer cannot post for it.
    corps.InviteTo("ann", "bob", { "bob" }, 1000.0);
    REQUIRE(corps.Join("bob", "ANN", 1001.0).Ok());

    // Its goods in the office, its credits in the treasury.
    REQUIRE(ann.ship->AddCargo(Good::Iron(), 40));
    REQUIRE(w.sim.MoveGoods(ann, "hold", "storage", Good::Iron().Index(), 40) == 40);
    w.Board(bob, "post", w.Of(Good::Iron(), 1), {}, 0, "", true);
    CHECK(Told(bob, "only a corporation's CEO or a director"));

    const double     treasury = corps.Find(id)->treasury;
    Exchange::Bundle give;
    give.goods.push_back({ Good::Iron().Index(), 25, "storage" });
    w.Board(ann, "post", give, w.Credits(900), 0, "", true);
    const int deal = w.OpenId();
    REQUIRE(deal != 0);
    const Contract& c = w.sim.Contracts().at(deal);
    CHECK(c.issuer == Corps::OwnerOf(id));
    CHECK(c.poster == "ann");
    CHECK(corps.Find(id)->offices.begin()->second.goods.at("shared").Amount(Good::Iron()) == 15);
    CHECK(corps.Find(id)->treasury ==
          doctest::Approx(treasury - WorldRules::ExchangeRules().postingFee));
    // Anyone docked here reads it as the corporation's.
    REQUIRE(w.sim.BoardFor(cy).size() == 1);
    CHECK(w.sim.BoardFor(cy)[0].issuer == "Ann Works [ANN]");
    CHECK(w.sim.BoardFor(ann)[0].mine);

    // Taken by an outsider: the treasury is paid.
    w.Board(cy, "accept", {}, {}, deal);
    CHECK(w.sim.Contracts().count(deal) == 0);
    CHECK(cy.ship->GetCargoAmount(Good::Iron()) + w.Hangar(cy, Good::Iron()) == 25);
    CHECK(corps.Find(id)->treasury > treasury);
    CHECK(Told(ann, "was taken by cy"));

    // Offered to the corporation: its members only; paid by it, from its office.
    ClientSession& di2 = di;
    REQUIRE(di2.ship->AddCargo(Good::Ice(), 10));
    w.Board(di2, "post", w.Of(Good::Ice(), 10), w.Credits(300), 0, "corp:ANN");
    const int offered = w.OpenId();
    REQUIRE(offered != 0);
    CHECK(w.sim.BoardFor(cy).empty());
    w.Board(cy, "accept", {}, {}, offered);
    CHECK(Told(cy, "not offered to you"));
    // An officer takes it for the corporation: the treasury pays, the office receives.
    w.Board(ann, "accept", {}, {}, offered, "", true);
    CHECK(w.sim.Contracts().count(offered) == 0);
    CHECK(corps.Find(id)->offices.begin()->second.goods.at("shared").Amount(Good::Ice()) == 10);
}

TEST_CASE("nothing is made or lost across any run of contracts, escrow counted (#473)")
{
    Desk                        w;
    std::vector<ClientSession*> pilots = { &w.Pilot("ann", 10000.0), &w.Pilot("bob", 10000.0),
                                           &w.Pilot("cy", 10000.0) };
    for (ClientSession* p : pilots)
    {
        w.Dock(*p);
        REQUIRE(p->ship->AddCargo(Good::Iron(), 30));
        REQUIRE(p->ship->AddCargo(Good::Ice(), 10));
    }
    const FactionId guild = Fac::TradersGuild();
    auto            goods = [&](ResourceType t)
    {
        long long n = 0;
        for (ClientSession* p : pilots)
            n += p->ship->GetCargoAmount(t) + w.Hangar(*p, t);
        for (const auto& kv : w.sim.Contracts())
            n += kv.second.giveGoods.Amount(t);
        return n;
    };
    auto money = [&]()
    {
        double m = w.sim.MindOf(guild).treasury;
        for (ClientSession* p : pilots)
            m += p->account.GetMoney();
        for (const auto& kv : w.sim.Contracts())
            m += (double)kv.second.giveCredits;
        return m;
    };
    const long long iron = goods(Good::Iron()), ice = goods(Good::Ice());
    // The posting fee goes to the Guild, which the sum counts; the escrow is counted in place.
    const double cash = money();

    std::uint32_t rng = 777u;
    auto          next = [&](std::uint32_t n)
    {
        rng = rng * 1664525u + 1013904223u;
        return (rng >> 8) % n;
    };
    int taken = 0;
    for (int i = 0; i < 400; ++i)
    {
        ClientSession& who = *pilots[next(3)];
        switch (next(4))
        {
            case 0:
            {
                Exchange::Bundle give = next(2) ? w.Of(Good::Iron(), (int)next(20) + 1)
                                                : w.Of(Good::Ice(), (int)next(8) + 1);
                if (next(3) == 0)
                    give.credits = (long long)next(400) + 1;
                Exchange::Bundle ask = next(2) ? w.Credits((long long)next(500) + 1)
                                               : w.Of(Good::Ice(), (int)next(5) + 1);
                w.Board(who, "post", give, ask);
                break;
            }
            case 1:
            case 2:
            {
                const int before = (int)w.sim.Contracts().size();
                w.Board(who, "accept", {}, {}, w.OpenId());
                taken += (int)w.sim.Contracts().size() < before ? 1 : 0;
                break;
            }
            default: w.Board(who, "cancel", {}, {}, w.OpenId()); break;
        }
        if (i % 100 == 99)
        {
            w.sim.SetTime(w.sim.Time() + 20.0 * 86400.0);  // all that is left runs out
            w.sim.StepBoard();
        }
        CHECK(goods(Good::Iron()) == iron);
        CHECK(goods(Good::Ice()) == ice);
        CHECK(money() == doctest::Approx(cash));
    }
    CHECK(taken > 5);
}

TEST_CASE("what a pilot sees of a trade and of the board reaches an agent too (#473)")
{
    Desk           w;
    ClientSession& ann = w.Pilot("ann");
    ClientSession& bob = w.Pilot("bob");
    w.Dock(ann);
    w.Dock(bob);
    REQUIRE(ann.ship->AddCargo(Good::Iron(), 30));
    w.Open(ann, bob);
    w.Act(ann, "put", "", w.Of(Good::Iron(), 5));
    w.Board(ann, "post", w.Of(Good::Iron(), 10), w.Credits(100));

    auto read = [&](ClientSession& s)
    {
        Proto::Snapshot snap = w.sim.BuildSnapshot(s, s.systemId);
        Proto::Snapshot back;
        REQUIRE(Proto::DecodeSnapshot(Proto::EncodeSnapshot(snap), back));
        Obs::View v;
        v.snapshot = &back;
        return std::make_pair(Obs::Describe(v, Obs::Detail::Brief),
                              Obs::DescribeBoard(back.player.board, back.time));
    };
    const auto [seen, board] = read(bob);
    CHECK(seen.find("TRADE  with ann, revision") != std::string::npos);
    CHECK(seen.find("ann offers: 5 Iron") != std::string::npos);
    CHECK(seen.find("CONTRACTS  1 exchange contract") != std::string::npos);
    CHECK(board.find("gives 10 Iron, for 100 cr") != std::string::npos);
    CHECK(board.find("you can take it") != std::string::npos);
    CHECK(read(ann).second.find("yours") != std::string::npos);
}

// --- Courier contracts (#473, slice 4): goods carried in a pilot's hold for a reward ---------

namespace
{
struct Haul : Desk
{
    int         origin = 0, far = 0;  // two stations that keep hangars, in the home system
    std::string farKey, farName;

    Haul()
    {
        origin = GuildStation();
        const SystemState* st = sim.SystemById(home);
        for (const auto& e : st->entities)
            if (e->GetKind() == EntityKind::Station && e->Has(Component::Storage) &&
                e->GetId() != origin && far == 0)
            {
                far = e->GetId();
                farKey = sim.HangarKey(*st, *e);
                farName = e->GetName() + ", " + sim.SystemName(home);
            }
        REQUIRE(far != 0);
    }

    // A courier contract, as the verb has it: goods in the hold, a reward and a collateral.
    void Post(ClientSession& s, ResourceType t, int n, long long reward, long long collateral,
              const std::string& to = "", bool corp = false)
    {
        Proto::Act::Board b;
        b.action = "post";
        b.kind = "courier";
        b.dest = farName;
        b.giving = Of(t, n);
        b.giving.credits = reward;
        b.collateral = collateral;
        b.to = to;
        b.corp = corp;
        std::vector<Proto::TradeAck> acks;
        sim.ApplyAction(s, b, acks);
    }
    void Verb(ClientSession& s, const std::string& action, int id, bool corp = false)
    {
        Board(s, action, {}, {}, id, "", corp);
    }
    // An untaken courier contract, if there is one.
    int Untaken(std::uint32_t pick = 0) const
    {
        std::vector<int> ids;
        for (const auto& kv : sim.Contracts())
            if (kv.second.IsCourier() && !kv.second.Carried())
                ids.push_back(kv.first);
        return ids.empty() ? 0 : ids[pick % ids.size()];
    }
    int CourierId() const
    {
        int id = 0;
        for (const auto& kv : sim.Contracts())
            if (kv.second.IsCourier())
                id = std::max(id, kv.first);
        return id;
    }
    void   DockFar(ClientSession& s) { s.dockedStationId = far; }
    double Treasury() { return sim.MindOf(Fac::TradersGuild()).treasury; }
};
}  // namespace

TEST_CASE("a courier takes the goods into their hold, carries them and hands them in for the "
          "reward and the collateral back (#473 slice 4)")
{
    Haul           w;
    ClientSession& ann = w.Pilot("ann");
    ClientSession& bob = w.Pilot("bob");
    w.Dock(ann);
    w.Dock(bob);
    REQUIRE(ann.ship->AddCargo(Good::Iron(), 30));
    const double annMoney = ann.account.GetMoney(), bobMoney = bob.account.GetMoney();
    const double treasury = w.Treasury();

    w.Post(ann, Good::Iron(), 20, 400, 150);
    const int id = w.CourierId();
    REQUIRE(id != 0);
    CHECK(w.sim.Contracts().at(id).giveGoods.Amount(Good::Iron()) == 20);
    CHECK(ann.ship->GetCargoAmount(Good::Iron()) == 10);
    CHECK(ann.account.GetMoney() ==
          doctest::Approx(annMoney - 400.0 - WorldRules::ExchangeRules().postingFee));

    // Bob reads it over the wire: where, the covered share, the service's quote.
    Proto::Snapshot snap = w.sim.BuildSnapshot(bob, bob.systemId);
    Proto::Snapshot back;
    REQUIRE(Proto::DecodeSnapshot(Proto::EncodeSnapshot(snap), back));
    REQUIRE(back.player.board.size() == 1);
    const Proto::DealView& d = back.player.board[0];
    CHECK(d.kind == "courier");
    CHECK(d.dest == w.farName);
    CHECK(d.giveCredits == 400);
    CHECK(d.collateral == 150);
    CHECK(d.value > 0.0);
    CHECK(d.cover == doctest::Approx(150.0 / d.value));
    CHECK(d.quoteFee > 0.0);
    CHECK(d.quoteHours > 0.0);
    CHECK(d.canAccept);
    CHECK(Obs::DescribeBoard(back.player.board, back.time).find("COURIER") != std::string::npos);

    // Taken: the collateral is held, the goods ride in bob's hold, and it is no longer offered.
    w.Verb(bob, "accept", id);
    REQUIRE(w.sim.Contracts().count(id) == 1);
    CHECK(w.sim.Contracts().at(id).Carried());
    CHECK(bob.ship->GetCargoAmount(Good::Iron()) == 20);
    CHECK(bob.account.GetMoney() == doctest::Approx(bobMoney - 150.0));
    CHECK(Told(ann, "was taken by bob"));
    CHECK(w.sim.BoardFor(ann).size() == 1);
    CHECK(w.sim.BoardFor(ann)[0].carrier == "bob");
    // No one can cancel or take it now.
    w.Verb(ann, "cancel", id);
    CHECK(w.sim.Contracts().count(id) == 1);
    CHECK(Told(ann, "is carrying it"));

    // Handing in away from the destination is refused; at it, the goods go to ann's hangar.
    w.Verb(bob, "deliver", id);
    CHECK(Told(bob, "dock at"));
    w.DockFar(bob);
    CHECK(w.sim.BoardFor(bob)[0].canDeliver);
    w.Verb(bob, "deliver", id);
    CHECK(w.sim.Contracts().count(id) == 0);
    CHECK(bob.ship->GetCargoAmount(Good::Iron()) == 0);
    const Simulation::Hangar* h = w.sim.FindHangar(w.farKey, "ann");
    REQUIRE(h != nullptr);
    CHECK(h->goods.Amount(Good::Iron()) == 20);
    const double fee = w.Treasury() - treasury - WorldRules::ExchangeRules().postingFee;
    CHECK(fee >= 0.0);
    CHECK(bob.account.GetMoney() == doctest::Approx(bobMoney + 400.0 - fee));
    CHECK(ann.account.GetMoney() + bob.account.GetMoney() + fee +
              WorldRules::ExchangeRules().postingFee ==
          doctest::Approx(annMoney + bobMoney));
    CHECK(Told(ann, "was delivered by bob"));
    CHECK(Told(bob, "Delivered courier contract"));
}

TEST_CASE("a courier who cannot carry it, cannot pay, or does not keep it in the hold loses the "
          "collateral to the issuer (#473 slice 4)")
{
    Haul           w;
    ClientSession& ann = w.Pilot("ann");
    ClientSession& bob = w.Pilot("bob", 100.0);
    ClientSession& cy = w.Pilot("cy");
    for (ClientSession* p : { &ann, &bob, &cy })
        w.Dock(*p);
    REQUIRE(ann.ship->AddCargo(Good::Iron(), 40));
    const double annMoney = ann.account.GetMoney();

    // Bob has not the collateral; the hold must have room.
    w.Post(ann, Good::Iron(), 20, 100, 500);
    const int id = w.CourierId();
    REQUIRE(id != 0);
    w.Verb(bob, "accept", id);
    CHECK(Told(bob, "lack 500 cr of collateral"));
    CHECK_FALSE(w.sim.Contracts().at(id).Carried());
    while (cy.ship->AddCargo(Good::Iron(), 1))
    {
    }
    w.Verb(cy, "accept", id);
    CHECK_FALSE(w.sim.Contracts().at(id).Carried());
    CHECK(Told(cy, "hold has room"));
    cy.ship->ClearCargo();

    // Jettisoned on the way: the next look finds the hold short, and the collateral is ann's.
    w.Verb(cy, "accept", id);
    REQUIRE(w.sim.Contracts().at(id).Carried());
    const double cyMoney = cy.account.GetMoney();
    cy.ship->RemoveCargo(Good::Iron(), 5);
    w.sim.StepBoard();
    CHECK(w.sim.Contracts().count(id) == 0);
    CHECK(Told(cy, "no longer has the goods in their hold"));
    CHECK(Told(ann, "failed"));
    // The reward comes back (it was held) and the collateral is ann's: she is out the posting fee
    // and the goods, which cy still has, and cy is out the collateral.
    CHECK(ann.account.GetMoney() ==
          doctest::Approx(annMoney - WorldRules::ExchangeRules().postingFee + 500.0));
    CHECK(cy.account.GetMoney() == doctest::Approx(cyMoney));
    CHECK(cy.ship->GetCargoAmount(Good::Iron()) == 15);
}

TEST_CASE("a courier contract runs out, or its courier's ship is lost, and the collateral and the "
          "reward are the issuer's; untaken, it all goes back (#473 slice 4)")
{
    Haul           w;
    ClientSession& ann = w.Pilot("ann");
    ClientSession& bob = w.Pilot("bob");
    for (ClientSession* p : { &ann, &bob })
        w.Dock(*p);
    REQUIRE(ann.ship->AddCargo(Good::Iron(), 40));
    const double annMoney = ann.account.GetMoney(), bobMoney = bob.account.GetMoney();
    const double fee = WorldRules::ExchangeRules().postingFee;

    // Untaken at its deadline: the goods and the reward back, the posting fee not.
    w.Post(ann, Good::Iron(), 10, 200, 100);
    w.sim.SetTime(w.sim.Time() + 15.0 * 86400.0);
    w.sim.StepBoard();
    CHECK(w.CourierId() == 0);
    CHECK(ann.ship->GetCargoAmount(Good::Iron()) + w.Hangar(ann, Good::Iron()) == 40);
    CHECK(ann.account.GetMoney() == doctest::Approx(annMoney - fee));

    // Taken, then too slow: bob keeps the goods, ann has the collateral.
    w.Post(ann, Good::Iron(), 10, 200, 100);
    int id = w.CourierId();
    w.Verb(bob, "accept", id);
    REQUIRE(w.sim.Contracts().at(id).Carried());
    w.sim.SetTime(w.sim.Time() + 15.0 * 86400.0);
    w.sim.StepBoard();
    CHECK(w.sim.Contracts().count(id) == 0);
    CHECK(bob.ship->GetCargoAmount(Good::Iron()) == 10);
    CHECK(bob.account.GetMoney() == doctest::Approx(bobMoney - 100.0));
    CHECK(ann.account.GetMoney() == doctest::Approx(annMoney - 2.0 * fee + 100.0));
    CHECK(Told(ann, "ran out of time"));

    // Taken, then the ship is lost with the goods: the same, at once.
    w.Post(ann, Good::Iron(), 10, 200, 100);
    id = w.CourierId();
    w.Verb(bob, "accept", id);
    REQUIRE(w.sim.Contracts().at(id).Carried());
    w.sim.ServerRespawnPlayer(bob);
    CHECK(w.sim.Contracts().count(id) == 0);
    CHECK(Told(bob, "lost their ship"));
    CHECK(ann.account.GetMoney() == doctest::Approx(annMoney - 3.0 * fee + 200.0));
}

TEST_CASE("a courier's destination may be a bare station name, and the pilot is shown the stations "
          "they may name (#648)")
{
    Haul           w;
    ClientSession& ann = w.Pilot("ann");
    w.Dock(ann);
    REQUIRE(ann.ship->AddCargo(Good::Iron(), 40));
    const std::string bare = w.farName.substr(0, w.farName.rfind(", "));

    // The picker's list: the stations this pilot knows that keep hangars, but not the one they
    // are docked at, each as "Station, System".
    const std::vector<std::string> dests = w.sim.DestinationsFor(ann);
    CHECK(std::find(dests.begin(), dests.end(), w.farName) != dests.end());
    std::string hereName;
    for (const auto& e : w.sim.SystemById(w.home)->entities)
        if (e->GetId() == w.origin)
            hereName = w.sim.PlaceName(w.sim.HangarKey(*w.sim.SystemById(w.home), *e));
    REQUIRE_FALSE(hereName.empty());
    CHECK(std::find(dests.begin(), dests.end(), hereName) == dests.end());
    for (const std::string& d : dests)
        CHECK(d.find(", ") != std::string::npos);
    // ...and it is the answer to "list", with what posting costs.
    ann.offersDue = true;
    Proto::Snapshot snap = w.sim.BuildSnapshot(ann, ann.systemId);
    Proto::Snapshot back;
    REQUIRE(Proto::DecodeSnapshot(Proto::EncodeSnapshot(snap), back));
    CHECK(back.player.hasOffers);
    CHECK(back.player.destinations == dests);
    CHECK(back.player.postingFee == doctest::Approx(WorldRules::ExchangeRules().postingFee));
    const std::string told = Obs::DescribeDestinations(dests, back.player.postingFee);
    CHECK(told.find(w.farName) != std::string::npos);
    CHECK(told.find("POSTING a contract costs") != std::string::npos);

    // Each way of naming it lands on the same station.
    const std::string forms[] = { w.farName, bare, w.farKey,
                                  bare.substr(0, std::max<size_t>(3, bare.size() - 1)) };
    for (const std::string& form : forms)
    {
        std::string       why;
        const std::string key = w.sim.FindDestination(ann, form, why);
        INFO(form << ": " << why);
        CHECK(key == w.farKey);
    }
    // A lower-case one too, and a bare name in a posted contract.
    std::string lower = bare;
    for (char& c : lower)
        c = (char)std::tolower((unsigned char)c);
    w.Post(ann, Good::Iron(), 10, 100, 0);
    {
        Proto::Act::Board b;
        b.action = "post";
        b.kind = "courier";
        b.dest = lower;
        b.giving = w.Of(Good::Iron(), 10);
        b.giving.credits = 100;
        std::vector<Proto::TradeAck> acks;
        w.sim.ApplyAction(ann, b, acks);
    }
    int posted = 0;
    for (const auto& kv : w.sim.Contracts())
        if (kv.second.IsCourier())
        {
            CHECK(kv.second.dest == w.farKey);
            CHECK(kv.second.destName == w.farName);
            posted++;
        }
    CHECK(posted == 2);

    // A name nobody has is refused with a way forward, and nothing is taken.
    const double money = ann.account.GetMoney();
    std::string  why;
    CHECK(w.sim.FindDestination(ann, "Nowhere Prime", why).empty());
    CHECK(why.find("deals lists") != std::string::npos);
    CHECK(ann.account.GetMoney() == doctest::Approx(money));
}

TEST_CASE("a courier reward above the freight service's price is no warning; the quote is told "
          "as it is (#648)")
{
    Haul           w;
    ClientSession& ann = w.Pilot("ann", 200000.0);
    ClientSession& bob = w.Pilot("bob");
    w.Dock(ann);
    w.Dock(bob);
    REQUIRE(ann.ship->AddCargo(Good::Iron(), 5));
    w.Post(ann, Good::Iron(), 5, 100000, 0);
    const auto view = w.sim.BoardFor(bob);
    REQUIRE(view.size() == 1);
    REQUIRE(view[0].quoteFee > 0.0);
    REQUIRE((double)view[0].giveCredits > view[0].quoteFee);
    CHECK(view[0].note.empty());
    const std::string said = Obs::DescribeBoard(view, w.sim.Time());
    CHECK(said.find("WARNING") == std::string::npos);
    CHECK(said.find("for comparison, the freight service charges") != std::string::npos);
    // The issuer is told whose risk a thin cover is.
    const std::string mine = Obs::DescribeBoard(w.sim.BoardFor(ann), w.sim.Time());
    CHECK(mine.find("RISK (yours)") != std::string::npos);
}

TEST_CASE("the issuer of an untaken courier contract may send the goods by the NPC freight "
          "service instead, which is one shipment model (#473 slice 4)")
{
    Haul           w;
    ClientSession& ann = w.Pilot("ann");
    w.Dock(ann);
    REQUIRE(ann.ship->AddCargo(Good::Iron(), 20));
    const double annMoney = ann.account.GetMoney();
    w.Post(ann, Good::Iron(), 20, 300, 0);
    const int id = w.CourierId();
    REQUIRE(id != 0);
    const auto view = w.sim.BoardFor(ann);
    REQUIRE(view.size() == 1);
    CHECK(view[0].canService);
    const double quote = view[0].quoteFee;
    REQUIRE(quote > 0.0);
    w.Verb(ann, "service", id);
    CHECK(w.sim.Contracts().count(id) == 0);
    CHECK(ann.account.GetMoney() ==
          doctest::Approx(annMoney - WorldRules::ExchangeRules().postingFee - quote));
    CHECK(w.sim.ShipmentsFor("ann").size() == 1);
    w.sim.SetTime(w.sim.Time() + 3.0 * 86400.0);
    w.sim.StepShipments();
    const Simulation::Hangar* h = w.sim.FindHangar(w.farKey, "ann");
    REQUIRE(h != nullptr);
    CHECK(h->goods.Amount(Good::Iron()) == 20);
    // Not once somebody carries it.
    REQUIRE(ann.ship->AddCargo(Good::Iron(), 5));
    w.Post(ann, Good::Iron(), 5, 100, 0);
    ClientSession& bob = w.Pilot("bob");
    w.Dock(bob);
    w.Verb(bob, "accept", w.CourierId());
    w.Verb(ann, "service", w.CourierId());
    CHECK(Told(ann, "is carrying it"));
}

TEST_CASE("a corporation takes a courier contract with its treasury, and is paid into it "
          "(#473 slice 4)")
{
    Haul           w;
    ClientSession& ann = w.Pilot("ann");
    ClientSession& bob = w.Pilot("bob");
    ClientSession& cy = w.Pilot("cy");
    for (ClientSession* p : { &ann, &bob, &cy })
        w.Dock(*p);
    Corps::Registry& corps = w.sim.Corporations();
    REQUIRE(corps.Create("bob", "Bob Haulage", "BOB", 1000.0).Ok());
    const std::string id = corps.IdOf("bob");
    corps.Credit(id, 1000.0);
    corps.InviteTo("bob", "cy", { "cy" }, 1000.0);
    REQUIRE(corps.Join("cy", "BOB", 1001.0).Ok());
    REQUIRE(ann.ship->AddCargo(Good::Iron(), 20));
    w.Post(ann, Good::Iron(), 20, 300, 400);
    const int deal = w.CourierId();
    REQUIRE(deal != 0);

    // A member who is not an officer cannot act for it.
    w.Verb(cy, "accept", deal, true);
    CHECK_FALSE(w.sim.Contracts().at(deal).Carried());
    CHECK(Told(cy, "only your corporation's CEO or a director"));
    const double before = corps.Find(id)->treasury;
    w.Verb(bob, "accept", deal, true);
    REQUIRE(w.sim.Contracts().at(deal).Carried());
    CHECK(w.sim.Contracts().at(deal).carrierCorp == id);
    CHECK(corps.Find(id)->treasury == doctest::Approx(before - 400.0));
    w.DockFar(bob);
    w.Verb(bob, "deliver", deal);
    CHECK(w.sim.Contracts().count(deal) == 0);
    CHECK(corps.Find(id)->treasury >
          before + 200.0);  // the reward less the fee, the collateral back
}

TEST_CASE("a corporation issues a courier contract from its office to its office there, and a "
          "failure pays its treasury (#473 slice 4)")
{
    Haul           w;
    ClientSession& ann = w.Pilot("ann");
    ClientSession& bob = w.Pilot("bob");
    w.Dock(ann);
    w.Dock(bob);
    Corps::Registry& corps = w.sim.Corporations();
    REQUIRE(corps.Create("ann", "Ann Works", "ANN", 1000.0).Ok());
    const std::string id = corps.IdOf("ann");
    corps.Credit(id, 20000.0);
    Corps::Act open;
    open.verb = "office";
    REQUIRE(w.sim.ApplyOfficeAct("ann", open).Ok());
    // A rentable station elsewhere is the destination.
    std::string destSystem, destStation, destKey;
    for (const auto& l : w.sim.Universe().links)
        for (const std::string& sid : { l.a, l.b })
            if (destKey.empty() && sid != w.home && w.sim.SystemById(sid) != nullptr)
                for (const auto& e : w.sim.SystemById(sid)->entities)
                    if (destKey.empty() && e->GetKind() == EntityKind::Station &&
                        e->Has(Component::Storage) &&
                        static_cast<const Station&>(*e).GetFaction() != Factions::Unaffiliated())
                    {
                        destSystem = sid;
                        destStation = e->GetName();
                        destKey = w.sim.HangarKey(*w.sim.SystemById(sid), *e);
                    }
    REQUIRE_FALSE(destKey.empty());
    w.sim.Learn(ann, destSystem);
    const std::string destName = destStation + ", " + w.sim.SystemName(destSystem);
    // No office at the destination yet: it cannot be posted there.
    REQUIRE(ann.ship->AddCargo(Good::Iron(), 30));
    REQUIRE(w.sim.MoveGoods(ann, "hold", "storage", Good::Iron().Index(), 30) == 30);
    Exchange::Bundle give;
    give.goods.push_back({ Good::Iron().Index(), 12, "storage" });
    give.credits = 250;
    Proto::Act::Board b;
    b.action = "post";
    b.kind = "courier";
    b.dest = destName;
    b.giving = give;
    b.collateral = 60;
    b.corp = true;
    std::vector<Proto::TradeAck> acks;
    w.sim.ApplyAction(ann, b, acks);
    CHECK(w.CourierId() == 0);
    CHECK(Told(ann, "no open office at the destination"));
    // An office there too, rented by name.
    Corps::Act there;
    there.verb = "office";
    there.name = destStation;
    there.system = destSystem;
    const Corps::Outcome farOffice = w.sim.ApplyOfficeAct("ann", there);
    INFO(farOffice.error);
    REQUIRE(farOffice.Ok());
    const double treasury = corps.Find(id)->treasury;
    w.sim.ApplyAction(ann, b, acks);
    const int deal = w.CourierId();
    REQUIRE(deal != 0);
    CHECK(w.sim.Contracts().at(deal).issuer == Corps::OwnerOf(id));
    CHECK(corps.Find(id)->treasury ==
          doctest::Approx(treasury - 250.0 - WorldRules::ExchangeRules().postingFee));
    w.Verb(bob, "accept", deal);
    REQUIRE(w.sim.Contracts().at(deal).Carried());
    // Delivered at the destination: into the corporation's office there.
    bob.systemId = destSystem;
    for (const auto& e : w.sim.SystemById(destSystem)->entities)
        if (e->GetKind() == EntityKind::Station &&
            w.sim.HangarKey(*w.sim.SystemById(destSystem), *e) == destKey)
            bob.dockedStationId = e->GetId();
    w.Verb(bob, "deliver", deal);
    CHECK(w.sim.Contracts().count(deal) == 0);
    int stored = 0;
    for (const auto& kv : corps.Find(id)->offices)
        if (kv.first == destKey)
            stored = kv.second.goods.at("shared").Amount(Good::Iron());
    CHECK(stored == 12);
    CHECK(Told(ann, "was delivered by bob"));
}

TEST_CASE("a taken courier contract is saved with the world: the courier and what they put up "
          "(#473 slice 4)")
{
    Haul           w;
    ClientSession& ann = w.Pilot("ann");
    ClientSession& bob = w.Pilot("bob");
    w.Dock(ann);
    w.Dock(bob);
    REQUIRE(ann.ship->AddCargo(Good::Iron(), 20));
    w.Post(ann, Good::Iron(), 20, 300, 120);
    const int id = w.CourierId();
    REQUIRE(id != 0);
    w.Verb(bob, "accept", id);
    REQUIRE(w.sim.Contracts().at(id).Carried());
    // An untaken one beside it.
    REQUIRE(ann.ship->AddCargo(Good::Iron(), 4));
    w.Post(ann, Good::Iron(), 4, 50, 10);
    const int open = w.CourierId();
    REQUIRE(open != id);

    const TempDir     tmp;
    const std::string path = tmp.Path("world_courier.json");
    REQUIRE(w.sim.SaveWorld(path));
    Simulation b;
    b.LoadUniverse(std::string(TEST_WORLD_DIR) + "universe.json");
    b.AttachRegion(7, SYSTEMS);
    b.Seed(1234u);
    REQUIRE(b.LoadWorld(path) == Save::Result::Ok);
    b.MaterializeAllSystems(SYSTEMS);
    REQUIRE(b.Contracts().count(id) == 1);
    const Contract& c = b.Contracts().at(id);
    CHECK(c.IsCourier());
    CHECK(c.carrier == "bob");
    CHECK(c.collateral == 120);
    CHECK(c.giveCredits == 300);
    CHECK(c.dest == w.farKey);
    CHECK(c.destName == w.farName);
    CHECK(c.giveGoods.Amount(Good::Iron()) == 20);
    REQUIRE(b.Contracts().count(open) == 1);
    CHECK_FALSE(b.Contracts().at(open).Carried());

    // Bob back on the restarted server with the goods in his hold hands them in.
    ClientSession& bob2 = b.CreateSession(w.home, Vector2{ 0.0f, 0.0f }, GetShipCatalog()[0].stats);
    bob2.accountName = "bob";
    bob2.account.SetMoney(1000.0);
    REQUIRE(bob2.ship->AddCargo(Good::Iron(), 20));
    bob2.dockedStationId = w.far;
    Proto::Act::Board hand;
    hand.action = "deliver";
    hand.id = id;
    std::vector<Proto::TradeAck> acks;
    b.ApplyAction(bob2, hand, acks);
    CHECK(b.Contracts().count(id) == 0);
    CHECK(bob2.account.GetMoney() > 1000.0 + 400.0);
}

TEST_CASE("nothing is made or lost across any run of courier contracts, collateral counted "
          "(#473 slice 4)")
{
    Haul                        w;
    std::vector<ClientSession*> pilots = { &w.Pilot("ann", 10000.0), &w.Pilot("bob", 10000.0),
                                           &w.Pilot("cy", 10000.0) };
    for (ClientSession* p : pilots)
    {
        w.Dock(*p);
        REQUIRE(p->ship->AddCargo(Good::Iron(), 40));
    }
    long long lost = 0;  // goods that left the world: a wreck's share, a jettison
    auto      goods = [&]()
    {
        long long n = 0;
        for (ClientSession* p : pilots)
            n += p->ship->GetCargoAmount(Good::Iron());
        for (const auto& place : w.sim.Hangars())
            for (const auto& h : place.second)
                n += h.second.goods.Amount(Good::Iron());
        for (const auto& kv : w.sim.Contracts())
            if (!kv.second.Carried())  // a carried one's goods are in the courier's hold
                n += kv.second.giveGoods.Amount(Good::Iron());
        return n;
    };
    auto money = [&]()
    {
        double m = w.Treasury();
        for (ClientSession* p : pilots)
            m += p->account.GetMoney();
        for (const auto& kv : w.sim.Contracts())
        {
            m += (double)kv.second.giveCredits;
            if (kv.second.Carried())
                m += (double)kv.second.collateral;
        }
        return m;
    };
    const long long iron = goods();
    const double    cash = money();

    std::uint32_t rng = 4242u;
    auto          next = [&](std::uint32_t n)
    {
        rng = rng * 1664525u + 1013904223u;
        return (rng >> 8) % n;
    };
    int delivered = 0, carried = 0;
    for (int i = 0; i < 500; ++i)
    {
        ClientSession& who = *pilots[next(3)];
        switch (next(8))
        {
            case 0:
            case 1:
                w.Post(who, Good::Iron(), (int)next(15) + 1, (long long)next(300) + 1,
                       (long long)next(400));
                break;
            case 2:
            case 3:
                w.Verb(who, "accept", w.Untaken(next(7)));
                for (const auto& kv : w.sim.Contracts())
                    carried += kv.second.Carried() ? 1 : 0;
                break;
            case 4: who.dockedStationId = next(2) ? w.far : w.origin; break;
            case 5:
            {
                // A carrier flies to the destination and hands in.
                const int before = (int)w.sim.Contracts().size();
                for (const auto& kv : w.sim.Contracts())
                    if (kv.second.Carried())
                    {
                        for (ClientSession* p : pilots)
                            if (p->accountName == kv.second.carrier)
                            {
                                p->dockedStationId = w.far;
                                w.Verb(*p, "deliver", kv.first);
                            }
                        break;
                    }
                delivered += (int)w.sim.Contracts().size() < before ? 1 : 0;
                break;
            }
            case 6:
                if (next(4) == 0)
                {
                    const int before = who.ship->GetCargoAmount(Good::Iron());
                    who.ship->RemoveCargo(Good::Iron(), std::min(before, (int)next(10)));
                    lost += before - who.ship->GetCargoAmount(Good::Iron());
                    w.sim.StepBoard();
                }
                break;
            default: w.Verb(who, next(2) ? "cancel" : "service", w.Untaken(next(7))); break;
        }
        if (i % 100 == 99)
        {
            w.sim.SetTime(w.sim.Time() + 20.0 * 86400.0);
            w.sim.StepBoard();
            w.sim.StepShipments();
        }
        // Shipments in transit hold goods too: counted with the hangars once they land.
        long long inTransit = 0;
        for (ClientSession* p : pilots)
            for (const Proto::ShipmentView& v : w.sim.ShipmentsFor(p->accountName))
                inTransit += v.goods[(size_t)Good::Iron().Index()];
        CHECK(goods() + inTransit + lost == iron);
        CHECK(money() == doctest::Approx(cash));
        for (ClientSession* p : pilots)
            p->journal.clear();
    }
    INFO("carried " << carried);
    CHECK(delivered >= 2);
}

// --- Ships and structures in bundles (#473, slice 5) -----------------------------------------

namespace
{
struct Assets : Desk
{
    // A parked ship of hull 1, with `iron` aboard and a policy, at the dock: the pilot buys one,
    // loads it, buys another to fly, and the first is left here.
    int Parked(ClientSession& s, int iron = 12, bool insure = true)
    {
        REQUIRE(sim.BuyShip(s, 1));
        const int key = s.currentShip;
        if (iron > 0)
            REQUIRE(s.ship->AddCargo(Good::Iron(), iron));
        if (insure)
            REQUIRE(sim.InsureShip(s, key));
        REQUIRE(sim.BuyShip(s, 1));
        REQUIRE(s.currentShip != key);
        return key;
    }

    static Exchange::Bundle Ship(int key)
    {
        Exchange::Bundle b;
        b.ships.push_back(ShipIdOf(key));
        return b;
    }
    static Exchange::Bundle Struct(int id)
    {
        Exchange::Bundle b;
        b.structures.push_back(id);
        return b;
    }

    // A finished outpost of `owner` in the home system.
    int Build(const std::string& owner)
    {
        const Blueprint* bp = Blueprints::Find("outpost");
        REQUIRE(bp != nullptr);
        auto t = std::make_unique<Structure>(
            Vector2{ 140000.0f + 9000.0f * (float)built_++, -300000.0f }, 0.0f, "Depot " + owner,
            bp->archetype);
        t->SetBlueprint(bp->id);
        const int id = sim.AddStatic(home, std::move(t), owner);
        REQUIRE(id != 0);
        return id;
    }
    const Structure* At(int id) const
    {
        for (const auto& e : sim.SystemById(home)->entities)
            if (e->GetId() == id && e->GetKind() == EntityKind::Structure)
                return static_cast<const Structure*>(e.get());
        return nullptr;
    }
    int         built_ = 0;
    std::string OwnerOf(int id) const { return At(id) != nullptr ? At(id)->GetOwner() : ""; }

    bool Text(const std::vector<Proto::OfferView>& offers, const std::string& part) const
    {
        for (const Proto::OfferView& o : offers)
        {
            if (o.title.find(part) != std::string::npos ||
                o.problem.find(part) != std::string::npos)
                return true;
            for (const std::string& l : o.lines)
                if (l.find(part) != std::string::npos)
                    return true;
        }
        return false;
    }
};
}  // namespace

TEST_CASE("a ship is traded with its fit and its hold; its insurance lapses; both are told (#473)")
{
    Assets         w;
    ClientSession& ann = w.Pilot("ann", 500000.0);
    ClientSession& bob = w.Pilot("bob", 500000.0);
    w.Dock(ann);
    w.Dock(bob);
    const int key = w.Parked(ann);
    REQUIRE(ann.CoverOf(key) > 0.0);
    const std::string design = ann.DesignOf(key);
    w.Open(ann, bob);

    // What may be put in is told to the pilot first: the parked ship, never the flown one.
    const std::vector<Proto::OfferView> offers = w.sim.OffersFor(ann);
    REQUIRE(offers.size() == 1);
    CHECK(offers[0].kind == "ship");
    CHECK(offers[0].ref == ShipIdOf(key));
    CHECK(offers[0].problem.empty());

    w.Act(ann, "put", "", w.Ship(key));
    const Proto::TradeView seller = w.sim.TradeViewFor(ann), buyer = w.sim.TradeViewFor(bob);
    REQUIRE(seller.mine.assets.size() == 1);
    REQUIRE(buyer.theirs.assets.size() == 1);
    CHECK(w.Text(buyer.theirs.assets, "Hold: 12 Iron"));
    CHECK(w.Text(buyer.theirs.assets, "Fit (stock)"));
    CHECK(w.Text(buyer.theirs.assets, "comes to you uninsured"));
    CHECK(w.Text(seller.mine.assets, "lapses with it"));
    // ...and across the wire, in the snapshot.
    Proto::Snapshot snap = w.sim.BuildSnapshot(bob, bob.systemId);
    Proto::Snapshot back;
    REQUIRE(Proto::DecodeSnapshot(Proto::EncodeSnapshot(snap), back));
    REQUIRE(back.player.trade.theirs.assets.size() == 1);
    CHECK(back.player.trade.theirs.assets[0].lines == buyer.theirs.assets[0].lines);

    // A confirm waits for both; nothing moves before.
    w.Confirm(ann);
    CHECK(ann.Owns(key));
    w.Confirm(bob);
    CHECK_FALSE(ann.Owns(key));
    CHECK(ann.CoverOf(key) == 0.0);
    CHECK(ann.berths.count(key) == 0);
    REQUIRE(bob.ownedShips.size() == 2);  // the starter he flies, and this one
    const int got = bob.ownedShips.back();
    CHECK(ShipHull(got) == ShipHull(key));
    CHECK(bob.DesignOf(got) == design);
    CHECK(bob.berths.at(got).hold.Amount(Good::Iron()) == 12);
    CHECK(bob.CoverOf(got) == 0.0);
    CHECK(Told(ann, "Trade with bob done"));
    CHECK(Told(bob, "you received the ship " + GetShipCatalog()[1].name));
}

TEST_CASE(
    "a ship that is flown, the starter, or parked elsewhere is refused with the reason (#473)")
{
    Assets         w;
    ClientSession& ann = w.Pilot("ann", 500000.0);
    ClientSession& bob = w.Pilot("bob", 500000.0);
    w.Dock(ann);
    w.Dock(bob);
    const int key = w.Parked(ann, 0, false);
    w.Open(ann, bob);

    w.Act(ann, "put", "", w.Ship(ann.currentShip));
    CHECK(Told(ann, "you are flying"));
    w.Act(ann, "put", "", w.Ship(0));
    CHECK(Told(ann, "starter"));
    w.Act(ann, "put", "", w.Ship(key + SHIP_STRIDE * 5));
    CHECK(Told(ann, "you have no ship"));
    CHECK(w.sim.TradeViewFor(ann).mine.assets.empty());

    // Put in, then flown before the confirms: the settlement checks again and says so.
    w.Act(ann, "put", "", w.Ship(key));
    REQUIRE(w.sim.TradeViewFor(ann).mine.assets.size() == 1);
    REQUIRE(w.sim.SwitchShip(ann, key));
    CHECK(w.sim.TradeViewFor(bob).theirs.assets[0].problem.find("flying") != std::string::npos);
    w.Confirm(bob);
    w.Confirm(ann);
    CHECK(ann.Owns(key));
    CHECK(bob.ownedShips.size() == 1);
}

TEST_CASE("a structure is sold with its own transfer rules: described, licensed, never in a fight "
          "(#473)")
{
    Assets         w;
    ClientSession& ann = w.Pilot("ann", 50000.0);
    ClientSession& bob = w.Pilot("bob", 50000.0);
    w.Dock(ann);
    w.Dock(bob);
    SystemState& st = *w.sim.SystemById(w.home);
    REQUIRE_FALSE(w.sim.LicenceHolder(st).empty());  // the Guild's space: a licence is asked
    const int id = w.Build("ann");
    w.Open(ann, bob);

    // The holder licenses those it thinks well of: bob is not, and is told before accepting.
    w.Act(ann, "put", "", w.Struct(id));
    CHECK(Told(ann, "would not license bob"));
    CHECK(w.sim.TradeViewFor(ann).mine.assets.empty());

    bob.account.AddReputation(Fac::TradersGuild(), 50.0f);
    w.sim.StepOwners();  // standing is noted while a pilot is on
    ann.journal.clear();
    w.Act(ann, "put", "", w.Struct(id));
    const Proto::TradeView v = w.sim.TradeViewFor(bob);
    REQUIRE(v.theirs.assets.size() == 1);
    CHECK(v.theirs.assets[0].problem.empty());
    CHECK(w.Text(v.theirs.assets, "Licence"));
    CHECK(w.Text(v.theirs.assets, "Wall: hull 100%"));
    CHECK(w.Text(v.theirs.assets, "against a reference fleet"));
    CHECK_FALSE(w.Text(v.theirs.assets, "influence ann has here"));
    CHECK(w.Text(v.theirs.assets, "Holds:"));
    CHECK(w.Text(v.theirs.assets, "outpost"));

    // Under fire, it cannot change hands: the confirm is refused and nothing moves.
    REQUIRE_FALSE(w.sim.DamageStructure(st, id, 1.0f, &bob));
    w.Confirm(ann);
    w.Confirm(bob);
    CHECK(w.OwnerOf(id) == "ann");
    CHECK(w.sim.TradeViewFor(ann).problem.find("under attack") != std::string::npos);

    // The shooting stops; the sale goes through, and the licence goes with it.
    w.sim.SetTime(w.sim.Time() + Simulation::ATTACK_EPISODE_SECONDS + 1.0);
    w.sim.StepOwners();
    w.Act(ann, "withdraw", "", w.Struct(id));
    w.Act(ann, "put", "", w.Struct(id));
    w.Confirm(ann);
    w.Confirm(bob);
    CHECK(w.OwnerOf(id) == "bob");
    CHECK(Told(ann, "Trade with bob done"));
    CHECK(Told(bob, "the structure Depot ann"));
    // Not theirs any more, so it is not theirs to sell again.
    w.Act(ann, "put", "", w.Struct(id));
    CHECK(Told(ann, "is not yours"));
}

TEST_CASE("a contract can hold a ship and a structure: escrow, a description before taking, saved, "
          "and back to a pilot who is away (#473)")
{
    Assets         w;
    ClientSession& ann = w.Pilot("ann", 500000.0);
    ClientSession& bob = w.Pilot("bob", 500000.0);
    w.Dock(ann);
    w.Dock(bob);
    const int key = w.Parked(ann);
    const int tag = w.Build("ann");
    bob.account.AddReputation(Fac::TradersGuild(), 50.0f);
    w.sim.StepOwners();

    Exchange::Bundle give = w.Ship(key);
    give.structures.push_back(tag);
    w.Board(ann, "post", give, w.Credits(9000));
    const int id = w.OpenId();
    REQUIRE(id != 0);
    // Held: the ship is out of her account, the structure is locked where it stands.
    CHECK_FALSE(ann.Owns(key));
    CHECK(ann.CoverOf(key) == 0.0);
    CHECK(w.sim.Contracts().at(id).giveShips.size() == 1);
    CHECK(w.sim.StructureListed(w.home, tag));
    CHECK(Told(ann, "insurance on the ship lapsed"));
    // ...and cannot be handed over or posted twice meanwhile.
    w.Board(ann, "post", w.Struct(tag), w.Credits(1));
    CHECK(w.sim.Contracts().size() == 1);
    CHECK(Told(ann, "already listed"));

    // Bob reads it as the server describes it, over the wire.
    Proto::Snapshot snap = w.sim.BuildSnapshot(bob, bob.systemId);
    Proto::Snapshot back;
    REQUIRE(Proto::DecodeSnapshot(Proto::EncodeSnapshot(snap), back));
    REQUIRE(back.player.board.size() == 1);
    const Proto::DealView& d = back.player.board[0];
    CHECK(d.canAccept);
    REQUIRE(d.giveAssets.size() == 2);
    CHECK(d.giveAssets[0].kind == "ship");
    CHECK(w.Text(d.giveAssets, "Hold: 12 Iron"));
    CHECK(w.Text(d.giveAssets, "Licence"));
    const std::string seen = Obs::DescribeBoard(back.player.board, back.time);
    CHECK(seen.find("the ship") != std::string::npos);
    CHECK(seen.find("STRUCTURE") != std::string::npos);

    // Saved with the world, loaded again, and still there.
    const TempDir     tmp;
    const std::string path = tmp.Path("world.json");
    w.sim.SaveWorld(path);
    {
        Simulation b;
        b.LoadUniverse(std::string(TEST_WORLD_DIR) + "universe.json");
        b.AttachRegion(7, SYSTEMS);
        REQUIRE(b.LoadWorld(path) == Save::Result::Ok);
        REQUIRE(b.Contracts().count(id) == 1);
        const Contract& c = b.Contracts().at(id);
        REQUIRE(c.giveShips.size() == 1);
        CHECK(c.giveShips[0].hold.Amount(Good::Iron()) == 12);
        CHECK(c.giveStructures.size() == 1);
    }

    // Bob takes it: the ship is in his hangar and the structure is his; Ann is paid.
    const double annMoney = ann.account.GetMoney();
    w.Board(bob, "accept", {}, {}, id);
    CHECK(w.sim.Contracts().count(id) == 0);
    CHECK(w.OwnerOf(tag) == "bob");
    REQUIRE(bob.ownedShips.size() == 2);
    CHECK(bob.berths.at(bob.ownedShips.back()).hold.Amount(Good::Iron()) == 12);
    CHECK(ann.account.GetMoney() == doctest::Approx(annMoney + 9000.0));
    CHECK(Told(ann, "was taken by bob"));
    CHECK(Told(bob, "Took contract"));
    CHECK_FALSE(w.sim.StructureListed(w.home, tag));
}

TEST_CASE("a contract's ship goes back when it ends, even to a pilot who is away; a structure is "
          "unlocked (#473)")
{
    Assets         w;
    ClientSession& ann = w.Pilot("ann", 500000.0);
    w.Dock(ann);
    const int        key = w.Parked(ann);
    const int        tag = w.Build("ann");
    Exchange::Bundle give = w.Ship(key);
    give.structures.push_back(tag);
    w.Board(ann, "post", give, w.Credits(5000));
    const int id = w.OpenId();
    REQUIRE(id != 0);

    // Taken back by cancelling: the ship is hers again, uninsured, with its hold.
    w.Board(ann, "cancel", {}, {}, id);
    CHECK(w.sim.Contracts().empty());
    const int back = ann.ownedShips.back();
    CHECK(back == key);  // the first key of its hull that is free
    CHECK(ShipHull(back) == ShipHull(key));
    CHECK(ann.berths.at(back).hold.Amount(Good::Iron()) == 12);
    CHECK(ann.CoverOf(back) == 0.0);
    CHECK_FALSE(w.sim.StructureListed(w.home, tag));

    // Posted again, and left to run out while she is away: she finds it at her next login.
    const TempDir     tmp;
    const std::string path = tmp.Path("ann.json");
    Exchange::Bundle  again = w.Ship(back);
    w.Board(ann, "post", again, w.Credits(5000));
    REQUIRE(w.OpenId() != 0);
    REQUIRE(w.sim.SaveAccount(ann, path));
    w.sim.DestroySession(ann.id);
    w.sim.SetTime(w.sim.Time() + 20.0 * 86400.0);
    w.sim.StepBoard();
    CHECK(w.sim.Contracts().empty());
    ClientSession& again2 = w.Pilot("ann", 0.0);
    REQUIRE(w.sim.LoadAccount(again2, path) == Save::Result::Ok);
    CHECK_FALSE(again2.Owns(back));  // not yet: a book of owners gives it at the next pass
    w.sim.StepOwners();
    CHECK(again2.Owns(back));
    CHECK(Told(again2, "came back to your hangar"));
    // ...and only once.
    w.sim.StepOwners();
    int n = 0;
    for (int k : again2.ownedShips)
        n += ShipHull(k) == ShipHull(back) ? 1 : 0;
    CHECK(n == 2);  // the one she flies, and the one that came back, once
}

TEST_CASE("a structure that is under fire, still being built, or a corporation's cannot be posted "
          "as the pilot's; a taker the holder would refuse is told before taking (#473)")
{
    Assets         w;
    ClientSession& ann = w.Pilot("ann", 50000.0);
    ClientSession& bob = w.Pilot("bob", 50000.0);
    w.Dock(ann);
    w.Dock(bob);
    SystemState& st = *w.sim.SystemById(w.home);
    const int    id = w.Build("ann");

    // Posted openly; bob is not well thought of by the holder, so it is shown, with why, and
    // taking is refused.
    w.Board(ann, "post", w.Struct(id), w.Credits(100));
    const int cid = w.OpenId();
    REQUIRE(cid != 0);
    const std::vector<Proto::DealView> board = w.sim.BoardFor(bob);
    REQUIRE(board.size() == 1);
    CHECK_FALSE(board[0].canAccept);
    CHECK(board[0].why.find("would not license bob") != std::string::npos);
    w.Board(bob, "accept", {}, {}, cid);
    CHECK(w.OwnerOf(id) == "ann");
    CHECK(Told(bob, "would not license"));

    // Well thought of, it can be taken -- unless it is under attack.
    bob.account.AddReputation(Fac::TradersGuild(), 50.0f);
    w.sim.StepOwners();
    REQUIRE_FALSE(w.sim.DamageStructure(st, id, 1.0f, &bob));
    CHECK_FALSE(w.sim.BoardFor(bob)[0].canAccept);
    CHECK(w.sim.BoardFor(bob)[0].why.find("under attack") != std::string::npos);
    w.sim.SetTime(w.sim.Time() + Simulation::ATTACK_EPISODE_SECONDS + 1.0);
    w.sim.StepOwners();
    CHECK(w.sim.BoardFor(bob)[0].canAccept);

    // Courier contracts carry goods only.
    Proto::Act::Board b;
    b.action = "post";
    b.kind = "courier";
    b.giving = w.Struct(id);
    b.giving.credits = 100;
    b.dest = "anywhere";
    std::vector<Proto::TradeAck> acks;
    w.sim.ApplyAction(ann, b, acks);
    CHECK(Told(ann, "carries goods"));
}

TEST_CASE("a listed structure that is destroyed ends its contract and gives the ship back (#473)")
{
    Assets         w;
    ClientSession& ann = w.Pilot("ann", 500000.0);
    w.Dock(ann);
    const int        key = w.Parked(ann);
    const int        tag = w.Build("ann");
    Exchange::Bundle give = w.Ship(key);
    give.structures.push_back(tag);
    w.Board(ann, "post", give, w.Credits(5000));
    REQUIRE(w.OpenId() != 0);
    w.sim.RemoveStatic(w.home, tag);
    w.sim.StepBoard();
    CHECK(w.sim.Contracts().empty());
    CHECK(Told(ann, "lost a structure it listed"));
    int n = 0;
    for (int k : ann.ownedShips)
        n += ShipHull(k) == ShipHull(key) ? 1 : 0;
    CHECK(n >= 1);
}

TEST_CASE("nothing is duplicated or lost across any run of ship and structure deals (#473)")
{
    Assets                      w;
    std::vector<ClientSession*> pilots = { &w.Pilot("ann", 5.0e6), &w.Pilot("bob", 5.0e6),
                                           &w.Pilot("cy", 5.0e6) };
    for (ClientSession* p : pilots)
    {
        w.Dock(*p);
        p->account.AddReputation(Fac::TradersGuild(), 50.0f);
    }
    w.sim.StepOwners();
    for (ClientSession* p : pilots)
        w.Parked(*p, 5, true);
    std::vector<int> tags;
    for (ClientSession* p : pilots)
        tags.push_back(w.Build(p->accountName));

    // Every ship by hull and hold: owned, held in a contract, or waiting for someone away.
    auto ships = [&]()
    {
        long long n = 0, iron = 0;
        for (ClientSession* p : pilots)
        {
            n += (long long)p->ownedShips.size();
            for (const auto& b : p->berths)
                iron += b.second.hold.Amount(Good::Iron());
        }
        for (const auto& kv : w.sim.Contracts())
            for (const ShipCopy& c : kv.second.giveShips)
            {
                n++;
                iron += c.hold.Amount(Good::Iron());
            }
        return std::make_pair(n, iron);
    };
    auto structs = [&]()
    {
        int n = 0;
        for (int id : tags)
            n += w.At(id) != nullptr ? 1 : 0;
        return n;
    };
    const auto before = ships();
    const int  built = structs();
    REQUIRE(built == 3);
    // Pilots keep their parked hulls apart from the flown one: the total of ships is fixed.

    std::uint32_t rng = 4242u;
    auto          next = [&](std::uint32_t n)
    {
        rng = rng * 1664525u + 1013904223u;
        return (rng >> 8) % n;
    };
    int moved = 0;
    for (int i = 0; i < 400; ++i)
    {
        ClientSession& who = *pilots[next(3)];
        ClientSession& other = *pilots[next(3)];
        switch (next(6))
        {
            case 0:  // post a ship or a structure
            {
                Exchange::Bundle give;
                const int        pick = (int)next(4);
                if (pick < 3 && who.ownedShips.size() > 1)
                    give = w.Ship(who.ownedShips[next((std::uint32_t)who.ownedShips.size())]);
                else
                    give = w.Struct(tags[next(3)]);
                w.Board(who, "post", give, w.Credits((long long)next(500)));
                break;
            }
            case 1:
            case 2:
            {
                const int before2 = (int)w.sim.Contracts().size();
                w.Board(who, "accept", {}, {}, w.OpenId());
                moved += (int)w.sim.Contracts().size() < before2 ? 1 : 0;
                break;
            }
            case 3: w.Board(who, "cancel", {}, {}, w.OpenId()); break;
            case 4:  // a direct trade of one thing, confirmed by both
            {
                if (&who == &other)
                    break;
                w.Act(who, "cancel");
                w.Act(who, "open", other.accountName);
                w.Act(other, "open", who.accountName);
                Exchange::Bundle give =
                    next(2) && who.ownedShips.size() > 1
                        ? w.Ship(who.ownedShips[next((std::uint32_t)who.ownedShips.size())])
                        : w.Struct(tags[next(3)]);
                w.Act(who, "put", "", give);
                w.Confirm(who);
                w.Confirm(other);
                moved += w.sim.TradeViewFor(who).mine.assets.empty() &&
                                 !w.sim.TradeViewFor(who).with.empty()
                             ? 1
                             : 0;
                break;
            }
            default:  // time passes: what is left runs out; the shooting stops
                if (next(5) == 0)
                {
                    w.sim.SetTime(w.sim.Time() + 20.0 * 86400.0);
                    w.sim.StepBoard();
                }
                break;
        }
        const auto now = ships();
        CHECK(now.first == before.first);
        CHECK(now.second == before.second);
        CHECK(structs() == built);
    }
    CHECK(moved > 3);
}

TEST_CASE("a structure a siege is against cannot be sold, put in a trade or listed in a contract "
          "(#473)")
{
    Assets w;
    w.Pilot("ann", 50000.0);
    const int         id = w.Build("ann");
    const std::string key = w.sim.StaticKey(w.home, id);
    REQUIRE_FALSE(key.empty());
    const TempDir     tmp;
    const std::string path = tmp.Path("world.json");
    w.sim.SaveWorld(path);

    // The world as saved, with one more plan in it: the Syndicate's siege of that structure,
    // standing at it (a plan is the faction's record, saved like any other).
    nlohmann::json j;
    {
        std::ifstream in(path);
        in >> j;
    }
    j["plans"].push_back({ { "id", 9001 },
                           { "kind", "siege" },
                           { "faction", Factions::Id(Fac::Syndicate()) },
                           { "against", Factions::Id(Fac::TradersGuild()) },
                           { "from", w.entry },
                           { "target", w.home },
                           { "site", key },
                           { "startedAt", 0.0 },
                           { "dueAt", 1.0e9 },
                           { "force", 3.0 },
                           { "evicting", "ann" },
                           { "arrived", true } });
    {
        std::ofstream out(path);
        out << j.dump();
    }
    Simulation b;
    b.LoadUniverse(std::string(TEST_WORLD_DIR) + "universe.json");
    b.AttachRegion(7, SYSTEMS);
    REQUIRE(b.LoadWorld(path) == Save::Result::Ok);
    b.MaterializeAllSystems(SYSTEMS);
    REQUIRE(b.Plans().size() >= 1);
    const SystemState* st = b.SystemById(w.home);
    const Structure*   t = nullptr;
    for (const auto& e : st->entities)
        if (e->GetKind() == EntityKind::Structure && e->GetOwner() == "ann")
            t = static_cast<const Structure*>(e.get());
    REQUIRE(t != nullptr);
    CHECK(b.StructureSaleProblem(*st, *t, "").find("under siege") != std::string::npos);

    // ...and through the verbs: put in a trade, listed in a contract.
    ClientSession& a = b.CreateSession(w.home, Vector2{ 0.0f, 0.0f }, GetShipCatalog()[0].stats);
    a.accountName = "ann";
    a.ship->SetPilotName("ann");
    a.account.SetMoney(5000.0);
    ClientSession& c = b.CreateSession(w.home, Vector2{ 0.0f, 0.0f }, GetShipCatalog()[0].stats);
    c.accountName = "bob";
    c.ship->SetPilotName("bob");
    for (ClientSession* s : { &a, &c })
        for (const auto& e : st->entities)
            if (e->GetKind() == EntityKind::Station &&
                static_cast<const Station&>(*e).GetFaction() == Fac::TradersGuild())
            {
                s->dockedStationId = e->GetId();
                break;
            }
    std::vector<Proto::TradeAck> acks;
    Proto::Act::Board            post;
    post.action = "post";
    post.giving.structures.push_back(t->GetId());
    post.asking.credits = 10;
    b.ApplyAction(a, post, acks);
    CHECK(Told(a, "under siege"));
    CHECK(b.Contracts().empty());
    Proto::Act::Deal open;
    open.action = "open";
    open.with = "bob";
    b.ApplyAction(a, open, acks);
    open.with = "ann";
    b.ApplyAction(c, open, acks);
    Proto::Act::Deal put;
    put.action = "put";
    put.bundle.structures.push_back(t->GetId());
    b.ApplyAction(a, put, acks);
    CHECK(Told(a, "under siege"));
    CHECK(b.TradeViewFor(a).mine.assets.empty());
    // Described to its owner, the reason is on the line too.
    const std::vector<Proto::OfferView> offers = b.OffersFor(a);
    REQUIRE(offers.size() == 1);
    CHECK(offers[0].problem.find("under siege") != std::string::npos);
}

TEST_CASE("a CEO reading a structure contract is told what taking it for the corporation would "
          "mean (#473)")
{
    Assets         w;
    ClientSession& ann = w.Pilot("ann", 500000.0);
    ClientSession& bob = w.Pilot("bob", 500000.0);
    w.Dock(ann);
    w.Dock(bob);
    REQUIRE(w.sim.Corporations().Create("bob", "Beta", "BB", 1.8e9).Ok());
    bob.account.AddReputation(Fac::TradersGuild(), 50.0f);
    w.sim.StepOwners();
    const int id = w.Build("ann");
    w.Board(ann, "post", w.Struct(id), w.Credits(100));
    REQUIRE(w.OpenId() != 0);

    const std::vector<Proto::DealView> board = w.sim.BoardFor(bob);
    REQUIRE(board.size() == 1);
    REQUIRE(board[0].giveAssets.size() == 1);
    CHECK(w.Text(board[0].giveAssets, "For Beta [BB], holds:"));
    CHECK(w.Text(board[0].giveAssets, "For Beta [BB], licence:"));
    // Someone in no corporation is told of themselves only.
    ClientSession& cy = w.Pilot("cy", 500000.0);
    w.Dock(cy);
    REQUIRE(w.sim.BoardFor(cy).size() == 1);
    CHECK_FALSE(w.Text(w.sim.BoardFor(cy)[0].giveAssets, "For Beta"));
}
