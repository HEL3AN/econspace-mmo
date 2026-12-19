#include <doctest/doctest.h>

#include "goods_named.h"
#include "economy/Inventory.h"
#include "sim/InventoryList.h"
#include "missions/Mission.h"
#include "sim/Observation.h"

#include <string>

// The inventory window as lists (#472): which containers are reachable from where the pilot
// is, what each holds, and what a move between them can carry -- the numbers the window's
// buttons and the agent's inventory tool both offer.

using InventoryList::Container;
using InventoryList::Preset;

namespace
{
Proto::PlayerView Pilot()
{
    Proto::PlayerView p;
    p.cargoByType.assign((size_t)Goods::Count(), 0);
    p.cargoByType[(size_t)Good::Iron().Index()] = 30;
    p.cargoByType[(size_t)Good::Crystal().Index()] = 4;
    p.cargoUsed = 34;
    p.cargoCap = 500;
    return p;
}
}  // namespace

TEST_CASE("Inventory: goods by type, as every container holds them")
{
    Inventory inv;
    CHECK(inv.Empty());
    inv.Add(Good::Iron(), 10);
    inv.Add(Good::Iron(), 5);
    inv.Add(Good::Ice(), 0);  // nothing
    inv.Add(Good::Ice(), -3);
    CHECK(inv.Amount(Good::Iron()) == 15);
    CHECK(inv.Amount(Good::Ice()) == 0);
    CHECK(inv.Used() == 150);      // Iron takes 10 a unit (#472)
    CHECK(inv.All().size() == 1);  // none at zero

    CHECK(inv.Remove(Good::Iron(), 4) == 4);
    CHECK(inv.Remove(Good::Iron(), 100) == 11);  // what there was
    CHECK(inv.Remove(Good::Ice(), 1) == 0);
    CHECK(inv.Empty());
}

TEST_CASE("Inventory: in space only the hold is reachable")
{
    const auto all = InventoryList::Reachable(Pilot());
    REQUIRE(all.size() == 1);
    CHECK(all[0].id == "hold");
    CHECK(all[0].Used() == 320);
    CHECK(all[0].Room() == 180);
    CHECK(InventoryList::Find(all, "storage") == nullptr);
}

TEST_CASE("Inventory: docked at one's own structure, its storage is listed after the hold")
{
    Proto::PlayerView p = Pilot();
    p.docked = true;
    p.storageCap = 10000;
    p.storedByType.assign((size_t)Goods::Count(), 0);
    p.storedByType[(size_t)Good::Ice().Index()] = 200;
    const auto all = InventoryList::Reachable(p);
    REQUIRE(all.size() == 2);
    const Container* store = InventoryList::Find(all, "storage");
    REQUIRE(store != nullptr);
    CHECK(store->Used() == 2000);
    CHECK(store->Room() == 8000);

    // Docked somewhere whose storage is not the pilot's side's: the server sends none.
    p.storageCap = 0;
    CHECK(InventoryList::Reachable(p).size() == 1);
}

TEST_CASE("Inventory: a container's rows are what it holds, priced where there is a market")
{
    const auto         all = InventoryList::Reachable(Pilot());
    std::vector<float> prices((size_t)Goods::Count(), 0.0f);
    prices[(size_t)Good::Iron().Index()] = 10.0f;
    const auto rows = InventoryList::Rows(all[0], prices);
    REQUIRE(rows.size() == 2);  // nothing that is not there
    CHECK(rows[0].type == Good::Iron());
    CHECK(rows[0].amount == 30);
    CHECK(rows[0].value == doctest::Approx(300.0));
    CHECK(rows[1].type == Good::Crystal());
    CHECK(rows[1].price == 0.0f);  // no market for it here

    // In space there are no prices at all.
    CHECK(InventoryList::Rows(all[0], {})[0].value == 0.0);
}

TEST_CASE("Inventory: the filter keeps names that contain it, in any case")
{
    const auto all = InventoryList::Reachable(Pilot());
    const auto rows = InventoryList::Rows(all[0], {}, "CRYS");
    REQUIRE(rows.size() == 1);
    CHECK(rows[0].type == Good::Crystal());
    CHECK(InventoryList::Rows(all[0], {}, "zz").empty());
}

TEST_CASE("Inventory: a move carries no more than wanted, held, or there is room for")
{
    Container hold;
    hold.id = "hold";
    hold.goods.assign((size_t)Goods::Count(), 0);
    hold.goods[(size_t)Good::Iron().Index()] = 30;
    hold.capacity = 500;
    Container store;
    store.id = "storage";
    store.goods.assign((size_t)Goods::Count(), 0);
    store.capacity = 200;

    CHECK(InventoryList::Movable(hold, store, Good::Iron(), 10) == 10);
    CHECK(InventoryList::Movable(hold, store, Good::Iron(), 100) == 20);  // the room
    CHECK(InventoryList::Movable(hold, store, Good::Ice(), 10) == 0);     // none held
    CHECK(InventoryList::Movable(hold, hold, Good::Iron(), 10) == 0);     // nowhere to go
}

TEST_CASE("Inventory: the amount presets")
{
    CHECK(InventoryList::PresetAmount(Preset::One, 30) == 1);
    CHECK(InventoryList::PresetAmount(Preset::Ten, 30) == 10);
    CHECK(InventoryList::PresetAmount(Preset::Ten, 4) == 4);
    CHECK(InventoryList::PresetAmount(Preset::Half, 31) == 15);
    CHECK(InventoryList::PresetAmount(Preset::Half, 1) == 1);
    CHECK(InventoryList::PresetAmount(Preset::All, 31) == 31);
    CHECK(InventoryList::PresetAmount(Preset::All, 0) == 0);
}

