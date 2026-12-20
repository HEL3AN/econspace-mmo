// Ships and structures in a bundle (#473 slice 5, documents/player_exchange.md): a ship parked
// where a deal is done, or a structure standing in its system, changes hands the way goods do --
// held by the server, described in full to both sides, checked again at the last moment.
//
// A ship is a pilot's record (ClientSession: ownedShips, designs, berths, insurance), so
// changing hands is taking that record out of one account and writing it into another's under
// the first key of its hull that is free there. Its fit, its hold and its design go with it; its
// insurance does not -- a hull cannot be insured, dumped for the payout and traded on. In a
// contract it is taken out at posting and held in the contract (saved with it), and goes back,
// to a pilot who is away through the book of owners, if the contract ends untaken.
//
// A structure is not moved: it stays where it stands, and `HandOver` (#468) is the whole of what
// a sale does -- its licence, storage and rules of engagement go with it, the new party's leave
// is asked again (#431 slice 6), and it weighs on a different party's influence from then on.
// Listed in a contract it is locked against dismantling and handing over. A sale is refused
// while it is still being built, under siege or under attack: nobody sells a wall out from
// under the guns, and nobody buys one by accident.
//
// Everything is described by the server (OfferView), to the one reading it: a ship's hull, fit,
// hold, worth and that its insurance lapses; a structure's system, tier, hull, licence, rent
// owed, what it weighs toward who holds the system. A refusal the buyer would meet is told
// before they accept.
//
// One translation unit of Simulation (#17).

#include "sim/Simulation.h"

#include "core/Archetype.h"
#include "core/Blueprint.h"
#include "core/Faction.h"
#include "core/Fitting.h"
#include "entities/Ship.h"
#include "entities/ShipType.h"
#include "entities/Structure.h"
#include "sim/FactionMind.h"
#include "sim/WorldRules.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace
{
bool SameName(const std::string& a, const std::string& b)
{
    if (a.size() != b.size())
        return false;
    for (size_t i = 0; i < a.size(); ++i)
        if (std::tolower((unsigned char)a[i]) != std::tolower((unsigned char)b[i]))
            return false;
    return true;
}

std::string Cr(double c)
{
    return std::to_string((long long)std::llround(c)) + " cr";
}

std::string Hours(double seconds)
{
    const double h = std::max(0.0, seconds) / 3600.0;
    char         buf[40];
    if (h < 1.0)
        std::snprintf(buf, sizeof buf, "%.0f min", h * 60.0);
    else if (h < 48.0)
        std::snprintf(buf, sizeof buf, "%.0f h", h);
    else
        std::snprintf(buf, sizeof buf, "%.0f days", h / 24.0);
    return buf;
}

// "engine" for "hull.engine", "pulse laser" for "weapon.pulse_laser".
std::string ModuleName(const std::string& id)
{
    std::string n = id.substr(id.rfind('.') == std::string::npos ? 0 : id.rfind('.') + 1);
    for (char& c : n)
        if (c == '_')
            c = ' ';
    return n;
}

}  // namespace

const Structure* Simulation::StructureOfId(const SystemState& st, int id)
{
    for (const auto& e : st.entities)
        if (e->GetId() == id && e->GetKind() == EntityKind::Structure)
            return static_cast<const Structure*>(e.get());
    return nullptr;
}

// --- Ships ------------------------------------------------------------------------------------

std::string Simulation::ShipSaleProblem(const ClientSession& s, int key) const
{
    const std::vector<ShipType>& catalog = GetShipCatalog();
    if (!s.Owns(key) || ShipHull(key) < 0 || ShipHull(key) >= (int)catalog.size())
        return "you have no such ship";
    const std::string name = catalog[(size_t)ShipHull(key)].name;
    if (key == 0)
        return "the starter " + name + " is free for every pilot: nobody trades it";
    if (key == s.currentShip)
        return "you are flying the " + name +
               ": only a parked ship can be traded -- switch to "
               "another ship first";
    if (!s.IsDocked())
        return "dock at the station the deal is at: a ship is traded where it is parked";
    if (!ShipIsHere(s, key))
    {
        const auto b = s.berths.find(key);
        return "the " + name + " is parked at " +
               (b != s.berths.end() ? PlaceName(b->second.place) : std::string("elsewhere")) +
               ", not here";
    }
    return std::string();
}

