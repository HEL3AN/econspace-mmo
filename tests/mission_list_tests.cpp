#include <doctest/doctest.h>

#include "goods_named.h"
#include "economy/Resource.h"
#include "missions/Mission.h"
#include "sim/MissionList.h"

#include <map>
#include <string>

// What the missions window lists (#297), decided without a window.

namespace
{
Proto::MissionView Job(MissionType type, int giver, int dest = 0, int target = 0, int progress = 0)
{
    Proto::MissionView m;
    m.type = (int)type;
    m.title = "Job";
    m.giverStationId = giver;
    m.destStationId = dest;
    m.targetCount = target;
    m.progress = progress;
    m.rewardMoney = 1200.0;
    return m;
}

Proto::EntityLayout StationAt(int id, const char* name)
{
    Proto::EntityLayout l;
    l.id = id;
    l.kind = Proto::EntityKind::Station;
    l.name = name;
    return l;
}
}  // namespace

TEST_CASE("MissionList: active missions say how far along they are and where they end")
{
    Proto::Snapshot snap;
    snap.player.cargoByType.assign(8, 0);
    snap.player.cargoByType[0] = 7;

    Proto::MissionView bounty = Job(MissionType::Bounty, 10, 0, 5, 2);
    Proto::MissionView mining = Job(MissionType::Mining, 10, 0, 20);
    mining.resource = 0;  // the first good
    Proto::MissionView delivery = Job(MissionType::Delivery, 10, 99);
    Proto::MissionView done = Job(MissionType::Bounty, 10, 0, 3, 3);
    done.completable = true;
    snap.missionActive = { bounty, mining, delivery, done };

    std::map<int, Proto::EntityLayout> layout{ { 10, StationAt(10, "Vale Station") } };
    Obs::View                          view;
    view.snapshot = &snap;
    view.layout = &layout;

    const std::vector<MissionList::Row> rows = MissionList::Build(view, MissionList::Board::Active);
    REQUIRE(rows.size() == 4);

    CHECK(rows[0].index == 0);
    CHECK(rows[0].kind == "bounty");
    CHECK(rows[0].status == "2 / 5");
    CHECK(rows[0].progress == doctest::Approx(0.4f));
    CHECK(rows[0].handInName == "Vale Station");
    CHECK(rows[0].handInHere);
    CHECK_FALSE(rows[0].needs.empty());

    // Mining counts what the hold carries.
    CHECK(rows[1].status == "7 / 20");

    // A delivery ends at its destination, which is in another system: nothing to fly to here.
    CHECK(rows[2].handInId == 99);
    CHECK(rows[2].status == "deliver");
    CHECK(rows[2].progress < 0.0f);
    CHECK_FALSE(rows[2].handInHere);

    // Ready is the server's word, and then nothing more is needed.
    CHECK(rows[3].ready);
    CHECK(rows[3].status == "ready");
    CHECK(rows[3].needs.empty());
}

TEST_CASE("MissionList: offers are the docked station's board, numbered as the server numbers them")
{
    Proto::Snapshot snap;
    snap.missionOffers = { Job(MissionType::Mining, 10), Job(MissionType::Delivery, 10, 11) };
    Obs::View view;
    view.snapshot = &snap;

    const std::vector<MissionList::Row> rows = MissionList::Build(view, MissionList::Board::Offers);
    REQUIRE(rows.size() == 2);
    CHECK(rows[1].index == 1);
    CHECK(rows[1].kind == "delivery");
    CHECK(rows[1].reward == doctest::Approx(1200.0));
    CHECK(MissionList::Build(view, MissionList::Board::Active).empty());

    Obs::View nothing;
    CHECK(MissionList::Build(nothing, MissionList::Board::Offers).empty());
}

