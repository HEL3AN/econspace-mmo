// The world's own events that leave an ore field behind (#617, documents/mining_and_fields.md,
// slice 2).
//
// Time is cut into epochs (`events.epochHours`). When one begins, every live region's key --
// the seed, the epoch, its slot -- says whether something happens in it, of which kind, in which
// system, when in the epoch, how big and for how long. That is decided once and kept: a birth is
// written down (world.json `fields`) until the clock reaches it, and then the field is a static
// like any other, added through AddStatic with a delta, saved with the system's changes and
// ended by the schedule. Nothing here looks at who is where, so a cold system has its events
// the same as a hot one.
//
// What a region may spend is its ore bank: `eventShare` of what the region's stations and
// fleets use, a flow that fills a bank capped at `bankHours` of it. An Impact's rock is paid from
// the bank; a Collision moves ore from a belt, and makes none. Nothing comes from nothing.
//
// A region that opens (or a world that begins) is not a clean slate: its last `preRollEpochs`
// epochs are decided with the same keys, so there are fields at every stage of life.
//
// One translation unit of Simulation (#17).

#include "sim/Simulation.h"
#include "sim/EventKinds.h"
#include "sim/WorldRules.h"

#include "core/Archetype.h"
#include "core/Orbits.h"
#include "entities/AsteroidField.h"
#include "core/World.h"
#include "entities/Planet.h"
#include "gen/Galaxy.h"
#include "gen/Region.h"
#include "gen/Rng.h"
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <optional>

namespace
{
constexpr uint64_t EVENT_KEY = 0xE7E27u;
constexpr double   HOUR = 3600.0;
constexpr double   TURN = 6.283185307179586;
// The ores a ship is made of, in the order Gen::OreModel counts them.
constexpr const char* ORES[3] = { "Iron", "Ice", "Crystal" };
// The epochs before the world began, which the pre-roll decides, keep an unsigned key.
constexpr int64_t EPOCH_BASE = 1 << 20;

// One of `weights`' indices, by weight; -1 when they are all nothing.
int Pick(Gen::Rng& rng, const std::vector<double>& weights)
{
    double sum = 0.0;
    for (double w : weights)
        sum += std::max(0.0, w);
    if (sum <= 0.0)
        return -1;
    double at = rng.Unit() * sum;
    for (size_t i = 0; i < weights.size(); i++)
    {
        at -= std::max(0.0, weights[i]);
        if (at < 0.0)
            return (int)i;
    }
    return (int)weights.size() - 1;
}

// The seconds of omen a birth has: its own, or its kind's.
double OmenSeconds(const Simulation::FieldBirth& b, const FieldEvents::Kind& k)
{
    return b.omen >= 0.0 ? b.omen : k.omenMinutes * 60.0;
}

std::string Fill(std::string line, const std::string& key, const std::string& value)
{
    const std::string token = "{" + key + "}";
    for (size_t at = line.find(token); at != std::string::npos; at = line.find(token))
        line.replace(at, token.size(), value);
    return line;
}
}  // namespace

bool Simulation::IsCentreSlot(int slot) const
{
    return std::find(skeleton_.centres.begin(), skeleton_.centres.end(), slot) !=
           skeleton_.centres.end();
}

// What the region's stations and fleets use, in units an hour, with the margin: the flow the
// belts were sized for and the bank accrues from.
std::array<double, 3> Simulation::RegionOreNeed(int slot) const
{
    std::array<double, 3> out = { 0.0, 0.0, 0.0 };
    if (fieldModelFrom_ != Archetypes::Generation())
    {
        fieldModel_ = std::make_shared<const Gen::OreModel>(OreModelFromData());
        fieldModelFrom_ = Archetypes::Generation();
    }
    if (!fieldModel_ || !fieldModel_->Active())
        return out;
    std::vector<nlohmann::json> docs;
    for (const std::string& id : RegionSystems(slot))
    {
        const auto d = regionDocs_.find(id);
        if (d == regionDocs_.end())
            continue;
        nlohmann::json doc = nlohmann::json::parse(d->second, nullptr, false);
        if (doc.is_object())
            docs.push_back(std::move(doc));
    }
    std::vector<const nlohmann::json*> ptrs;
    for (const nlohmann::json& d : docs)
        ptrs.push_back(&d);
    const std::array<long long, 3> need = Gen::OreNeed(ptrs, *fieldModel_);
    for (int k = 0; k < 3; k++)
        out[(size_t)k] =
            (double)need[(size_t)k] / 1000.0 * ((double)fieldModel_->marginPermille / 1000.0);
    return out;
}

