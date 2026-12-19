#include "core/WorldLoader.h"

#include "core/Orbits.h"
#include "core/Archetype.h"
#include "core/Blueprint.h"

#include "entities/Star.h"
#include "entities/Planet.h"
#include "entities/Station.h"
#include "entities/AsteroidField.h"
#include "entities/Nebula.h"
#include "entities/Derelict.h"
#include "entities/JumpGate.h"
#include "entities/Structure.h"
#include "core/Faction.h"
#include "economy/Resource.h"
#include "raylib.h"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <fstream>
#include <utility>

using json = nlohmann::json;

static StarType StarTypeFromString(const std::string& s)
{
    if (s == "Red")
        return StarType::Red;
    if (s == "Blue")
        return StarType::Blue;
    return StarType::Yellow;
}

// A belt's or a planet's good, by id (#343); anything the registry does not know reads as
// its first good, as an unknown name always read as Iron.
static ResourceType ResourceFromString(const std::string& s)
{
    return ResourceFromName(s);
}

static Vector2 Vec2FromJson(const json& arr)
{
    return Vector2{ (float)arr[0], (float)arr[1] };
}

static Color ColorFromJson(const json& arr)
{
    return Color{ (unsigned char)arr[0], (unsigned char)arr[1], (unsigned char)arr[2], 255 };
}

json WorldLoader::ToJson(const Sighting& s)
{
    // [kind, name, owner, flags]: an account keeps one of these per system it has seen.
    json seen = json::array();
    for (const SeenObject& o : s.seen)
        seen.push_back(
            json::array({ o.kind, o.name, o.owner, (o.market ? 1 : 0) | (o.building ? 2 : 0) }));
    json j = { { "at", s.at }, { "seen", seen } };
    if (s.more > 0)
        j["more"] = s.more;
    if (s.outdated)
        j["outdated"] = true;
    return j;
}

WorldLoader::Sighting WorldLoader::SightingFrom(const json& j)
{
    Sighting s;
    if (!j.is_object())
        return s;
    s.at = j.value("at", -1.0);
    s.more = std::max(0, j.value("more", 0));
    const auto outdated = j.find("outdated");
    s.outdated = outdated != j.end() && outdated->is_boolean() && outdated->get<bool>();
    const auto seen = j.find("seen");
    if (seen == j.end() || !seen->is_array())
        return s;
    for (const json& o : *seen)
    {
        if (!o.is_array() || o.size() < 4 || !o[0].is_string() || !o[1].is_string() ||
            !o[2].is_string() || !o[3].is_number_integer())
            continue;
        if (s.seen.size() >= Sighting::MAX_SEEN)  // a peer's or a file's: bounded all the same
        {
            s.more++;
            continue;
        }
        const int flags = o[3].get<int>();
        s.seen.push_back({ o[0].get<std::string>(), o[1].get<std::string>(),
                           o[2].get<std::string>(), (flags & 1) != 0, (flags & 2) != 0 });
    }
    return s;
}

void WorldLoader::RenameSightings(std::map<std::string, Sighting>&          sightings,
                                  const std::map<std::string, std::string>& ids, bool outdate)
{
    std::map<std::string, Sighting> out;
    for (auto& [system, seen] : sightings)
    {
        const auto to = ids.find(system);
        if (to == ids.end())
        {
            out[system] = std::move(seen);
            continue;
        }
        seen.outdated = seen.outdated || outdate;
        out[to->second] = std::move(seen);
    }
    sightings = std::move(out);
}

WorldLoader::Universe WorldLoader::LoadUniverse(const std::string& path)
{
    Universe universe;

    std::ifstream file(path);
    if (!file.is_open())
    {
        TraceLog(LOG_WARNING, "WorldLoader: galaxy index not found %s", path.c_str());
        return universe;
    }

    json data = json::parse(file, nullptr, false);
    if (data.is_discarded())
    {
        TraceLog(LOG_WARNING, "WorldLoader: parse error %s", path.c_str());
        return universe;
    }

    universe.startId = data.value("start", std::string(""));
    for (const json& s : data["systems"])
    {
        SystemInfo info;
        info.id = s["id"];
        info.name = s.value("name", info.id);
        info.file = s["file"];
        info.mapPos = s.contains("map") ? Vec2FromJson(s["map"]) : Vector2{ 0.0f, 0.0f };
        info.security = (float)s.value("security", 0.5);
        info.owner = s.value("owner", std::string());
        universe.systems.push_back(info);
    }

    if (data.contains("links"))
        for (const json& l : data["links"])
            universe.links.push_back(SystemLink{ l[0], l[1] });

    if (universe.startId.empty() && !universe.systems.empty())
        universe.startId = universe.systems.front().id;

    TraceLog(LOG_INFO, "WorldLoader: systems in galaxy: %d", (int)universe.systems.size());
    return universe;
}

