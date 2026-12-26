// Fleets (#464, slice 2): what each side in a system flies, design by design.
//
// A faction's presence and the role populations are floats -- how many ships -- and a fleet
// says which: design id -> ships, per (faction, role), in SystemAggregate::fleets. Every
// fight reads it (FighterIn), and the spawn director draws from it (FleetDesign). The float
// stays the truth for the count: each macro pass scales a fleet to it, so a cold loss, a
// migration or a siege's ships lent and given back -- all of them proportional -- leave its
// mix alone, and only what knows which ship it was edits a design's count. See
// documents/npc_fits_living_world.md.
//
// Region styles (#464, slice 3): what a region's markets hold and make leans what its NPCs
// fly, in proportion, with its people's culture as a modest prior.

#include "sim/Simulation.h"
#include "sim/WorldRules.h"
#include "core/Archetype.h"
#include "core/Faction.h"
#include "core/Fitting.h"
#include "core/ShipDesign.h"
#include "entities/NpcShip.h"
#include "gen/Region.h"
#include "raylib.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <set>
#include <tuple>
#include <nlohmann/json.hpp>

namespace
{
// Below this a fleet's number is no ship at all.
constexpr float FLEET_EPSILON = 1e-4f;

using Fleet = std::map<std::string, float>;

// The lone gang just outside a start (#677) can field only its weakest design. Use the
// security it was seeded at: police arriving must not upgrade it by lifting security.
const Archetype* Lurker(const Simulation& sim, const SystemState& st, FactionId f, NpcRole role)
{
    if (role != NpcRole::Pirate || f != Factions::Pirates() || st.agg.controller == f)
        return nullptr;
    if (!WorldRules::SecurityRules().LurkBand(st.agg.baseSecurity))
        return nullptr;
    const auto& adjacent = sim.Neighbors(st.id);
    if (std::none_of(adjacent.begin(), adjacent.end(), [&](const std::string& id)
                     { return sim.IsStart(id) || id == sim.Universe().startId; }))
        return nullptr;

    // The catalogue already derived each design's sustained fire for its archetype.
    const auto* designs = Archetypes::ShipCatalogue().DesignsFor(Factions::Id(f), NpcRoleId(role));
    const Archetype* weakest = nullptr;
    if (designs != nullptr)
        for (const std::string& id : *designs)
        {
            const Archetype* a = Archetypes::ForDesign(id);
            if (a != nullptr &&
                (weakest == nullptr || Ships::Dps(a->ship) < Ships::Dps(weakest->ship)))
                weakest = a;
        }
    return weakest;
}

// The doctrine's designs for `role` in equal shares of `total`: what Pick spreads them as.
void SeedFromDoctrine(Fleet& fleet, FactionId f, NpcRole role, float total)
{
    fleet.clear();
    const std::vector<std::string>* list =
        Archetypes::ShipCatalogue().DesignsFor(Factions::Id(f), NpcRoleId(role));
    if (list == nullptr || list->empty())
        return;
    for (const std::string& id : *list)
        fleet[id] += total / (float)list->size();
}
// `n` ships of `design` join `fleet`, which stood for `total` ships before them: one that is
// still empty is first seeded from the doctrine, so that ships bought do not become the
// whole of a side that was there before them.
void Join(Fleet& fleet, FactionId f, NpcRole role, float total, const std::string& design, float n)
{
    float sum = 0.0f;
    for (const auto& kv : fleet)
        sum += kv.second;
    if (sum <= FLEET_EPSILON && total > FLEET_EPSILON)
        SeedFromDoctrine(fleet, f, role, total);
    fleet[design] += n;
}

// One way to fit a design: the variant, the family and line it is in, and the share of the
// style it takes.
struct Fit
{
    std::string design, family, line;
    float       share = 0.0f;
};
// Every fit of `base`'s designs in the style, by share, largest first: each design alike, each
// family and line by the style's shares. Shares sum to one over the fits.
std::vector<Fit> StyleFits(const Ships::Catalogue& cat, const std::vector<std::string>& base,
                           const Ships::Style& style)
{
    std::vector<Fit> fits;
    for (const std::string& d : base)
    {
        const Ships::Design* design = cat.FindDesign(d);
        if (design != nullptr && cat.FamilyOf(*design) == nullptr)
        {
            // A ship with only its base gun shares the region's hull lines, once per line.
            for (const auto& [line, ls] : style.lines)
            {
                const std::string v = cat.VariantOf(d, {}, line);
                if (!v.empty())
                    fits.push_back({ v, {}, line, ls / (float)base.size() });
            }
            continue;
        }
        for (const auto& [family, fs] : style.families)
            for (const auto& [line, ls] : style.lines)
            {
                const std::string v = cat.VariantOf(d, family, line);
                if (!v.empty())
                    fits.push_back({ v, family, line, fs * ls / (float)base.size() });
            }
    }
    std::stable_sort(fits.begin(), fits.end(),
                     [](const Fit& a, const Fit& b) { return a.share > b.share; });
    float shares = 0.0f;
    for (const Fit& x : fits)
        shares += x.share;
    if (shares > 0.0f)
        for (Fit& x : fits)
            x.share /= shares;
    return fits;
}

// FleetKey, made once per faction and role: every macro pass asks for a few in every system,
// and the macro pass must stay cheap. A key whose faction's id is no longer its prefix -- a
// registry loaded again -- is made again.
const std::string& KeyFor(FactionId f, NpcRole role)
{
    static std::vector<std::string> keys;
    constexpr size_t                ROLES = 6;
    const size_t                    at = (size_t)f.Index() * ROLES + (size_t)role;
    if (at >= keys.size())
        keys.resize(at + 1);
    std::string&       k = keys[at];
    const std::string& id = Factions::Id(f);
    if (k.size() <= id.size() || k.compare(0, id.size(), id) != 0 || k[id.size()] != '/')
        k = Simulation::FleetKey(f, role);
    return k;
}
}  // namespace