// What the bank of region `slot` gains an hour, by ore: the share of the need events carry
// there, and in a frontier -- where the players are the demand -- a flow of its own.
std::array<double, 3> Simulation::FieldFlow(int slot) const
{
    const WorldRules::Events& r = WorldRules::EventRules();
    const bool                centre = IsCentreSlot(slot);
    std::array<double, 3>     need = RegionOreNeed(slot);
    std::array<double, 3>     flow = { 0.0, 0.0, 0.0 };
    for (int k = 0; k < 3; k++)
    {
        flow[(size_t)k] = (centre ? r.shareCentre : r.shareFrontier) * need[(size_t)k];
        if (!centre)
        {
            const auto f = r.frontierFlow.find(ORES[k]);
            if (f != r.frontierFlow.end())
                flow[(size_t)k] += f->second;
        }
    }
    return flow;
}

double Simulation::FieldBank(int slot, int ore) const
{
    const auto it = fieldRegions_.find(slot);
    return it == fieldRegions_.end() || ore < 0 || ore > 2 ? 0.0 : it->second.bank[(size_t)ore];
}

int Simulation::FieldsAlive(int slot) const
{
    int n = 0;
    for (const std::string& id : RegionSystems(slot))
    {
        const SystemState* st = SystemById(id);
        if (st == nullptr)
            continue;
        for (const auto& e : st->entities)
            if (e->GetKind() == EntityKind::Field &&
                static_cast<const AsteroidField&>(*e).HasLife())
                n++;
    }
    for (const FieldBirth& b : fieldBirths_)
        n += b.slot == slot ? 1 : 0;
    return n;
}

void Simulation::StepFields()
{
    const WorldRules::Events& r = WorldRules::EventRules();
    if (!(r.chance > 0.0) || FieldEvents::Kinds().empty() || skeleton_.slots.empty())
        return;  // a world of files, or no events in the data: nothing happens
    const double length = std::max(0.01, r.epochHours) * HOUR;
    const int    now = (int)std::floor(time_ / length);
    // A world from before the events has the regions it has as they are: only regions that
    // open from now on are given a past.
    if (fieldsLegacy_)
    {
        for (int slot : openSlots_)
            fieldRegions_.emplace(slot, FieldRegion{ now - 1, { 0.0, 0.0, 0.0 } });
        fieldsLegacy_ = false;
    }
    for (int slot : openSlots_)
    {
        const RegionOpening* o = OpeningOf(slot);
        if (o != nullptr && (o->state == "archived" || o->state == "returned"))
            continue;
        auto it = fieldRegions_.find(slot);
        if (it == fieldRegions_.end())
        {
            // Nothing happens in a region whose systems are not built yet; it is begun when
            // they are, with its past.
            const std::vector<std::string> ids = RegionSystems(slot);
            const SystemState*             first = ids.empty() ? nullptr : SystemById(ids.front());
            if (first == nullptr || first->entities.empty())
                continue;
            it = fieldRegions_.emplace(slot, FieldRegion{ now - r.preRollEpochs - 1, {} }).first;
        }
        FieldRegion& fr = it->second;
        // A long absence is not replayed beyond the past a new region gets.
        if (now - fr.epoch > r.preRollEpochs + 1)
            fr.epoch = now - r.preRollEpochs - 1;
        if (fr.epoch >= now)
            continue;
        const std::array<double, 3> flow = FieldFlow(slot);  // once for all the epochs due
        while (fr.epoch < now)
        {
            ++fr.epoch;
            for (int k = 0; k < 3; k++)
                fr.bank[(size_t)k] = std::min(fr.bank[(size_t)k] + flow[(size_t)k] * r.epochHours,
                                              flow[(size_t)k] * r.bankHours);
            DecideField(slot, fr, fr.epoch);
        }
    }
    BirthFields();
}

