#pragma once

#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

// What one side of an exchange puts in (#473, documents/player_exchange.md): a *bundle*, the
// server's own description of goods, credits and charts. A direct trade has one per pilot;
// the exchange contracts that follow it have a giving and an asking one. Nothing in it is
// free text: every line is a thing the server checks and describes back.
namespace Exchange
{

// A receipt shows the fee charged, including fractions of a credit. The whole-credit
// balance required to cover a charge is a separate figure used in refusals.
inline std::string FeeText(double fee)
{
    char text[64];
    std::snprintf(text, sizeof text, fee == std::floor(fee) ? "%.0f cr" : "%.2f cr", fee);
    return text;
}

// Goods and modules (modules are goods, #472 slice 10): `amount` units of resource `type`,
// taken from the container `from` as InventoryList names them -- "hold" when empty.
struct GoodLine
{
    int         type = -1;  // ResourceType as int
    int         amount = 0;
    std::string from;
};

// A chart on offer: a system, as its id. The side that is *receiving* is told a `text` instead
// of a name -- what is new to them -- because a name and a place are the goods themselves.
struct ChartLine
{
    std::string system;  // empty on the receiving side's list
    std::string text;
};

struct Bundle
{
    std::vector<GoodLine>    goods;
    long long                credits = 0;
    std::vector<std::string> charts;  // systems, by id or name when asked for; ids when held
    // A ship of the giver's, by its id (#356), parked where the deal is done: its fit, its hold
    // and its design go with it, its insurance does not (slice 5).
    std::vector<std::string> ships;
    // A structure of the giver's in the system the deal is done in, by its id (#468): the
    // structure's own transfer rules apply -- its licence is asked of the new party, a siege
    // refuses it (slice 5).
    std::vector<int> structures;

    bool Empty() const
    {
        return goods.empty() && credits <= 0 && charts.empty() && ships.empty() &&
               structures.empty();
    }
};

// The most lines one bundle may carry on the wire, and the most a direct trade holds.
inline constexpr size_t MAX_LINES = 32;
// Units of one good on a line (and of one good in a whole trade): a sum of lines stays far from
// what an int holds, and nothing a hold carries is anywhere near it.
inline constexpr int MAX_UNITS = 1000000;
// Credits a bundle may name: a double holds whole credits exactly to here.
inline constexpr long long MAX_CREDITS = 1000000000000LL;

}  // namespace Exchange
