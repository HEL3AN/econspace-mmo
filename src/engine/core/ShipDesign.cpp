#include "core/ShipDesign.h"

#include "core/Faction.h"
#include "core/Fitting.h"
#include "core/JsonKeys.h"
#include "render/Modules.h"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <fstream>

using json = nlohmann::json;

namespace
{
const char* const POSITIONS[] = { "bow", "mid", "stern" };

// The socket kinds a section may expose, in the kit's own words (world_format.md, "A ship's
// socket kinds"). A ship's end is always one or the other: a `bow` at the bow, a `stern` at
// the stern -- so there is exactly one stern, and it is where the drives are. A socket a
// design cannot name is a misspelling, not a new kind.
const char* const SOCKETS[] = { "top", "edge", "bow", "stern", "front", "side", "spine", "bottom" };

// What goes here is mirrored, so it comes in pairs: one wing is a fish, not a ship.
bool Paired(const std::string& socket)
{
    return socket == "side" || socket == "edge";
}

template <size_t N> bool OneOf(const std::string& s, const char* const (&list)[N])
{
    for (const char* x : list)
        if (s == x)
            return true;
    return false;
}

// A non-negative number, or an error naming the field.
bool ReadNumber(const json& j, const char* key, float& out, std::string& err)
{
    if (!j.contains(key))
        return true;
    if (!j[key].is_number() || j[key].get<double>() < 0.0)
    {
        err = std::string("'") + key + "' is not a non-negative number";
        return false;
    }
    out = j[key].get<float>();
    return true;
}

bool ReadString(const json& j, const char* key, std::string& out, std::string& err)
{
    if (!j.contains(key) || !j[key].is_string() || j[key].get<std::string>().empty())
    {
        err = std::string("'") + key + "' is missing or not a name";
        return false;
    }
    out = j[key].get<std::string>();
    return true;
}

// Mass is required and more than zero: a part that weighs nothing makes a ship whose
// acceleration is whatever its drives say over nothing.
bool ReadMass(const json& j, float& out, std::string& err)
{
    if (!j.contains("mass"))
    {
        err = "'mass' is missing: every part weighs something";
        return false;
    }
    if (!ReadNumber(j, "mass", out, err))
        return false;
    if (out <= 0.0f)
    {
        err = "'mass' must be more than zero";
        return false;
    }
    return true;
}

bool ReadProvides(const json& j, Ships::Provides& p, std::string& err)
{
    if (!j.contains("provides"))
        return true;
    const json& pj = j["provides"];
    if (!pj.is_object())
    {
        err = "'provides' is not an object";
        return false;
    }
    // Only what a stat is derived from. Hull and damage arrived with the NPCs that read them
    // (#279 step 4); shields and sensors come with the stat that reads them -- accepted
    // before that, they would be numbers nothing uses.
    if (!OnlyKnownKeys(pj,
                       { "thrust", "rcs", "cargo", "ore", "mining", "hull", "armour", "damage",
                         "scan", "locks", "lockRange", "energy", "recharge", "shield",
                         "shieldRegen" },
                       err) ||
        !ReadNumber(pj, "thrust", p.thrust, err) || !ReadNumber(pj, "rcs", p.rcs, err) ||
        !ReadNumber(pj, "cargo", p.cargo, err) || !ReadNumber(pj, "ore", p.ore, err) ||
        !ReadNumber(pj, "mining", p.mining, err) || !ReadNumber(pj, "hull", p.hull, err) ||
        !ReadNumber(pj, "armour", p.armour, err) || !ReadNumber(pj, "damage", p.damage, err) ||
        !ReadNumber(pj, "scan", p.scan, err) || !ReadNumber(pj, "locks", p.locks, err) ||
        !ReadNumber(pj, "lockRange", p.lockRange, err) ||
        !ReadNumber(pj, "energy", p.energy, err) || !ReadNumber(pj, "recharge", p.recharge, err) ||
        !ReadNumber(pj, "shield", p.shield, err) ||
        !ReadNumber(pj, "shieldRegen", p.shieldRegen, err))
    {
        err = "provides: " + err;
        return false;
    }
    return true;
}

// The same shape as a blueprint's cost (#39): resource name -> positive whole amount, and at
// least one of them -- every part is made of something.
bool ReadCost(const json& j, Ships::Cost& cost, std::string& err)
{
    if (!j.contains("cost") || !j["cost"].is_object() || j["cost"].empty())
    {
        err = "'cost' is missing: a part is an object of resource amounts";
        return false;
    }
    for (auto it = j["cost"].begin(); it != j["cost"].end(); ++it)
    {
        ResourceType r;
        if (!Goods::Find(it.key(), r))
        {
            err = "cost: '" + it.key() + "' is not a resource";
            return false;
        }
        if (!it.value().is_number_integer() || it.value().get<int>() <= 0)
        {
            err = "cost: '" + it.key() + "' is not a positive whole amount";
            return false;
        }
        cost.emplace_back(r, it.value().get<int>());
    }
    return true;
}

// A gun's aim (#619 slice 2): all four numbers, each above zero -- a gun that leaves one out
// would be one nobody chose.
bool ReadGunSpec(const json& j, Ships::GunSpec& g, std::string& err)
{
    if (!j.is_object() ||
        !OnlyKnownKeys(j, { "optimal", "falloff", "tracking", "signatureRes" }, err))
    {
        if (err.empty())
            err = "not an object";
        err = "gun: " + err;
        return false;
    }
    for (const char* key : { "optimal", "falloff", "tracking", "signatureRes" })
        if (!j.contains(key))
        {
            err = std::string("gun: '") + key + "' is missing";
            return false;
        }
    if (!ReadNumber(j, "optimal", g.optimal, err) || !ReadNumber(j, "falloff", g.falloff, err) ||
        !ReadNumber(j, "tracking", g.tracking, err) ||
        !ReadNumber(j, "signatureRes", g.signatureRes, err))
    {
        err = "gun: " + err;
        return false;
    }
    if (g.optimal <= 0.0f || g.falloff <= 0.0f || g.tracking <= 0.0f || g.signatureRes <= 0.0f)
    {
        err = "gun: every number must be more than zero";
        return false;
    }
    return true;
}

}  // namespace

namespace Ships
{
const char* KindName(ModuleKind k)
{
    switch (k)
    {
        case ModuleKind::Weapon: return "weapon";
        case ModuleKind::Repair: return "repair";
        case ModuleKind::Hardener: return "hardener";
        case ModuleKind::Sensor: return "sensor";
        case ModuleKind::Utility: return "utility";
    }
    return "utility";
}

bool KindFromName(const std::string& s, ModuleKind& out)
{
    for (ModuleKind k : { ModuleKind::Weapon, ModuleKind::Repair, ModuleKind::Hardener,
                          ModuleKind::Sensor, ModuleKind::Utility })
        if (s == KindName(k))
        {
            out = k;
            return true;
        }
    return false;
}
}  // namespace Ships