void Simulation::DecideField(int slot, FieldRegion& fr, int epoch)
{
    const WorldRules::Events& r = WorldRules::EventRules();
    const double              length = std::max(0.01, r.epochHours) * HOUR;
    Gen::Rng                  rng(
        Gen::Key(regionSeed_, EVENT_KEY, (uint64_t)((int64_t)epoch + EPOCH_BASE), (uint64_t)slot));
    if (rng.Unit() >= r.chance)
        return;
    const double t0 = ((double)epoch + rng.Unit()) * length;
    if (FieldsAlive(slot) >= r.alive)
        return;

    // Where each kind can happen: the region's built systems that have what it needs, weighted
    // towards those with a market or one a gate away, which the economy's own crews can reach.
    std::vector<std::string> ids = RegionSystems(slot);
    std::sort(ids.begin(), ids.end());
    struct Site
    {
        std::string id;
        double      weight = 1.0;
        bool        planet = false;
        bool        star = false;  // a comet has a light to fall past
        bool        ice = false;   // a planet of ice, where a vent wakes
        double      belt = 0.0;    // the most ore a belt of it that anyone can see holds
    };
    std::vector<Site> sites;
    for (const std::string& id : ids)
    {
        const SystemState* st = SystemById(id);
        if (st == nullptr || st->entities.empty())
            continue;
        Site s;
        s.id = id;
        for (const auto& e : st->entities)
        {
            if (e->GetKind() == EntityKind::Planet)
            {
                s.planet = true;
                s.ice = s.ice || static_cast<const Planet&>(*e).GetPlanetType() == PlanetType::Ice;
            }
            if (e->GetKind() == EntityKind::Star)
                s.star = true;
            if (e->GetKind() == EntityKind::Field &&
                !static_cast<const AsteroidField&>(*e).HasLife() && SignatureOf(*e) <= 0.0f)
                s.belt = std::max(s.belt, static_cast<const AsteroidField&>(*e).GetOre());
        }
        bool near = false;
        for (const std::string& n : Neighbors(id))
        {
            const SystemState* ns = SystemById(n);
            near = near || (ns != nullptr && ns->profile.markets > 0);
        }
        s.weight = 1.0 + (st->profile.markets > 0 ? r.marketWeight : (near ? r.nearWeight : 0.0));
        sites.push_back(std::move(s));
    }

    // A kind, among those that have somewhere to happen and something to spend.
    const std::vector<FieldEvents::Kind>& kinds = FieldEvents::Kinds();
    auto                                  fits = [&r](const FieldEvents::Kind& k, const Site& s)
    {
        if (k.needs == "planet")
            return s.planet;
        if (k.needs == "star")
            return s.star;
        if (k.needs == "ice")
            return s.ice;
        return s.belt * k.moves >= r.minOre;
    };
    std::vector<double> kindWeights;
    for (const FieldEvents::Kind& k : kinds)
    {
        bool ok = false;
        for (const Site& s : sites)
            ok = ok || fits(k, s);
        if (ok && k.needs != "belt")
        {
            ok = false;  // and an ore of its own that the bank can pay for
            for (int i = 0; i < 3; i++)
            {
                const auto w = k.ores.find(ORES[i]);
                ok = ok || (w != k.ores.end() && w->second > 0.0 && fr.bank[(size_t)i] >= r.minOre);
            }
        }
        kindWeights.push_back(ok ? k.weight : 0.0);
    }
    const int ki = Pick(rng, kindWeights);
    if (ki < 0)
        return;
    const FieldEvents::Kind& kind = kinds[(size_t)ki];

    std::vector<double> siteWeights;
    for (const Site& s : sites)
        siteWeights.push_back(fits(kind, s) ? s.weight : 0.0);
    const int si = Pick(rng, siteWeights);
    if (si < 0)
        return;

    FieldBirth b;
    b.slot = slot;
    b.kind = kind.id;
    b.system = sites[(size_t)si].id;
    b.t0 = t0;
    b.hours = rng.Between(kind.hoursLo, kind.hoursHi);
    b.size = (float)rng.Between(kind.sizeLo, kind.sizeHi);
    b.seed = rng.Next();
    if (kind.needs != "belt")
    {
        // What it is made of, among the ores the bank can pay for; all of a share of that bank.
        std::vector<double> oreWeights;
        for (int i = 0; i < 3; i++)
        {
            const auto w = kind.ores.find(ORES[i]);
            oreWeights.push_back(w != kind.ores.end() && fr.bank[(size_t)i] >= r.minOre ? w->second
                                                                                        : 0.0);
        }
        const int oi = Pick(rng, oreWeights);
        if (oi < 0)
            return;
        const double share = rng.Between(kind.shareLo, kind.shareHi);
        b.ore = ORES[oi];
        b.amount = (int)std::floor(share * fr.bank[(size_t)oi]);
        if ((double)b.amount < r.minOre)
            return;
        fr.bank[(size_t)oi] -= (double)b.amount;
    }
    fieldBirths_.push_back(std::move(b));
}

