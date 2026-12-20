#include "core/Archetype.h"

#include "render/Modules.h"

#include "core/JsonKeys.h"
#include "entities/Planet.h"
#include "entities/Station.h"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <fstream>
#include <map>
#include <memory>

using json = nlohmann::json;

namespace Archetypes
{
namespace
{
Registry  g_process;  // what a process that never makes another registry reads and writes
Registry* g_current = &g_process;

// Unique across registries, so a cache built from one (the hangar catalog) is rebuilt when
// another is switched in.
unsigned NextGeneration()
{
    static unsigned last = 0;
    return ++last;
}
}  // namespace

Registry& Current()
{
    return *g_current;
}

Scope::Scope(Registry& r) : previous_(g_current)
{
    g_current = &r;
}

Scope::~Scope()
{
    g_current = previous_;
}
}  // namespace Archetypes

namespace
{
using Archetypes::Current;

EntityKind KindFromString(const std::string& s)
{
    if (s == "Star")
        return EntityKind::Star;
    if (s == "Planet")
        return EntityKind::Planet;
    if (s == "Station")
        return EntityKind::Station;
    if (s == "Field")
        return EntityKind::Field;
    if (s == "Gate")
        return EntityKind::Gate;
    if (s == "Nebula")
        return EntityKind::Nebula;
    if (s == "Derelict")
        return EntityKind::Derelict;
    if (s == "Npc")
        return EntityKind::Npc;
    if (s == "PlayerShip")
        return EntityKind::PlayerShip;
    if (s == "Structure")
        return EntityKind::Structure;
    return EntityKind::Unknown;
}

Color ColorFromJson(const json& j, Color fallback)
{
    if (!j.is_array() || j.size() < 3)
        return fallback;
    auto ch = [&](size_t i, unsigned char def) -> unsigned char
    {
        if (i >= j.size() || !j[i].is_number())
            return def;
        int v = j[i].get<int>();
        return (unsigned char)(v < 0 ? 0 : (v > 255 ? 255 : v));
    };
    return Color{ ch(0, fallback.r), ch(1, fallback.g), ch(2, fallback.b), ch(3, 255) };
}

// Reads one archetype. Returns false with `err` set on anything that would leave the
// entry unusable: unlike a snapshot field, a bad archetype is content the author can
// fix, and failing loudly at load beats an invisible object at runtime.
bool ParseArchetype(const json& j, Archetype& a, std::string& err)
{
    if (!j.is_object())
    {
        err = "archetype entry is not an object";
        return false;
    }
    a.id = j.value("id", std::string());
    if (a.id.empty())
    {
        err = "archetype without an id";
        return false;
    }
    // A misspelled field would otherwise be read as absent and take its default, which
    // is the same silent wrong object an unknown component is (#191).
    if (!OnlyKnownKeys(j,
                       { "id", "name", "kind", "glyph", "sprite", "layer", "style", "material",
                         "livery", "shape", "design", "light", "color", "size", "world",
                         "components", "phase", "stage", "facing" },
                       err))
    {
        err = "archetype '" + a.id + "': " + err;
        return false;
    }
    a.name = j.value("name", a.id);
    a.kind = KindFromString(j.value("kind", std::string()));
    if (a.kind == EntityKind::Unknown)
    {
        err = "archetype '" + a.id + "' has an unknown kind";
        return false;
    }
    if (j.contains("phase"))
    {
        const std::string phase = j["phase"].is_string() ? j["phase"].get<std::string>() : "";
        if (a.kind != EntityKind::Field ||
            (phase != "arriving" && phase != "fresh" && phase != "mature" && phase != "scattered"))
        {
            err = "archetype '" + a.id +
                  "': phase is arriving, fresh, mature or scattered, and "
                  "only a field has one";
            return false;
        }
        a.phase = phase;
    }
    if (j.contains("stage") || j.contains("facing"))
    {
        const std::string facing = j.value("facing", std::string());
        if (a.phase.empty() || !j.value("stage", std::string("x")).size() ||
            (!facing.empty() && facing != "planet" && facing != "star"))
        {
            err = "archetype '" + a.id +
                  "': stage is a word and facing is planet or star, and only a field with a "
                  "phase has either";
            return false;
        }
        a.stage = j.value("stage", std::string());
        a.facing = facing;
    }

    a.visual.glyph = j.value("glyph", std::string("?"));
    a.visual.sprite = j.value("sprite", std::string());
    a.visual.layer = j.value("layer", 0);

    const std::string style = j.value("style", std::string("point"));
    if (style == "point")
        a.visual.style = GlyphStyle::Point;
    else if (style == "region")
        a.visual.style = GlyphStyle::Region;
    else if (style == "directional")
        a.visual.style = GlyphStyle::Directional;
    else
    {
        err = "archetype '" + a.id + "': unknown style '" + style + "'";
        return false;
    }
    a.visual.material = j.value("material", std::string());
    a.visual.livery = j.value("livery", std::string());

    // A ship drawn from a design (#279) is the design's shape: written twice, the two would
    // disagree about what the ship is.
    if (j.contains("design"))
    {
        a.design = j["design"].is_string() ? j["design"].get<std::string>() : std::string();
        const Ships::Design* d = Current().ships.FindDesign(a.design);
        if (d == nullptr || j.contains("shape"))
        {
            err =
                "archetype '" + a.id + "': " +
                (d == nullptr ? "design '" + a.design + "' is not in ships.json"
                              : std::string("a ship drawn from a design has no shape of its own"));
            return false;
        }
        json        shape;
        std::string why;
        if (!Ships::ShapeOf(Current().ships, *d, shape, why) ||
            !Render::ParseShape(shape, a.visual.shape, why) ||
            !Ships::Derive(Current().ships, *d, a.ship, why))
        {
            err = "archetype '" + a.id + "': design '" + a.design + "': " + why;
            return false;
        }
    }
    else if (j.contains("shape"))
    {
        std::string why;
        if (!Render::ParseShape(j["shape"], a.visual.shape, why))
        {
            err = "archetype '" + a.id + "': " + why;
            return false;
        }
    }

    if (j.contains("light") && j["light"].is_object())
    {
        if (!OnlyKnownKeys(j["light"], { "radius", "intensity", "self" }, err))
        {
            err = "archetype '" + a.id + "': light: " + err;
            return false;
        }
        if (j["light"].contains("self") && !j["light"]["self"].is_boolean())
        {
            err = "archetype '" + a.id + "': light: self is not a boolean";
            return false;
        }
        a.visual.lightRadius = j["light"].value("radius", 0.0f);
        a.visual.lightIntensity = j["light"].value("intensity", 1.0f);
        a.visual.lightSelf = j["light"].value("self", false);
    }

    if (j.contains("color"))
        a.visual.color = ColorFromJson(j["color"], a.visual.color);
    a.defaultSize = j.value("size", 0.0f);

    if (j.contains("world"))
    {
        const json& w = j["world"];
        if (!w.is_object())
        {
            err = "archetype '" + a.id + "': world is not an object";
            return false;
        }
        if (!OnlyKnownKeys(w, { "category", "subType" }, err))
        {
            err = "archetype '" + a.id + "': world: " + err;
            return false;
        }
        a.worldCategory = w.value("category", std::string());
        a.worldSubType = w.value("subType", std::string());
        if (a.worldCategory.empty())
        {
            err = "archetype '" + a.id + "': world block without a category";
            return false;
        }

        // The editor writes the subtype into a system file and the world loader reads it
        // back. Read back, a role it does not know is a trade hub and a planet type it
        // does not know is rocky -- so every object placed from this archetype would turn
        // into something else, with nothing anywhere to say so (#191).
        const std::string& c = a.worldCategory;
        const std::string& sub = a.worldSubType;
        if (c == "stations")
        {
            StationRole role;
            if (!ParseStationRole(sub, role))
            {
                err = "archetype '" + a.id + "': world.subType '" + sub +
                      "' is not a station role (TradeHub, MiningOutpost, Shipyard, Military)";
                return false;
            }
        }
        else if (c == "planets")
        {
            PlanetType type;
            if (!ParsePlanetType(sub, type))
            {
                err = "archetype '" + a.id + "': world.subType '" + sub +
                      "' is not a planet type (Rocky, Gas, Ice, Lava, Oceanic)";
                return false;
            }
        }
        else if (c == "asteroidFields" || c == "nebulae" || c == "derelicts" || c == "gates")
        {
            if (!sub.empty())
            {
                err = "archetype '" + a.id + "': category '" + c + "' has no subType";
                return false;
            }
        }
        else
        {
            err =
                "archetype '" + a.id + "': world.category '" + c + "' is not one a system file has";
            return false;
        }
    }

    if (!j.contains("components"))
        return true;
    const json& cs = j["components"];
    if (!cs.is_object())
    {
        err = "archetype '" + a.id + "': components is not an object";
        return false;
    }

    for (auto it = cs.begin(); it != cs.end(); ++it)
    {
        Component c = Component::Dockable;
        bool      known = false;
        for (Component candidate : AllComponents())
            if (it.key() == ComponentName(candidate))
            {
                c = candidate;
                known = true;
                break;
            }
        if (!known)
        {
            err = "archetype '" + a.id + "': unknown component '" + it.key() + "'";
            return false;
        }
        a.components.Add(c);

        const json& p = it.value();
        if (!p.is_object())
        {
            err = "archetype '" + a.id + "': component '" + it.key() + "' is not an object";
            return false;
        }

        // Every parameter a component reads, by name. A component with none takes an
        // empty list, so `"market": { "spread": 2 }` is refused rather than ignored.
        std::vector<const char*> params;
        switch (c)
        {
            case Component::Dockable:
            case Component::Salvageable:
            case Component::JumpLink: params = { "range" }; break;
            case Component::Mineable: params = { "extractRate", "range" }; break;
            case Component::Defensive: params = { "range", "damage", "damageType" }; break;
            case Component::Storage: params = { "capacity" }; break;
            case Component::Shipyard: params = { "markup" }; break;
            case Component::Signature: params = { "strength" }; break;
            case Component::Hazard: params = { "radius", "hidesShips" }; break;
            // What building one costs and takes is its blueprint's (data/blueprints.json),
            // not the archetype's: one kind of object may be made more than one way.
            case Component::Buildable:
            case Component::Market: break;
        }
        if (!OnlyKnownKeys(p, params, err))
        {
            err = "archetype '" + a.id + "': component '" + it.key() + "': " + err;
            return false;
        }

        switch (c)
        {
            case Component::Dockable: a.dockRange = p.value("range", a.dockRange); break;
            case Component::Mineable:
                a.extractRate = p.value("extractRate", a.extractRate);
                a.extractRange = p.value("range", a.extractRange);
                break;
            case Component::Salvageable: a.salvageRange = p.value("range", a.salvageRange); break;
            case Component::JumpLink: a.jumpRange = p.value("range", a.jumpRange); break;
            case Component::Defensive:
                a.weaponRange = p.value("range", a.weaponRange);
                a.weaponDamage = p.value("damage", a.weaponDamage);
                // A battery's guns are of a damage type like any ship's (#557); a name the
                // catalogue lacks is a load error, never a quietly untyped gun.
                if (p.contains("damageType"))
                {
                    a.weaponType = p["damageType"].is_string() ? p["damageType"].get<std::string>()
                                                               : std::string();
                    const auto& types = Current().ships.damageTypes;
                    if (std::find(types.begin(), types.end(), a.weaponType) == types.end())
                    {
                        err = "archetype '" + a.id + "': component 'defensive': damageType '" +
                              a.weaponType + "' is not one of ships.json's damageTypes";
                        return false;
                    }
                }
                break;
            // Parsed and checked so that data written now stays valid, but no pass reads
            // it: holding cargo off a ship belongs to the player-mutable world (#44).
            case Component::Storage:
                a.storageCapacity = p.value("capacity", a.storageCapacity);
                break;
            case Component::Hazard:
                a.hazardRadius = p.value("radius", a.hazardRadius);
                a.hazardHidesShips = p.value("hidesShips", a.hazardHidesShips);
                break;
            // A marker: a blueprint may only name an archetype that says it can be built.
            case Component::Buildable: break;
            // Where a refit is sold, and how dear (#279 fitting): a module costs its ore at
            // the system's prices times this. A yard sells work, not ore.
            case Component::Shipyard:
                a.refitMarkup = p.value("markup", a.refitMarkup);
                if (a.refitMarkup < 1.0f)
                {
                    err = "archetype '" + a.id + "': shipyard markup " +
                          std::to_string(a.refitMarkup) +
                          " is below 1, and a yard would buy modules back for more than it "
                          "sold them";
                    return false;
                }
                break;
            // How loud it is to a scanner (#346): a pass resolves this much of it, so a
            // strength of 0.35 takes three. Zero would be a thing nobody could ever find.
            case Component::Signature:
                a.signatureStrength = p.value("strength", a.signatureStrength);
                if (a.signatureStrength <= 0.0f || a.signatureStrength > 1.0f)
                {
                    err = "archetype '" + a.id +
                          "': signature strength must be above 0 and at "
                          "most 1";
                    return false;
                }
                break;
            // No archetype-level parameters. What varies about a market is per system,
            // not per kind of station.
            case Component::Market: break;
        }
    }
    return true;
}
}  // namespace