std::string Simulation::FleetKey(FactionId f, NpcRole role)
{
    return Factions::Id(f) + "/" + NpcRoleId(role);
}

Ships::Fighter Simulation::FighterIn(const SystemState& st, FactionId f, NpcRole role) const
{
    if (const Archetype* ship = Lurker(*this, st, f, role))
    {
        const Ships::Stats& s = ship->ship;
        return { Ships::Dps(s), s.combatHull, s.armour, s.mix, s.resist };
    }
    const auto it = st.agg.fleets.find(KeyFor(f, role));
    if (it == st.agg.fleets.end())
        return FighterOf(f, role);
    if (designFightersFrom_ != Archetypes::Generation())
    {
        designFighters_.clear();
        designFightersFrom_ = Archetypes::Generation();
    }
    Ships::Fighter mean;
    float          ships = 0.0f;
    for (const auto& [design, n] : it->second)
    {
        if (n <= 0.0f)
            continue;
        auto d = designFighters_.find(design);
        if (d == designFighters_.end())
            d = designFighters_
                    .emplace(design, Ships::DesignFighter(Archetypes::ShipCatalogue(), design))
                    .first;
        // A design that does not derive counts as nothing, as in the doctrine's average.
        mean.dps += d->second.dps * n;
        mean.hull += d->second.hull * n;
        mean.armour += d->second.armour * n;
        for (size_t t = 0; t < mean.mix.size(); ++t)
            mean.mix[t] += d->second.mix[t] * d->second.dps * n;  // by the fire it brings
        for (size_t l = 0; l < mean.resist.size(); ++l)
            for (size_t t = 0; t < mean.resist[l].size(); ++t)
                mean.resist[l][t] += d->second.resist[l][t] * n;
        ships += n;
    }
    if (ships <= 0.0f)
        return FighterOf(f, role);
    for (float& m : mean.mix)
        m = mean.dps > 0.0f ? m / mean.dps : 0.0f;
    for (auto& row : mean.resist)
        for (float& r : row)
            r /= ships;
    mean.dps /= ships;
    mean.hull /= ships;
    mean.armour /= ships;
    return mean;
}

std::string Simulation::FleetDesign(const SystemState& st, FactionId f, NpcRole role,
                                    unsigned key) const
{
    if (const Archetype* ship = Lurker(*this, st, f, role))
        return ship->design;
    const auto it = st.agg.fleets.find(KeyFor(f, role));
    float      total = 0.0f;
    if (it != st.agg.fleets.end())
        for (const auto& kv : it->second)
            total += std::max(0.0f, kv.second);
    if (total <= 0.0f)
        return Archetypes::ShipCatalogue().Pick(Factions::Id(f), NpcRoleId(role), key);
    // Consecutive keys -- the n-th ship of a role as a system warms -- spread evenly over the
    // fleet (the golden ratio's sequence), so a fleet of three cutters and a cruiser warms as
    // about that, and the same key always finds the same design.
    const double golden = 0.6180339887498949;
    const double u = std::fmod((double)key * golden, 1.0) * (double)total;
    double       at = 0.0;
    std::string  last;
    for (const auto& [design, n] : it->second)
    {
        if (n <= 0.0f)
            continue;
        at += (double)n;
        last = design;
        if (u < at)
            return design;
    }
    return last;
}

