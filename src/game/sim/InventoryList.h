#pragma once

#include "economy/Resource.h"
#include "sim/Protocol.h"

#include <map>
#include <string>
#include <string_view>
#include <vector>

// The inventory window as lists (#472): the containers reachable from where the pilot is, and
// what each holds. The half of the window with no drawing in it, as MissionList is for the
// missions window; the agent's `inventory` tool reads the same lists, so a container has one
// name and one count in both.
//
// A container is (place, holder, division) -- documents/holds_and_storage.md. What is
// reachable comes from the snapshot: the hold always, and, docked at a structure whose storage
// is the pilot's side's (#438), that storage; docked at a station that keeps hangars, the
// pilot's hangar there.
namespace InventoryList
{

struct Container
{
    std::string      id;     // what a move names it by: "hold", "hangar", "storage"
    std::string      name;   // what the window calls it: "Hold", "Hangar", "Storage"
    std::vector<int> goods;  // how many of each good, in AllResourceTypes order
    int              capacity = 0;
    // Of `capacity`, room only mined goods may fill: a ship's ore hold (#572, slice 12). They
    // may fill the rest too; nothing else may fill this.
    int ore = 0;
    // Nothing goes in or out: a hangar whose rent is owed (#472).
    bool closed = false;
    // Goods come out and never go in: a wreck, or another pilot's can.
    bool takeOnly = false;
    // Goods go in and never out: a division the pilot's role may put into but not take from
    // (#472 slice 5).
    bool putOnly = false;
    // A division of a structure's storage shares one room with the others (#472 slice 5): the
    // structure's whole capacity and what all of them hold, which are what the window and the
    // agent show once; `capacity` stays what this one can still take in. 0: not a division.
    int pool = 0;
    int poolUsed = 0;

    int Amount(ResourceType type) const;
    int Used() const;
    int Room() const;
    int OreUsed() const;                // the room its mined goods take
    int Room(ResourceType type) const;  // ...for one more of `type`, the ore hold counted
};

// The ship alone, without copying hangar and corporation storage for a capacity check.
Container Hold(const Proto::PlayerView& p);

// The hold first, then what is reachable here.
std::vector<Container> Reachable(const Proto::PlayerView& p);
// ...and in space, the cans and wrecks within loot reach that hold anything (#472), from the
// snapshot's entities and the layout's archetypes; `account` is who is asking, whose own cans
// take more. Ids "can:<id>".
std::vector<Container> Reachable(const Proto::Snapshot&                    snap,
                                 const std::map<int, Proto::EntityLayout>& layout,
                                 const std::string&                        account);
// The units a can of one's own holds at most: Simulation::CAN_UNITS, which the server checks.
constexpr int CAN_UNITS = 10000;

// "5 Iron, 3 Ice": what a per-good list holds, for a line of text; empty for nothing.
std::string Describe(const std::vector<int>& goods);
int         Total(const std::vector<int>& goods);   // units
int         Volume(const std::vector<int>& goods);  // room (#472)
// How cargo is written wherever it is shown -- the client's windows and econagent's text
// (#650): units first, then the room they take, so "50 Iron (500 m3)" and a hold of
// "500 / 500 m3" can be read together. A capacity is room, a list of goods is units; one
// helper keeps the two from being mistaken for each other.
std::string Units(ResourceType type, int amount);          // "50 Iron (500 m3)"
std::string DescribeUnits(const std::vector<int>& goods);  // "50 Iron (500 m3), 3 Ice (3 m3)"
std::string Room(int used, int capacity);                  // "500 / 500 m3"
std::string HoldLine(int used, int capacity);              // "Hold 500 / 500 m3"

// The goods an active mission still has to be handed in from the hold (#650): a mining job's
// ore, a supply job's goods, a market contract's. Derived from the snapshot's missions each
// time and never stored; a sale of these units is the pilot's to confirm.
struct Reserved
{
    std::vector<int> units;  // per good, in AllResourceTypes order, at most what the hold has
    std::vector<std::string> notes;  // per good: "31 reserved for Mine 31 Iron"; empty for none

    int         Of(ResourceType type) const;
    std::string Note(ResourceType type) const;
    // What of `held` is free to sell or move.
    int Free(ResourceType type, int held) const;
};
Reserved ReservedFor(const Proto::Snapshot& snap);

// What a sale of `wanted` units of a good would take, given the reservation: `amount` goes
// ahead, `heldBack` is reserved units the sale would also have eaten, unless `force`. Only the
// hold has any reserved; `from` is the container's id ("" or "hold" for it).
struct SellCheck
{
    int         held = 0;      // in the container
    int         amount = 0;    // units to sell
    int         heldBack = 0;  // reserved units left out of it
    int         reserved = 0;  // the good's reserved units in all
    std::string note;          // "31 reserved for ..."
};
SellCheck CheckSell(const Proto::Snapshot& snap, ResourceType type, int wanted,
                    const std::string& from, bool force);

// Why a purchase stopped short, for "bought 12 of 20 -- not enough money": `snap` as it is after
// the purchase, `room` what the container has left for the good. Empty when nothing stopped it.
std::string BuyShortReason(const Proto::Snapshot& snap, ResourceType type, int room);

// The one with this id, or null.
const Container* Find(const std::vector<Container>& all, std::string_view id);

struct Row
{
    ResourceType type;
    std::string  name;
    int          amount = 0;
    float        price = 0.0f;     // what the market here pays a unit; 0 where there is none
    double       value = 0.0;      // amount times price
    int          volume = 1;       // the room one unit takes (#472)
    double       perVolume = 0.0;  // what a unit of room holds, at the market's price here
};

// What a container holds, in AllResourceTypes order, with nothing that is not there. `filter`
// keeps the goods whose name contains it, in any case; `prices` is the snapshot's market here,
// empty when there is none.
std::vector<Row> Rows(const Container& c, const std::vector<float>& prices,
                      std::string_view filter = {});

// Find a selected good again after a hold update. A missing stack returns -1.
int RowIndex(const std::vector<Row>& rows, int typeIndex);

// How many of a good a move can carry: no more than wanted, than `from` has, than `to` has
// room for. The server counts again; this is what a button offers.
int Movable(const Container& from, const Container& to, ResourceType type, int wanted);

// The amount buttons beside the field: one, ten, half of what there is (at least one), all.
enum class Preset
{
    One,
    Ten,
    Half,
    All,
};
int PresetAmount(Preset preset, int available);

}  // namespace InventoryList