const char* ComponentName(Component c)
{
    switch (c)
    {
        case Component::Dockable: return "dockable";
        case Component::Mineable: return "mineable";
        case Component::Market: return "market";
        case Component::Defensive: return "defensive";
        case Component::Storage: return "storage";
        case Component::JumpLink: return "jumpLink";
        case Component::Hazard: return "hazard";
        case Component::Salvageable: return "salvageable";
        case Component::Buildable: return "buildable";
        case Component::Shipyard: return "shipyard";
        case Component::Signature: return "signature";
    }
    return "unknown";
}

const std::vector<Component>& AllComponents()
{
    static const std::vector<Component> all = {
        Component::Dockable,  Component::Mineable, Component::Market,   Component::Defensive,
        Component::Storage,   Component::JumpLink, Component::Hazard,   Component::Salvageable,
        Component::Buildable, Component::Shipyard, Component::Signature
    };
    return all;
}

namespace Archetypes
{
const Ships::Catalogue& ShipCatalogue()
{
    return Current().ships;
}

namespace
{
// Draws `d` as `base` wearing d's shape, with d's numbers, and keeps it.
bool AddDrawn(const Ships::Design& d, const Archetype* base, std::string& error);
}  // namespace

bool Load(const std::string& path)
{
    Current().error.clear();
    // Whatever happens below, what was read before may be gone: the ship catalogue is
    // replaced before the archetypes are read.
    Current().generation = NextGeneration();
    Current().added.clear();  // made from the catalogue being replaced

    // The module library first, from beside this file: archetypes name modules, and a
    // part naming one that is not loaded is a load error (#240).
    {
        const size_t      slash = path.find_last_of("/\\");
        const std::string dir =
            slash == std::string::npos ? std::string() : path.substr(0, slash + 1);
        std::string why;
        if (!Render::Modules::Load(dir + "modules.json", why))
        {
            Current().error = why;
            return false;
        }
        // Then the ship designs, which ship archetypes are drawn from. Nothing has to have
        // them; a file that is there and wrong is an error.
        Current().ships = Ships::Catalogue();
        if (std::ifstream(dir + "ships.json").is_open() &&
            !Ships::Load(dir + "ships.json", Current().ships, why))
        {
            Current().error = why;
            return false;
        }
    }

    std::ifstream f(path);
    if (!f.is_open())
    {
        Current().error = "cannot open " + path;
        return false;
    }

    json j;
    try
    {
        f >> j;
    }
    catch (const std::exception& e)
    {
        Current().error = std::string("malformed JSON in ") + path + ": " + e.what();
        return false;
    }

    if (!j.contains("archetypes") || !j["archetypes"].is_array())
    {
        Current().error = path + ": expected an \"archetypes\" array";
        return false;
    }

    std::vector<Archetype> loaded;
    for (const json& entry : j["archetypes"])
    {
        Archetype   a;
        std::string err;
        if (!ParseArchetype(entry, a, err))
        {
            Current().error = path + ": " + err;
            return false;
        }
        // What the object can do decides part of what it wears (#137, #240 phase 5): a kit
        // line with `when` stays only if the archetype has (or, with "!", lacks) that
        // component. A name that is no component is a load error, like any misspelling.
        auto& kitLines = a.visual.shape.kit.entries;
        for (size_t k = 0; k < kitLines.size();)
        {
            const std::string& w = kitLines[k].when;
            if (w.empty())
            {
                k++;
                continue;
            }
            const bool        negate = w[0] == '!';
            const std::string name = negate ? w.substr(1) : w;
            bool              known = false, has = false;
            for (Component c : AllComponents())
                if (name == ComponentName(c))
                {
                    known = true;
                    has = a.Has(c);
                }
            if (!known)
            {
                Current().error = path + ": archetype '" + a.id + "': kit line when \"" + w +
                                  "\" names no component";
                return false;
            }
            if (has == negate)
                kitLines.erase(kitLines.begin() + (long)k);
            else
                k++;
        }
        for (const Archetype& seen : loaded)
            if (seen.id == a.id)
            {
                Current().error = path + ": duplicate archetype id '" + a.id + "'";
                return false;
            }
        loaded.push_back(std::move(a));
    }

    // An NPC is drawn as the design it flies (#279 step 4), so a doctrine naming a design that
    // no ship archetype draws would put an invisible ship in the world.
    for (const Ships::Doctrine& d : Current().ships.doctrines)
        for (const auto& [role, designs] : d.roles)
            for (const std::string& design : designs)
            {
                bool drawn = false;
                for (const Archetype& a : loaded)
                    drawn = drawn || (a.design == design && a.kind == EntityKind::Npc);
                if (!drawn)
                {
                    Current().error = path + ": doctrine '" + d.faction + "' flies '" + design +
                                      "' as " + role + ", and no Npc archetype draws that design";
                    return false;
                }
            }
    // So is a player's (#279 step 5): a hull in the hangar that nothing draws would be flown
    // as nothing.
    for (const Ships::HangarEntry& h : Current().ships.hangar)
    {
        bool drawn = false;
        for (const Archetype& a : loaded)
            drawn = drawn || (a.design == h.design && a.kind == EntityKind::Npc);
        if (!drawn)
        {
            Current().error = path + ": the hangar sells '" + h.design +
                              "', and no Npc archetype draws that design";
            return false;
        }
    }

    // Swapped in only once the whole file parsed: a half-applied registry would be
    // worse than the previous one.
    Current().archetypes = std::move(loaded);

    // Every variant of a stock design (#464) is drawn as its stock design's archetype wearing
    // its own shape, on every side of the wire alike: an NPC flying one needs no design
    // message, and a variant nothing can draw is a load error like a doctrine's.
    for (const Ships::Variant& v : Current().ships.variants)
    {
        const Archetype* base = nullptr;
        for (const Archetype& a : Current().archetypes)
            if (base == nullptr && a.kind == EntityKind::Npc && a.design == v.base)
                base = &a;
        std::string why;
        if (base == nullptr)
            why = "no Npc archetype draws its stock design '" + v.base + "'";
        if (base == nullptr || !AddDrawn(v.design, base, why))
        {
            Current().error = path + ": variant '" + v.design.id + "': " + why;
            Current().added.clear();
            return false;
        }
    }
    return true;
}

const Archetype* ForDesign(const std::string& design)
{
    if (design.empty())
        return nullptr;
    for (const Archetype& a : Current().archetypes)
        if (a.design == design && a.kind == EntityKind::Npc)
            return &a;
    auto it = Current().added.find(design);
    return it == Current().added.end() ? nullptr : &it->second->look;
}

bool AddDesign(const Ships::Design& d, std::string& error)
{
    if (Current().added.count(d.id) != 0 || Current().ships.FindDesign(d.id) != nullptr)
        return true;
    // The stock archetype of the same frame says what such a ship is -- its glyph, layer,
    // material -- and this design says what it looks like and what it can do.
    const Archetype* base = nullptr;
    for (const Archetype& a : Current().archetypes)
        if (a.kind == EntityKind::Npc && !a.design.empty())
            if (const Ships::Design* sd = Current().ships.FindDesign(a.design))
                if (sd->frame == d.frame && base == nullptr)
                    base = &a;
    return AddDrawn(d, base, error);
}

namespace
{
bool AddDrawn(const Ships::Design& d, const Archetype* base, std::string& error)
{
    if (base == nullptr)
    {
        error = "design '" + d.id + "': no ship of frame '" + d.frame + "' is drawn";
        return false;
    }
    auto        added = std::make_unique<AddedDesign>();
    std::string why;
    json        shape;
    added->design = d;
    added->look = *base;
    added->look.id = base->id + "@" + d.id;
    added->look.design = d.id;
    added->look.visual.shape = Render::Shape();
    if (!Ships::Validate(Current().ships, d, why) ||
        !Ships::ShapeOf(Current().ships, d, shape, why) ||
        !Render::ParseShape(shape, added->look.visual.shape, why) ||
        !Ships::Derive(Current().ships, d, added->look.ship, why))
    {
        error = why;
        return false;
    }
    Current().added[d.id] = std::move(added);
    return true;
}
}  // namespace

const Ships::Design* FindDesign(const std::string& id)
{
    if (const Ships::Design* d = Current().ships.FindDesign(id))
        return d;
    auto it = Current().added.find(id);
    return it == Current().added.end() ? nullptr : &it->second->design;
}

unsigned Generation()
{
    return Current().generation;
}

const Archetype* Find(const std::string& id)
{
    for (const Archetype& a : Current().archetypes)
        if (a.id == id)
            return &a;
    // A look drawn for a derived design is `<base id>@<design id>` (AddDrawn): it resolves
    // like any archetype, or an entity given its id would have none.
    const size_t at = id.find('@');
    if (at != std::string::npos)
    {
        auto it = Current().added.find(id.substr(at + 1));
        if (it != Current().added.end() && it->second->look.id == id)
            return &it->second->look;
    }
    return nullptr;
}

Archetype* Mutable(const std::string& id)
{
    for (Archetype& a : Current().archetypes)
        if (a.id == id)
            return &a;
    return nullptr;
}

std::vector<const Archetype*> With(Component c)
{
    std::vector<const Archetype*> out;
    for (const Archetype& a : Current().archetypes)
        if (a.Has(c))
            out.push_back(&a);
    return out;
}

std::vector<const Archetype*> OfKind(EntityKind kind)
{
    std::vector<const Archetype*> out;
    for (const Archetype& a : Current().archetypes)
        if (a.kind == kind)
            out.push_back(&a);
    return out;
}

const std::vector<Archetype>& All()
{
    return Current().archetypes;
}

const std::string& Error()
{
    return Current().error;
}
}  // namespace Archetypes