TEST_CASE("MissionList: a parcel fits the ship's available hold, including ore space (#7)")
{
    const ResourceType iron = Good::Iron(), food = Good::Named("Food");
    Proto::PlayerView  player;
    player.docked = true;
    player.hangar.capacity = 1000;  // station storage cannot carry the parcel
    player.cargoCap = 100;
    player.oreCap = 60;
    player.cargoByType.assign((size_t)Goods::Count(), 0);
    player.cargoByType[food.Index()] = 6;  // 30 of the 40 general m3 already used
    player.cargoUsed = 30;
    auto parcel = Job(MissionType::Delivery, 10, 11, 2);
    parcel.resource = food.Index();
    CHECK(MissionList::ParcelFits(player, parcel));
    parcel.targetCount = 3;
    CHECK_FALSE(MissionList::ParcelFits(player, parcel));
    parcel.resource = iron.Index();
    parcel.targetCount = 7;  // ore can use the remaining 10 general m3 too
    CHECK(MissionList::ParcelFits(player, parcel));
    --player.cargoCap;
    CHECK_FALSE(MissionList::ParcelFits(player, parcel));
    parcel.targetCount = 0;
    CHECK(MissionList::ParcelFits(player, parcel));  // no parcel to load
    parcel.targetCount = -1;
    CHECK_FALSE(MissionList::ParcelFits(player, parcel));
    parcel.targetCount = 1;
    parcel.resource = -1;
    CHECK_FALSE(MissionList::ParcelFits(player, parcel));
    parcel.resource = Goods::Count();
    CHECK_FALSE(MissionList::ParcelFits(player, parcel));
    CHECK(MissionList::ParcelFits({}, Job(MissionType::Contract, 10, 11, 200)));
}

TEST_CASE("MissionList: a delivery only sends the pilot on when the parcel is still aboard (#7)")
{
    Proto::Snapshot snap;
    auto            parcel = Job(MissionType::Delivery, 10, 11, 4);
    parcel.resource = 0;
    snap.missionActive = { parcel };
    snap.player.cargoByType = { 4 };
    Obs::View view;
    view.snapshot = &snap;
    const auto row = [&] { return MissionList::Build(view, MissionList::Board::Active).at(0); };
    CHECK(row().aboard);
    CHECK(row().status == "aboard");
    --snap.player.cargoByType[0];
    CHECK_FALSE(row().aboard);
    CHECK(row().status == "missing");
    CHECK(row().needs.find("not in the hold") != std::string::npos);
}

TEST_CASE("MissionList: suggest the first fitting delivery to a named local station (#7)")
{
    Proto::Snapshot snap;
    snap.player.docked = true;
    snap.player.dockedStationId = 10;
    snap.player.cargoCap = 40;
    auto offer = [](int id, int dest, int amount)
    {
        auto m = Job(MissionType::Delivery, 10, dest, amount);
        m.resource = Good::Iron().Index();
        m.offerId = id;
        return m;
    };
    auto contract = offer(1, 11, 1);
    contract.type = (int)MissionType::Contract;
    snap.missionOffers = {
        contract,         offer(0, 11, 1), offer(Offers::ContractOffer(1), 11, 1),
        offer(2, 10, 1),  offer(3, 12, 1), offer(4, 13, 1),
        offer(5, 14, 1),  offer(6, 11, 0), offer(7, 11, 5),
        offer(42, 11, 4), offer(8, 11, 2)
    };
    std::map<int, Proto::EntityLayout> layout{ { 10, StationAt(10, "Vale Station") },
                                               { 11, StationAt(11, "Vale Yards") },
                                               { 12, StationAt(12, "") },
                                               { 13, StationAt(13, "Planet") } };
    layout.at(13).kind = Proto::EntityKind::Planet;
    Obs::View view;
    CHECK(MissionList::FirstDelivery(view) == 0);
    view.snapshot = &snap;
    CHECK(MissionList::FirstDelivery(view) == 0);
    view.layout = &layout;
    CHECK(MissionList::FirstDelivery(view) == 42);
    CHECK(snap.missionOffers.front().offerId == 1);
    snap.player.cargoCap = 20;
    CHECK(MissionList::FirstDelivery(view) == 8);
    snap.player.docked = false;
    CHECK(MissionList::FirstDelivery(view) == 0);
    snap.player.docked = true;
    snap.missionActive.push_back(Job(MissionType::Bounty, 10));
    CHECK(MissionList::FirstDelivery(view) == 0);
    snap.missionActive.clear();
    view.layout = nullptr;
    Proto::EntitySnapshot station;
    station.id = 11;
    station.kind = Proto::EntityKind::Station;
    station.name = "Vale Yards";
    snap.entities.push_back(station);
    CHECK(MissionList::FirstDelivery(view) == 8);
}