void Simulation::ReconcileFleets(SystemState& st, bool verify) const
{
    SystemAggregate& a = st.agg;
    // The numbers fleets describe: who flies each role here now, and each faction's presence.
    struct Want
    {
        FactionId f;
        NpcRole   role;
        float     n;
    };
    const FactionId trade =
        Factions::IsLawful(a.controller) ? a.controller : Factions::Unaffiliated();
    // Reused from call to call: this runs for every system on every pass.
    static thread_local std::vector<Want> wants;
    wants.assign({ { Factions::Pirates(), NpcRole::Pirate, a.pirates },
                   { a.policeFaction, NpcRole::Police, a.police },
                   { trade, NpcRole::Trader, a.traders },
                   { Factions::Unaffiliated(), NpcRole::Miner, a.miners } });
    for (FactionId f : Factions::All())
        if (a.presence[f] > FLEET_EPSILON)
            wants.push_back({ f, NpcRole::Warship, a.presence[f] });

    const Ships::Catalogue& cat = Archetypes::ShipCatalogue();
    // The fleets wanted, by their node in the map: a node does not move until it is erased.
    static thread_local std::vector<const Fleet*> kept;
    kept.clear();
    for (const Want& w : wants)
    {
        if (w.n <= FLEET_EPSILON)
            continue;
        Fleet& fleet = a.fleets[KeyFor(w.f, w.role)];
        kept.push_back(&fleet);
        if (const Archetype* ship = Lurker(*this, st, w.f, w.role))
        {
            // The same mix even on a load from before this gang flew its cheaper hull.
            if (fleet.size() != 1 || fleet.begin()->first != ship->design)
                fleet.clear();
            fleet[ship->design] = w.n;
            continue;
        }
        // A design this catalogue does not have (a variant rule changed) is the role's stock
        // design now: counted, never dropped.
        float sum = 0.0f;
        for (auto it = fleet.begin(); it != fleet.end();)
        {
            if (!(it->second > 0.0f) || !std::isfinite(it->second))
            {
                it = fleet.erase(it);
                continue;
            }
            if (verify && cat.FindDesign(it->first) == nullptr)
            {
                const float       n = it->second;
                const std::string stock = cat.Pick(Factions::Id(w.f), NpcRoleId(w.role), 0);
                it = fleet.erase(it);
                if (!stock.empty())
                    fleet[stock] += n;  // a map insert never moves `it`
                continue;
            }
            ++it;
        }
        for (const auto& kv : fleet)
            sum += kv.second;
        if (sum <= FLEET_EPSILON)
            SeedFromDoctrine(fleet, w.f, w.role, w.n);
        else if (std::fabs(sum - w.n) > FLEET_EPSILON)
            for (auto& kv : fleet)
                kv.second *= w.n / sum;
    }
    // Whatever no number describes any more -- and anything left empty -- goes.
    for (auto it = a.fleets.begin(); it != a.fleets.end();)
    {
        const bool wanted =
            !it->second.empty() && std::find(kept.begin(), kept.end(), &it->second) != kept.end();
        it = wanted ? std::next(it) : a.fleets.erase(it);
    }
}

bool Simulation::DoctrineMix(const std::string& key, const std::map<std::string, float>& fleet)
{
    const size_t slash = key.rfind('/');
    if (slash == std::string::npos || fleet.empty())
        return false;
    const std::vector<std::string>* list =
        Archetypes::ShipCatalogue().DesignsFor(key.substr(0, slash), key.substr(slash + 1));
    if (list == nullptr || list->empty())
        return false;
    float total = 0.0f;
    for (const auto& kv : fleet)
        total += kv.second;
    std::map<std::string, float> seed;
    for (const std::string& id : *list)
        seed[id] += total / (float)list->size();
    if (seed.size() != fleet.size())
        return false;
    for (const auto& [id, n] : fleet)
    {
        const auto s = seed.find(id);
        if (s == seed.end() || std::fabs(s->second - n) > 1e-3f * std::max(1.0f, total))
            return false;
    }
    return true;
}

void Simulation::RecountFleets(SystemState& st) const
{
    // The four role populations are what flies here, so their fleets are what flies here:
    // a ship shot down is gone from its own design's count, whichever it was.
    SystemAggregate& a = st.agg;
    for (auto it = a.fleets.begin(); it != a.fleets.end();)
    {
        const std::string role = it->first.substr(it->first.rfind('/') + 1);
        const bool        counted =
            role == NpcRoleId(NpcRole::Trader) || role == NpcRoleId(NpcRole::Miner) ||
            role == NpcRoleId(NpcRole::Police) || role == NpcRoleId(NpcRole::Pirate);
        it = counted ? a.fleets.erase(it) : std::next(it);
    }
    for (const auto& e : st.entities)
    {
        if (e->GetKind() != EntityKind::Npc)
            continue;
        const NpcShip& n = static_cast<const NpcShip&>(*e);
        if (!n.IsAlive() || n.IsLeaving() || n.GetTask() != 0 || n.GetDesign().empty())
            continue;
        const NpcRole r = n.GetRole();
        if (r == NpcRole::Trader || r == NpcRole::Miner || r == NpcRole::Police ||
            r == NpcRole::Pirate)
            a.fleets[FleetKey(n.GetFaction(), r)][n.GetDesign()] += 1.0f;
    }
}

namespace
{
// What one system's market holds and makes, by good, onto `supply` -- in credits at the good's
// base price, not in units: a region's heaps of a cheap good must not outvote its dear one.
void AddSupply(const SystemState& st, double hours, std::vector<double>& supply)
{
    if (st.profile.markets <= 0)
        return;
    const MarketRates& r = st.profile.rates;
    for (ResourceType g : AllResourceTypes())
    {
        const size_t i = (size_t)g.Index();
        if (i >= supply.size())
            continue;
        double made = i < r.source.size() ? r.source[i] : 0.0;
        for (const Recipe& rec : r.recipes)
            for (const auto& out : rec.out)
                if ((size_t)out.first.Index() == i)
                    made += out.second * rec.rate;
        supply[i] += (st.market.Stock(g) + hours * made) * st.market.GetBasePrice(g);
    }
}
}  // namespace