void Simulation::BirthFields()
{
    if (fieldBirths_.empty())
        return;
    std::vector<FieldBirth> later;
    std::vector<FieldBirth> due;
    for (FieldBirth& b : fieldBirths_)
    {
        // The static is placed when its omen begins, ahead of the moment (slice 3).
        const FieldEvents::Kind* k = FieldEvents::Find(b.kind);
        const double             lead = k != nullptr ? OmenSeconds(b, *k) : 0.0;
        (b.t0 - lead <= time_ ? due : later).push_back(std::move(b));
    }
    fieldBirths_ = std::move(later);
    // In the order they were decided, which is the order of their epochs.
    for (const FieldBirth& b : due)
        BirthField(b);
}

bool Simulation::BirthField(const FieldBirth& b)
{
    const WorldRules::Events& r = WorldRules::EventRules();
    const FieldEvents::Kind*  kind = FieldEvents::Find(b.kind);
    SystemState*              st = SystemById(b.system);
    if (kind == nullptr || st == nullptr || st->entities.empty())
        return false;  // the data changed under a saved birth, or the region has gone
    const double ends = b.t0 + b.hours * HOUR;
    if (ends <= time_)
        return false;  // over before anybody could have looked

    Gen::Rng             rng(b.seed);
    std::string          oreId = b.ore;
    int                  amount = b.amount;
    Vector2              at = { 0.0f, 0.0f };
    std::string          where;
    std::optional<Orbit> orbit;
    std::optional<Track> track;
    AsteroidField*       belt = nullptr;
    if (kind->needs == "planet" || kind->needs == "ice")
    {
        std::vector<const Planet*> planets;
        std::vector<int>           open;  // those it may happen on, by index among all of them
        for (const auto& e : st->entities)
            if (e->GetKind() == EntityKind::Planet)
            {
                const Planet* p = static_cast<const Planet*>(e.get());
                if (kind->needs == "planet" || p->GetPlanetType() == PlanetType::Ice)
                    open.push_back((int)planets.size());
                planets.push_back(p);
            }
        if (open.empty())
            return false;
        const int     pi = open[(size_t)rng.Range(0, (int)open.size() - 1)];
        const Planet& p = *planets[(size_t)pi];
        Orbit         o;
        o.planet = pi;
        o.radius = std::max((float)(p.GetSize() * kind->orbitRadius), p.GetSize() + 2.0f * b.size);
        o.speed = (float)(kind->orbitSpeed * o.radius);
        o.phase = (float)(rng.Unit() * TURN);
        // Its omen: it falls in along the line it will have on arrival, from further out.
        const double lead = OmenSeconds(b, *kind);
        if (lead > 0.0 && time_ < b.t0)
        {
            o.arriveAt = b.t0;
            o.fallSecs = std::min(lead, b.t0 - time_);
            o.fallFrom = (float)(kind->omenDistance * o.radius);
        }
        orbit = o;
        at = Orbits::SatellitePosition(o, p.GetPosition(), time_);
        where = p.GetName();
    }
    else if (kind->needs == "star")
    {
        // A comet falls past the star on a straight line, entering and leaving at `reach` of
        // the system's radius and closest to the star at the midpoint of its time (its omen
        // and its life): where it is at any instant is that line and the clock's, nothing more.
        std::vector<const Entity*> stars;
        for (const auto& e : st->entities)
            if (e->GetKind() == EntityKind::Star)
                stars.push_back(e.get());
        if (stars.empty())
            return false;
        const Entity& star = *stars[(size_t)rng.Range(0, (int)stars.size() - 1)];
        const double  radius = (double)World::SYSTEM_RADIUS;
        const double  q = radius * rng.Between(kind->perihelionLo, kind->perihelionHi);
        const double  angle = rng.Unit() * TURN;
        const double  side = rng.Chance(50) ? 1.0 : -1.0;
        const double  dx = std::cos(angle), dy = std::sin(angle);
        const double  nx = -dy * side, ny = dx * side;
        const double  begins = b.t0 - OmenSeconds(b, *kind);
        const double  half = 0.5 * (b.t0 + b.hours * HOUR - begins);
        const double  along = std::sqrt(std::max(0.0, std::pow(kind->reach * radius, 2.0) - q * q));
        const double  speed = half > 0.0 ? along / half : 0.0;
        const double  mid = begins + half;
        Track         t;
        t.at = mid;
        t.from = { (float)(star.GetPosition().x + nx * q), (float)(star.GetPosition().y + ny * q) };
        t.vel = { (float)(dx * speed), (float)(dy * speed) };
        if (b.hasAim)  // the same line, moved so that it is at `aim` at the moment
        {
            const Vector2 now = Orbits::TrackPosition(t, b.t0);
            t.from.x += b.aim.x - now.x;
            t.from.y += b.aim.y - now.y;
        }
        track = t;
        at = Orbits::TrackPosition(t, time_);
        where = star.GetName();
    }
    else
    {
        std::vector<AsteroidField*> belts;
        for (const auto& e : st->entities)
            if (e->GetKind() == EntityKind::Field)
            {
                AsteroidField* f = static_cast<AsteroidField*>(e.get());
                if (!f->HasLife() && SignatureOf(*f) <= 0.0f &&
                    f->GetOre() * kind->moves >= r.minOre)
                    belts.push_back(f);
            }
        if (belts.empty())
            return false;
        belt = belts[(size_t)rng.Range(0, (int)belts.size() - 1)];
        where = belt->GetName();
        // It parts with a share of what it holds; the fragments are what it parted with.
        amount = (int)std::floor(belt->GetOre() * kind->moves);
        oreId = Goods::Id(belt->GetResource());
        const double angle = rng.Unit() * TURN;
        const double away = (double)belt->GetSize() * 1.6 + (double)b.size;
        at = { belt->GetPosition().x + (float)(std::cos(angle) * away),
               belt->GetPosition().y + (float)(std::sin(angle) * away) };
    }
    ResourceType ore;
    if (amount <= 0 || !Goods::Find(oreId, ore))
        return false;
    if (belt != nullptr)
        belt->Take((double)amount);

    const bool quiet = (double)amount < r.publicOre;
    FieldCurve curve = kind->hasCurve ? kind->curve : WorldRules::FieldRules().curve;
    // A vent's ore is for all its puffs: each is the whole of its share over their number.
    int held = amount;
    if (curve.period > 0.0)
        held =
            std::max(1, (int)std::floor((double)amount / std::ceil(b.hours * HOUR / curve.period)));
    std::vector<std::string> taken;
    for (const auto& e : st->entities)
        if (e->GetKind() == EntityKind::Field)
            taken.push_back(e->GetName());
    const std::string title = FieldEvents::TitleOf(*kind, SystemName(b.system), where, taken);
    auto              field = std::make_unique<AsteroidField>(at, b.size, title, ore, held);
    field->SetLife(b.t0, b.hours * HOUR, curve);
    field->Age(time_);
    // The look of the stretch of its life it is born into: the omen, or -- for a field the
    // pre-roll gave a past, or a kind with no omen -- the debris.
    field->SetArchetype(FieldEvents::LookOf(*kind, quiet, field->PhaseAt(time_)));
    if (orbit)
        field->SetOrbit(*orbit);
    if (track)
        field->SetTrack(*track);
    const int id = AddStatic(b.system, std::move(field), std::string());
    if (id == 0)
        return false;
    if (orbit || track)
        Orbits::Place(st->entities, time_);

    // The news says what happened and where, never how much; a pilot who is there saw it. Only
    // what is recent is news: a field a new region was given a past with is simply there. A
    // field with an omen says it at the moment, when the omen ends (SyncFieldLook).
    if (time_ >= b.t0 && time_ - b.t0 < std::max(0.01, r.epochHours) * HOUR)
        TellMoment(kind->id, b.system, where, title);
    return true;
}

