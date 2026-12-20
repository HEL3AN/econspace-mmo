#include "sim/EventKinds.h"

#include "core/Archetype.h"
#include "core/JsonKeys.h"

#include <nlohmann/json.hpp>

#include <cstdint>
#include <algorithm>
#include <cstdio>
#include <fstream>
#include <sstream>

namespace FieldEvents
{
namespace
{
constexpr double HOUR_SECONDS = 3600.0;

std::vector<Kind> g_kinds;
std::string       g_error;
std::string       g_hash;

// FNV-1a over the file's bytes, as hex: a world's note of the events it was made with.
std::string HashOf(const std::string& text)
{
    uint64_t h = 1469598103934665603ull;
    for (unsigned char c : text)
        h = (h ^ c) * 1099511628211ull;
    char buf[24];
    snprintf(buf, sizeof(buf), "%016llx", (unsigned long long)h);
    return buf;
}

bool Number(const nlohmann::json& j, const char* key, double& out, const std::string& where,
            std::string& why)
{
    if (!j.contains(key))
        return true;
    if (!j[key].is_number() || j[key].get<double>() < 0.0)
    {
        why = where + ": '" + key + "' is not a number of zero or more";
        return false;
    }
    out = j[key].get<double>();
    return true;
}

// [lo, hi], two numbers of zero or more with lo not above hi.
bool Range(const nlohmann::json& j, const char* key, double& lo, double& hi,
           const std::string& where, std::string& why)
{
    if (!j.contains(key))
        return true;
    const nlohmann::json& r = j[key];
    if (!r.is_array() || r.size() != 2 || !r[0].is_number() || !r[1].is_number() ||
        r[0].get<double>() < 0.0 || r[0].get<double>() > r[1].get<double>())
    {
        why = where + ": '" + key + "' is [low, high], two numbers of zero or more";
        return false;
    }
    lo = r[0].get<double>();
    hi = r[1].get<double>();
    return true;
}

bool ReadKind(const nlohmann::json& j, size_t index, Kind& k, std::string& why)
{
    const std::string where = "events.json: kind " + std::to_string(index);
    if (!j.is_object())
    {
        why = where + ": not an object";
        return false;
    }
    std::string bad;
    if (!OnlyKnownKeys(j,
                       { "id", "name", "weight", "needs", "ores", "share", "moves", "hours", "size",
                         "orbit", "omen", "track", "curve", "field", "title", "archetypes",
                         "line" },
                       bad))
    {
        why = where + ": " + bad;
        return false;
    }
    k.id = j.value("id", std::string());
    if (k.id.empty())
    {
        why = where + ": no id";
        return false;
    }
    const std::string at = "events.json: '" + k.id + "'";
    k.name = j.value("name", k.id);
    k.needs = j.value("needs", std::string());
    if (k.needs != "planet" && k.needs != "belt" && k.needs != "star" && k.needs != "ice")
    {
        why = at + ": needs is planet, belt, star or ice";
        return false;
    }
    k.field = j.value("field", k.name);
    k.title = j.value("title", std::string());
    k.line = j.value("line", std::string());
    if (!Number(j, "weight", k.weight, at, why) || !Number(j, "moves", k.moves, at, why) ||
        !Range(j, "share", k.shareLo, k.shareHi, at, why) ||
        !Range(j, "hours", k.hoursLo, k.hoursHi, at, why) ||
        !Range(j, "size", k.sizeLo, k.sizeHi, at, why))
        return false;
    if (k.hoursLo <= 0.0 || k.shareHi > 1.0 || k.moves > 1.0)
    {
        why = at + ": hours must be above zero, share and moves are shares of 0 to 1";
        return false;
    }
    if (j.contains("ores"))
    {
        if (!j["ores"].is_object())
        {
            why = at + ": ores is an object of ore id to weight";
            return false;
        }
        for (auto it = j["ores"].begin(); it != j["ores"].end(); ++it)
        {
            if (!it.value().is_number() || it.value().get<double>() < 0.0)
            {
                why = at + ": ores '" + it.key() + "' is not a weight of zero or more";
                return false;
            }
            k.ores[it.key()] = it.value().get<double>();
        }
    }
    if (k.needs != "belt" && k.ores.empty())
    {
        why = at + ": a kind that spends the bank says what it is made of (ores)";
        return false;
    }
    if (k.needs == "belt" && k.moves <= 0.0)
    {
        why = at + ": a kind that needs a belt says how much of it it moves (moves)";
        return false;
    }
    if (j.contains("orbit"))
    {
        std::string           o;
        const nlohmann::json& orbit = j["orbit"];
        if (!orbit.is_object() || !OnlyKnownKeys(orbit, { "radius", "speed" }, o))
        {
            why = at + ": orbit is { radius, speed }" + (o.empty() ? "" : " (" + o + ")");
            return false;
        }
        if (!Number(orbit, "radius", k.orbitRadius, at, why) ||
            !Number(orbit, "speed", k.orbitSpeed, at, why))
            return false;
    }
    if (j.contains("omen"))
    {
        std::string           o;
        const nlohmann::json& omen = j["omen"];
        if (!omen.is_object() || !OnlyKnownKeys(omen, { "minutes", "distance" }, o))
        {
            why = at + ": omen is { minutes, distance }" + (o.empty() ? "" : " (" + o + ")");
            return false;
        }
        if (!Number(omen, "minutes", k.omenMinutes, at, why) ||
            !Number(omen, "distance", k.omenDistance, at, why))
            return false;
    }
    if (j.contains("track"))
    {
        std::string           o;
        const nlohmann::json& track = j["track"];
        if (!track.is_object() || !OnlyKnownKeys(track, { "perihelion", "reach" }, o))
        {
            why = at + ": track is { perihelion, reach }" + (o.empty() ? "" : " (" + o + ")");
            return false;
        }
        if (!Range(track, "perihelion", k.perihelionLo, k.perihelionHi, at, why) ||
            !Number(track, "reach", k.reach, at, why))
            return false;
        if (k.perihelionHi >= k.reach || k.reach > 1.0)
        {
            why = at + ": a track passes the star nearer than it enters, inside the system";
            return false;
        }
        k.hasTrack = true;
    }
    if (k.omenMinutes > 0.0 &&
        !((k.needs == "planet" && k.omenDistance > 0.0) || (k.needs == "star" && k.hasTrack)))
    {
        why = at + ": an omen falls in towards a planet and says from how far (distance), or is "
                   "a comet's, which has a track";
        return false;
    }
    if (k.needs == "star" && !k.hasTrack)
    {
        why = at + ": a kind that needs a star crosses the system, and says how (track)";
        return false;
    }
    if (j.contains("curve"))
    {
        std::string           o;
        const nlohmann::json& c = j["curve"];
        if (!c.is_object() ||
            !OnlyKnownKeys(
                c, { "bloomEnd", "bloomFrom", "richEnd", "thinEnd", "thinTo", "periodHours" }, o))
        {
            why = at + ": curve is { bloomEnd, bloomFrom, richEnd, thinEnd, thinTo, periodHours }" +
                  (o.empty() ? "" : " (" + o + ")");
            return false;
        }
        double hours = 0.0;
        if (!Number(c, "bloomEnd", k.curve.bloomEnd, at, why) ||
            !Number(c, "bloomFrom", k.curve.bloomFrom, at, why) ||
            !Number(c, "richEnd", k.curve.richEnd, at, why) ||
            !Number(c, "thinEnd", k.curve.thinEnd, at, why) ||
            !Number(c, "thinTo", k.curve.thinTo, at, why) ||
            !Number(c, "periodHours", hours, at, why))
            return false;
        if (k.curve.bloomEnd > k.curve.richEnd || k.curve.richEnd > k.curve.thinEnd ||
            k.curve.thinEnd > 1.0 || k.curve.bloomFrom > 1.0 || k.curve.thinTo > 1.0)
        {
            why = at +
                  ": a curve rises to full by bloomEnd, holds to richEnd and thins to thinEnd, "
                  "all within the life";
            return false;
        }
        k.curve.period = hours * HOUR_SECONDS;
        k.hasCurve = true;
    }
    if (k.needs == "ice" && (k.orbitRadius <= 0.0 || !k.hasCurve || k.curve.period <= 0.0))
    {
        why = at + ": a vent sits on its planet (orbit) and puffs in cycles (curve.periodHours)";
        return false;
    }
    if (!j.contains("archetypes") || !j["archetypes"].is_object() ||
        !OnlyKnownKeys(j["archetypes"], { "public", "signature" }, why))
    {
        why = at + ": archetypes is { public, signature }, each a look for every phase" +
              (why.empty() ? "" : " (" + why + ")");
        return false;
    }
    const nlohmann::json& looks = j["archetypes"];
    for (int quiet = 0; quiet < 2; quiet++)
    {
        const char* which = quiet != 0 ? "signature" : "public";
        if (!looks.contains(which))
        {
            if (quiet != 0)
            {
                k.signatureLooks = k.publicLooks;  // one look for both: a kind may skip the twin
                break;
            }
            why = at + ": archetypes.public is missing";
            return false;
        }
        std::map<std::string, std::string>& out = quiet != 0 ? k.signatureLooks : k.publicLooks;
        if (!looks[which].is_object() ||
            !OnlyKnownKeys(looks[which], { "arriving", "fresh", "mature", "scattered" }, why))
        {
            why = at + ": archetypes." + which + " is { arriving, fresh, mature, scattered }" +
                  (why.empty() ? "" : " (" + why + ")");
            return false;
        }
        for (const char* phase : { "arriving", "fresh", "mature", "scattered" })
        {
            // A vent has one look all through its puffs: the fresh one.
            const bool puffs = k.hasCurve && k.curve.period > 0.0;
            const bool wanted = std::string(phase) == "arriving"
                                    ? k.omenMinutes > 0.0
                                    : (!puffs || std::string(phase) == "fresh");
            if (!looks[which].contains(phase))
            {
                if (!wanted)
                    continue;
                why = at + ": archetypes." + which + "." + phase + " is missing";
                return false;
            }
            const std::string id = looks[which][phase].is_string()
                                       ? looks[which][phase].get<std::string>()
                                       : std::string();
            const Archetype*  a = Archetypes::Find(id);
            if (a == nullptr || a->kind != EntityKind::Field)
            {
                why = at + ": archetype '" + id + "' is not a field archetype";
                return false;
            }
            if (a->phase != phase)
            {
                why = at + ": archetype '" + id + "' is for the phase '" + a->phase + "', not '" +
                      phase + "'";
                return false;
            }
            // Small events are a signature and large ones are seen: the split is the look's.
            if (a->Has(Component::Signature) != (quiet != 0))
            {
                why = at + ": archetype '" + id + "' " +
                      (quiet != 0 ? "has no signature, and a small event's look is hidden"
                                  : "has a signature, and a large event's look is seen");
                return false;
            }
            out[phase] = id;
        }
    }
    return true;
}
}  // namespace

bool Load(const std::string& path)
{
    g_error.clear();
    std::ifstream in(path);
    if (!in.is_open())
    {
        g_error = "cannot open " + path;
        return false;
    }
    std::stringstream text;
    text << in.rdbuf();
    const nlohmann::json j = nlohmann::json::parse(text.str(), nullptr, false);
    std::string          bad;
    if (j.is_discarded() || !j.is_object() || !j.contains("kinds") || !j["kinds"].is_array())
    {
        g_error = path + ": not an events file (no 'kinds' list)";
        return false;
    }
    if (!OnlyKnownKeys(j, { "schema", "kinds" }, bad))
    {
        g_error = path + ": " + bad;
        return false;
    }
    std::vector<Kind> kinds;
    for (size_t i = 0; i < j["kinds"].size(); i++)
    {
        Kind k;
        if (!ReadKind(j["kinds"][i], i, k, g_error))
            return false;
        for (const Kind& other : kinds)
            if (other.id == k.id)
            {
                g_error = path + ": two kinds are called '" + k.id + "'";
                return false;
            }
        kinds.push_back(std::move(k));
    }
    g_kinds = std::move(kinds);
    g_hash = HashOf(text.str());
    return true;
}

const std::string& Error()
{
    return g_error;
}

const std::vector<Kind>& Kinds()
{
    return g_kinds;
}

const Kind* Find(const std::string& id)
{
    for (const Kind& k : g_kinds)
        if (k.id == id)
            return &k;
    return nullptr;
}

std::string TitleOf(const Kind& k, const std::string& system, const std::string& planet,
                    const std::vector<std::string>& taken)
{
    if (k.title.empty())
        return k.field;
    auto fill = [&](const std::string& letter)
    {
        std::string out = k.title;
        for (const auto& kv : { std::pair<std::string, std::string>{ "{system}", system },
                                std::pair<std::string, std::string>{ "{planet}", planet },
                                std::pair<std::string, std::string>{ "{place}", planet },
                                std::pair<std::string, std::string>{ "{letter}", letter } })
            for (size_t at = out.find(kv.first); at != std::string::npos; at = out.find(kv.first))
                out.replace(at, kv.first.size(), kv.second);
        return out;
    };
    if (k.title.find("{letter}") == std::string::npos)
    {
        // No letter in the pattern: a second field of the same cause and place is told apart
        // by one added to the end ("Ulondor II impact debris B").
        const std::string plain = fill(std::string());
        if (std::find(taken.begin(), taken.end(), plain) == taken.end())
            return plain;
        for (int n = 1;; n++)
        {
            const std::string name =
                plain + " " + (char)('A' + n % 26) + (n >= 26 ? std::to_string(n / 26) : "");
            if (std::find(taken.begin(), taken.end(), name) == taken.end())
                return name;
        }
    }
    for (int n = 0;; n++)
    {
        // A, B, ... Z, then AA, AB...
        std::string letter(1, (char)('A' + n % 26));
        if (n >= 26)
            letter = std::string(1, (char)('A' + n / 26 - 1)) + letter;
        const std::string name = fill(letter);
        if (std::find(taken.begin(), taken.end(), name) == taken.end())
            return name;
    }
}

const std::string& LookOf(const Kind& k, bool signature, const std::string& phase)
{
    static const std::string none;
    const auto&              looks = signature ? k.signatureLooks : k.publicLooks;
    const auto               it = looks.find(phase);
    return it == looks.end() ? none : it->second;
}

const Kind* KindOfLook(const std::string& archetype, bool* signature)
{
    for (const Kind& k : g_kinds)
        for (int quiet = 0; quiet < 2; quiet++)
            for (const auto& l : quiet != 0 ? k.signatureLooks : k.publicLooks)
                if (l.second == archetype)
                {
                    if (signature != nullptr)
                        *signature = quiet != 0;
                    return &k;
                }
    return nullptr;
}

std::string Names()
{
    std::string out;
    for (const Kind& k : g_kinds)
        out += " " + k.id;
    return out;
}

const std::string& Hash()
{
    return g_hash;
}

void Set(const std::vector<Kind>& kinds)
{
    g_kinds = kinds;
    g_hash = "test";
}
}  // namespace FieldEvents