std::vector<std::unique_ptr<Entity>> WorldLoader::LoadSystem(const std::string& path)
{
    std::ifstream file(path);
    if (!file.is_open())
    {
        TraceLog(LOG_WARNING, "WorldLoader: file not found %s", path.c_str());
        return {};
    }

    // Third argument false — don't throw on a parse error.
    json data = json::parse(file, nullptr, false);
    if (data.is_discarded())
    {
        TraceLog(LOG_WARNING, "WorldLoader: JSON parse error in %s", path.c_str());
        return {};
    }
    // Written by hand: a mistake in it is a load error, as a parse error is (#357).
    std::vector<std::string> problems;
    CheckDocument(data, path, problems);
    if (!problems.empty())
    {
        for (const std::string& p : problems)
            TraceLog(LOG_ERROR, "WorldLoader: %s", p.c_str());
        return {};
    }

    return BuildSystem(data);
}

const std::vector<WorldLoader::DocumentList>& WorldLoader::DocumentLists()
{
    // What BuildSystem reads from each list, and what it reads without a default.
    static const std::vector<DocumentList> LISTS = {
        { "stars", { "type", "size", "pos", "archetype" }, {} },
        // A planet's "name" is the generator's for a rogue world; what is shown is its system's
        // name and its place (NamePlanets, #259), so BuildSystem does not read it.
        { "planets",
          { "type", "color", "orbitRadius", "orbitSpeed", "angle", "size", "deposit", "archetype",
            "name" },
          { "orbitRadius", "size" } },
        { "stations",
          { "name", "pos", "size", "faction", "role", "archetype", "orbits" },
          { "name", "size" } },
        { "asteroidFields",
          { "name", "pos", "size", "resource", "ore", "archetype", "orbits", "bornAt", "life",
            "curve", "track" },
          { "name", "size", "resource", "ore" } },
        { "nebulae", { "name", "pos", "radius", "archetype", "orbits" }, { "radius" } },
        { "derelicts",
          { "name", "pos", "size", "reward", "expiresAt", "archetype", "orbits", "cargo" },
          { "name" } },
        { "gates",
          { "name", "pos", "size", "destination", "archetype" },
          { "name", "pos", "size", "destination" } },
        { "structures",
          { "archetype", "name", "pos", "size", "startedAt", "completesAt", "expiresAt",
            "blueprint", "orbits", "grewFrom" },
          { "archetype" } },
    };
    return LISTS;
}

const std::vector<const char*>& WorldLoader::DocumentKeys()
{
    // "character" is the generator's word for what a system is like, kept for the editor.
    static const std::vector<const char*> KEYS = { "star",      "stars",          "planets",
                                                   "stations",  "asteroidFields", "nebulae",
                                                   "derelicts", "gates",          "structures",
                                                   "character" };
    return KEYS;
}

const std::vector<const char*>& WorldLoader::StarKeys()
{
    static const std::vector<const char*> KEYS = { "type", "size", "archetype" };
    return KEYS;
}

const std::vector<const char*>& WorldLoader::OrbitKeys()
{
    static const std::vector<const char*> KEYS = { "planet", "radius", "speed", "phase" };
    return KEYS;
}

static std::string Quoted(const std::string& s)
{
    return "\"" + s + "\"";
}

// Each key of `j` not in `known` or `extra`, said.
static void UnknownKeys(const json& j, const std::vector<const char*>& known,
                        const std::vector<const char*>& extra, const std::string& where,
                        std::vector<std::string>& problems)
{
    if (!j.is_object())
        return;
    for (auto it = j.begin(); it != j.end(); ++it)
    {
        bool found = false;
        for (const auto* list : { &known, &extra })
            for (const char* k : *list)
                found = found || it.key() == k;
        if (!found)
            problems.push_back(where + ": unknown field " + Quoted(it.key()));
    }
}