std::string Simulation::RegionCulture(int slot) const
{
    // Its natives' (#342 S5): they speak the culture of their theme.
    const auto natives = natives_.find(slot);
    if (natives != natives_.end())
    {
        const nlohmann::json j = nlohmann::json::parse(natives->second, nullptr, false);
        if (j.is_object())
        {
            const std::string culture = j.value("culture", j.value("theme", std::string()));
            if (!culture.empty())
                return culture;
        }
    }
    // Else whoever holds most of it: a centre's major, or a frontier's conqueror.
    std::map<int, int> held;
    for (const auto& kv : systems_)
        if (Gen::SlotOf(kv.first) == slot && kv.second.agg.claimed)
            held[kv.second.agg.controller.Index()]++;
    int best = -1, most = 0;
    for (const auto& [f, n] : held)
        if (n > most)
        {
            best = f;
            most = n;
        }
    if (best < 0)
        return std::string();
    for (FactionId f : Factions::All())
        if (f.Index() == best)
            return Factions::Def(f).culture;
    return std::string();
}

std::vector<double> Simulation::RegionSupply(int slot) const
{
    std::vector<double> supply((size_t)Goods::Count(), 0.0);
    const double        hours = WorldRules::StyleRules().hours;
    for (const auto& kv : systems_)
        if (Gen::SlotOf(kv.first) == slot)
            AddSupply(kv.second, hours, supply);
    return supply;
}

Ships::Style Simulation::RegionStyle(int slot) const
{
    const WorldRules::Styles& rules = WorldRules::StyleRules();
    const std::string         culture = RegionCulture(slot);
    const auto                lean = rules.cultures.find(culture);
    return Ships::StyleFrom(Archetypes::ShipCatalogue(), RegionSupply(slot),
                            lean != rules.cultures.end() ? &lean->second : nullptr, rules.culture);
}

void Simulation::StepStyles()
{
    // Every region's supply in one walk over the systems, not one walk per region.
    const WorldRules::Styles&          rules = WorldRules::StyleRules();
    std::map<int, std::vector<double>> supply;
    for (const RegionOpening& o : growth_.openings)
        if (o.state != "archived")
            supply[o.slot].assign((size_t)Goods::Count(), 0.0);
    for (const auto& kv : systems_)
    {
        const auto it = supply.find(Gen::SlotOf(kv.first));
        if (it != supply.end())
            AddSupply(kv.second, rules.hours, it->second);
    }
    std::map<int, Ships::Style> next;
    for (auto& [slot, units] : supply)
    {
        const std::string culture = RegionCulture(slot);
        const auto        lean = rules.cultures.find(culture);
        Ships::Style      s =
            Ships::StyleFrom(Archetypes::ShipCatalogue(), units,
                             lean != rules.cultures.end() ? &lean->second : nullptr, rules.culture);
        // Said where it is news: a region's first reckoning, or a new lead.
        const auto was = styles_.find(slot);
        if (was == styles_.end() || was->second.LeadingFamily() != s.LeadingFamily() ||
            was->second.LeadingLine() != s.LeadingLine())
        {
            std::string families, lines;
            char        buf[64];
            for (const auto& [id, share] : s.families)
            {
                std::snprintf(buf, sizeof buf, "%s%s %.0f%%", families.empty() ? "" : ", ",
                              id.c_str(), 100.0 * share);
                families += buf;
            }
            for (const auto& [id, share] : s.lines)
            {
                std::snprintf(buf, sizeof buf, "%s%s %.0f%%", lines.empty() ? "" : ", ", id.c_str(),
                              100.0 * share);
                lines += buf;
            }
            TraceLog(LOG_INFO, "World: region %d (%s) fits %s; hulls %s", slot,
                     culture.empty() ? "no culture" : culture.c_str(), families.c_str(),
                     lines.c_str());
        }
        next[slot] = std::move(s);
    }
    styles_ = std::move(next);
}

const Ships::Cost& Simulation::DesignCost(const std::string& design) const
{
    if (designCostsFrom_ != Archetypes::Generation())
    {
        designCosts_.clear();
        designParts_.clear();
        designCostsFrom_ = Archetypes::Generation();
    }
    auto it = designCosts_.find(design);
    if (it == designCosts_.end())
    {
        const Ships::Catalogue& c = Archetypes::ShipCatalogue();
        const Ships::Design*    d = c.FindDesign(design);
        Ships::Stats            s;
        std::string             why;
        it = designCosts_
                 .emplace(design,
                          d != nullptr && Ships::Derive(c, *d, s, why) ? s.cost : Ships::Cost())
                 .first;
    }
    return it->second;
}

Ships::Cost Simulation::GunCost(const std::string& design)
{
    const Ships::Catalogue& c = Archetypes::ShipCatalogue();
    const Ships::Design*    d = c.FindDesign(design);
    std::map<int, int>      units;
    if (d != nullptr)
        for (const Ships::FitLine& l : d->fit)
            if (const Ships::ModulePart* m = c.FindModule(l.module);
                m != nullptr && c.FamilyOfModule(l.module) != nullptr)
            {
                ResourceType g;
                if (ModuleGood(m->id, g))
                    units[g.Index()] += l.count;
            }
    Ships::Cost out;
    for (const auto& [i, n] : units)
        out.emplace_back(ResourceType::FromIndex(i), n);
    return out;
}