ShipCopy Simulation::PeekShip(const ClientSession& s, int key) const
{
    ShipCopy c;
    c.hull = ShipHull(key);
    c.design = s.DesignOf(key);
    c.from = s.accountName;
    c.place = PlaceKeyHere(s);
    const auto b = s.berths.find(key);
    if (b != s.berths.end())
    {
        c.hold = b->second.hold;
        if (!b->second.place.empty())
            c.place = b->second.place;
    }
    return c;
}

ShipCopy Simulation::TakeShip(ClientSession& s, int key)
{
    ShipCopy c = PeekShip(s, key);
    s.ownedShips.erase(std::remove(s.ownedShips.begin(), s.ownedShips.end(), key),
                       s.ownedShips.end());
    s.shipDesigns.erase(key);
    s.berths.erase(key);
    s.insurance.erase(key);  // it lapses: the hull is not insured by what the seller paid
    return c;
}

int Simulation::GiveShip(ClientSession& s, const ShipCopy& c)
{
    const int key = s.NextKey(c.hull);
    s.ownedShips.push_back(key);
    s.shipDesigns[key] = c.design;
    ClientSession::Berth b;
    b.place = c.place;
    b.hold = c.hold;
    s.berths[key] = std::move(b);
    return key;
}

double Simulation::ShipCopyValue(const ShipCopy& c, const SystemState& st) const
{
    const std::vector<ShipType>& catalog = GetShipCatalog();
    if (c.hull < 0 || c.hull >= (int)catalog.size())
        return 0.0;
    const ShipType&         t = catalog[(size_t)c.hull];
    const Ships::Catalogue& ships = Archetypes::ShipCatalogue();
    const Ships::Design*    stock = ships.FindDesign(t.stats.design);
    const Ships::Design*    flown = designs_.Find(c.design);
    if (stock == nullptr)
        return t.price;
    std::vector<float> ore;
    for (ResourceType rt : AllResourceTypes())
        ore.push_back((float)st.market.GetPrice(rt));
    return ShipValue(ships, t.price, *stock, flown != nullptr ? *flown : *stock, ore);
}

std::string Simulation::ShipLabel(const ShipCopy& c) const
{
    const std::vector<ShipType>& catalog = GetShipCatalog();
    std::string                  aboard;
    for (const auto& [type, n] : c.hold.All())
        aboard += (aboard.empty() ? "" : ", ") + std::to_string(n) + " " + ResourceName(type);
    return "the ship " +
           (c.hull >= 0 && c.hull < (int)catalog.size() ? catalog[(size_t)c.hull].name
                                                        : std::string("(unknown)")) +
           (aboard.empty() ? std::string(", empty hold") : " with " + aboard + " aboard");
}