// What kind of thing an object of each list is, for its "archetype" (#142). A structure may
// also name a station's archetype, when it is an outpost growing into one (#342 S6).
static bool ListKind(const std::string& list, EntityKind& kind)
{
    static const std::pair<const char*, EntityKind> KINDS[] = {
        { "stars", EntityKind::Star },       { "planets", EntityKind::Planet },
        { "stations", EntityKind::Station }, { "asteroidFields", EntityKind::Field },
        { "nebulae", EntityKind::Nebula },   { "derelicts", EntityKind::Derelict },
        { "gates", EntityKind::Gate },
    };
    for (const auto& k : KINDS)
        if (list == k.first)
        {
            kind = k.second;
            return true;
        }
    return false;
}

static void CheckArchetype(const json& o, const std::string& list, const std::string& at,
                           std::vector<std::string>& problems)
{
    if (!o.contains("archetype") || !o["archetype"].is_string())
        return;
    const std::string id = o["archetype"].get<std::string>();
    const Archetype*  a = Archetypes::Find(id);
    EntityKind        kind;
    if (a == nullptr)
        problems.push_back(at + ": unknown archetype " + Quoted(id));
    else if (ListKind(list, kind) && a->kind != kind)
        problems.push_back(at + ": archetype " + Quoted(id) + " is not one of the " + list);
}

static void CheckStarType(const json& o, const std::string& at, std::vector<std::string>& problems)
{
    if (!o.contains("type") || !o["type"].is_string())
        return;
    const std::string type = o["type"].get<std::string>();
    if (type != "Yellow" && type != "Red" && type != "Blue")
        problems.push_back(at + ": a star's \"type\" is \"Yellow\", \"Red\" or \"Blue\", not " +
                           Quoted(type));
}

void WorldLoader::CheckDocument(const json& doc, const std::string& where,
                                std::vector<std::string>&       problems,
                                const std::vector<const char*>& objectExtra,
                                const std::set<std::string>&    moreFactions)
{
    if (!doc.is_object())
    {
        problems.push_back(where + ": a system document is a JSON object");
        return;
    }
    UnknownKeys(doc, DocumentKeys(), {}, where, problems);
    if (doc.contains("star") && doc["star"].is_object())
    {
        UnknownKeys(doc["star"], StarKeys(), {}, where + ": star", problems);
        CheckStarType(doc["star"], where + ": star", problems);
        CheckArchetype(doc["star"], "stars", where + ": star", problems);
    }
    for (const DocumentList& rule : DocumentLists())
    {
        if (!doc.contains(rule.list) || !doc[rule.list].is_array())
            continue;
        const json&       list = doc[rule.list];
        const std::string name = rule.list;
        for (size_t i = 0; i < list.size(); i++)
        {
            const json& o = list[i];
            if (!o.is_object())
                continue;
            const std::string at = where + ": " + name + "[" + std::to_string(i) + "]" +
                                   (o.contains("name") && o["name"].is_string()
                                        ? " " + Quoted(o["name"].get<std::string>())
                                        : "");
            UnknownKeys(o, rule.known, objectExtra, at, problems);
            if (o.contains("orbits"))
                UnknownKeys(o["orbits"], OrbitKeys(), {}, at + ": orbits", problems);
            CheckArchetype(o, name, at, problems);
            if (name == "stars")
                CheckStarType(o, at, problems);
            if (name == "planets" && o.contains("type") && o["type"].is_string())
            {
                PlanetType type;
                if (!ParsePlanetType(o["type"].get<std::string>(), type))
                    problems.push_back(at + ": unknown planet type " +
                                       Quoted(o["type"].get<std::string>()));
            }
            if (name == "stations" && o.contains("role") && o["role"].is_string())
            {
                StationRole role;
                if (!ParseStationRole(o["role"].get<std::string>(), role))
                    problems.push_back(at + ": unknown role " +
                                       Quoted(o["role"].get<std::string>()));
            }
            if (name == "stations" && o.contains("faction") && o["faction"].is_string())
            {
                const std::string f = o["faction"].get<std::string>();
                FactionId         known;
                if (!Factions::Find(f, known) && moreFactions.count(f) == 0)
                    problems.push_back(at + ": unknown faction " + Quoted(f));
            }
        }
    }
}