const Ships::Cost& Simulation::PartsCost(const std::string& design) const
{
    const Ships::Cost& all = DesignCost(design);  // also drops both caches when data changed
    auto               it = designParts_.find(design);
    if (it != designParts_.end())
        return it->second;
    // The whole cost less what the guns are made of: a gun is bought as a module good, whose
    // own parts the yard that made it has already paid.
    const Ships::Catalogue& c = Archetypes::ShipCatalogue();
    const Ships::Design*    d = c.FindDesign(design);
    std::map<int, int>      units;
    for (const auto& [good, n] : all)
        units[good.Index()] += n;
    if (d != nullptr)
        for (const Ships::FitLine& l : d->fit)
            if (const Ships::ModulePart* m = c.FindModule(l.module);
                m != nullptr && c.FamilyOfModule(l.module) != nullptr)
            {
                ResourceType g;
                if (!ModuleGood(m->id, g))
                    continue;
                for (const auto& [good, n] : m->cost)
                    units[good.Index()] -= n * l.count;
            }
    Ships::Cost out;
    for (const auto& [i, n] : units)
        if (n > 0)
            out.emplace_back(ResourceType::FromIndex(i), n);
    return designParts_.emplace(design, std::move(out)).first->second;
}

Inventory Simulation::WreckModules(const std::string& design, double share, int key)
{
    Inventory    out;
    const double frac = (double)((uint32_t)key * 2654435761u % 1000u) / 1000.0;
    for (const auto& [good, n] : GunCost(design))
        out.Add(good, (int)std::floor((double)n * share + frac));
    return out;
}

double Simulation::ShipPriceAt(const SystemState& st, const std::string& design) const
{
    double price = 0.0;
    for (const auto& [good, n] : PartsCost(design))
        price += st.market.Ask(good) * (double)n;
    for (const auto& [good, n] : GunCost(design))
        price += st.market.Ask(good) * (double)n;
    return price;
}

bool Simulation::Defensive(FactionId f) const
{
    const float keep = Factions::TemperamentOf(f).capacity;
    float       have = 0.0f, want = 0.0f;
    for (const auto& kv : systems_)
        if (kv.second.agg.claimed && kv.second.agg.controller == f)
        {
            have += kv.second.agg.presence[f];
            want += keep;
        }
    return want > 0.0f && have < (float)WorldRules::StyleRules().defensiveBelow * want;
}

SystemState* Simulation::BuyingMarket(const std::string& systemId, bool pirates)
{
    SystemState* here = SystemById(systemId);
    if (here == nullptr)
        return nullptr;
    // A market that will sell a gang guns: one nobody's law is over.
    auto deals = [&](const SystemState& s)
    {
        FactionId law;
        return s.profile.markets > 0 && (!pirates || !LawIn(s, law));
    };
    if (deals(*here))
        return here;
    // Out a ring at a time, in the galaxy's own order of neighbours: the same one every time.
    std::set<std::string>    seen = { systemId };
    std::vector<std::string> ring = { systemId };
    for (int d = 1; d <= WorldRules::GrowthRules().marketReach && !ring.empty(); d++)
    {
        std::vector<std::string> next;
        for (const std::string& id : ring)
            for (const std::string& n : Neighbors(id))
                if (seen.insert(n).second)
                {
                    SystemState* s = SystemById(n);
                    if (s == nullptr)
                        continue;
                    if (deals(*s))
                        return s;
                    next.push_back(n);
                }
        ring = std::move(next);
    }
    return nullptr;
}

std::vector<std::pair<SystemState*, int>> Simulation::MarketsWithin(const std::string& systemId,
                                                                    bool               pirates)
{
    std::vector<std::pair<SystemState*, int>> out;
    SystemState*                              here = SystemById(systemId);
    if (here == nullptr)
        return out;
    auto deals = [&](const SystemState& s)
    {
        FactionId law;
        return s.profile.markets > 0 && (!pirates || !LawIn(s, law));
    };
    if (deals(*here))
        out.emplace_back(here, 0);
    // Out a ring at a time, in the galaxy's own order of neighbours: the same one every time.
    std::set<std::string>    seen = { systemId };
    std::vector<std::string> ring = { systemId };
    for (int d = 1; d <= WorldRules::GrowthRules().marketReach && !ring.empty(); d++)
    {
        std::vector<std::string> next;
        for (const std::string& id : ring)
            for (const std::string& n : Neighbors(id))
                if (seen.insert(n).second)
                {
                    SystemState* s = SystemById(n);
                    if (s == nullptr)
                        continue;
                    if (deals(*s))
                        out.emplace_back(s, d);
                    next.push_back(n);
                }
        ring = std::move(next);
    }
    return out;
}