Proto::OfferView Simulation::DescribeShip(const ShipCopy& c, const ClientSession& viewer,
                                          bool buyer, double lapsing, const SystemState* st) const
{
    (void)viewer;
    const std::vector<ShipType>& catalog = GetShipCatalog();
    Proto::OfferView             o;
    o.kind = "ship";
    if (c.hull < 0 || c.hull >= (int)catalog.size())
    {
        o.title = "a ship that is not in this world";
        o.problem = "it cannot be traded";
        return o;
    }
    const ShipType& t = catalog[(size_t)c.hull];
    o.ref = ShipIdOf(ShipKey(c.hull, 0));
    o.title = t.name;
    ShipStats  stats = t.stats;
    const bool refitted = c.design != t.stats.design;
    if (!ShipStatsFor(c.design, stats))
        stats = t.stats;
    char buf[200];
    std::snprintf(buf, sizeof buf,
                  "speed %.0f, turn %.1f, cargo %d, mining %.1f/s, hull %.0f, guns %.0f/shot",
                  stats.maxSpeed, stats.turnSpeed, stats.cargoCapacity, stats.miningRate,
                  stats.hull, stats.damage);
    o.lines.push_back(buf);
    // The fit, as the design lists it.
    const Ships::Design* d = designs_.Find(c.design);
    if (d == nullptr)
        d = Archetypes::ShipCatalogue().FindDesign(c.design);
    std::map<std::string, int> fit;
    if (d != nullptr)
        for (const Ships::FitLine& l : d->fit)
            fit[ModuleName(l.module)] += std::max(1, l.count);
    std::string fitText;
    for (const auto& [name, n] : fit)
        fitText += (fitText.empty() ? "" : ", ") + std::to_string(n) + "x " + name;
    o.lines.push_back(std::string(refitted ? "Fit (refitted): " : "Fit (stock): ") +
                      (fitText.empty() ? std::string("none") : fitText));
    // The hold goes with it, in full.
    std::string hold;
    for (const auto& [type, n] : c.hold.All())
        hold += (hold.empty() ? "" : ", ") + std::to_string(n) + " " + ResourceName(type);
    o.lines.push_back("Hold: " + (hold.empty() ? std::string("empty") : hold) + " (goes with it)");
    if (st != nullptr)
        o.lines.push_back("Worth about " + Cr(ShipCopyValue(c, *st)) + " at this market");
    if (buyer)
        o.lines.push_back("Insurance does not transfer: it comes to you uninsured");
    else if (lapsing > 0.0)
        o.lines.push_back("Insurance does not transfer: your policy (" + Cr(lapsing) +
                          " of cover) lapses with it");
    else
        o.lines.push_back("Insurance does not transfer: it is not insured now");
    if (!c.place.empty() && PlaceName(c.place).size() > 0)
        o.lines.push_back("Parked at " + PlaceName(c.place));
    return o;
}

// --- Structures -------------------------------------------------------------------------------

Structure* Simulation::StructureNamed(SystemState& st, int id) const
{
    for (const auto& e : st.entities)
        if (e->GetId() == id && e->GetKind() == EntityKind::Structure)
            return static_cast<Structure*>(e.get());
    return nullptr;
}

bool Simulation::StructureListed(const std::string& system, int id) const
{
    const std::string key = StaticKey(system, id);
    if (key.empty())
        return false;
    for (const auto& kv : contracts_)
        if (kv.second.IsExchange() && kv.second.system == system)
            for (const std::string& k : kv.second.giveStructures)
                if (k == key)
                    return true;
    return false;
}

std::string Simulation::StructureSaleProblem(const SystemState& st, const Structure& t,
                                             const std::string& to) const
{
    FactionId f;
    if (Outposts::FactionOf(t.GetOwner(), f))
        return t.GetName() + " is a faction's: it is not for sale";
    if (t.IsBuilding())
        return t.GetName() + " is still being built";
    const std::string key = StaticKey(st.id, t.GetId());
    for (const auto& kv : director_.Plans().All())
        if (kv.second.kind == Plan::Kind::Siege && kv.second.target == st.id &&
            kv.second.site == key)
            return t.GetName() + " is under siege: a wall is not sold out from under the guns";
    if (attacks_.count(st.id + "/" + key) != 0)
        return t.GetName() + " is under attack: it cannot change hands until the shooting stops";
    if (!to.empty())
    {
        // The new owner's count of structures is capped as a builder's is (#468): a structure
        // handed over or sold is not a way past it.
        std::string        corpId;
        const Corps::Corp* corp = Corps::CorpOwner(to, corpId) ? corps_.Find(corpId) : nullptr;
        const int          cap = Blueprints::PerAccount();
        const int          most = corp != nullptr ? cap * (int)corp->members.size() : cap;
        if (cap > 0 && StructuresOwnedBy(to) >= most)
            return OwnerName(to) + " already has " + std::to_string(most) +
                   " structures standing: no more may be taken over";
        // The new party asks the holder's leave again: a sale is not a way past a refusal.
        const std::string holder = LicenceHolder(st);
        const std::string party = StructureParty(to);
        std::string       why;
        if (!holder.empty() && !party.empty() && !OwnSpace(party, holder) &&
            !Admits(st, holder, party, why))
            return HolderName(holder) + " would not license " + OwnerName(to) + " in " +
                   SystemName(st.id) + ": " + why;
    }
    return std::string();
}