void Simulation::TellMoment(const std::string& kindId, const std::string& systemId,
                            const std::string& planet, const std::string& field)
{
    const FieldEvents::Kind* kind = FieldEvents::Find(kindId);
    if (kind == nullptr)
        return;
    const std::string text = Fill(
        Fill(Fill(kind->line, "planet", planet), "system", SystemName(systemId)), "field", field);
    if (OnPublicCharts(systemId))
        Announce("field", std::nullopt, systemId, text);
    else
        Record("field", std::nullopt, systemId, text);
    for (auto& kv : sessions_)
        if (kv.second.systemId == systemId)
            kv.second.RecordEvent(Ev::Kind::Notice, text);
}

void Simulation::SyncFieldLook(const std::string& systemId, AsteroidField& f)
{
    SystemState* st = SystemById(systemId);
    if (st == nullptr || !f.HasLife() || f.GetArchetype() == nullptr)
        return;
    bool                     quiet = false;
    const FieldEvents::Kind* kind = FieldEvents::KindOfLook(f.GetArchetype()->id, &quiet);
    if (kind == nullptr)
        return;  // a field of the console's, or of a kind the data no longer has
    const std::string want = FieldEvents::LookOf(*kind, quiet, f.PhaseAt(time_));
    if (want.empty() || want == f.GetArchetype()->id)
        return;
    const bool wasArriving = f.GetArchetype()->phase == "arriving";
    f.SetArchetype(want);
    MarkStaticChanged(*st, f.GetId());
    if (wasArriving &&
        time_ - f.BornAt() < std::max(0.01, WorldRules::EventRules().epochHours) * HOUR)
    {
        // The planet it struck, by the orbit it is on.
        std::string where;
        if (f.GetOrbit())
        {
            int n = 0;
            for (const auto& e : st->entities)
                if (e->GetKind() == EntityKind::Planet && n++ == f.GetOrbit()->planet)
                    where = e->GetName();
        }
        TellMoment(kind->id, systemId, where, f.GetName());
    }
}