TEST_CASE("MissionList: count a paid hand-in only for the requested ready mission (#7)")
{
    auto first = Job(MissionType::Delivery, 10, 11, 4);
    first.offerId = 19;
    first.completable = true;
    first.rewardMoney = 408.1;
    auto second = first;
    second.offerId = 27;
    Proto::Snapshot before, after;
    before.missionActive = { first, second };
    before.player.money = 500.0;
    after.missionActive = { first };
    after.player.money = before.player.money + second.rewardMoney;
    CHECK_FALSE(MissionList::HandInPaid(before, after, -1));
    CHECK_FALSE(MissionList::HandInPaid(before, after, 2));
    CHECK_FALSE(MissionList::HandInPaid(before, after, 0));
    CHECK(MissionList::HandInPaid(before, after, 1));
    after.missionActive = { second, first };
    CHECK_FALSE(MissionList::HandInPaid(before, after, 1));
    after.missionActive = { first };
    after.player.money -= 0.01;
    CHECK_FALSE(MissionList::HandInPaid(before, after, 1));
    after.player.money = before.player.money;
    CHECK_FALSE(MissionList::HandInPaid(before, after, 1));
    after.player.money += second.rewardMoney + 1.0;
    CHECK(MissionList::HandInPaid(before, after, 1));
    before.missionActive[1].completable = false;
    CHECK_FALSE(MissionList::HandInPaid(before, after, 1));
}

TEST_CASE("MissionList: the selected order survives an earlier expiry and a reconnect (#7)")
{
    auto parcel = Job(MissionType::Delivery, 10, 11, 4);
    auto other = parcel;
    ++other.resource;
    Proto::Snapshot snap;
    snap.missionActive = { Job(MissionType::Survey, 10), parcel, other };
    CHECK(MissionList::ActiveIndex(snap, parcel) == 1);
    snap.missionActive.erase(snap.missionActive.begin());
    CHECK(MissionList::ActiveIndex(snap, parcel) == 0);
    CHECK(MissionList::ActiveIndex(snap, other) == 1);
    snap.missionActive.erase(snap.missionActive.begin());
    CHECK(MissionList::ActiveIndex(snap, parcel) == -1);
}

TEST_CASE("MissionList: identify restored missions by their terms and count duplicates (#7)")
{
    auto parcel = Job(MissionType::Delivery, 10, 11, 4);
    parcel.completable = true;
    Proto::Snapshot before, after;
    before.missionActive = { parcel, parcel };
    after.missionActive = { parcel };
    after.player.money = parcel.rewardMoney;
    CHECK(MissionList::HandInPaid(before, after, 0));

    before.missionActive = { parcel };
    auto& other = after.missionActive.front();
    other.progress++;
    other.completable = false;
    CHECK_FALSE(MissionList::HandInPaid(before, after, 0));
    SUBCASE("kind")
    {
        other.type = (int)MissionType::Mining;
    }
    SUBCASE("issuer")
    {
        ++other.giverStationId;
    }
    SUBCASE("destination")
    {
        ++other.destStationId;
    }
    SUBCASE("plan")
    {
        ++other.planId;
    }
    SUBCASE("amount")
    {
        ++other.targetCount;
    }
    SUBCASE("good")
    {
        ++other.resource;
    }
    SUBCASE("reward")
    {
        other.rewardMoney += 1.0;
    }
    CHECK(MissionList::HandInPaid(before, after, 0));
}