double Simulation::StructureValue(const SystemState& st, const Structure& t) const
{
    double           v = 0.0;
    const Blueprint* bp = t.GetBlueprint();
    if (bp != nullptr)
        for (const auto& [type, n] : bp->cost)
            v += n * st.market.Mid(type);
    return v;
}

std::string Simulation::StructureLabel(const SystemState& st, const Structure& t) const
{
    return "the structure " + t.GetName() + " in " + SystemName(st.id);
}

Proto::OfferView Simulation::DescribeStructure(const SystemState& st, const Structure& t,
                                               const std::string& to, bool buyer) const
{
    Proto::OfferView o;
    o.kind = "structure";
    o.ref = std::to_string(t.GetId());
    const Blueprint* bp = t.GetBlueprint();
    o.title = t.GetName() + (bp != nullptr ? " (" + bp->name + ")" : std::string());
    o.problem = StructureSaleProblem(st, t, to);
    char buf[240];
    std::snprintf(buf, sizeof buf, "In %s; %s tier; owned by %s", SystemName(st.id).c_str(),
                  bp != nullptr && !bp->tier.empty() ? bp->tier.c_str() : "no",
                  OwnerName(t.GetOwner()).c_str());
    o.lines.push_back(buf);
    // The wall, in the yardstick every wall is measured in (#568): how long the reference fleet
    // needs, net of the mending, and how many of its ships' guns it takes to out-fire the mending.
    const float              maxHull = t.MaxHull(time_);
    const float              frac = t.HullFraction(time_);
    const float              mend = t.MendRate();
    const Blueprints::Siege& siege = Blueprints::SiegeRules();
    const std::string        hullNow = std::to_string((int)std::lround(frac * 100.0f)) + "%";
    if (siege.referenceDps <= 0.0f || siege.referenceShip <= 0.0f)
    {
        std::snprintf(buf, sizeof buf, "Hull %s now (%.0f of %.0f)", hullNow.c_str(),
                      frac * maxHull, maxHull);
        o.lines.push_back(buf);
    }
    else
    {
        const std::string fleet = std::to_string(std::max(1, siege.referenceShips)) + " warship" +
                                  (siege.referenceShips > 1 ? "s" : "");
        std::string       wall = "Wall: hull " + hullNow + " now; ";
        if (mend >= siege.referenceDps)
            wall += "it mends faster than a reference fleet of " + fleet +
                    " can fire: it holds against them";
        else
        {
            const double secs = (double)(frac * maxHull) / (double)(siege.referenceDps - mend);
            wall += "holds about " + Hours(secs) + " against a reference fleet of " + fleet;
        }
        if (mend > 0.0f)
        {
            std::snprintf(buf, sizeof buf, "; fire below %.1f ship%s' guns does nothing (it mends)",
                          mend / siege.referenceShip,
                          mend / siege.referenceShip == 1.0f ? "" : "s");
            wall += buf;
        }
        else
            wall += "; it does not mend now, so any fire counts";
        o.lines.push_back(wall);
    }
    if (t.GetStoredUsed() > 0)
        o.lines.push_back("Storage: " + std::to_string(t.GetStoredUsed()) +
                          " units aboard go with it");

    // The licence: what is paid and what is owed goes with the structure.
    const std::string holder = LicenceHolder(st);
    const std::string oldParty = StructureParty(t.GetOwner());
    const std::string party = to.empty() ? std::string() : StructureParty(to);
    const std::string whose = buyer ? "your" : "the buyer's";
    const double      rent = LicenceRent(st);
    const double      period = WorldRules::LicenceRules().periodDays * 86400.0;
    if (holder.empty())
        o.lines.push_back("Licence: none needed -- nobody holds " + SystemName(st.id));
    else if (!party.empty() && OwnSpace(party, holder))
        o.lines.push_back("Licence: none needed -- it would stand in its owner's own space");
    else
    {
        const Corps::Licence* had = oldParty.empty() ? nullptr : LicenceOf(oldParty, st.id);
        const Corps::Licence* has = party.empty() ? nullptr : LicenceOf(party, st.id);
        if (has != nullptr && has->holder == holder && time_ < has->until)
            o.lines.push_back("Licence: " + whose + " own from " + HolderName(holder) +
                              " stands, paid for " + Hours(has->until - time_) + " more");
        else if (had != nullptr && had->holder == holder)
        {
            if (time_ < had->until)
                o.lines.push_back("Licence: " + HolderName(holder) + "'s, paid for " +
                                  Hours(had->until - time_) + " more, then " + Cr(rent) +
                                  " a week; it goes with the structure");
            else
            {
                const double weeks = std::ceil((time_ - had->until) / std::max(1.0, period));
                o.lines.push_back("Licence: " + HolderName(holder) + "'s, RENT UNPAID for " +
                                  Hours(time_ - had->until) + " (about " + Cr(weeks * rent) +
                                  " owed at " + Cr(rent) + " a week); the debt goes with it");
            }
        }
        else
            o.lines.push_back("Licence: it stands in " + HolderName(holder) +
                              "'s space without one; " + Cr(rent) + " a week is asked of " +
                              (to.empty() ? std::string("the new owner")
                               : buyer    ? std::string("you")
                                          : std::string("the buyer")) +
                              " from the sale");
    }

    // What it does to who holds the system.
    bool              claim = false;
    const float       w = InfluenceWeight(t, claim);
    const std::string heldBy =
        HolderOf(st.agg).empty() ? std::string("nobody") : HolderName(HolderOf(st.agg));
    if (w <= 0.0f)
        o.lines.push_back("Holds: it weighs nothing toward who holds " + SystemName(st.id) + " (" +
                          heldBy + " does)");
    else
    {
        InfluenceMap now = InfluenceIn(st);
        const auto   have = now.corp.find(oldParty);
        int          theirs = 0;  // their structures here, to say what this one is among them
        for (const auto& e : st.entities)
            if (e->GetKind() == EntityKind::Structure && StructureParty(e->GetOwner()) == oldParty)
                ++theirs;
        const std::string owner = OwnerName(t.GetOwner());
        const std::string what = claim ? "claim" : "structure";
        std::string       text =
            "Holds: " + heldBy + " holds " + SystemName(st.id) + "; " +
            (theirs <= 1
                 ? "this " + what + " is " + owner + "'s only structure here"
                 : "this " + what + " is 1 of " + owner + "'s " + std::to_string(theirs) +
                       " structures here, weighing " + std::to_string((int)std::lround(w)) +
                       " of the " +
                       std::to_string((int)std::lround(have != now.corp.end() ? have->second : w)) +
                       " influence they have");
        if (!party.empty() && !oldParty.empty() && party != oldParty)
        {
            InfluenceMap after = now;
            after.corp[oldParty] = std::max(0.0f, after.corp[oldParty] - w);
            after.corp[party] += w;
            if (claim)
                after.corpClaims.insert(party);
            // Only a corporation or a faction holds a system: a pilot in none, whatever they
            // have there, cannot take the lead.
            auto leader = [&](const InfluenceMap& m)
            {
                std::string best;
                float       most = 0.0f;
                for (const auto& kv : m.corp)
                    if (kv.first.rfind(InfluenceMap::PILOT, 0) != 0 && kv.second > most)
                    {
                        most = kv.second;
                        best = kv.first;
                    }
                for (FactionId f : Factions::All())
                    if (m.faction[f] >= most && m.faction[f] > 0.0f)
                    {
                        most = m.faction[f];
                        best = InfluenceMap::Key(f);
                    }
                return best;
            };
            const std::string before = leader(now), then = leader(after);
            auto              named = [&](const std::string& key)
            { return key.empty() ? std::string("nobody") : HolderName(key); };
            if (before != then)
                text += "; the sale moves the lead here from " + named(before) + " to " +
                        named(then) + ": with a claim, and leading long enough, the system";
            else if (party.rfind(InfluenceMap::PILOT, 0) == 0 &&
                     oldParty.rfind(InfluenceMap::PILOT, 0) == 0)
                text += "; pilots in no corporation cannot hold a system: it changes nothing "
                        "there";
            else
                text += "; the sale does not change who leads here";
        }
        o.lines.push_back(text);
    }
    return o;
}