TEST_CASE("Inventory: the agent's inventory tool reads the same containers as the window")
{
    Proto::Snapshot snap;
    snap.player = Pilot();
    Obs::View v;
    v.snapshot = &snap;
    std::string text = Obs::DescribeInventory(v);
    CHECK(text.find("INVENTORY in space") != std::string::npos);
    CHECK(text.find("Hold (hold) 320 / 500 m3: 30 Iron (300 m3), 4 Crystal (20 m3)") !=
          std::string::npos);
    CHECK(text.find("Storage") == std::string::npos);

    snap.player.docked = true;
    snap.player.storageCap = 100;
    snap.player.storedByType.assign((size_t)Goods::Count(), 0);
    text = Obs::DescribeInventory(v);
    CHECK(text.find("Storage (storage) 0 / 100 m3: empty") != std::string::npos);
    CHECK(text.find("move_goods") != std::string::npos);
}

TEST_CASE("an ore hold takes mined goods alone, and mined goods may fill the rest too (#572)")
{
    const ResourceType iron = Good::Iron(), circuits = Good::Named("Circuits");
    Inventory          hold;
    // 100 of room, 60 of it ore-only: 40 for anything.
    CHECK(hold.Room(100, 60, iron) == 100);
    CHECK(hold.Room(100, 60, circuits) == 40);
    hold.Add(iron, 7);  // 70 volume of ore: spills 10 into the general room
    CHECK(hold.Room(100, 60, iron) == 30);
    CHECK(hold.Room(100, 60, circuits) == 30);
    hold.Add(circuits, 30);
    CHECK(hold.Fits(100, 60));
    CHECK(hold.Room(100, 60, iron) == 0);
    CHECK_FALSE(hold.Fits(100, 90));  // an ore hold grown at the general hold's cost: no
    CHECK(hold.Room(100, 0, circuits) == 0);

    // The list a window and the agent read says the same.
    Container c;
    c.id = "hold";
    c.capacity = 100;
    c.ore = 60;
    c.goods.assign((size_t)Goods::Count(), 0);
    CHECK(c.Room(circuits) == 40);
    Container to = c;
    CHECK(InventoryList::Movable(c, to, circuits, 1000) == 0);  // same id
    to.id = "other";
    c.goods[(size_t)iron.Index()] = 0;
    CHECK(InventoryList::Movable(to, c, circuits, 1000) == 0);  // nothing to give
    to.goods = c.goods;
    to.goods[(size_t)circuits.Index()] = 100;
    CHECK(InventoryList::Movable(to, c, circuits, 1000) == 40);
}

// A hold's capacity is room and its list is units (#650); units a mission needs are reserved.
TEST_CASE("Inventory: units with their room, and what a mission reserves")
{
    const ResourceType iron = Good::Iron();
    const int          volume = Goods::Volume(iron);
    CHECK(InventoryList::Units(iron, 50) == "50 Iron (" + std::to_string(50 * volume) + " m3)");
    CHECK(InventoryList::HoldLine(500, 500) == "Hold 500 / 500 m3");

    Proto::Snapshot snap;
    snap.player = Pilot();
    snap.player.cargoByType[(size_t)iron.Index()] = 50;
    snap.player.docked = true;

    // Nothing asks for it: all of it is free.
    CHECK(InventoryList::ReservedFor(snap).Of(iron) == 0);
    InventoryList::SellCheck free = InventoryList::CheckSell(snap, iron, 1000, "", false);
    CHECK(free.amount == 50);
    CHECK(free.heldBack == 0);

    // A mining job for 31 Iron, derived from the missions every time.
    Proto::MissionView m;
    m.type = (int)MissionType::Mining;
    m.title = "Mining";
    m.resource = iron.Index();
    m.targetCount = 31;
    snap.missionActive.push_back(m);
    const InventoryList::Reserved r = InventoryList::ReservedFor(snap);
    CHECK(r.Of(iron) == 31);
    CHECK(r.Free(iron, 50) == 19);
    CHECK(r.Note(iron) == "31 reserved for Mining: 31 Iron");
    CHECK(r.Of(Good::Crystal()) == 0);

    // The tool's sale stops at the free units and says why; force sells the rest too.
    const InventoryList::SellCheck stop = InventoryList::CheckSell(snap, iron, 100000, "", false);
    CHECK(stop.amount == 19);
    CHECK(stop.heldBack == 31);
    CHECK(stop.note == "31 reserved for Mining: 31 Iron");
    CHECK(InventoryList::CheckSell(snap, iron, 100000, "", true).amount == 50);
    CHECK(InventoryList::CheckSell(snap, iron, 10, "", false).heldBack == 0);  // within the free
    CHECK(InventoryList::CheckSell(snap, iron, 100000, "hold", false).amount == 19);

    // More wanted than held: reserved is what the hold has, never more.
    snap.missionActive[0].targetCount = 80;
    CHECK(InventoryList::ReservedFor(snap).Of(iron) == 50);
    CHECK(InventoryList::CheckSell(snap, iron, 5, "", false).amount == 0);

    // A bounty reserves nothing.
    snap.missionActive[0].type = (int)MissionType::Bounty;
    CHECK(InventoryList::ReservedFor(snap).Of(iron) == 0);
}