TEST_CASE("MissionList: an escort job says where its convoy is and points at its hauler (#430)")
{
    Proto::Snapshot    snap;
    Proto::MissionView m = Job(MissionType::Escort, 10, 0, 1, 0);
    m.planId = 7;
    m.systemId = "r1-2-3";
    m.systemName = "Kor";
    m.convoySystemId = "r1-1-0";
    m.convoySystemName = "Vela";
    m.convoyNextName = "Ost";
    snap.missionActive = { m };
    Obs::View view;
    view.snapshot = &snap;

    // Waiting to set out.
    std::vector<MissionList::Row> rows = MissionList::Build(view, MissionList::Board::Active);
    REQUIRE(rows.size() == 1);
    CHECK(rows[0].status == "waiting at Vela");
    CHECK(rows[0].convoy == "waiting at Vela");
    CHECK_FALSE(rows[0].rode);
    CHECK(rows[0].handInId == 0);
    CHECK_FALSE(rows[0].handInHere);

    // On its way, in another system: where it is and where it goes next.
    snap.missionActive[0].convoyMoving = true;
    rows = MissionList::Build(view, MissionList::Board::Active);
    CHECK(rows[0].status == "en route in Vela \xe2\x86\x92 Ost");
    CHECK(Obs::ConvoyStatus(snap.missionActive[0], "->") == "en route in Vela -> Ost");
    snap.missionActive[0].convoyNextName.clear();
    CHECK(MissionList::Build(view, MissionList::Board::Active)[0].status ==
          "en route in Vela \xe2\x86\x92 its site");

    // Here, with the ship: the hauler is what the job points at.
    Proto::EntitySnapshot hauler;
    hauler.id = 55;
    hauler.kind = Proto::EntityKind::Npc;
    hauler.name = "Guild hauler";
    snap.entities.push_back(hauler);
    snap.missionActive[0].haulerId = 55;
    snap.missionActive[0].convoyEscortIds = { 56, 57 };
    snap.missionActive[0].rode = true;
    rows = MissionList::Build(view, MissionList::Board::Active);
    CHECK(rows[0].status == "with convoy");
    CHECK(rows[0].rode);
    CHECK(rows[0].handInId == 55);
    CHECK(rows[0].handInName == "Guild hauler");
    CHECK(rows[0].handInHere);
    CHECK(rows[0].needs.find("hauler (#55)") != std::string::npos);

    // ...and the instruments know its ships for this pilot's convoy.
    CHECK(Obs::ConvoyPartOf(snap, 55) == Obs::ConvoyPart::Hauler);
    CHECK(Obs::ConvoyPartOf(snap, 57) == Obs::ConvoyPart::Escort);
    CHECK(Obs::ConvoyPartOf(snap, 58) == Obs::ConvoyPart::None);
    CHECK(Obs::ConvoyPartOf(snap, 0) == Obs::ConvoyPart::None);
}

TEST_CASE(
    "MissionList: a survey job is a plan's job, handed in anywhere, and counts its scan (#345)")
{
    Proto::Snapshot    snap;
    Proto::MissionView m = Job(MissionType::Survey, 10, 0, 1, 0);
    m.planId = 9;
    m.systemId = "r1-2-3";
    m.systemName = "Kor";
    m.title = "Survey: Kor";
    snap.missionActive = { m };
    snap.missionOffers = { m };
    Obs::View view;
    view.snapshot = &snap;

    std::vector<MissionList::Row> rows = MissionList::Build(view, MissionList::Board::Offers);
    REQUIRE(rows.size() == 1);
    CHECK(rows[0].kind == "survey");
    CHECK(rows[0].job);
    CHECK(rows[0].where == "Kor");
    rows = MissionList::Build(view, MissionList::Board::Active);
    REQUIRE(rows.size() == 1);
    CHECK(rows[0].status == "0 / 1");
    snap.missionActive[0].progress = 1;
    CHECK(MissionList::Build(view, MissionList::Board::Active)[0].progress ==
          doctest::Approx(1.0f));
}