// --- What a pilot may put in --------------------------------------------------------------------

std::vector<Proto::OfferView> Simulation::OffersFor(const ClientSession& s) const
{
    std::vector<Proto::OfferView> out;
    const SystemState*            st = SystemOf(s);
    if (st == nullptr || s.accountName.empty())
        return out;
    // The ships parked here (and a ship the pilot flies is listed, with why not).
    for (int key : s.ownedShips)
    {
        if (key == 0 || key == s.currentShip || !s.IsDocked() || !ShipIsHere(s, key))
            continue;  // the starter, the flown ship, or one parked elsewhere: not on offer here
        const std::string problem = ShipSaleProblem(s, key);
        const double      cover = s.CoverOf(key);
        Proto::OfferView  o = DescribeShip(PeekShip(s, key), s, false, cover, st);
        o.ref = ShipIdOf(key);
        o.title += key / SHIP_STRIDE > 0 ? " #" + std::to_string(key / SHIP_STRIDE + 1) : "";
        o.problem = problem;
        out.push_back(std::move(o));
    }
    // Structures here: the pilot's own, and a corporation's they command.
    for (const auto& e : st->entities)
    {
        if (e->GetKind() != EntityKind::Structure || e->GetOwner().empty())
            continue;
        const Structure& t = static_cast<const Structure&>(*e);
        const bool       own = SameName(t.GetOwner(), s.accountName);
        if (!own && !corps_.Commands(s.accountName, t.GetOwner()))
            continue;
        Proto::OfferView o = DescribeStructure(*st, t, std::string(), false);
        if (!own)
            o.lines.push_back("Belongs to " + OwnerName(t.GetOwner()) +
                              ": give it by a contract posted for the corporation");
        if (StructureListed(st->id, t.GetId()))
            o.problem = "it is already listed in a contract";
        out.push_back(std::move(o));
    }
    return out;
}

