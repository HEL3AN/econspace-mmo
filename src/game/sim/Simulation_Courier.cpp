// Courier contracts (#473 slice 4, documents/player_exchange.md section 5): a pilot, or a
// corporation, puts goods up at one station and a reward to have them carried to another. The
// goods and the reward are held by the server from the posting, as an exchange's escrow is. A
// courier docked at the origin takes the contract: the collateral the issuer asked is taken from
// their money and held, and the goods are released into *their hold* -- they are carried, hold
// volume matters, and the way between the stations is whatever it is.
//
// Docked at the destination, the courier hands in: the goods out of their hold into the room the
// issuer has there (reserved when the contract was posted), the reward and the collateral back to
// the courier. When the time runs out, or the goods are no longer in the courier's hold -- the
// ship was lost, the goods jettisoned or put away -- the collateral and the reward are the
// issuer's. What a courier does with goods they still hold is their own affair; that is what the
// collateral is for, and the board shows how much of the goods' value it covers.
//
// The NPC delivery service (#472) is the ceiling of what a courier is worth: the board shows its
// quote for the same route beside the reward, and its issuer may send the goods by it instead.
// Both are one shipment model (`Shipment`, hangar to hangar, arriving when the world clock says).
//
// One translation unit of Simulation (#17).

#include "sim/Simulation.h"

#include "core/Faction.h"
#include "entities/Entity.h"
#include "entities/Ship.h"
#include "sim/WorldRules.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <string>
#include <vector>

namespace
{
constexpr double HOUR = 3600.0;

bool SameText(const std::string& a, const std::string& b)
{
    if (a.size() != b.size())
        return false;
    for (size_t i = 0; i < a.size(); ++i)
        if (std::tolower((unsigned char)a[i]) != std::tolower((unsigned char)b[i]))
            return false;
    return true;
}

std::string Cr(long long c)
{
    return std::to_string(c) + " cr";
}

std::string SystemOfKey(const std::string& key)
{
    return key.substr(0, key.find('|'));
}

// "5 Iron, 3 Ice".
std::string GoodsText(const Inventory& goods)
{
    std::string out;
    for (const auto& [type, n] : goods.All())
        out += (out.empty() ? "" : ", ") + std::to_string(n) + " " + ResourceName(type);
    return out.empty() ? std::string("nothing") : out;
}
}  // namespace

int Simulation::KeptRoom(const std::string& issuer, const std::string& place) const
{
    int kept = 0;
    for (const auto& kv : contracts_)
    {
        const Contract& c = kv.second;
        if (!c.IsExchange() || c.issuer != issuer)
            continue;
        if (c.IsCourier())
        {
            if (c.dest == place)
                kept += c.giveGoods.Used();
        }
        else if (c.place == place)
        {
            Inventory ask;
            for (const Exchange::GoodLine& g : c.asking.goods)
                ask.Add(ResourceType::FromIndex(g.type), g.amount);
            kept += ask.Used();
        }
    }
    return kept;
}

std::string Simulation::FindDestination(const ClientSession& s, const std::string& text,
                                        std::string& why) const
{
    if (text.empty())
    {
        why = "name the station it goes to";
        return std::string();
    }
    auto keeps = [](const Entity& e)
    { return e.GetKind() == EntityKind::Station && e.Has(Component::Storage); };
    if (text.find('|') != std::string::npos)
    {
        const SystemState* in = nullptr;
        const Entity*      e = OfficeStation(text, &in);
        if (e == nullptr || !keeps(*e) || !Knows(s, in->id))
        {
            why = "no station of yours to know by that key";
            return std::string();
        }
        return text;
    }
    // "Station, System", or the station's name alone when only one known system has it.
    std::string  name = text, system;
    const size_t cut = text.rfind(", ");
    if (cut != std::string::npos)
    {
        name = text.substr(0, cut);
        system = text.substr(cut + 2);
    }
    // The station's name alone is enough when one known station has it (a prefix is read the same
    // way, when exactly one does): the picker lists "Station, System", but an agent types a name.
    std::vector<std::string> found, prefixed;
    for (const auto& kv : systems_)
    {
        const SystemState& st = kv.second;
        if (!system.empty() && !SameText(SystemName(st.id), system) && !SameText(st.id, system))
            continue;
        if (!Knows(s, st.id))
            continue;
        for (const auto& e : st.entities)
        {
            if (!keeps(*e))
                continue;
            if (SameText(e->GetName(), name))
                found.push_back(HangarKey(st, *e));
            else if (name.size() >= 3 && e->GetName().size() > name.size() &&
                     SameText(e->GetName().substr(0, name.size()), name))
                prefixed.push_back(HangarKey(st, *e));
        }
    }
    if (found.empty() && prefixed.size() == 1)
        return prefixed[0];
    if (found.size() == 1)
        return found[0];
    if (found.empty() && prefixed.empty())
        why = "you know no station called " + text +
              " that keeps hangars; deals lists the ones "
              "you may name";
    else
    {
        std::string                     names;
        const std::vector<std::string>& many = found.empty() ? prefixed : found;
        for (size_t i = 0; i < many.size() && i < 4; ++i)
            names += (names.empty() ? "" : "; ") + PlaceName(many[i]);
        why = "several stations answer to " + name + " (" + names +
              (many.size() > 4 ? "; ..." : "") + "): say \"Station, System\"";
    }
    return std::string();
}