// An object may say which archetype of its kind it is (#142): a derelict that is a leviathan,
// a belt that is a motherlode (#211), later a station a player designed (#44). Without the
// field an object is its kind's ordinary archetype, as it always was. A name that is not an
// archetype -- or is one of another kind, a gate in the derelicts list -- is said by name and
// ignored, so one typo neither empties a system nor quietly builds the wrong thing.
static void ApplyArchetype(Entity& e, const json& o)
{
    if (!o.is_object() || !o.contains("archetype") || !o["archetype"].is_string())
        return;
    const std::string id = o["archetype"];
    const Archetype*  a = Archetypes::Find(id);
    if (a == nullptr || a->kind != e.GetKind())
    {
        TraceLog(LOG_WARNING, "WorldLoader: '%s' names archetype '%s', which %s -- built as usual",
                 o.value("name", std::string("an object")).c_str(), id.c_str(),
                 a == nullptr ? "does not exist" : "is a different kind of thing");
        return;
    }
    e.SetArchetype(id);
}

// A satellite (#210): `"orbits": { "planet": i, "radius": r, "speed": s, "phase": p }`.
// The position is then the planet's plus a turning offset, so "pos" may be left out; one
// that is given is where the object stands until the clock first places it.
static void ApplyOrbit(Entity& e, const json& o)
{
    if (!o.contains("orbits"))
        return;
    const json& j = o["orbits"];
    if (!j.is_object() || !j.contains("planet") || !j.contains("radius"))
    {
        TraceLog(LOG_WARNING,
                 "WorldLoader: '%s' has an orbits block without planet and radius "
                 "-- left where it stands",
                 o.value("name", std::string("an object")).c_str());
        return;
    }
    Orbit orbit;
    orbit.planet = j["planet"].get<int>();
    orbit.radius = j["radius"].get<float>();
    orbit.speed = j.value("speed", 0.0f);
    orbit.phase = j.value("phase", 0.0f);
    orbit.arriveAt = j.value("arriveAt", 0.0);
    orbit.fallSecs = j.value("fallSecs", 0.0);
    orbit.fallFrom = j.value("fallFrom", 0.0f);
    e.SetOrbit(orbit);
}

// A body on a path (#617 slice 4): `"track": { "from": [x, y], "vel": [vx, vy], "at": t }`.
static void ApplyTrack(Entity& e, const json& o)
{
    if (!o.contains("track") || !o["track"].is_object())
        return;
    const json& j = o["track"];
    if (!j.contains("from") || !j["from"].is_array() || j["from"].size() != 2 ||
        !j.contains("vel") || !j["vel"].is_array() || j["vel"].size() != 2)
    {
        TraceLog(LOG_WARNING, "WorldLoader: '%s' has a track without from and vel -- left standing",
                 o.value("name", std::string("an object")).c_str());
        return;
    }
    Track t;
    t.from = { j["from"][0].get<float>(), j["from"][1].get<float>() };
    t.vel = { j["vel"][0].get<float>(), j["vel"][1].get<float>() };
    t.at = j.value("at", 0.0);
    e.SetTrack(t);
}

static json TrackJson(const Track& t)
{
    return { { "from", json::array({ t.from.x, t.from.y }) },
             { "vel", json::array({ t.vel.x, t.vel.y }) },
             { "at", t.at } };
}

static json OrbitJson(const Orbit& orbit)
{
    json o = { { "planet", orbit.planet },
               { "radius", orbit.radius },
               { "speed", orbit.speed },
               { "phase", orbit.phase } };
    if (orbit.arriveAt > 0.0)  // a body falling in (#617)
    {
        o["arriveAt"] = orbit.arriveAt;
        o["fallSecs"] = orbit.fallSecs;
        o["fallFrom"] = orbit.fallFrom;
    }
    return o;
}

static Vector2 PosOf(const json& o)
{
    return o.contains("pos") ? Vec2FromJson(o["pos"]) : Vector2{ 0.0f, 0.0f };
}