std::vector<Proto::OfferView> Simulation::AssetOffers(const Contract&      c,
                                                      const ClientSession& viewer, bool mine,
                                                      const std::string& takeAs) const
{
    std::vector<Proto::OfferView> out;
    const SystemState*            st = SystemById(c.system);
    for (const ShipCopy& copy : c.giveShips)
    {
        out.push_back(DescribeShip(copy, viewer, !mine, 0.0, st));
    }
    for (const std::string& key : c.giveStructures)
    {
        const Structure* t = nullptr;
        if (st != nullptr)
            for (const auto& kv : st->keys)
                if (kv.second == key)
                    t = StructureOfId(*st, kv.first);
        if (t == nullptr)
        {
            Proto::OfferView o;
            o.kind = "structure";
            o.title = "a structure that is gone";
            o.problem = "it no longer stands";
            out.push_back(std::move(o));
            continue;
        }
        Proto::OfferView o = DescribeStructure(*st, *t, mine ? std::string() : takeAs, !mine);
        if (!SameName(t->GetOwner(), c.issuer))
            o.problem = "it is no longer the poster's";
        // A CEO or director may take it for the corporation: what that would mean for its
        // licence and for who holds the system is told too.
        const Corps::Corp* vc = mine ? nullptr : corps_.Of(viewer.accountName);
        if (vc != nullptr && corps_.Commands(viewer.accountName, Corps::OwnerOf(vc->id)))
        {
            const Proto::OfferView alt = DescribeStructure(*st, *t, Corps::OwnerOf(vc->id), true);
            for (const std::string& line : alt.lines)
                if (line.rfind("Licence:", 0) == 0 || line.rfind("Holds:", 0) == 0)
                    o.lines.push_back("For " + vc->name + " [" + vc->ticker + "], " +
                                      (char)std::tolower((unsigned char)line[0]) + line.substr(1));
            if (!alt.problem.empty() && o.problem.empty())
                o.lines.push_back("For " + vc->name + " [" + vc->ticker +
                                  "] it is refused: " + alt.problem);
        }
        out.push_back(std::move(o));
    }
    return out;
}