std::vector<std::string> Simulation::DestinationsFor(const ClientSession& s) const
{
    // Every station this pilot knows that keeps hangars, the system they are in first, then the
    // rest by system: what a courier may be sent to. Where they are docked is left out -- a
    // courier contract goes to another station.
    std::string here;
    if (const Entity* station = DockedHangarStation(s))
        if (const SystemState* st = SystemOf(s))
            here = HangarKey(*st, *station);
    const SystemState*       mine = SystemOf(s);
    std::vector<std::string> nearby, distant;
    for (const auto& kv : systems_)
    {
        const SystemState& st = kv.second;
        if (!Knows(s, st.id))
            continue;
        for (const auto& e : st.entities)
            if (e->GetKind() == EntityKind::Station && e->Has(Component::Storage))
            {
                const std::string key = HangarKey(st, *e);
                if (key != here)
                    (mine != nullptr && st.id == mine->id ? nearby : distant)
                        .push_back(PlaceName(key));
            }
    }
    std::sort(distant.begin(), distant.end());
    std::sort(nearby.begin(), nearby.end());
    nearby.insert(nearby.end(), distant.begin(), distant.end());
    if (nearby.size() > MAX_DESTINATIONS)
        nearby.resize(MAX_DESTINATIONS);
    return nearby;
}

// --- Taking ---------------------------------------------------------------------------------

bool Simulation::AcceptCourier(ClientSession& s, const Contract& c, bool forCorp)
{
    auto refuse = [&](const std::string& why)
    {
        s.RecordEvent(Ev::Kind::Notice, "Contract not taken: " + why);
        return false;
    };
    if (time_ >= c.deadline)
        return refuse("it has run out of time");
    std::string        corpId;
    const Corps::Corp* corp = forCorp ? corps_.Of(s.accountName) : nullptr;
    if (corp != nullptr)
        corpId = corp->id;
    if (corp != nullptr ? corp->treasury < (double)c.collateral
                        : std::floor(s.account.GetMoney()) < (double)c.collateral)
        return refuse((corp != nullptr ? "the treasury lacks " : "you lack ") + Cr(c.collateral) +
                      " of collateral");
    std::string why;
    Container   hold;
    if (!ContainerOf(s, "hold", hold, why) || !hold.accepts)
        return refuse("no hold to carry it in: " + why);
    Inventory after = *hold.goods;
    for (const auto& [type, n] : c.giveGoods.All())
    {
        const int fits =
            after.Room(hold.capacity, hold.ore, type) / std::max(1, Goods::Volume(type));
        if (fits < n)
            return refuse("your hold has room for " + std::to_string(std::max(0, fits)) + " " +
                          ResourceName(type) + ", not " + std::to_string(n));
        after.Add(type, n);
    }

    // --- Done. ---
    *hold.goods = after;
    if (corp != nullptr)
        corps_.Debit(corpId, (double)c.collateral, "deal", s.accountName, "courier collateral");
    else
        s.account.AddMoney(-(double)c.collateral);
    Contract& held = contracts_[c.id];
    held.carrier = s.accountName;
    held.carrierCorp = corpId;
    held.takenAt = time_;

    const std::string who = corp != nullptr
                                ? corp->name + " [" + corp->ticker + "] (" + s.accountName + ")"
                                : s.accountName;
    const std::string goods = GoodsText(c.giveGoods);
    s.RecordEvent(
        Ev::Kind::Notice,
        "Took courier contract #" + std::to_string(c.id) + ": " + goods + " to " + c.destName +
            " by " + std::to_string((long long)(c.deadline - time_) / 3600) + " h for " +
            Cr(c.giveCredits) + ", " + Cr(c.collateral) +
            " of collateral held. Keep the goods in your hold; deliver when docked there.");
    TellAccount(c.poster, Ev::Kind::Notice,
                "Your courier contract #" + std::to_string(c.id) + " was taken by " + who + ": " +
                    goods + " are on their way to " + c.destName + ".");
    if (corp != nullptr)
        corps_.Record(s.accountName, Ev::Kind::Notice,
                      "Took courier contract #" + std::to_string(c.id) + ": " + goods + " to " +
                          c.destName + ", " + Cr(c.collateral) + " of collateral held");
    std::string issuerCorp;
    if (Corps::CorpOwner(c.issuer, issuerCorp))
        corps_.Record(c.poster, Ev::Kind::Notice,
                      "Courier contract #" + std::to_string(c.id) + " was taken by " + who);
    tradeLog_.push_back("trade: courier contract #" + std::to_string(c.id) + ": " + c.issuer +
                        " gave " + goods + " to carry to " + c.destName + " to " + who +
                        ", collateral " + Cr(c.collateral));
    return true;
}