// Builds entities from already-parsed JSON. Order: star, planets, stations,
// asteroid fields, nebulae, derelicts, gates, structures — the editor relies on it (entity
// indices correspond to JSON elements).
std::vector<std::unique_ptr<Entity>> WorldLoader::BuildSystem(const json& data)
{
    std::vector<std::unique_ptr<Entity>> entities;

    // Star (optional — new/minimal systems may not have one).
    if (data.contains("star"))
    {
        const json& starJson = data["star"];
        StarType    starType = StarTypeFromString(starJson.value("type", std::string("Yellow")));
        float       starSize = (float)starJson.value("size", 150000.0);
        entities.push_back(std::make_unique<Star>(Vector2{ 0.0f, 0.0f }, starSize, starType));
        ApplyArchetype(*entities.back(), starJson);
    }
    // Or several, each where it says (#142): a binary lights a system from two sides
    // (#119), and nothing else about a star assumes it is alone.
    if (data.contains("stars") && data["stars"].is_array())
        for (const json& s : data["stars"])
        {
            const StarType type = StarTypeFromString(s.value("type", std::string("Yellow")));
            const Vector2  at = s.contains("pos") ? Vec2FromJson(s["pos"]) : Vector2{ 0.0f, 0.0f };
            entities.push_back(std::make_unique<Star>(at, (float)s.value("size", 150000.0), type));
            ApplyArchetype(*entities.back(), s);
        }

    if (data.contains("planets"))
        for (const json& p : data["planets"])
        {
            const std::string typeName = p.value("type", std::string("Rocky"));
            PlanetType        type = PlanetType::Rocky;
            if (!ParsePlanetType(typeName, type))
                TraceLog(LOG_WARNING, "WorldLoader: planet has unknown type '%s' -- built as Rocky",
                         typeName.c_str());
            // Color is optional: if not set, the planet's default type color is used.
            Color color = p.contains("color") ? ColorFromJson(p["color"]) : PlanetTypeColor(type);
            entities.push_back(std::make_unique<Planet>(
                p.value("orbitRadius", 350000.0), p.value("orbitSpeed", 30.0),
                p.value("angle", 0.0), p.value("size", 15000.0), color,
                ResourceFromString(p.value("deposit", std::string("Iron"))), type));
            ApplyArchetype(*entities.back(), p);
        }

    if (data.contains("stations"))
    {
        for (const json& s : data["stations"])
        {
            // A faction this registry does not have is said by name, like a role: the station
            // is still built, as the unaffiliated one's (#357).
            FactionId         faction = Factions::Unaffiliated();
            const std::string factionId = s.value("faction", Factions::Id(faction));
            if (!Factions::Find(factionId, faction))
                TraceLog(LOG_WARNING,
                         "WorldLoader: station '%s' has unknown faction '%s' -- built as %s",
                         s.value("name", std::string("?")).c_str(), factionId.c_str(),
                         Factions::Id(faction).c_str());
            const std::string roleName = s.value("role", std::string("TradeHub"));
            StationRole       role = StationRole::TradeHub;
            // Still built, so one typo does not empty a system -- but said by name, since
            // the station it becomes is a different station (#191).
            if (!ParseStationRole(roleName, role))
                TraceLog(LOG_WARNING,
                         "WorldLoader: station '%s' has unknown role '%s' -- built as TradeHub",
                         s.value("name", std::string("?")).c_str(), roleName.c_str());
            entities.push_back(
                std::make_unique<Station>(PosOf(s), (float)s["size"], s["name"], faction, role));
            ApplyArchetype(*entities.back(), s);
            ApplyOrbit(*entities.back(), s);
        }
    }

    if (data.contains("asteroidFields"))
    {
        for (const json& f : data["asteroidFields"])
        {
            entities.push_back(
                std::make_unique<AsteroidField>(PosOf(f), (float)f["size"], f["name"],
                                                ResourceFromString(f["resource"]), (int)f["ore"]));
            ApplyArchetype(*entities.back(), f);
            ApplyOrbit(*entities.back(), f);
            ApplyTrack(*entities.back(), f);
            // A field with a life (#617): when it was born, how long it lasts, and the curve
            // its cap follows -- fixed at birth, so a rule tuned later leaves it alone.
            if (f.value("life", 0.0) > 0.0)
            {
                FieldCurve curve;
                if (f.contains("curve") && f["curve"].is_object())
                {
                    const json& c = f["curve"];
                    curve.bloomEnd = c.value("bloomEnd", curve.bloomEnd);
                    curve.bloomFrom = c.value("bloomFrom", curve.bloomFrom);
                    curve.richEnd = c.value("richEnd", curve.richEnd);
                    curve.thinEnd = c.value("thinEnd", curve.thinEnd);
                    curve.thinTo = c.value("thinTo", curve.thinTo);
                    curve.period = c.value("period", curve.period);
                }
                static_cast<AsteroidField&>(*entities.back())
                    .SetLife(f.value("bornAt", 0.0), f["life"].get<double>(), curve);
            }
        }
    }

    if (data.contains("nebulae"))
    {
        for (const json& n : data["nebulae"])
        {
            entities.push_back(std::make_unique<Nebula>(PosOf(n), (float)n["radius"],
                                                        n.value("name", std::string("Nebula"))));
            ApplyArchetype(*entities.back(), n);
            ApplyOrbit(*entities.back(), n);
        }
    }

    if (data.contains("derelicts"))
    {
        for (const json& d : data["derelicts"])
        {
            entities.push_back(std::make_unique<Derelict>(PosOf(d), (float)d.value("size", 45.0),
                                                          d["name"],
                                                          (double)d.value("reward", 500.0)));
            static_cast<Derelict&>(*entities.back()).SetExpiresAt(d.value("expiresAt", 0.0));
            // What it holds (#346): good id -> amount. A good this build does not have is let
            // go, as a save's wreck cargo is.
            if (d.contains("cargo") && d["cargo"].is_object())
                for (auto c = d["cargo"].begin(); c != d["cargo"].end(); ++c)
                {
                    ResourceType good;
                    if (c.value().is_number_integer() && Goods::Find(c.key(), good))
                        static_cast<Derelict&>(*entities.back())
                            .Contents()
                            .Add(good, c.value().get<int>());
                }
            ApplyArchetype(*entities.back(), d);
            ApplyOrbit(*entities.back(), d);
        }
    }

    if (data.contains("gates"))
    {
        for (const json& g : data["gates"])
        {
            entities.push_back(
                std::make_unique<JumpGate>(Vec2FromJson(g["pos"]), (float)g["size"], g["name"],
                                           g.value("destination", std::string("Unknown"))));
            ApplyArchetype(*entities.back(), g);
        }
    }

    // What players built (#39), last so nothing the data writes moves in the list. Unlike the
    // arrays above, an entry must say what it is: there is no ordinary structure for it to be.
    if (data.contains("structures"))
    {
        for (const json& t : data["structures"])
        {
            const std::string id = t.value("archetype", std::string());
            const Archetype*  a = Archetypes::Find(id);
            // A station's archetype only for an outpost growing into one (#342 S6): its
            // blueprint is an upgrade that builds it.
            const Blueprint* grows = Blueprints::Find(t.value("blueprint", std::string()));
            const bool upgrade = a != nullptr && a->kind == EntityKind::Station &&
                                 grows != nullptr && !grows->onto.empty() && grows->archetype == id;
            if (a == nullptr || (a->kind != EntityKind::Structure && !upgrade))
            {
                TraceLog(LOG_WARNING,
                         "WorldLoader: structure '%s' names '%s', which is not a "
                         "structure archetype -- skipped",
                         t.value("name", std::string("?")).c_str(), id.c_str());
                continue;
            }
            auto st = std::make_unique<Structure>(PosOf(t), (float)t.value("size", 0.0),
                                                  t.value("name", a->name), id);
            st->StartBuilding(t.value("startedAt", 0.0), t.value("completesAt", 0.0));
            st->SetExpiresAt(t.value("expiresAt", 0.0));
            st->SetBlueprint(t.value("blueprint", std::string()));
            // The tiers it grew through (#438), the first first.
            if (t.contains("grewFrom") && t["grewFrom"].is_array())
            {
                std::vector<std::string> from;
                for (const json& id : t["grewFrom"])
                    if (id.is_string())
                        from.push_back(id.get<std::string>());
                st->SetGrewFrom(std::move(from));
            }
            ApplyOrbit(*st, t);
            entities.push_back(std::move(st));
        }
    }

    Orbits::Place(entities, 0.0);  // satellites without a "pos" need one before anything asks
    return entities;
}