namespace
{
bool ParseModule(const json& j, Ships::ModulePart& m, std::string& err)
{
    if (!j.is_object() || !OnlyKnownKeys(j,
                                         { "id", "mass", "provides", "cost", "look", "gun", "kind",
                                           "cycle", "energy", "ammo" },
                                         err))
    {
        if (err.empty())
            err = "not an object";
        return false;
    }
    if (!ReadString(j, "id", m.id, err) || !ReadMass(j, m.mass, err) ||
        !ReadProvides(j, m.provides, err) || !ReadCost(j, m.cost, err))
        return false;
    if (j.contains("gun"))
    {
        if (m.provides.damage <= 0.0f)
        {
            err = "'gun' on a module that provides no damage";
            return false;
        }
        if (!ReadGunSpec(j["gun"], m.gun, err))
            return false;
        m.hasGun = true;
    }
    // Whether it is a slot on the module bar, and of what kind (#619 slice 3): a weapon by its
    // damage, a mining laser by its mining, any other by saying `kind`. A weapon cycles at the
    // one rate of every ship's guns (PLAYER_FIRE_INTERVAL), so it says no cycle of its own.
    if (j.contains("kind"))
    {
        std::string name;
        if (!ReadString(j, "kind", name, err))
            return false;
        if (!Ships::KindFromName(name, m.kind))
        {
            err = "module '" + m.id + "': kind '" + name +
                  "' is not weapon, repair, hardener, sensor or utility";
            return false;
        }
        m.active = true;
    }
    else if (m.provides.damage > 0.0f)
    {
        m.kind = Ships::ModuleKind::Weapon;
        m.active = true;
    }
    else if (m.provides.mining > 0.0f)
    {
        m.kind = Ships::ModuleKind::Utility;
        m.active = true;
    }
    for (const char* key : { "cycle", "energy" })
        if (j.contains(key))
        {
            float v = 0.0f;
            if (!ReadNumber(j, key, v, err))
                return false;
            if (v < 0.0f || !m.active)
            {
                err = std::string("module '") + m.id + "': '" + key +
                      (m.active ? "' is below zero" : "' on a passive part");
                return false;
            }
            (std::string(key) == "cycle" ? m.cycle : m.energy) = v;
        }
    // A weapon that fires from the hold (#619 slice 4): { "good": "Ammunition", "rounds": 20 } --
    // one unit of the good is that many shots. The good must exist, so a typo is a load error.
    if (j.contains("ammo"))
    {
        const json& aj = j["ammo"];
        if (!m.active || m.kind != Ships::ModuleKind::Weapon)
        {
            err = "module '" + m.id + "': 'ammo' on a part that is not a weapon";
            return false;
        }
        ResourceType good;
        if (!aj.is_object() || !OnlyKnownKeys(aj, { "good", "rounds" }, err) ||
            !ReadString(aj, "good", m.ammo, err) || !aj.contains("rounds") ||
            !aj["rounds"].is_number_integer() || aj["rounds"].get<int>() <= 0 ||
            !Goods::Find(m.ammo, good))
        {
            err = "module '" + m.id +
                  "': 'ammo' is { \"good\": a good, \"rounds\": shots one unit of it is, above 0 }";
            return false;
        }
        m.rounds = aj["rounds"].get<int>();
    }
    if (m.active && m.kind != Ships::ModuleKind::Weapon && m.kind != Ships::ModuleKind::Utility &&
        m.cycle <= 0.0f)
    {
        err = "module '" + m.id + "': a " + Ships::KindName(m.kind) + " needs a 'cycle'";
        return false;
    }
    if (m.kind == Ships::ModuleKind::Weapon && m.active && m.cycle > 0.0f)
    {
        err = "module '" + m.id + "': a weapon cycles as every gun does and takes no 'cycle'";
        return false;
    }
    if (j.contains("look"))
    {
        if (!j["look"].is_object())
        {
            err = "'look' is not an object of socket kind -> { mount, turn, scale, z }";
            return false;
        }
        for (auto it = j["look"].begin(); it != j["look"].end(); ++it)
        {
            if (!OneOf(it.key(), SOCKETS))
            {
                err = "look: '" + it.key() + "' is not a socket kind";
                return false;
            }
            if (!it.value().is_object() ||
                !OnlyKnownKeys(it.value(), { "mount", "turn", "scale", "z" }, err))
            {
                err = "look: " + it.key() + ": " + (err.empty() ? "not an object" : err);
                return false;
            }
            m.look.emplace_back(it.key(), it.value());
        }
    }
    return true;
}

// A ship section's drawing (#279 step 3). Its hull is read here, without the module library:
// it may not name a module, so nothing about the class rule waits for the renderer.
bool ParseSectionShape(const json& j, Ships::Section& s, std::string& err)
{
    if (!j.is_object() || !OnlyKnownKeys(j, { "sections", "kit", "parts" }, err) ||
        !j.contains("sections") || !j["sections"].is_array() || j["sections"].empty())
    {
        err = "shape: " +
              (err.empty() ? std::string("{ \"sections\": [...], \"kit\", \"parts\" }") : err);
        return false;
    }
    if (j.contains("kit") && !j["kit"].is_array())
    {
        err = "shape: 'kit' is a list of kit lines; the frame says how a ship is mirrored";
        return false;
    }
    if (j.contains("parts") && !j["parts"].is_array())
    {
        err = "shape: 'parts' is a list of parts";
        return false;
    }
    Render::Shape hull;
    std::string   why;
    if (!Render::ParseShape(json{ { "sections", j["sections"] }, { "parts", json::array() } }, hull,
                            why))
    {
        err = "shape: " + why;
        return false;
    }
    // A ship is mirrored about the way it flies, and a ship's hull is the same for every ship
    // of its design: what the seed varies goes on it, as trim.
    auto symmetric = [&](const json& pj, const char* what) -> bool
    {
        for (const json& e : pj)
        {
            if (!e.is_object())
                continue;  // ParseShape has said so where it reads them
            if (e.contains("repeat"))
            {
                err = std::string("shape: a ") + what +
                      " repeats; a ship is mirrored, never repeated -- `repeat: 2` puts the " +
                      "second wing in front of the nose";
                return false;
            }
            if (e.value("mirror", false))
                continue;
            const json at = e.value("at", json::array({ 0.0, 0.0 }));
            const bool onAxis =
                at.is_array() && at.size() == 2 && at[1].is_number() && at[1].get<double>() == 0.0;
            // Along the axis, or for a form that is its own mirror both ways (a bar, a
            // capsule, a lattice, anything round), across it too.
            const std::string form = e.value("form", std::string("disc"));
            const bool        both = form == "bar" || form == "capsule" || form == "lattice" ||
                                     form == "disc" || form == "ring";
            const json        angle = e.value("angle", json(0.0));
            const bool square = angle.is_number() && std::fmod(std::fabs(angle.get<double>()),
                                                               both ? 90.0 : 180.0) == 0.0;
            if (!onAxis || !square)
            {
                err = std::string("shape: a ") + what +
                      " is off the axis or turned across it without `mirror`; a ship is " +
                      "bilateral";
                return false;
            }
        }
        return true;
    };
    if (!symmetric(j["sections"], "hull part") ||
        (j.contains("parts") && !symmetric(j["parts"], "part")))
        return false;
    for (const Render::Part& p : hull.parts)
        if (!p.module.empty() || !p.vary.empty() || !p.palette.empty() || p.chance < 1.0f)
        {
            err = "shape: a hull part is fixed -- no module, range, palette or chance; what "
                  "the seed varies is trim, on the hull";
            return false;
        }
    s.shape = j;
    s.hull = hull.parts;
    const Rectangle box = Render::MeasuredBounds(hull);
    s.aft = box.x;
    s.fore = box.x + box.width;
    return true;
}

bool ParseSection(const json& j, Ships::Section& s, std::string& err)
{
    if (!j.is_object() ||
        !OnlyKnownKeys(j, { "id", "position", "mass", "provides", "cost", "sockets", "shape" },
                       err))
    {
        if (err.empty())
            err = "not an object";
        return false;
    }
    if (!ReadString(j, "id", s.id, err) || !ReadString(j, "position", s.position, err))
        return false;
    if (!OneOf(s.position, POSITIONS))
    {
        err = "position '" + s.position + "' is not bow, mid or stern";
        return false;
    }
    if (!ReadMass(j, s.mass, err) || !ReadProvides(j, s.provides, err) || !ReadCost(j, s.cost, err))
        return false;
    if (j.contains("sockets"))
    {
        if (!j["sockets"].is_object())
        {
            err = "'sockets' is not an object of socket kind -> capacity";
            return false;
        }
        for (auto it = j["sockets"].begin(); it != j["sockets"].end(); ++it)
        {
            if (!OneOf(it.key(), SOCKETS))
            {
                err = "sockets: '" + it.key() + "' is not a socket kind";
                return false;
            }
            if (!it.value().is_number_integer() || it.value().get<int>() <= 0)
            {
                err = "sockets: '" + it.key() + "' is not a positive whole capacity";
                return false;
            }
            // One bow and one stern: an end facing forward is only a bow's, and one facing
            // aft only a stern's. A mid section's ends are where it meets its neighbours.
            if ((it.key() == "bow" || it.key() == "stern") && it.key() != s.position)
            {
                err = "sockets: a " + s.position + " section has no '" + it.key() + "'";
                return false;
            }
            s.sockets.emplace_back(it.key(), it.value().get<int>());
        }
    }
    if (!j.contains("shape"))
    {
        err = "'shape' is missing: a section is drawn as something";
        return false;
    }
    return ParseSectionShape(j["shape"], s, err);
}

bool ParseFrame(const json& j, Ships::Frame& f, std::string& err)
{
    if (!j.is_object() ||
        !OnlyKnownKeys(
            j, { "id", "class", "mass", "provides", "cost", "mids", "minAspect", "bowHeavy" }, err))
    {
        if (err.empty())
            err = "not an object";
        return false;
    }
    if (!ReadString(j, "id", f.id, err) || !ReadString(j, "class", f.hullClass, err) ||
        !ReadMass(j, f.mass, err) || !ReadProvides(j, f.provides, err) || !ReadCost(j, f.cost, err))
        return false;
    const json& m = j.contains("mids") ? j["mids"] : json();
    if (!m.is_array() || m.size() != 2 || !m[0].is_number_integer() || !m[1].is_number_integer() ||
        m[0].get<int>() < 1 || m[1].get<int>() < m[0].get<int>())
    {
        err = "'mids' is not [least, most] with 1 <= least <= most";
        return false;
    }
    f.minMids = m[0].get<int>();
    f.maxMids = m[1].get<int>();
    if (!j.contains("minAspect") || !j["minAspect"].is_number() ||
        j["minAspect"].get<double>() <= 0.0)
    {
        err = "'minAspect' is missing: a class says how long it is for its width";
        return false;
    }
    f.minAspect = j["minAspect"].get<float>();
    if (j.contains("bowHeavy") && !j["bowHeavy"].is_boolean())
    {
        err = "'bowHeavy' is true or false";
        return false;
    }
    f.bowHeavy = j.value("bowHeavy", false);
    return true;
}

bool ParseDesign(const json& j, Ships::Design& d, std::string& err)
{
    if (!j.is_object() ||
        !OnlyKnownKeys(j, { "id", "name", "frame", "bow", "mid", "stern", "fit" }, err))
    {
        if (err.empty())
            err = "not an object";
        return false;
    }
    if (!ReadString(j, "id", d.id, err) || !ReadString(j, "frame", d.frame, err) ||
        !ReadString(j, "bow", d.bow, err) || !ReadString(j, "stern", d.stern, err))
        return false;
    d.name = j.contains("name") && j["name"].is_string() ? j["name"].get<std::string>() : d.id;
    if (!j.contains("mid") || !j["mid"].is_array())
    {
        err = "'mid' is not a list of sections";
        return false;
    }
    for (const json& m : j["mid"])
    {
        if (!m.is_string())
        {
            err = "'mid' holds something that is not a section name";
            return false;
        }
        d.mids.push_back(m.get<std::string>());
    }
    if (!j.contains("fit") || !j["fit"].is_array())
    {
        err = "'fit' is not a list";
        return false;
    }
    for (const json& l : j["fit"])
    {
        Ships::FitLine line;
        if (!l.is_object() || !OnlyKnownKeys(l, { "module", "in", "on", "count", "scale" }, err))
        {
            err = "fit: " + (err.empty() ? std::string("a line is not an object") : err);
            return false;
        }
        if (!ReadString(l, "module", line.module, err) || !ReadString(l, "in", line.in, err) ||
            !ReadString(l, "on", line.on, err))
        {
            err = "fit: " + err;
            return false;
        }
        // Pinned: a count that carries function is a whole number in the design, never a
        // range for the seed to pick from.
        if (!l.contains("count") || !l["count"].is_number_integer() || l["count"].get<int>() < 1)
        {
            err = "fit: '" + line.module + "': 'count' is not a whole number of at least 1";
            return false;
        }
        line.count = l["count"].get<int>();
        if (!ReadNumber(l, "scale", line.scale, err))
        {
            err = "fit: '" + line.module + "': " + err;
            return false;
        }
        d.fit.push_back(line);
    }
    return true;
}

void Add(Ships::Provides& sum, const Ships::Provides& p, float times = 1.0f)
{
    sum.thrust += p.thrust * times;
    sum.rcs += p.rcs * times;
    sum.cargo += p.cargo * times;
    sum.ore += p.ore * times;
    sum.mining += p.mining * times;
    sum.scan += p.scan * times;
    sum.hull += p.hull * times;
    sum.armour += p.armour * times;
    sum.damage += p.damage * times;
    sum.locks += p.locks * times;
    sum.lockRange += p.lockRange * times;
    sum.energy += p.energy * times;
    sum.recharge += p.recharge * times;
    sum.shield += p.shield * times;
    sum.shieldRegen += p.shieldRegen * times;
}

void Add(std::vector<int>& sum, const Ships::Cost& c, int times = 1)
{
    for (const auto& [r, n] : c)
        if ((size_t)r.Index() < sum.size())
            sum[(size_t)r.Index()] += n * times;
}

template <class T> const T* FindIn(const std::vector<T>& v, const std::string& id)
{
    for (const T& x : v)
        if (x.id == id)
            return &x;
    return nullptr;
}

template <class T> bool Unique(const std::vector<T>& v, const char* what, std::string& err)
{
    for (size_t i = 0; i < v.size(); ++i)
        for (size_t k = i + 1; k < v.size(); ++k)
            if (v[i].id == v[k].id)
            {
                err = std::string(what) + " '" + v[i].id + "' is defined twice";
                return false;
            }
    return true;
}
}  // namespace