// --- Handing in -----------------------------------------------------------------------------

bool Simulation::DeliverCourier(ClientSession& s, int id)
{
    auto refuse = [&](const std::string& why)
    {
        s.RecordEvent(Ev::Kind::Notice, "Not delivered: " + why);
        return false;
    };
    const auto it = contracts_.find(id);
    if (it == contracts_.end() || !it->second.Carried())
        return refuse("there is no contract #" + std::to_string(id) + " carried by anyone");
    const Contract c = it->second;
    if (c.carrier != s.accountName)
        return refuse("it is carried by " + c.carrier);
    const Entity*      station = DockedHangarStation(s);
    const SystemState* st = SystemOf(s);
    if (station == nullptr || st == nullptr || HangarKey(*st, *station) != c.dest)
        return refuse("dock at " + c.destName + " to hand it in");
    if (time_ > c.deadline)
    {
        FailCourier(id, "ran out of time");
        return false;
    }
    for (const auto& [type, n] : c.giveGoods.All())
        if (s.ship->GetCargoAmount(type) < n)
            return refuse("your hold has " + std::to_string(s.ship->GetCargoAmount(type)) + " " +
                          ResourceName(type) + ", the contract names " + std::to_string(n));

    // --- Done. ---
    for (const auto& [type, n] : c.giveGoods.All())
        s.ship->RemoveCargo(type, n);
    GiveToIssuer(c, c.giveGoods, 0, c.dest);
    const double fee = std::floor(FeeAt(*st, *station).rate * (double)c.giveCredits);
    const double paid = (double)c.giveCredits - fee + (double)c.collateral;
    if (!c.carrierCorp.empty() && corps_.Find(c.carrierCorp) != nullptr)
        corps_.Credit(c.carrierCorp, paid, "deal", s.accountName);
    else
        s.account.AddMoney(paid);
    PayFee(*st, fee);
    contracts_.erase(id);

    const std::string goods = GoodsText(c.giveGoods);
    s.RecordEvent(
        Ev::Kind::Notice,
        "Delivered courier contract #" + std::to_string(id) + " at " + c.destName + ": " +
            Cr((long long)(c.giveCredits - (long long)fee)) + " for the carriage" +
            (fee > 0.0 ? " after the market's fee of " + Cr((long long)fee) : std::string()) +
            ", " + Cr(c.collateral) + " of collateral back.");
    std::string issuerCorp;
    const bool  corpIssued = Corps::CorpOwner(c.issuer, issuerCorp);
    TellAccount(c.poster, Ev::Kind::Notice,
                "Your courier contract #" + std::to_string(id) + " was delivered by " +
                    s.accountName + ": " + goods + " are in " +
                    (corpIssued ? "your corporation's" : "your") +
                    (corpIssued ? " office" : " hangar") + " at " + c.destName + ".");
    if (corpIssued)
        corps_.Record(c.poster, Ev::Kind::Notice,
                      "Courier contract #" + std::to_string(id) + " was delivered: " + goods +
                          " at " + c.destName);
    if (!c.carrierCorp.empty())
        corps_.Record(s.accountName, Ev::Kind::Notice,
                      "Delivered courier contract #" + std::to_string(id) + ": " +
                          Cr((long long)paid) + " to the treasury");
    tradeLog_.push_back("trade: courier contract #" + std::to_string(id) + " delivered by " +
                        s.accountName + ": " + goods + " to " + c.issuer + " at " + c.destName);
    return true;
}