std::string WorldLoader::RomanNumeral(int n)
{
    static const std::pair<int, const char*> DIGITS[] = {
        { 1000, "M" }, { 900, "CM" }, { 500, "D" }, { 400, "CD" }, { 100, "C" },
        { 90, "XC" },  { 50, "L" },   { 40, "XL" }, { 10, "X" },   { 9, "IX" },
        { 5, "V" },    { 4, "IV" },   { 1, "I" }
    };
    std::string out;
    for (const auto& d : DIGITS)
        for (; n >= d.first; n -= d.first)
            out += d.second;
    return out;
}

void WorldLoader::NamePlanets(std::vector<std::unique_ptr<Entity>>& entities,
                              const std::string&                    systemName)
{
    std::vector<Planet*> planets;
    for (auto& e : entities)
        if (e->GetKind() == EntityKind::Planet)
            planets.push_back(static_cast<Planet*>(e.get()));
    std::stable_sort(planets.begin(), planets.end(), [](const Planet* a, const Planet* b)
                     { return a->GetOrbitRadius() < b->GetOrbitRadius(); });
    for (size_t i = 0; i < planets.size(); i++)
        planets[i]->SetName(systemName + " " + RomanNumeral((int)i + 1));
}

nlohmann::json WorldLoader::DescribeObject(const Entity& e, std::string& array)
{
    json o = json::object();
    array.clear();
    o["pos"] = { e.GetPosition().x, e.GetPosition().y };
    switch (e.GetKind())
    {
        case EntityKind::Station:
        {
            const Station& s = static_cast<const Station&>(e);
            array = "stations";
            o["name"] = s.GetName();
            o["size"] = s.GetSize();
            o["faction"] = Factions::Id(s.GetFaction());
            o["role"] = StationRoleId(s.GetRole());
            break;
        }
        case EntityKind::Field:
        {
            const AsteroidField& f = static_cast<const AsteroidField&>(e);
            array = "asteroidFields";
            o["name"] = f.GetName();
            o["size"] = f.GetSize();
            o["resource"] = ResourceName(f.GetResource());
            o["ore"] = f.GetOreMax();
            if (f.HasLife())
            {
                o["bornAt"] = f.BornAt();
                o["life"] = f.Life();
                const FieldCurve& c = f.Curve();
                o["curve"] = { { "bloomEnd", c.bloomEnd },
                               { "bloomFrom", c.bloomFrom },
                               { "richEnd", c.richEnd },
                               { "thinEnd", c.thinEnd },
                               { "thinTo", c.thinTo } };
                if (c.period > 0.0)
                    o["curve"]["period"] = c.period;
            }
            break;
        }
        case EntityKind::Nebula:
            array = "nebulae";
            o["name"] = e.GetName();
            o["radius"] = e.GetSize();
            break;
        case EntityKind::Derelict:
        {
            const Derelict& d = static_cast<const Derelict&>(e);
            array = "derelicts";
            o["name"] = d.GetBaseName();  // searched or not is state, not description
            o["size"] = d.GetSize();
            o["reward"] = d.GetReward();
            if (d.GetExpiresAt() > 0.0)  // a structure's wreck decays (#41)
                o["expiresAt"] = d.GetExpiresAt();
            if (d.GetCargoAmount() > 0)  // what it holds (#346); a save's state keeps the rest
            {
                json cargo = json::object();
                for (const auto& kv : d.Contents().All())
                    cargo[Goods::Id(kv.first)] = kv.second;
                o["cargo"] = std::move(cargo);
            }
            break;
        }
        case EntityKind::Structure:
        {
            // Its time line is description, not state: a site is described as one, and a
            // finished structure by what it is. Whose it is goes with the state.
            const Structure& t = static_cast<const Structure&>(e);
            array = "structures";
            o["name"] = t.GetName();
            o["size"] = t.GetSize();
            o["archetype"] = t.GetBuilds();
            if (!t.GetBlueprintId().empty())
                o["blueprint"] = t.GetBlueprintId();
            if (!t.GetGrewFrom().empty())
                o["grewFrom"] = t.GetGrewFrom();
            if (t.IsBuilding())
            {
                o["startedAt"] = t.GetStartedAt();
                o["completesAt"] = t.GetCompletesAt();
            }
            if (t.GetExpiresAt() > 0.0)
                o["expiresAt"] = t.GetExpiresAt();
            if (t.GetOrbit().has_value())  // a faction's orbital outpost (#318)
                o["orbits"] = OrbitJson(*t.GetOrbit());
            return o;
        }
        case EntityKind::Star:
        case EntityKind::Planet:
        case EntityKind::Gate:
        case EntityKind::Npc:
        case EntityKind::PlayerShip:
        case EntityKind::Unknown: return json();
    }
    if (e.GetArchetype() != nullptr)
        o["archetype"] = e.GetArchetype()->id;
    if (e.GetOrbit().has_value())
        o["orbits"] = OrbitJson(*e.GetOrbit());
    if (e.GetTrack().has_value())
        o["track"] = TrackJson(*e.GetTrack());
    return o;
}