void Simulation::SaveFields(nlohmann::json& j) const
{
    using nlohmann::json;
    json regions = json::object();
    for (const auto& kv : fieldRegions_)
        regions[std::to_string(kv.first)] = {
            { "epoch", kv.second.epoch },
            { "bank", json::array({ kv.second.bank[0], kv.second.bank[1], kv.second.bank[2] }) }
        };
    json births = json::array();
    for (const FieldBirth& b : fieldBirths_)
        births.push_back({ { "slot", b.slot },
                           { "kind", b.kind },
                           { "system", b.system },
                           { "t0", b.t0 },
                           { "hours", b.hours },
                           { "size", b.size },
                           { "seed", b.seed },
                           { "ore", b.ore },
                           { "amount", b.amount },
                           { "omen", b.omen } });
    // A section an older build ignores (#20); it would simply have no fields to decide from.
    j["fields"] = { { "regions", std::move(regions) },
                    { "births", std::move(births) },
                    { "events", FieldEvents::Hash() } };
}

void Simulation::LoadFields(const nlohmann::json& j)
{
    fieldRegions_.clear();
    fieldBirths_.clear();
    fieldsLegacy_ = !j.contains("fields") || !j["fields"].is_object();
    if (fieldsLegacy_)
        return;
    const nlohmann::json& f = j["fields"];
    if (f.contains("regions") && f["regions"].is_object())
        for (auto it = f["regions"].begin(); it != f["regions"].end(); ++it)
        {
            if (!it.value().is_object())
                continue;
            FieldRegion fr;
            fr.epoch = it.value().value("epoch", 0);
            const nlohmann::json& bank = it.value().value("bank", nlohmann::json::array());
            for (size_t k = 0; k < 3 && k < bank.size(); k++)
                fr.bank[k] = bank[k].is_number() ? bank[k].get<double>() : 0.0;
            fieldRegions_[std::atoi(it.key().c_str())] = fr;
        }
    if (f.contains("births") && f["births"].is_array())
        for (const nlohmann::json& bj : f["births"])
        {
            if (!bj.is_object())
                continue;
            FieldBirth b;
            b.slot = bj.value("slot", 0);
            b.kind = bj.value("kind", std::string());
            b.system = bj.value("system", std::string());
            b.t0 = bj.value("t0", 0.0);
            b.hours = bj.value("hours", 1.0);
            b.size = bj.value("size", 500.0f);
            b.seed = bj.value("seed", (uint64_t)0);
            b.ore = bj.value("ore", std::string());
            b.amount = bj.value("amount", 0);
            b.omen = bj.value("omen", -1.0);
            fieldBirths_.push_back(std::move(b));
        }
    // Events edited since this world was made change what is decided from now on, never a
    // field that is alive; the server says so.
    if (f.value("events", std::string()) != FieldEvents::Hash())
        TraceLog(LOG_WARNING,
                 "World: data/events.json is not the file this world was made with; fields "
                 "alive are kept, what is decided from now on follows the new events");
}