// --- Failing --------------------------------------------------------------------------------

void Simulation::FailCourier(int id, const std::string& why)
{
    const auto it = contracts_.find(id);
    if (it == contracts_.end() || !it->second.Carried())
        return;
    const Contract c = it->second;
    contracts_.erase(it);
    // The collateral and the reward, held until now, are the issuer's.
    GiveToIssuer(c, Inventory(), c.giveCredits + c.collateral, c.place);
    const std::string goods = GoodsText(c.giveGoods);
    const std::string owed = Cr(c.giveCredits + c.collateral) + " (the reward back and " +
                             Cr(c.collateral) + " of collateral)";
    TellAccount(c.poster, Ev::Kind::Notice,
                "Your courier contract #" + std::to_string(id) + " failed: " + c.carrier + " " +
                    why + ". You are paid " + owed + "; the " + goods + " are not delivered.");
    TellAccount(c.carrier, Ev::Kind::Notice,
                "Courier contract #" + std::to_string(id) + " failed: " + why + ". Your " +
                    Cr(c.collateral) + " of collateral went to " + c.issuer + ".");
    std::string issuerCorp;
    if (Corps::CorpOwner(c.issuer, issuerCorp))
        corps_.Record(c.poster, Ev::Kind::Notice,
                      "Courier contract #" + std::to_string(id) + " failed: " + c.carrier + " " +
                          why);
    if (!c.carrierCorp.empty())
        corps_.Record(c.carrier, Ev::Kind::Notice,
                      "Courier contract #" + std::to_string(id) + " failed: " + why + ", " +
                          Cr(c.collateral) + " of collateral lost");
    tradeLog_.push_back("trade: courier contract #" + std::to_string(id) + " failed (" + why +
                        "): " + c.carrier + " forfeits " + Cr(c.collateral) + " to " + c.issuer);
}

void Simulation::FailCouriersOf(const std::string& account, const std::string& why)
{
    std::vector<int> ids;
    for (const auto& kv : contracts_)
        if (kv.second.Carried() && kv.second.carrier == account)
            ids.push_back(kv.first);
    for (int id : ids)
        FailCourier(id, why);
}

void Simulation::StepCouriers()
{
    std::vector<std::pair<int, std::string>> failed;
    for (const auto& kv : contracts_)
    {
        const Contract& c = kv.second;
        if (!c.Carried())
            continue;
        if (time_ > c.deadline)
        {
            failed.push_back({ kv.first, "ran out of time" });
            continue;
        }
        // On, the goods are in their hold; off, they cannot have left it.
        for (const auto& [id, s] : sessions_)
        {
            if (s.accountName != c.carrier || !s.ship)
                continue;
            for (const auto& [type, n] : c.giveGoods.All())
                if (s.ship->GetCargoAmount(type) < n)
                {
                    failed.push_back({ kv.first, "no longer has the goods in their hold" });
                    break;
                }
        }
    }
    for (const auto& f : failed)
        FailCourier(f.first, f.second);
}

// --- The service instead --------------------------------------------------------------------