namespace Ships
{
const ModulePart* Catalogue::FindModule(const std::string& id) const
{
    return FindIn(modules, id);
}
const Section* Catalogue::FindSection(const std::string& id) const
{
    return FindIn(sections, id);
}
const Frame* Catalogue::FindFrame(const std::string& id) const
{
    return FindIn(frames, id);
}
const Design* Catalogue::FindDesign(const std::string& id) const
{
    if (const Design* d = FindIn(designs, id))
        return d;
    const Variant* v = FindVariant(id);
    return v != nullptr ? &v->design : nullptr;
}
const Family* Catalogue::FindFamily(const std::string& id) const
{
    return FindIn(families, id);
}
const Line* Catalogue::FindLine(const std::string& id) const
{
    return FindIn(lines, id);
}
const Variant* Catalogue::FindVariant(const std::string& id) const
{
    // A variant's id always has the separator; a stock design's or a player's never does.
    if (id.find('~') == std::string::npos)
        return nullptr;
    for (const Variant& v : variants)
        if (v.design.id == id)
            return &v;
    return nullptr;
}

namespace
{
const Family* ModuleFamily(const Catalogue& c, const std::string& module)
{
    for (const Family& f : c.families)
        for (const std::string& m : f.modules)
            if (m == module)
                return &f;
    return nullptr;
}
}  // namespace

const Family* Catalogue::FamilyOfModule(const std::string& module) const
{
    return ModuleFamily(*this, module);
}

const Family* Catalogue::FamilyOf(const Design& d) const
{
    for (const FitLine& l : d.fit)
        if (const Family* f = ModuleFamily(*this, l.module))
            return f;
    return nullptr;
}

std::string Catalogue::VariantOf(const std::string& base, const std::string& family,
                                 const std::string& line) const
{
    const Design* d = FindIn(designs, base);
    const Family* own = d != nullptr ? FamilyOf(*d) : nullptr;
    if (family.empty() && !line.empty())
    {
        // Change just the hull. A warship keeps its guns, a bare pirate keeps none fitted.
        const std::string id = base + "~" + (own ? own->id : "") + "~" + line;
        return FindVariant(id) != nullptr ? id : std::string();
    }
    if (own == nullptr || FindFamily(family) == nullptr ||
        (!line.empty() && FindLine(line) == nullptr))
        return std::string();
    if (own->id == family && line.empty())
        return base;
    return base + "~" + family + (line.empty() ? std::string() : "~" + line);
}

static bool FitHull(const Catalogue& c, Design& v, const Line* line, std::string& error);

bool MakeVariant(const Catalogue& c, const Design& base, const Family& family, const Line* line,
                 Design& out, std::string& error)
{
    const Family* own = c.FamilyOf(base);
    if (own == nullptr || family.modules.empty())
    {
        error = "design '" + base.id + "' carries no family's guns";
        return false;
    }
    Design v = base;
    v.id = base.id + "~" + family.id + (line != nullptr ? "~" + line->id : std::string());
    v.name = base.name + " (" + family.name + (line != nullptr ? ", " + line->name : "") + ")";
    // Every gun of any family becomes the family's, as many as there were, at the size the
    // module's own look gives it: a scale was chosen for the gun the design had.
    if (own != &family)
        for (FitLine& l : v.fit)
            if (ModuleFamily(c, l.module) != nullptr)
            {
                l.module = family.modules.front();
                l.scale = 0.0f;
            }
    if (!FitHull(c, v, line, error))
        return false;
    out = std::move(v);
    return true;
}

static bool FitHull(const Catalogue& c, Design& v, const Line* line, std::string& error)
{
    // The hull, position by position: the first of the line's sections that keeps the ship a
    // ship. Every mid is the same section, so a line that has one turns them all.
    if (line != nullptr)
    {
        std::string why;
        for (const std::string& s : line->bow)
        {
            Design trial = v;
            trial.bow = s;
            if (Validate(c, trial, why))
            {
                v = trial;
                break;
            }
        }
        for (const std::string& s : line->mid)
        {
            Design trial = v;
            for (std::string& m : trial.mids)
                m = s;
            if (Validate(c, trial, why))
            {
                v = trial;
                break;
            }
        }
        for (const std::string& s : line->stern)
        {
            Design trial = v;
            trial.stern = s;
            if (Validate(c, trial, why))
            {
                v = trial;
                break;
            }
        }
    }
    if (!Validate(c, v, error))
    {
        error = "variant " + error;
        return false;
    }
    return true;
}

bool ArmedRole(const std::string& role)
{
    return role == "patrol" || role == "pirate" || role == "warship" || role == "guard";
}

const std::vector<std::string>* Catalogue::DesignsFor(const std::string& faction,
                                                      const std::string& role) const
{
    for (const char* who : { faction.c_str(), "default" })
        for (const Doctrine& d : doctrines)
            if (d.faction == who)
                for (const auto& [r, list] : d.roles)
                    if (r == role)
                        return &list;
    return nullptr;
}

std::string Catalogue::Pick(const std::string& faction, const std::string& role, unsigned key) const
{
    const std::vector<std::string>* list = DesignsFor(faction, role);
    if (list == nullptr || list->empty())
        return std::string();
    return (*list)[key % list->size()];
}

bool Validate(const Catalogue& c, const Design& d, std::string& error)
{
    const std::string where = "design '" + d.id + "': ";
    const Frame*      frame = c.FindFrame(d.frame);
    if (frame == nullptr)
    {
        error = where + "frame '" + d.frame + "' does not exist";
        return false;
    }
    if ((int)d.mids.size() < frame->minMids || (int)d.mids.size() > frame->maxMids)
    {
        error = where + "frame '" + frame->id + "' takes " + std::to_string(frame->minMids) +
                " to " + std::to_string(frame->maxMids) + " mid sections, not " +
                std::to_string(d.mids.size());
        return false;
    }

    // Each position's sections, checked to stand where they are put.
    std::vector<std::pair<std::string, const Section*>> placed;
    auto place = [&](const std::string& id, const char* position) -> bool
    {
        const Section* s = c.FindSection(id);
        if (s == nullptr)
        {
            error = where + "section '" + id + "' does not exist";
            return false;
        }
        if (s->position != position)
        {
            error = where + "section '" + id + "' is a " + s->position + " section, not a " +
                    position + " one";
            return false;
        }
        placed.emplace_back(position, s);
        return true;
    };
    if (!place(d.bow, "bow"))
        return false;
    for (const std::string& m : d.mids)
        if (!place(m, "mid"))
            return false;
    if (!place(d.stern, "stern"))
        return false;

    // Every module placed, within what the sockets at its position hold. Lines that share a
    // position and a socket share its capacity.
    struct Use
    {
        std::string in, on;
        int         used = 0;
    };
    std::vector<Use> uses;
    for (const FitLine& line : d.fit)
    {
        const ModulePart* m = c.FindModule(line.module);
        if (m == nullptr)
        {
            error = where + "module '" + line.module + "' has no part entry";
            return false;
        }
        if (!OneOf(line.in, POSITIONS))
        {
            error = where + "'" + line.module + "' is in '" + line.in +
                    "', which is not bow, mid or stern";
            return false;
        }
        if (m->provides.thrust > 0.0f && line.in != "stern")
        {
            error = where + "'" + line.module + "' is a drive and drives sit in the stern";
            return false;
        }
        // A module goes only where it has a look for: a socket it would be drawn on as
        // nothing is a socket it does not fit (#279 fitting).
        bool drawn = false;
        for (const auto& [kind, look] : m->look)
            drawn = drawn || kind == line.on;
        if (!drawn)
        {
            error = where + "'" + line.module + "' does not go on a '" + line.on + "' socket";
            return false;
        }
        if (Paired(line.on) && line.count % 2 != 0)
        {
            error = where + "'" + line.module + "' on '" + line.on + "' is mirrored and comes " +
                    "in pairs, not " + std::to_string(line.count);
            return false;
        }
        Use* use = nullptr;
        for (Use& u : uses)
            if (u.in == line.in && u.on == line.on)
                use = &u;
        if (use == nullptr)
        {
            uses.push_back({ line.in, line.on, 0 });
            use = &uses.back();
        }
        use->used += line.count;

        int capacity = 0;
        for (const auto& [position, s] : placed)
            if (position == line.in)
                for (const auto& [kind, n] : s->sockets)
                    if (kind == line.on)
                        capacity += n;
        if (use->used > capacity)
        {
            error = where + "the " + line.in + " has " + std::to_string(capacity) + " '" + line.on +
                    "' sockets and the fit puts " + std::to_string(use->used) + " modules there";
            return false;
        }
    }

    // The class rule, on the hull as it is laid out.
    const Silhouette look = Measure(c, d);
    if (look.length < frame->minAspect * look.width)
    {
        char buf[160];
        std::snprintf(buf, sizeof buf,
                      "a %s is at least %.2f times as long as it is wide, and "
                      "this hull is %.2f",
                      frame->hullClass.c_str(), (double)frame->minAspect,
                      (double)(look.length / look.width));
        error = where + buf;
        return false;
    }
    if (look.massAt > 0.0f && !frame->bowHeavy)
    {
        error = where + "its hull carries its mass forward of the middle, and only a class " +
                "that works in front of itself does (`bowHeavy`); a " + frame->hullClass +
                " is heaviest at its drives";
        return false;
    }
    return true;
}

namespace
{
// A design's sections in the order a ship is written, bow first, each with the position it
// stands at and how far along x its own frame is moved: laid end to end, stern to bow, and
// the whole centred on the middle of its length.
struct Laid
{
    const Section* section;
    std::string    position;
    float          dx;
};

std::vector<Laid> LayOut(const Catalogue& c, const Design& d)
{
    std::vector<Laid> out;
    out.push_back({ c.FindSection(d.bow), "bow", 0.0f });
    for (const std::string& m : d.mids)
        out.push_back({ c.FindSection(m), "mid", 0.0f });
    out.push_back({ c.FindSection(d.stern), "stern", 0.0f });
    float cursor = 0.0f;
    for (size_t k = out.size(); k-- > 0;)
    {
        out[k].dx = cursor - out[k].section->aft;
        cursor = out[k].dx + out[k].section->fore;
    }
    for (Laid& l : out)
        l.dx -= 0.5f * cursor;
    return out;
}

// A part's JSON moved `dx` along the ship.
json Moved(json part, float dx)
{
    json at = part.value("at", json::array({ 0.0, 0.0 }));
    if (at[0].is_array())  // a range moves as a whole
        for (json& x : at[0])
            x = x.get<double>() + (double)dx;
    else
        at[0] = at[0].get<double>() + (double)dx;
    part["at"] = at;
    return part;
}
}  // namespace

Silhouette Measure(const Catalogue& c, const Design& d)
{
    Silhouette    out;
    Render::Shape hull;
    for (const Laid& l : LayOut(c, d))
        for (Render::Part p : l.section->hull)
        {
            p.at.x += l.dx;
            hull.parts.push_back(p);
        }
    const Rectangle box = Render::MeasuredBounds(hull);
    out.length = box.width;
    out.width = box.height;

    // Where the area is: a fixed grid over the box, each point counted once whatever covers
    // it. Every mirrored part is its two copies.
    std::vector<Render::Part> copies;
    for (const Render::Part& p : hull.parts)
    {
        Render::Part a = p;
        a.mirror = false;
        copies.push_back(a);
        if (p.mirror)
        {
            a.at.y = -a.at.y;
            a.angle = -a.angle;
            copies.push_back(a);
        }
    }
    const int n = 160;
    double    sum = 0.0;
    int       count = 0;
    for (int i = 0; i < n; i++)
        for (int k = 0; k < n; k++)
        {
            const Vector2 at = { box.x + box.width * ((float)i + 0.5f) / (float)n,
                                 box.y + box.height * ((float)k + 0.5f) / (float)n };
            for (const Render::Part& p : copies)
                if (Render::Covers(p, at))
                {
                    sum += at.x;
                    count++;
                    break;
                }
        }
    const float middle = box.x + 0.5f * box.width;
    out.massAt = count > 0 && box.width > 0.0f
                     ? ((float)(sum / (double)count) - middle) / (0.5f * box.width)
                     : 0.0f;
    return out;
}

bool ShapeOf(const Catalogue& c, const Design& d, json& out, std::string& error)
{
    if (!Validate(c, d, error))
        return false;
    json sections = json::array(), parts = json::array(), function = json::array(),
         trim = json::array();
    std::vector<std::pair<std::string, int>> indexAt;  // position -> a hull part's index
    for (const Laid& l : LayOut(c, d))
    {
        const json& shape = l.section->shape;
        const int   first = (int)sections.size();
        json        own = json::array();
        for (const json& p : shape["sections"])
        {
            own.push_back((int)sections.size());
            indexAt.emplace_back(l.position, (int)sections.size());
            sections.push_back(Moved(p, l.dx));
        }
        if (shape.contains("parts"))
            for (const json& p : shape["parts"])
                parts.push_back(Moved(p, l.dx));
        if (shape.contains("kit"))
            for (json line : shape["kit"])
            {
                // A section's trim stays on the section: `in` counts its own hull parts.
                if (!line.is_object())
                {
                    error = "section '" + l.section->id + "': a kit line is not an object";
                    return false;
                }
                if (line.contains("fit"))
                {
                    error = "section '" + l.section->id + "': its kit is trim; what carries " +
                            "function is in a design's fit";
                    return false;
                }
                json in = json::array();
                if (!line.contains("in"))
                    in = own;
                else
                {
                    const json want =
                        line["in"].is_array() ? line["in"] : json::array({ line["in"] });
                    for (const json& k : want)
                    {
                        if (!k.is_number_integer() || k.get<int>() < 0 ||
                            k.get<int>() >= (int)own.size())
                        {
                            error = "section '" + l.section->id + "': a kit line's 'in' is " +
                                    "not one of its hull parts";
                            return false;
                        }
                        in.push_back(first + k.get<int>());
                    }
                }
                line["in"] = in;
                trim.push_back(line);
            }
    }
    for (const FitLine& f : d.fit)
    {
        json line = { { "of", f.module }, { "on", f.on }, { "count", f.count }, { "fit", true } };
        for (const auto& [kind, look] : c.FindModule(f.module)->look)
            if (kind == f.on)
                for (auto it = look.begin(); it != look.end(); ++it)
                    line[it.key()] = it.value();
        if (f.scale > 0.0f)
            line["scale"] = f.scale;
        json in = json::array();
        for (const auto& [position, index] : indexAt)
            if (position == f.in)
                in.push_back(index);
        line["in"] = in;
        function.push_back(line);
    }
    for (const json& t : trim)
        function.push_back(t);
    out = {
        { "sections", sections },
        { "kit",
          { { "symmetry", "bilateral" }, { "plain", c.rules.plain }, { "modules", function } } },
        { "parts", parts }
    };
    return true;
}

float EnergyDraw(const std::vector<ModuleSpec>& modules)
{
    float draw = 0.0f;
    for (const ModuleSpec& m : modules)
        if (m.kind == ModuleKind::Weapon && m.gun >= 0 && m.energy > 0.0f && m.cycle > 0.0f)
            draw += m.energy / m.cycle;
    return draw;
}

float SustainedVolley(const std::vector<Gun>& guns, const std::vector<ModuleSpec>& modules,
                      float recharge)
{
    float             unmetered = 0.0f, costly = 0.0f;
    std::vector<bool> paid(guns.size(), false);
    for (const ModuleSpec& m : modules)
        if (m.kind == ModuleKind::Weapon && m.gun >= 0 && (size_t)m.gun < guns.size() &&
            m.energy > 0.0f)
            paid[(size_t)m.gun] = true;
    for (size_t i = 0; i < guns.size(); ++i)
        (paid[i] ? costly : unmetered) += guns[i].damage;
    const float draw = EnergyDraw(modules);
    const float keep = draw <= recharge || draw <= 0.0f ? 1.0f : std::max(0.0f, recharge / draw);
    return unmetered + costly * keep;
}

bool Derive(const Catalogue& c, const Design& d, Stats& out, std::string& error)
{
    if (!Validate(c, d, error))
        return false;

    float            mass = 0.0f;
    Provides         sum;
    std::vector<int> cost((size_t)Goods::Count(), 0);
    int              parts = 0;

    const Frame* frame = c.FindFrame(d.frame);
    mass += frame->mass;
    Add(sum, frame->provides);
    Add(cost, frame->cost);
    ++parts;

    std::vector<std::string> sections = { d.bow };
    sections.insert(sections.end(), d.mids.begin(), d.mids.end());
    sections.push_back(d.stern);
    for (const std::string& id : sections)
    {
        const Section* s = c.FindSection(id);
        mass += s->mass;
        Add(sum, s->provides);
        Add(cost, s->cost);
        ++parts;
    }
    for (const FitLine& line : d.fit)
    {
        const ModulePart* m = c.FindModule(line.module);
        mass += m->mass * (float)line.count;
        Add(sum, m->provides, (float)line.count);
        Add(cost, m->cost, line.count);
        parts += line.count;
    }

    const Rules& r = c.rules;
    out = Stats();
    out.mass = mass;
    out.acceleration = sum.thrust / mass;
    out.maxSpeed = r.speedBase + r.speedPerAccel * out.acceleration;
    out.rcsAccel = sum.rcs / mass;
    out.turnSpeed = out.rcsAccel / r.rcsPerTurn;
    out.oreCapacity = (int)(sum.ore + 0.5f);
    out.cargoCapacity = (int)(sum.cargo + 0.5f) + out.oreCapacity;
    out.miningRate = sum.mining;
    out.scan = sum.scan;
    out.hull = sum.hull;
    out.armour = sum.armour;
    out.damage = sum.damage;
    out.cruise = out.maxSpeed * r.cruise;
    out.combatHull = out.hull + out.armour + r.baseHull;
    out.volley = out.damage + r.baseGun;
    out.locks = std::max(1, (int)(sum.locks + 0.5f));
    out.lockRange = r.lockRange + sum.lockRange;
    out.scanRes = r.scanRes;
    out.energy = r.energy + sum.energy;
    out.recharge = r.recharge + sum.recharge;
    out.shield = r.shield + sum.shield;
    out.shieldRegen = r.shieldRegen + sum.shieldRegen;
    out.shieldDelay = r.shieldDelay;
    // Its guns: the base gun every ship has, then each fitted one with its own aim (or the base
    // gun's, for a module that says none). Their damage adds up to the volley.
    out.guns.clear();
    {
        Gun base;
        base.damage = r.baseGun;
        base.spec = r.gun;
        out.guns.push_back(base);
    }
    out.modules.clear();
    {
        ModuleSpec base;
        base.id = "base.gun";
        base.kind = ModuleKind::Weapon;
        base.cycle = PLAYER_FIRE_INTERVAL;
        base.gun = 0;
        out.modules.push_back(base);
    }
    for (const FitLine& line : d.fit)
    {
        const ModulePart* m = c.FindModule(line.module);
        if (m == nullptr || !m->active)
            continue;
        // One slot, and one gun, for each module fitted: the bar and the groups address them.
        for (int n = 0; n < line.count; ++n)
        {
            ModuleSpec spec;
            spec.id = m->id;
            spec.kind = m->kind;
            spec.cycle = m->kind == ModuleKind::Weapon ? PLAYER_FIRE_INTERVAL : m->cycle;
            spec.energy = m->energy;
            spec.ammo = m->ammo;
            spec.rounds = m->rounds;
            spec.mines = m->provides.mining > 0.0f;
            if (m->kind == ModuleKind::Weapon && m->provides.damage > 0.0f)
            {
                Gun g;
                g.damage = m->provides.damage;
                g.spec = m->hasGun ? m->gun : r.gun;
                if (const Family* fam = c.FamilyOfModule(line.module); fam != nullptr)
                    g.mix = fam->damage;
                spec.gun = (int)out.guns.size();
                out.guns.push_back(g);
            }
            out.modules.push_back(spec);
        }
    }
    // What the volley is made of: each gun's damage in its family's types, the rest -- the
    // base gun -- untyped. And the shift of the hull line this design is a variant of.
    for (const FitLine& line : d.fit)
    {
        const ModulePart* m = c.FindModule(line.module);
        const Family*     fam = c.FamilyOfModule(line.module);
        if (m == nullptr || fam == nullptr || out.volley <= 0.0f)
            continue;
        for (int t = 0; t < MAX_DAMAGE_TYPES; ++t)
            out.mix[(size_t)t] +=
                m->provides.damage * (float)line.count * fam->damage[(size_t)t] / out.volley;
    }
    if (const Variant* v = c.FindVariant(d.id); v != nullptr && !v->line.empty())
        if (const Line* l = c.FindLine(v->line); l != nullptr)
            out.resist = l->resist;
    for (ResourceType t : AllResourceTypes())
        if (cost[(size_t)t.Index()] > 0)
            out.cost.emplace_back(t, cost[(size_t)t.Index()]);
    out.sustained = SustainedVolley(out.guns, out.modules, out.recharge);
    out.parts = parts;
    out.buildSeconds = r.buildSecondsPerMass * mass + r.buildSecondsPerPart * (float)parts;
    return true;
}

// Only a gang's base-gun design needs hull variants without a weapon family (#677).
// Several doctrines can name the same design.
static bool AddBareVariants(Catalogue& c, const Design& d, std::string& error)
{
    for (const Line& line : c.lines)
    {
        const std::string id = d.id + "~~" + line.id;
        if (c.FindVariant(id) != nullptr)
            continue;
        Variant v;
        v.base = d.id;
        v.line = line.id;
        v.design = d;
        v.design.id = id;
        v.design.name += " (" + line.name + ")";
        if (!FitHull(c, v.design, &line, error))
            return false;
        c.variants.push_back(std::move(v));
    }
    return true;
}

// What each faction flies (#279 step 4): { faction id or "default": { role: [design, ...] } }.
// The default names a design for every role, so an NPC never goes without one; an armed role
// is flown only by designs that carry guns.
bool ReadDoctrines(const json& j, Catalogue& c, std::string& error)
{
    if (!j.contains("doctrines") || !j["doctrines"].is_object())
    {
        error = "'doctrines' is missing: an object of faction -> { role: [designs] }";
        return false;
    }
    for (auto f = j["doctrines"].begin(); f != j["doctrines"].end(); ++f)
    {
        const std::string where = "doctrine '" + f.key() + "': ";
        FactionId         known;
        if (f.key() != "default" && !Factions::Find(f.key(), known))
        {
            error = where + "no such faction";
            return false;
        }
        if (!f.value().is_object())
        {
            error = where + "not an object of role -> [designs]";
            return false;
        }
        Doctrine d;
        d.faction = f.key();
        for (auto r = f.value().begin(); r != f.value().end(); ++r)
        {
            if (!OneOf(r.key(), NPC_ROLES))
            {
                error = where + "'" + r.key() + "' is not an NPC role";
                return false;
            }
            if (!r.value().is_array() || r.value().empty())
            {
                error = where + r.key() + ": not a list of designs";
                return false;
            }
            std::vector<std::string> designs, armedFrames, bare;
            for (const json& id : r.value())
            {
                const Design* design =
                    id.is_string() ? c.FindDesign(id.get<std::string>()) : nullptr;
                if (design == nullptr)
                {
                    error = where + r.key() + ": " +
                            (id.is_string() ? id.get<std::string>() : "?") + " is not a design";
                    return false;
                }
                Stats       st;
                std::string why;
                if (ArmedRole(r.key()))
                {
                    if (!Derive(c, *design, st, why) || st.volley <= 0.0f ||
                        (st.damage <= 0.0f && r.key() != "pirate"))
                    {
                        error = where + r.key() + ": '" + design->id + "' carries no guns";
                        return false;
                    }
                    if (st.damage > 0.0f)
                        armedFrames.push_back(design->frame);
                    else
                        bare.push_back(design->id);
                }
                designs.push_back(design->id);
            }
            // A poor gang can fly its own hull with just the base gun (#677). This doesn't
            // make a freighter a combat design: the same doctrine must also arm that frame.
            for (const std::string& id : bare)
            {
                const Design&      hull = *c.FindDesign(id);
                const std::string& frame = hull.frame;
                if (std::find(armedFrames.begin(), armedFrames.end(), frame) == armedFrames.end())
                {
                    error =
                        where + r.key() + ": no design with fitted guns on frame '" + frame + "'";
                    return false;
                }
                if (c.FindVariant(id) == nullptr && !AddBareVariants(c, hull, error))
                    return false;
            }
            d.roles.emplace_back(r.key(), std::move(designs));
        }
        c.doctrines.push_back(std::move(d));
    }
    for (const char* role : NPC_ROLES)
    {
        const std::vector<std::string>* list = nullptr;
        for (const Doctrine& d : c.doctrines)
            if (d.faction == "default")
                for (const auto& [r, designs] : d.roles)
                    if (r == role)
                        list = &designs;
        if (list == nullptr)
        {
            error = std::string("doctrine 'default': names no design for '") + role + "'";
            return false;
        }
    }
    return true;
}

// The goods a family or a line is made of: a list of good names, each one the registry has.
bool ReadGoods(const json& j, std::vector<ResourceType>& out, std::string& err)
{
    if (!j.contains("goods") || !j["goods"].is_array() || j["goods"].empty())
    {
        err = "'goods' is missing: a list of the goods it is made of";
        return false;
    }
    for (const json& g : j["goods"])
    {
        ResourceType r;
        if (!g.is_string() || !Goods::Find(g.get<std::string>(), r))
        {
            err = "goods: '" + (g.is_string() ? g.get<std::string>() : std::string("?")) +
                  "' is not a good";
            return false;
        }
        out.push_back(r);
    }
    return true;
}

bool ReadNames(const json& j, const char* key, std::vector<std::string>& out, std::string& err)
{
    if (!j.contains(key))
        return true;
    if (!j[key].is_array())
    {
        err = std::string("'") + key + "' is not a list of names";
        return false;
    }
    for (const json& n : j[key])
    {
        if (!n.is_string() || n.get<std::string>().empty())
        {
            err = std::string("'") + key + "' holds something that is not a name";
            return false;
        }
        out.push_back(n.get<std::string>());
    }
    return true;
}

// { "energy": 1.25, ... } onto `out` by the catalogue's damage type order; a type left out
// stays `fallback`. A name that is not a damage type, or a value below zero, is an error.
bool ReadTypeValues(const json& j, const Catalogue& c, TypeValues& out, float fallback,
                    std::string& err)
{
    if (!j.is_object())
    {
        err = "not an object of damage type -> number";
        return false;
    }
    out.fill(fallback);
    for (auto it = j.begin(); it != j.end(); ++it)
    {
        const auto at = std::find(c.damageTypes.begin(), c.damageTypes.end(), it.key());
        if (at == c.damageTypes.end() || !it.value().is_number() || it.value().get<float>() < 0.0f)
        {
            err = "'" + it.key() + "' is not a damage type with a number of zero or more";
            return false;
        }
        out[(size_t)(at - c.damageTypes.begin())] = it.value().get<float>();
    }
    return true;
}

// { "armour": { "kinetic": 0.9 } } onto a table of ones: layer name -> type -> multiplier.
bool ReadLayerTable(const json& j, const Catalogue& c, LayerTable& out, std::string& err)
{
    static const char* const NAMES[LayerCount] = { "shield", "armour", "hull" };
    if (!j.is_object())
    {
        err = "not an object of layer -> damage type -> number";
        return false;
    }
    out = NeutralTable();
    for (auto it = j.begin(); it != j.end(); ++it)
    {
        int layer = -1;
        for (int i = 0; i < LayerCount; ++i)
            if (it.key() == NAMES[i])
                layer = i;
        if (layer < 0)
        {
            err = "'" + it.key() + "' is not a layer (shield, armour, hull)";
            return false;
        }
        if (!ReadTypeValues(it.value(), c, out[(size_t)layer], 1.0f, err))
            return false;
    }
    return true;
}

// "damageTypes": ["energy", "kinetic"] and "layers": { "shield": { "energy": 1.25, ... }, ... }
// (#464, slice 8). Neither: no damage types, every multiplier 1.
bool ReadDamageTypes(const json& j, Catalogue& c, std::string& error)
{
    if (j.contains("damageTypes"))
    {
        std::vector<std::string> types;
        std::string              err;
        if (!ReadNames(j, "damageTypes", types, err) || types.empty() ||
            (int)types.size() > MAX_DAMAGE_TYPES)
        {
            error = "'damageTypes': " + (err.empty() ? std::string("one to four names") : err);
            return false;
        }
        c.damageTypes = std::move(types);
    }
    if (j.contains("layers"))
    {
        std::string err;
        if (c.damageTypes.empty() || !ReadLayerTable(j["layers"], c, c.layers, err))
        {
            error = "'layers': " + (err.empty() ? std::string("needs 'damageTypes'") : err);
            return false;
        }
    }
    return true;
}

// Every weapon does at least `minEffect` to every layer of every ship (#464, slice 8): an
// entry that could fall below it -- a family against a layer, with any line's shift -- is a
// load error, not a clamp nobody sees.
bool CheckEffects(const Catalogue& c, std::string& error)
{
    if (c.damageTypes.empty())
        return true;
    std::vector<const Line*> lines = { nullptr };
    for (const Line& l : c.lines)
        lines.push_back(&l);
    for (const Family& f : c.families)
        for (const Line* l : lines)
            for (int layer = 0; layer < LayerCount; ++layer)
            {
                const float e =
                    Effect(c, f.damage, l != nullptr ? l->resist : NeutralTable(), layer);
                if (e < c.minEffect - 1e-5f)
                {
                    error = "family '" + f.id + "' does " + std::to_string(e) + " to the " +
                            (layer == LayerShield   ? "shield"
                             : layer == LayerArmour ? "armour"
                                                    : "hull") +
                            (l != nullptr ? " of line '" + l->id + "'" : std::string()) +
                            ", below minEffect " + std::to_string(c.minEffect);
                    return false;
                }
            }
    return true;
}

// Weapon families (#464): { id: { "name", "modules": [...], "goods": [...] } }. A module is
// in at most one family and is a gun: a family of things that do not shoot would refit a
// patrol into a trader in a uniform.
bool ReadFamilies(const json& j, Catalogue& c, std::string& error)
{
    if (!j.contains("families"))
        return true;
    if (!j["families"].is_object())
    {
        error = "'families' is not an object of id -> family";
        return false;
    }
    for (auto it = j["families"].begin(); it != j["families"].end(); ++it)
    {
        Family      f;
        std::string err;
        f.id = it.key();
        const json& e = it.value();
        if (!e.is_object() || !OnlyKnownKeys(e, { "name", "modules", "goods", "damage" }, err) ||
            !ReadString(e, "name", f.name, err) || !ReadNames(e, "modules", f.modules, err) ||
            !ReadGoods(e, f.goods, err))
        {
            error = "family '" + f.id + "': " + (err.empty() ? "not an object" : err);
            return false;
        }
        if (e.contains("damage"))
        {
            // Shares over damage types, summing to 1: a gun is made of something.
            float sum = 0.0f;
            if (!ReadTypeValues(e["damage"], c, f.damage, 0.0f, err))
            {
                error = "family '" + f.id + "': damage: " + err;
                return false;
            }
            for (float v : f.damage)
                sum += v;
            if (std::fabs(sum - 1.0f) > 1e-3f)
            {
                error = "family '" + f.id + "': damage shares must sum to 1";
                return false;
            }
        }
        else if (!c.damageTypes.empty())
        {
            error = "family '" + f.id + "': 'damage' is missing (the catalogue has damage types)";
            return false;
        }
        if (f.id.find('~') != std::string::npos || f.modules.empty())
        {
            error = "family '" + f.id + "': needs modules, and an id without '~'";
            return false;
        }
        for (const std::string& m : f.modules)
        {
            const ModulePart* part = c.FindModule(m);
            if (part == nullptr || part->provides.damage <= 0.0f)
            {
                error = "family '" + f.id + "': '" + m + "' is not a gun";
                return false;
            }
            for (const Family& other : c.families)
                for (const std::string& om : other.modules)
                    if (om == m)
                    {
                        error =
                            "family '" + f.id + "': '" + m + "' is already in '" + other.id + "'";
                        return false;
                    }
        }
        c.families.push_back(std::move(f));
    }
    return true;
}

// Hull lines (#464): { id: { "name", "bow", "mid", "stern": [sections, best first],
// "goods" } }. Each section must stand at the position it is listed under.
bool ReadLines(const json& j, Catalogue& c, std::string& error)
{
    if (!j.contains("lines"))
        return true;
    if (!j["lines"].is_object())
    {
        error = "'lines' is not an object of id -> line";
        return false;
    }
    for (auto it = j["lines"].begin(); it != j["lines"].end(); ++it)
    {
        Line        l;
        std::string err;
        l.id = it.key();
        const json& e = it.value();
        if (!e.is_object() ||
            !OnlyKnownKeys(e, { "name", "bow", "mid", "stern", "goods", "resist" }, err) ||
            !ReadString(e, "name", l.name, err) || !ReadNames(e, "bow", l.bow, err) ||
            !ReadNames(e, "mid", l.mid, err) || !ReadNames(e, "stern", l.stern, err) ||
            !ReadGoods(e, l.goods, err))
        {
            error = "line '" + l.id + "': " + (err.empty() ? "not an object" : err);
            return false;
        }
        if (l.id.find('~') != std::string::npos)
        {
            error = "line '" + l.id + "': an id has no '~'";
            return false;
        }
        if (e.contains("resist") && !ReadLayerTable(e["resist"], c, l.resist, err))
        {
            error = "line '" + l.id + "': resist: " + err;
            return false;
        }
        const std::vector<std::string>* const lists[] = { &l.bow, &l.mid, &l.stern };
        for (size_t at = 0; at < 3; ++at)
            for (const std::string& s : *lists[at])
            {
                const char*    position = POSITIONS[at];
                const Section* sec = c.FindSection(s);
                if (sec == nullptr || sec->position != position)
                {
                    error = "line '" + l.id + "': '" + s + "' is not a " + position + " section";
                    return false;
                }
            }
        c.lines.push_back(std::move(l));
    }
    return true;
}

// Every variant of every armed stock design: each family, on its own hull and on each line.
bool MakeVariants(Catalogue& c, std::string& error)
{
    for (const Design& d : c.designs)
    {
        const Family* own = c.FamilyOf(d);
        if (own == nullptr)
            continue;
        for (const Family& f : c.families)
            for (size_t l = 0; l <= c.lines.size(); ++l)
            {
                const Line* line = l == 0 ? nullptr : &c.lines[l - 1];
                if (&f == own && line == nullptr)
                    continue;  // the stock design itself
                Variant v;
                if (!MakeVariant(c, d, f, line, v.design, error))
                    return false;
                v.base = d.id;
                v.family = f.id;
                v.line = line != nullptr ? line->id : std::string();
                c.variants.push_back(std::move(v));
            }
    }
    return true;
}

// What players fly (#279 step 5): [{ "design", "price" }], the starter first. An account owns
// hulls by their place here, so a list that is empty, names a design twice or one that is not
// a design is an error -- it would hand a pilot a ship that is not one, or two that are.
bool ReadHangar(const json& j, Catalogue& c, std::string& error)
{
    if (!j.contains("hangar") || !j["hangar"].is_array() || j["hangar"].empty())
    {
        error = "'hangar' is missing: a list of { design, price }, the starter first";
        return false;
    }
    for (const json& e : j["hangar"])
    {
        HangarEntry h;
        std::string err;
        if (!e.is_object() || !OnlyKnownKeys(e, { "design", "price" }, err) ||
            !ReadString(e, "design", h.design, err))
        {
            error = "hangar: " + (err.empty() ? std::string("an entry is not an object") : err);
            return false;
        }
        const std::string where = "hangar '" + h.design + "': ";
        if (!e.contains("price"))
        {
            error = where + "'price' is missing";
            return false;
        }
        if (!ReadNumber(e, "price", h.price, err))
        {
            error = where + err;
            return false;
        }
        if (c.FindDesign(h.design) == nullptr)
        {
            error = where + "is not a design";
            return false;
        }
        for (const HangarEntry& other : c.hangar)
            if (other.design == h.design)
            {
                error = where + "is in the hangar twice";
                return false;
            }
        c.hangar.push_back(h);
    }
    return true;
}

bool Parse(const json& j, Catalogue& out, std::string& error)
{
    error.clear();
    if (!j.is_object())
    {
        error = "not a ship catalogue (not an object)";
        return false;
    }
    if (!OnlyKnownKeys(j,
                       { "rules", "modules", "sections", "frames", "designs", "doctrines", "hangar",
                         "families", "lines", "damageTypes", "layers" },
                       error))
        return false;

    Catalogue c;
    if (!j.contains("rules") || !j["rules"].is_object())
    {
        error = "'rules' is missing";
        return false;
    }
    const json& rj = j["rules"];
    if (!OnlyKnownKeys(rj,
                       { "speedBase",
                         "speedPerAccel",
                         "rcsPerTurn",
                         "buildSecondsPerMass",
                         "buildSecondsPerPart",
                         "plain",
                         "cruise",
                         "baseHull",
                         "baseGun",
                         "minEffect",
                         "lockRange",
                         "lockBase",
                         "lockRef",
                         "lockMin",
                         "lockMax",
                         "lockGrace",
                         "scanRes",
                         "gun",
                         "energy",
                         "recharge",
                         "shield",
                         "shieldRegen",
                         "shieldDelay" },
                       error))
    {
        error = "rules: " + error;
        return false;
    }
    for (const char* key : { "speedBase", "speedPerAccel", "rcsPerTurn", "buildSecondsPerMass",
                             "buildSecondsPerPart", "plain", "cruise", "baseHull", "baseGun" })
        if (!rj.contains(key))
        {
            error = std::string("rules: '") + key + "' is missing";
            return false;
        }
    if (!ReadNumber(rj, "speedBase", c.rules.speedBase, error) ||
        !ReadNumber(rj, "speedPerAccel", c.rules.speedPerAccel, error) ||
        !ReadNumber(rj, "rcsPerTurn", c.rules.rcsPerTurn, error) ||
        !ReadNumber(rj, "buildSecondsPerMass", c.rules.buildSecondsPerMass, error) ||
        !ReadNumber(rj, "buildSecondsPerPart", c.rules.buildSecondsPerPart, error) ||
        !ReadNumber(rj, "plain", c.rules.plain, error) ||
        !ReadNumber(rj, "cruise", c.rules.cruise, error) ||
        !ReadNumber(rj, "baseHull", c.rules.baseHull, error) ||
        !ReadNumber(rj, "baseGun", c.rules.baseGun, error))
    {
        error = "rules: " + error;
        return false;
    }
    if (rj.contains("minEffect") && !ReadNumber(rj, "minEffect", c.minEffect, error))
    {
        error = "rules: " + error;
        return false;
    }
    for (auto [key, field] : { std::pair<const char*, float*>{ "lockRange", &c.rules.lockRange },
                               { "lockBase", &c.rules.lockBase },
                               { "lockRef", &c.rules.lockRef },
                               { "lockMin", &c.rules.lockMin },
                               { "lockMax", &c.rules.lockMax },
                               { "lockGrace", &c.rules.lockGrace },
                               { "scanRes", &c.rules.scanRes },
                               { "energy", &c.rules.energy },
                               { "recharge", &c.rules.recharge },
                               { "shield", &c.rules.shield },
                               { "shieldRegen", &c.rules.shieldRegen },
                               { "shieldDelay", &c.rules.shieldDelay } })
        if (rj.contains(key) && !ReadNumber(rj, key, *field, error))
        {
            error = "rules: " + error;
            return false;
        }
    if (rj.contains("gun") && !ReadGunSpec(rj["gun"], c.rules.gun, error))
    {
        error = "rules: " + error;
        return false;
    }
    if (c.rules.lockRef <= 0.0f || c.rules.scanRes <= 0.0f || c.rules.lockMin <= 0.0f ||
        c.rules.lockMax < c.rules.lockMin)
    {
        error = "rules: the lock numbers must be positive, with lockMax at least lockMin";
        return false;
    }
    if (c.rules.energy < 0.0f || c.rules.recharge < 0.0f || c.rules.shield < 0.0f ||
        c.rules.shieldRegen < 0.0f || c.rules.shieldDelay < 0.0f)
    {
        error = "rules: the capacitor and shield numbers may not be below zero";
        return false;
    }
    if (c.rules.rcsPerTurn <= 0.0f)
    {
        error = "rules: 'rcsPerTurn' must be more than zero";
        return false;
    }

    // Each list is read the same way: an array of entries, each named in its error.
    auto readList = [&](const char* key, auto& list, auto parse) -> bool
    {
        if (!j.contains(key) || !j[key].is_array())
        {
            error = std::string("'") + key + "' is not a list";
            return false;
        }
        for (const json& e : j[key])
        {
            typename std::decay_t<decltype(list)>::value_type item;
            std::string                                       err;
            if (!parse(e, item, err))
            {
                error = std::string(key) + " '" + item.id + "': " + err;
                return false;
            }
            list.push_back(std::move(item));
        }
        return Unique(list, key, error);
    };
    if (!readList("modules", c.modules, ParseModule) ||
        !readList("sections", c.sections, ParseSection) ||
        !readList("frames", c.frames, ParseFrame) || !readList("designs", c.designs, ParseDesign))
        return false;

    for (const Design& d : c.designs)
        if (!Validate(c, d, error))
            return false;
    if (!ReadDamageTypes(j, c, error) || !ReadFamilies(j, c, error) || !ReadLines(j, c, error) ||
        !CheckEffects(c, error) || !MakeVariants(c, error) || !ReadDoctrines(j, c, error) ||
        !ReadHangar(j, c, error))
        return false;

    out = std::move(c);
    return true;
}

json ToJson(const Design& d)
{
    json j = { { "id", d.id },   { "name", d.name }, { "frame", d.frame },
               { "bow", d.bow }, { "mid", d.mids },  { "stern", d.stern } };
    json fit = json::array();
    for (const FitLine& l : d.fit)
    {
        json line = {
            { "module", l.module }, { "in", l.in }, { "on", l.on }, { "count", l.count }
        };
        if (l.scale > 0.0f)
            line["scale"] = l.scale;
        fit.push_back(std::move(line));
    }
    j["fit"] = std::move(fit);
    return j;
}

bool FromJson(const json& j, Design& out, std::string& error)
{
    Design d;
    if (!ParseDesign(j, d, error))
        return false;
    out = std::move(d);
    return true;
}

std::string ContentId(const Design& d)
{
    // Everything that makes it the ship it is, and nothing that only names it. nlohmann's
    // object keeps its keys sorted and writes numbers its own way, so the text is the same
    // wherever it is made.
    json j = ToJson(d);
    j.erase("id");
    j.erase("name");
    const std::string text = j.dump();
    uint32_t          h = 2166136261u;
    for (unsigned char ch : text)
    {
        h ^= ch;
        h *= 16777619u;
    }
    char buf[16];
    std::snprintf(buf, sizeof buf, "u:%08x", (unsigned)h);
    return buf;
}

namespace
{
std::string Leading(const std::vector<std::pair<std::string, float>>& shares)
{
    std::string best;
    float       most = -1.0f;
    for (const auto& [id, share] : shares)
        if (share > most)
        {
            best = id;
            most = share;
        }
    return best;
}

// One vector of a style: `ids` with the goods each is made of.
template <class T>
std::vector<std::pair<std::string, float>>
Shares(const std::vector<T>& of, const std::vector<double>& supply,
       const std::map<std::string, double>* culture, double weight)
{
    std::vector<std::pair<std::string, float>> out;
    if (of.empty())
        return out;
    std::vector<double> economy, lean;
    double              economyTotal = 0.0, leanTotal = 0.0;
    for (const T& x : of)
    {
        double units = 0.0;
        for (ResourceType g : x.goods)
            if ((size_t)g.Index() < supply.size())
                units += std::max(0.0, supply[(size_t)g.Index()]);
        economy.push_back(units);
        economyTotal += units;
        double w = 0.0;
        if (culture != nullptr)
        {
            const auto it = culture->find(x.id);
            w = it != culture->end() ? std::max(0.0, it->second) : 0.0;
        }
        lean.push_back(w);
        leanTotal += w;
    }
    const double n = (double)of.size();
    // Nothing to trade: the people alone. Nothing to lean on: evenly.
    const double c = economyTotal > 0.0 ? std::clamp(weight, 0.0, 1.0) : 1.0;
    for (size_t i = 0; i < of.size(); ++i)
    {
        const double e = economyTotal > 0.0 ? economy[i] / economyTotal : 0.0;
        const double p = leanTotal > 0.0 ? lean[i] / leanTotal : 1.0 / n;
        out.emplace_back(of[i].id, (float)((1.0 - c) * e + c * p));
    }
    return out;
}
}  // namespace

std::string Style::LeadingFamily() const
{
    return Leading(families);
}

std::string Style::LeadingLine() const
{
    return Leading(lines);
}

Style StyleFrom(const Catalogue& c, const std::vector<double>& supply,
                const std::map<std::string, double>* culture, double cultureWeight)
{
    Style s;
    s.families = Shares(c.families, supply, culture, cultureWeight);
    s.lines = Shares(c.lines, supply, culture, cultureWeight);
    return s;
}

LayerTable NeutralTable()
{
    LayerTable t;
    for (TypeValues& row : t)
        row.fill(1.0f);
    return t;
}

float Effect(const Catalogue& c, const TypeValues& mix, const LayerTable& resist, int layer)
{
    float typed = 0.0f, effect = 0.0f;
    for (size_t t = 0; t < (size_t)MAX_DAMAGE_TYPES; ++t)
    {
        typed += mix[t];
        effect += mix[t] * c.layers[(size_t)layer][t] * resist[(size_t)layer][t];
    }
    return std::max(0.0f, 1.0f - typed) + effect;
}

void Strike(const Catalogue& c, const TypeValues& mix, const LayerTable& resist, float amount,
            Pools& pools)
{
    float* const pool[LayerCount] = { &pools.shield, &pools.armour, &pools.hull };
    for (int layer = 0; layer < LayerCount && amount > 0.0f; ++layer)
    {
        float& left = *pool[layer];
        if (left <= 0.0f)
            continue;
        const float m = Effect(c, mix, resist, layer);
        if (m <= 0.0f)
            continue;
        const float need = amount * m;
        if (left >= need)
        {
            left -= need;
            return;
        }
        amount -= left / m;  // what the broken layer did not hold carries on, raw
        left = 0.0f;
    }
}

bool ReadResist(const json& j, const Catalogue& c, LayerTable& out, std::string& err)
{
    return ReadLayerTable(j, c, out, err);
}

TypeValues MixOf(const Catalogue& c, const std::string& type)
{
    TypeValues mix{};
    for (size_t t = 0; t < c.damageTypes.size() && t < mix.size(); ++t)
        if (c.damageTypes[t] == type)
            mix[t] = 1.0f;
    return mix;
}

float PoolEffect(const Catalogue& c, const TypeValues& mix, const LayerTable& resist, float armour,
                 float hull)
{
    armour = std::max(0.0f, armour);
    hull = std::max(0.0f, hull);
    float       seconds = 0.0f;  // per point of raw damage a second
    const float pools[2] = { armour, hull };
    const int   layers[2] = { LayerArmour, LayerHull };
    for (int i = 0; i < 2; ++i)
    {
        const float m = Effect(c, mix, resist, layers[i]);
        if (pools[i] > 0.0f)
            seconds += m > 0.0f ? pools[i] / m : 1e9f;
    }
    return seconds > 0.0f ? (armour + hull) / seconds : 1.0f;
}

std::string StyleWords(const Catalogue& c, const Style& s, bool brief)
{
    auto order = [](std::vector<std::pair<std::string, float>> v)
    {
        std::stable_sort(v.begin(), v.end(),
                         [](const auto& a, const auto& b) { return a.second > b.second; });
        return v;
    };
    auto percent = [](float share)
    {
        char buf[16];
        std::snprintf(buf, sizeof buf, " %.0f%%", 100.0f * share);
        return std::string(buf);
    };
    std::string families, lines;
    for (const auto& [id, share] : order(s.families))
    {
        const Family* f = c.FindFamily(id);
        if (f == nullptr || (brief && !families.empty()))
            continue;
        families += (families.empty() ? "" : ", ") + f->name + percent(share);
    }
    for (const auto& [id, share] : order(s.lines))
    {
        const Line* l = c.FindLine(id);
        if (l == nullptr || (brief && !lines.empty()))
            continue;
        lines += (lines.empty() ? "" : ", ") + l->name + " hulls" + percent(share);
    }
    return families.empty() ? lines : lines.empty() ? families : families + "; " + lines;
}

std::string FitWords(const Catalogue& c, const std::string& design)
{
    const Variant* v = c.FindVariant(design);
    if (v == nullptr)
        return std::string();
    const Family* f = c.FindFamily(v->family);
    const Line*   l = v->line.empty() ? nullptr : c.FindLine(v->line);
    std::string   out = f != nullptr ? f->name : v->family;
    if (l != nullptr)
        out += (out.empty() ? "" : ", ") + l->name;
    return out;
}

bool IsPlayerDesign(const std::string& id)
{
    return id.size() == 10 && id[0] == 'u' && id[1] == ':';
}

bool Load(const std::string& path, Catalogue& out, std::string& error)
{
    std::ifstream in(path);
    if (!in.is_open())
    {
        error = "cannot open " + path;
        return false;
    }
    const json j = json::parse(in, nullptr, false);
    if (j.is_discarded())
    {
        error = path + ": not valid JSON";
        return false;
    }
    if (!Parse(j, out, error))
    {
        error = path + ": " + error;
        return false;
    }
    return true;
}
}  // namespace Ships