void Simulation::JoinBought(SystemState& st, FactionId f, const std::string& design,
                            const std::string& war, float n, float total)
{
    // They join what flies here -- its pirates, or its police where they fly under its flag --
    // and what it would lend a siege, in the same fit.
    const NpcRole    role = f == Factions::Pirates() ? NpcRole::Pirate : NpcRole::Police;
    SystemAggregate& a = st.agg;
    if (role == NpcRole::Pirate)
        Join(a.fleets[KeyFor(f, role)], f, role, a.pirates, design, n);
    else if (a.policeFaction == f)
        Join(a.fleets[KeyFor(f, role)], f, role, a.police, design, n);
    Join(a.fleets[KeyFor(f, NpcRole::Warship)], f, NpcRole::Warship, total, war, n);
}

void Simulation::StepFleetOrders()
{
    for (size_t i = 0; i < fleetOrders_.size();)
    {
        FleetOrder& o = fleetOrders_[i];
        if (o.arrivesAt > time_)
        {
            ++i;
            continue;
        }
        if (SystemState* st = SystemById(o.system))
        {
            const float before = st->agg.presence[o.faction];
            JoinBought(*st, o.faction, o.design, o.war, o.n, before);
            st->agg.presence[o.faction] += o.n;
        }
        fleetOrders_.erase(fleetOrders_.begin() + (long)i);
    }
}

float Simulation::BuyShips(SystemState& st, FactionId f, float want)
{
    // Its own market and those within the growth rules' market reach (#464, #566): each good
    // is bought where it is on a shelf at a price that is not dear, nearest first.
    const std::vector<std::pair<SystemState*, int>> shops =
        MarketsWithin(st.id, f == Factions::Pirates());
    if (!(want > 0.0f) || shops.empty())
        return 0.0f;
    const WorldRules::Styles& rules = WorldRules::StyleRules();
    const Ships::Catalogue&   cat = Archetypes::ShipCatalogue();
    const std::string         faction = Factions::Id(f);
    // The role its ships fly here day to day, and the warships they are in a siege.
    const NpcRole role = f == Factions::Pirates() ? NpcRole::Pirate : NpcRole::Police;
    const std::vector<std::string>* day = cat.DesignsFor(faction, NpcRoleId(role));
    const std::string               warship = cat.Pick(faction, "warship", 0);
    if (day == nullptr || day->empty())
        return 0.0f;

    // The region's style: as the last period reckoned it, or now.
    const int          slot = Gen::SlotOf(st.id);
    const auto         known = styles_.find(slot);
    const Ships::Style style = known != styles_.end() ? known->second : RegionStyle(slot);

    // Every fit, by its share, then the doctrine's own designs last, for whatever no fit could
    // be had for: the fit follows what the shelves within reach hold (#566), the share of a
    // fit that cannot be had going to the next that can.
    std::vector<Fit> fits = StyleFits(cat, *day, style);
    float            shares = 0.0f;
    for (const Fit& x : fits)
        shares += x.share;
    for (const std::string& d : *day)
        fits.push_back({ d, std::string(), std::string(), 0.0f });

    double&      treasury = director_.Mind(f).treasury;
    const double fee = Goods::Rules().fee;
    // As many of `design` as the markets within reach have the goods of, none of them dear, and
    // the treasury the money for: up to `n`, and bought (#566). The whole ship leaves the
    // shelves -- its frame, sections and parts as raw goods, its guns as module goods -- each
    // good at the nearest market that has it, at that market's ask, and the fee goes to that
    // market's owner as any trade's does. A good no market within reach has is a ship not
    // built: nothing is made from nothing. How far the farthest of them is says how long the
    // ships take to come home.
    struct Got
    {
        float n = 0.0f;
        int   jumps = 0;
    };
    auto buy = [&](const std::string& design, float n) -> Got
    {
        const Ships::Cost& parts = PartsCost(design);
        const Ships::Cost  guns = GunCost(design);
        if ((parts.empty() && guns.empty()) || n <= 0.0f)
            return {};
        struct Line
        {
            ResourceType good;
            int          units = 0;
            SystemState* at = nullptr;
            int          jumps = 0;
        };
        std::vector<Line> lines;
        double            can = n;
        int               far = 0;
        // What it will pay follows its need and its wealth (#566): as dear as `dearAt` times
        // the base when it is at its keep and poor, and as dear as the market ever asks when
        // its fleets are gone and it can well afford a ship -- the share of its keep it is
        // short of, times how many ships its treasury is (money over money plus a ship's
        // price), so a poor faction stays thrifty and a rich one in want pays what it must.
        // Nothing here is a number of its own: the ceiling is the market's, the need the
        // faction's own fleets, the wealth its own treasury.
        const double keepHere = std::max(1e-3, (double)Factions::TemperamentOf(f).capacity);
        double       coming = 0.0;
        for (const FleetOrder& o : fleetOrders_)
            if (o.faction == f && o.system == st.id)
                coming += o.n;
        const double need =
            std::clamp((keepHere - (double)st.agg.presence[f] - coming) / keepHere, 0.0, 1.0);
        const double       shipPrice = ShipPriceAt(*shops.front().first, design);
        const double       wealth = shipPrice > 0.0 ? treasury / (treasury + shipPrice) : 1.0;
        const MarketRules& mk = Goods::Rules();
        const double       askCeiling = mk.ceiling * (1.0 + mk.spread * 0.5);
        const double       accept =
            rules.dearAt + std::max(0.0, askCeiling - rules.dearAt) * need * wealth;
        auto source = [&](const std::pair<ResourceType, int>& c) -> bool
        {
            for (const auto& [shop, jumps] : shops)
            {
                const double base = shop->market.GetBasePrice(c.first);
                if (shop->market.Stock(c.first) < 0.02 * c.second ||
                    shop->market.Ask(c.first) > accept * base)
                    continue;
                lines.push_back({ c.first, c.second, shop, jumps });
                can = std::min(can, shop->market.Stock(c.first) / (double)c.second);
                far = std::max(far, jumps);
                return true;
            }
            return false;
        };
        for (const auto& c : parts)
            if (!source(c))
                return {};
        for (const auto& c : guns)
            if (!source(c))
                return {};
        double price = 0.0;
        for (const Line& l : lines)
            price += l.at->market.Ask(l.good) * (double)l.units;
        if (price > 0.0)
            can = std::min(can, treasury / (price * (1.0 + fee)));
        if (can <= 1e-6)
            return {};
        treasury -= price * can * (1.0 + fee);
        for (const Line& l : lines)
        {
            PayFee(*l.at, l.at->market.Ask(l.good) * (double)l.units * can * fee);
            l.at->market.SetStock(l.good, l.at->market.Stock(l.good) - (double)l.units * can);
        }
        return { (float)can, far };
    };

    float bought = 0.0f, carry = 0.0f;
    for (const Fit& x : fits)
    {
        const float target =
            (x.share > 0.0f && shares > 0.0f ? want * x.share / shares : 0.0f) + carry;
        const Got got = buy(x.design, target);
        carry = target - got.n;
        if (got.n <= 0.0f)
            continue;
        const std::string war = cat.VariantOf(warship, x.family, x.line);
        const std::string flown = war.empty() ? warship : war;
        if (got.jumps <= 0)
        {
            bought += got.n;
            JoinBought(st, f, x.design, flown, got.n, st.agg.presence[f] + bought - got.n);
        }
        else
        {
            // Bought away from home: on its way, and nowhere until it comes (the caller adds
            // only what is here).
            fleetOrders_.push_back(
                { st.id, f, x.design, flown, got.n,
                  time_ + (double)got.jumps * (double)Factions::MigrationRules().travel });
        }
    }
    return bought;
}