bool Simulation::BirthFieldNow(const std::string& kind, const std::string& systemId,
                               FieldBirth& out, std::string& why, double leadSeconds, double hours,
                               const Vector2* aim)
{
    const FieldEvents::Kind* k = FieldEvents::Find(kind);
    if (k == nullptr)
    {
        why = "there is no event called '" + kind + "'";
        return false;
    }
    if (SystemById(systemId) == nullptr)
    {
        why = "there is no system '" + systemId + "'";
        return false;
    }
    out = FieldBirth();
    out.slot = Gen::SlotOf(systemId);
    out.kind = kind;
    out.system = systemId;
    // Its omen runs first, as it would if the epoch had decided it; a kind without one is now.
    out.hasAim = aim != nullptr;
    if (aim != nullptr)
        out.aim = *aim;
    out.omen = leadSeconds >= 0.0 ? leadSeconds : -1.0;
    out.t0 = time_ + (leadSeconds >= 0.0 ? leadSeconds : k->omenMinutes * 60.0);
    out.hours = hours > 0.0 ? hours : 0.5 * (k->hoursLo + k->hoursHi);
    out.size = (float)(0.5 * (k->sizeLo + k->sizeHi));
    out.seed = Gen::Key(regionSeed_, EVENT_KEY, (uint64_t)std::llround(time_), (uint64_t)out.slot);
    if (k->needs != "belt")
    {
        // The first of its ores, as much as an event of it usually is: from no bank.
        out.ore = k->ores.begin()->first;
        out.amount = (int)std::llround(WorldRules::EventRules().publicOre * 1.5);
    }
    if (!BirthField(out))
    {
        why = "the system has no " + k->needs + " for it (or the ore is too little)";
        return false;
    }
    return true;
}