bool Simulation::SendByService(ClientSession& s, int id)
{
    auto refuse = [&](const std::string& why)
    {
        s.RecordEvent(Ev::Kind::Notice, "Not sent: " + why);
        return false;
    };
    const auto it = contracts_.find(id);
    if (it == contracts_.end() || !it->second.IsCourier())
        return refuse("there is no courier contract #" + std::to_string(id));
    const Contract c = it->second;
    if (c.poster != s.accountName && !corps_.Commands(s.accountName, c.issuer))
        return refuse("it is not yours");
    if (c.Carried())
        return refuse(c.carrier + " is carrying it");
    const SystemState* from = SystemById(c.system);
    const SystemState* to = SystemById(SystemOfKey(c.dest));
    const Entity*      destStation = OfficeStation(c.dest);
    if (from == nullptr || to == nullptr || destStation == nullptr)
        return refuse("the destination is gone");
    double value = 0.0;
    for (const auto& [type, n] : c.giveGoods.All())
        value += n * to->market.Mid(type);
    const DeliveryQuote q = QuoteDelivery(c.system, to->id, c.giveGoods.Used(), value);
    if (!q.ok)
        return refuse("the service will not carry it: " + q.why);

    // It arrives in the hangar of the pilot who posted it, as the service's goods always do.
    std::string       corpId;
    const bool        corpIssued = Corps::CorpOwner(c.issuer, corpId);
    const std::string toName = "your hangar at " + destStation->GetName();
    Hangar*           into = HangarOf(c.dest, c.poster, true);
    const int         room = HangarCapacity(*into, *destStation) - into->goods.Used() -
                             ReservedFor(c.poster, to->id, toName);
    if (c.giveGoods.Used() > room)
        return refuse("your hangar at " + c.destName + " has room for " +
                      std::to_string(std::max(0, room)) + " more, with what is on its way");
    const double fee = q.fee;
    if (corpIssued)
    {
        if (!corps_.Debit(corpId, fee, "rent_paid", s.accountName, "freight"))
            return refuse("the treasury lacks " + Cr((long long)fee));
    }
    else
    {
        if (std::floor(s.account.GetMoney()) < fee)
            return refuse("the service asks " + Cr((long long)fee) + " and you have " +
                          Cr((long long)std::floor(s.account.GetMoney())));
        s.account.AddMoney(-fee);
    }
    PayFee(*from, fee);

    Shipment sh;
    sh.id = nextShipment_++;
    sh.account = c.poster;
    sh.goods = c.giveGoods;
    sh.from = c.placeName;
    sh.toSystem = to->id;
    sh.toName = toName;
    sh.due = time_ + q.hours * HOUR;
    sh.fee = fee;
    shipments_.push_back(std::move(sh));
    // The reward was held for a courier; it is the issuer's again.
    contracts_.erase(id);
    GiveToIssuer(c, Inventory(), c.giveCredits, c.place);
    s.RecordEvent(Ev::Kind::Notice,
                  "Sent contract #" + std::to_string(id) + "'s goods by the freight service to " +
                      c.destName + ": " + Cr((long long)fee) + ", arriving in " +
                      std::to_string((int)std::ceil(q.hours)) + " h; the reward of " +
                      Cr(c.giveCredits) + " is yours again.");
    if (corpIssued)
        corps_.Record(s.accountName, Ev::Kind::Notice,
                      "Courier contract #" + std::to_string(id) + " sent by the freight service, " +
                          Cr((long long)fee));
    return true;
}

// --- The board's words ----------------------------------------------------------------------

void Simulation::DescribeCourier(const ClientSession& s, const Contract& c, Proto::DealView& d,
                                 bool mine, bool carriedByMe) const
{
    d.dest = c.destName;
    d.collateral = c.collateral;
    d.carrier = c.carrier;
    d.carried = carriedByMe;
    d.fee = 0.0;
    d.note.clear();
    const SystemState* to = SystemById(SystemOfKey(c.dest));
    if (to == nullptr)
        return;
    // What the goods are worth where they are going, and how much of it the collateral covers
    // (decision 5: the server does not set a floor; it says what is covered).
    double value = 0.0;
    for (const auto& [type, n] : c.giveGoods.All())
        value += n * to->market.Mid(type);
    d.value = value;
    d.cover = value > 0.0 ? (double)c.collateral / value : 0.0;
    if (const Entity* station = OfficeStation(c.dest))
        d.fee = std::floor(FeeAt(*to, *station).rate * (double)c.giveCredits);

    // The NPC service's quote for the same route: the ceiling of what a courier is worth.
    DeliveryQuote q;
    const auto    cached = courierQuotes_.find(c.id);
    if (cached != courierQuotes_.end() && time_ - cached->second.first < 60.0)
        q = cached->second.second;
    else
    {
        q = QuoteDelivery(c.system, to->id, c.giveGoods.Used(), value);
        if (courierQuotes_.size() > 256)
            courierQuotes_.clear();
        courierQuotes_[c.id] = { time_, q };
    }
    if (q.ok)
    {
        d.quoteFee = q.fee;
        d.quoteHours = q.hours;
        // A reward above the service's price is a courier's good case, not a warning: the quote
        // is told as it is and the client leaves it neutral (#648).
    }
    else
        d.quoteWhy = q.why;
    d.canService = mine && !c.Carried() && q.ok;

    if (carriedByMe)
    {
        const Entity*      station = DockedHangarStation(s);
        const SystemState* st = SystemOf(s);
        if (station == nullptr || st == nullptr || HangarKey(*st, *station) != c.dest)
            d.why = "dock at " + c.destName + " to hand it in";
        else if (time_ > c.deadline)
            d.why = "it has run out of time";
        else
        {
            d.canDeliver = true;
            for (const auto& [type, n] : c.giveGoods.All())
                if (s.ship == nullptr || s.ship->GetCargoAmount(type) < n)
                    d.canDeliver = false;
            if (!d.canDeliver)
                d.why = "the goods are not all in your hold";
        }
    }
}