float Simulation::RefitFleets(SystemState& st, FactionId f, double rate)
{
    if (!(rate > 0.0))
        return 0.0f;
    SystemState* shop = BuyingMarket(st.id, f == Factions::Pirates());
    if (shop == nullptr)
        return 0.0f;
    const WorldRules::Styles& rules = WorldRules::StyleRules();
    const Ships::Catalogue&   cat = Archetypes::ShipCatalogue();
    const std::string         faction = Factions::Id(f);
    const int                 slot = Gen::SlotOf(st.id);
    const auto                known = styles_.find(slot);
    const Ships::Style        style = known != styles_.end() ? known->second : RegionStyle(slot);
    double&                   treasury = director_.Mind(f).treasury;

    // The fleets of a holding that bought them: the role its ships fly day to day, and the
    // warships it would lend a siege.
    const NpcRole day = f == Factions::Pirates()    ? NpcRole::Pirate
                        : st.agg.policeFaction == f ? NpcRole::Police
                                                    : NpcRole::Warship;
    float         refitted = 0.0f;
    for (NpcRole role : { day, NpcRole::Warship })
    {
        const auto it = st.agg.fleets.find(KeyFor(f, role));
        if (it == st.agg.fleets.end())
            continue;
        Fleet&                          fleet = it->second;
        const std::vector<std::string>* base = cat.DesignsFor(faction, NpcRoleId(role));
        if (base == nullptr || base->empty())
            continue;
        float total = 0.0f;
        for (const auto& kv : fleet)
            total += kv.second;
        if (total <= FLEET_EPSILON)
            continue;
        // What the style would have of this many ships, and what is over and short of it.
        const std::vector<Fit>       fits = StyleFits(cat, *base, style);
        std::map<std::string, float> target;
        for (const Fit& x : fits)
            target[x.design] += total * x.share;
        std::vector<std::pair<std::string, float>> over, under;
        float                                      overSum = 0.0f, underSum = 0.0f;
        for (const auto& [design, n] : fleet)
        {
            const auto  t = target.find(design);
            const float d = n - (t == target.end() ? 0.0f : t->second);
            if (d > 0.0f)
            {
                over.emplace_back(design, d);
                overSum += d;
            }
        }
        for (const auto& [design, want] : target)
        {
            const auto  n = fleet.find(design);
            const float d = want - (n == fleet.end() ? 0.0f : n->second);
            if (d > 0.0f)
            {
                under.emplace_back(design, d);
                underSum += d;
            }
        }
        const float moved = (float)rate * std::min(overSum, underSum);
        if (moved <= 1e-7f)
            continue;
        // Each ship moved goes from a design that is over to one that is short, in proportion
        // to both, and is paid for: the price the new fit is dearer by, and the goods of its
        // guns when the family changes -- as far as the market has them and the treasury the
        // money, a refit that cannot be had waiting for the next period.
        std::vector<std::tuple<std::string, std::string, float>> done;
        for (const auto& [from, overN] : over)
            for (const auto& [to, underN] : under)
            {
                float                n = moved * (overN / overSum) * (underN / underSum);
                const Ships::Design* a = cat.FindDesign(from);
                const Ships::Design* b = cat.FindDesign(to);
                if (a == nullptr || b == nullptr)
                    continue;
                const Ships::Family* fb = cat.FamilyOf(*b);
                const Ships::Cost    guns =
                    fb != nullptr && fb != cat.FamilyOf(*a) ? GunCost(to) : Ships::Cost();
                // The new guns' goods at the ask where the family changes, and whatever the
                // rest of the ship -- its hull, from the faction's own yards -- is dearer by.
                auto gunPrice = [&](const std::string& design)
                {
                    double v = 0.0;
                    for (const auto& [good, units] : GunCost(design))
                        v += shop->market.Ask(good) * (double)units;
                    return v;
                };
                const double pay = (guns.empty() ? 0.0 : gunPrice(to)) +
                                   std::max(0.0, (ShipPriceAt(*shop, to) - gunPrice(to)) -
                                                     (ShipPriceAt(*shop, from) - gunPrice(from)));
                bool         dear = false;
                for (const auto& [good, units] : guns)
                {
                    if (shop->market.Ask(good) > rules.dearAt * shop->market.GetBasePrice(good))
                        dear = true;
                    else
                        n = std::min(n, (float)(shop->market.Stock(good) / (double)units));
                }
                if (dear)
                    continue;
                if (pay > 0.0)
                    n = std::min(n, (float)(treasury / pay));
                if (n <= 1e-7f)
                    continue;
                treasury -= pay * n;
                for (const auto& [good, units] : guns)
                    shop->market.SetStock(good, shop->market.Stock(good) - (double)units * n);
                // Stripping a fit down to its base gun returns the old guns too.
                if (fb != cat.FamilyOf(*a))
                    for (const auto& [good, units] : GunCost(from))
                        shop->market.SetStock(good, shop->market.Stock(good) + (double)units * n);
                done.emplace_back(from, to, n);
                refitted += n;
            }
        for (const auto& [from, to, n] : done)
        {
            fleet[from] -= n;
            fleet[to] += n;
        }
        if (day == NpcRole::Warship)
            break;  // one fleet, not the same one twice
    }
    return refitted;
}