std::string Simulation::AssetProblem(const Contract& c, const std::string& taker) const
{
    const SystemState* st = SystemById(c.system);
    for (const std::string& key : c.giveStructures)
    {
        const Structure* t = nullptr;
        if (st != nullptr)
            for (const auto& kv : st->keys)
                if (kv.second == key)
                    t = StructureOfId(*st, kv.first);
        if (t == nullptr)
            return "a structure it gives no longer stands";
        if (!SameName(t->GetOwner(), c.issuer))
            return t->GetName() + " is no longer the poster's";
        const std::string why = StructureSaleProblem(*st, *t, taker);
        if (!why.empty())
            return why;
    }
    return std::string();
}

void Simulation::StepAssetListings()
{
    std::vector<std::pair<int, std::string>> over;
    for (const auto& kv : contracts_)
    {
        const Contract& c = kv.second;
        if (!c.IsExchange() || c.giveStructures.empty())
            continue;
        const SystemState* st = SystemById(c.system);
        for (const std::string& key : c.giveStructures)
        {
            const Structure* t = nullptr;
            if (st != nullptr)
                for (const auto& k : st->keys)
                    if (k.second == key)
                        t = StructureOfId(*st, k.first);
            if (t == nullptr)
            {
                over.emplace_back(kv.first, "lost a structure it listed");
                break;
            }
            if (!SameName(t->GetOwner(), c.issuer))
            {
                over.emplace_back(kv.first, "was left without the structure it listed");
                break;
            }
        }
    }
    for (const auto& [id, why] : over)
        EndDeal(id, why);
}

void Simulation::ReturnShip(const std::string& account, const ShipCopy& c, const std::string& why)
{
    for (auto& kv : sessions_)
        if (kv.second.accountName == account)
        {
            GiveShip(kv.second, c);
            kv.second.RecordEvent(
                Ev::Kind::Notice,
                "Back in your hangar" +
                    (PlaceName(c.place).empty() ? std::string() : " at " + PlaceName(c.place)) +
                    ": " + ShipLabel(c) + " (" + why + ")");
            return;
        }
    owners_[account].ships.push_back(c);  // given at their next login (StepOwners)
}

// --- Saved forms ------------------------------------------------------------------------------

nlohmann::json Simulation::ShipCopyJson(const ShipCopy& c)
{
    nlohmann::json hold = nlohmann::json::array();
    for (const auto& [type, n] : c.hold.All())
        hold.push_back({ Goods::Id(type), n });
    return { { "hull", ShipIdOf(ShipKey(c.hull, 0)) },
             { "design", c.design },
             { "hold", hold },
             { "place", c.place },
             { "from", c.from } };
}

bool Simulation::ShipCopyFrom(const nlohmann::json& j, ShipCopy& c)
{
    if (!j.is_object() || !j.contains("hull") || !j["hull"].is_string())
        return false;
    int key = 0;
    if (!ShipKeyFromId(j["hull"].get<std::string>(), key))
        return false;  // a hull this world no longer has cannot be given back
    c.hull = ShipHull(key);
    c.design = j.value("design", std::string());
    c.place = j.value("place", std::string());
    c.from = j.value("from", std::string());
    if (j.contains("hold") && j["hold"].is_array())
        for (const nlohmann::json& l : j["hold"])
        {
            ResourceType g;
            if (l.is_array() && l.size() >= 2 && l[0].is_string() && l[1].is_number_integer() &&
                Goods::Find(l[0].get<std::string>(), g) && l[1].get<int>() > 0)
                c.hold.Add(g, l[1].get<int>());
        }
    return true;
}