float Simulation::Capture(SystemState& st, float destroyed)
{
    SystemAggregate& a = st.agg;
    const float      taken = (float)WorldRules::StyleRules().captureShare * destroyed;
    if (!(taken > 1e-7f))
        return 0.0f;
    const Ships::Catalogue&         cat = Archetypes::ShipCatalogue();
    const std::string               gang = Factions::Id(Factions::Pirates());
    const std::vector<std::string>* raiders = cat.DesignsFor(gang, NpcRoleId(NpcRole::Pirate));
    const std::string               warship = cat.Pick(gang, "warship", 0);
    if (raiders == nullptr || raiders->empty())
        return 0.0f;
    // The guns the police here carry, by family: what the ships they lost were shot down with.
    std::map<std::string, float> families;
    float                        armed = 0.0f;
    const auto                   cops = a.fleets.find(KeyFor(a.policeFaction, NpcRole::Police));
    if (cops != a.fleets.end())
        for (const auto& [id, n] : cops->second)
        {
            const Ships::Design* d = cat.FindDesign(id);
            const Ships::Family* fam = d != nullptr ? cat.FamilyOf(*d) : nullptr;
            if (fam != nullptr && n > 0.0f)
            {
                families[fam->id] += n;
                armed += n;
            }
        }
    // Their own stock design for what carried no family's guns, or where no fleet says.
    if (armed <= 0.0f)
    {
        families[std::string()] = 1.0f;
        armed = 1.0f;
    }
    const FactionId gangId = Factions::Pirates();
    Fleet&          flying = a.fleets[KeyFor(gangId, NpcRole::Pirate)];
    Fleet&          war = a.fleets[KeyFor(gangId, NpcRole::Warship)];
    const float     before = a.pirates, warBefore = a.presence[gangId];
    for (const auto& [family, n] : families)
    {
        const float share = taken * n / armed;
        // A captured gun goes to a design that can mount it. A base gun has no socket
        // to replace, so splitting the take over every hull would lose some of the guns.
        std::vector<std::string> fitted;
        if (!family.empty())
            for (const std::string& base : *raiders)
            {
                const std::string v = cat.VariantOf(base, family, {});
                if (!v.empty())
                    fitted.push_back(v);
            }
        const auto& designs = fitted.empty() ? *raiders : fitted;
        for (const std::string& design : designs)
            Join(flying, gangId, NpcRole::Pirate, before, design, share / (float)designs.size());
        if (!warship.empty())
        {
            const std::string v =
                family.empty() ? warship : cat.VariantOf(warship, family, std::string());
            Join(war, gangId, NpcRole::Warship, warBefore, v.empty() ? warship : v, share);
        }
    }
    a.pirates += taken;
    a.presence[gangId] += taken;
    return taken;
}
